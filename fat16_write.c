// fat16_write.c - create, write and remove files on a mounted FAT16 volume,
// through vol->disk.write. fat16_write.h describes what callers can rely on.
//
// Every change goes to the disk at once. The volume's two sector caches
// always match the disk: a sector is changed in its cache and then written
// back, and a cache is dropped if that write fails or if data is written
// past it. The FAT is changed in every copy by set_fat(), which keeps the
// copies in step even when a write fails.
//
// Order of writes: new clusters are allocated as a chain no file reaches,
// the data is written, and only then is the chain linked onto the file and
// its size recorded. Removing a file marks its entry deleted before freeing
// its clusters. So a file never points at a free cluster.
#include <stddef.h>

#include "fat16_internal.h"
#include "fat16_write.h"

#define FAT16_OK 0

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static bool write_sectors(struct fat16_volume_t *vol, uint32_t lba, uint32_t count,
                          const void *buf)
{
    return fat16_on_disk(vol, lba, count) && vol->disk.write(lba, count, buf);
}

// Write a cached sector back. If that fails, the disk may no longer match
// the cache, so the cache is dropped.
static bool store_cached(struct fat16_volume_t *vol, struct fat16_sector_cache_t *cache)
{
    if (write_sectors(vol, cache->lba, 1, cache->data)) {
        return true;
    }
    cache->valid = false;
    return false;
}

// Data is about to be written straight to count sectors from lba: drop the
// data cache if it holds one of them.
static void forget_cached(struct fat16_volume_t *vol, uint32_t lba, uint32_t count)
{
    struct fat16_sector_cache_t *cache = &vol->data_cache;

    if (cache->valid && cache->lba >= lba && cache->lba - lba < count) {
        cache->valid = false;
    }
}

static uint32_t clusters_for(const struct fat16_volume_t *vol, uint32_t bytes)
{
    return (uint32_t)(((uint64_t)bytes + vol->cluster_size - 1) / vol->cluster_size);
}

// ---- the FAT ----------------------------------------------------------------

// Write the cached FAT sector (sector is its offset within a FAT) to the
// first copies copies of the FAT. Returns how many it wrote.
static uint32_t write_fat_copies(struct fat16_volume_t *vol, uint32_t sector, uint32_t copies)
{
    for (uint32_t copy = 0; copy < copies; copy++) {
        uint32_t lba = vol->fat_lba + copy * vol->sectors_per_fat + sector;
        if (!write_sectors(vol, lba, 1, vol->fat_cache.data)) {
            return copy;
        }
    }
    return copies;
}

// Set the FAT entry of a data cluster to value in every copy of the FAT.
// All or nothing: if a copy cannot be written, the copies already written
// get the old value back (as far as the disk allows) and the call fails.
static bool set_fat(struct fat16_volume_t *vol, uint32_t cluster, uint16_t value)
{
    uint32_t offset = cluster * FAT_ENTRY_SIZE;
    uint32_t sector = offset / SECTOR_SIZE;

    if (!fat16_load_sector(vol, &vol->fat_cache, vol->fat_lba + sector)) {
        return false;
    }
    uint8_t *slot = vol->fat_cache.data + offset % SECTOR_SIZE;
    uint16_t old = fat16_get_u16(slot);
    put_u16(slot, value);
    uint32_t written = write_fat_copies(vol, sector, vol->fat_count);
    if (written == vol->fat_count) {
        return true;
    }
    put_u16(slot, old);
    (void)write_fat_copies(vol, sector, written); // undo; the call fails either way
    vol->fat_cache.valid = false;
    return false;
}

// A free data cluster, searching on from where the last search stopped.
static int32_t find_free_cluster(struct fat16_volume_t *vol, uint32_t *out)
{
    uint32_t cluster = vol->next_free;

    for (uint32_t i = 0; i < vol->cluster_count; i++, cluster++) {
        uint32_t value;

        if (!fat16_is_data_cluster(vol, cluster)) {
            cluster = FIRST_DATA_CLUSTER;
        }
        if (!fat16_next_cluster(vol, cluster, &value)) {
            return FAT16_IO_ERROR;
        }
        if (value == FAT_FREE) {
            *out = cluster;
            vol->next_free = cluster + 1;
            return FAT16_OK;
        }
    }
    return FAT16_NO_SPACE;
}

// Free the chain starting at cluster. False, leaving the rest of the chain
// allocated, at a disk error or a link that is neither a data cluster nor
// the end of the chain. Clusters are freed as they are passed, so a looping
// chain ends at the first one freed twice.
static bool free_chain(struct fat16_volume_t *vol, uint32_t cluster)
{
    for (uint32_t i = 0; i < vol->cluster_count; i++) {
        uint32_t next;

        if (!fat16_is_data_cluster(vol, cluster) || !fat16_next_cluster(vol, cluster, &next) ||
            !set_fat(vol, cluster, FAT_FREE)) {
            return false;
        }
        if (next >= FAT16_END_OF_CHAIN) {
            return true;
        }
        cluster = next;
    }
    return false;
}

// Free the chain starting at first, if there is one (first is not 0).
static bool release(struct fat16_volume_t *vol, uint32_t first)
{
    return first == 0 || free_chain(vol, first);
}

// Make a free cluster the new end of the chain ending at tail (0: it starts
// a new chain). On failure the FAT is as it was.
static bool claim(struct fat16_volume_t *vol, uint32_t cluster, uint32_t tail)
{
    if (!set_fat(vol, cluster, FAT16_EOC_MARK)) {
        return false;
    }
    if (tail == 0 || set_fat(vol, tail, (uint16_t)cluster)) {
        return true;
    }
    (void)set_fat(vol, cluster, FAT_FREE); // undo; the call fails either way
    return false;
}

// Allocate count clusters as a new chain, which no file reaches until it is
// attached. On failure the clusters taken are freed again.
static int32_t alloc_chain(struct fat16_volume_t *vol, uint32_t count, uint32_t *head)
{
    uint32_t tail = 0;

    *head = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t cluster;
        int32_t status = find_free_cluster(vol, &cluster);

        if (status == FAT16_OK && !claim(vol, cluster, tail)) {
            status = FAT16_IO_ERROR;
        }
        if (status != FAT16_OK) {
            (void)release(vol, *head); // undo; status is what gets reported
            *head = 0;
            return status;
        }
        if (*head == 0) {
            *head = cluster;
        }
        tail = cluster;
    }
    return FAT16_OK;
}

// ---- the root directory -----------------------------------------------------

// Write entry into the root directory at index (below vol->root_count).
static bool store_entry(struct fat16_volume_t *vol, uint32_t index,
                        const struct fat16_dir_entry_t *entry)
{
    struct fat16_sector_cache_t *cache = &vol->data_cache;

    if (!fat16_load_sector(vol, cache, vol->root_lba + index / ENTRIES_PER_SECTOR)) {
        return false;
    }
    fat16_copy_bytes(cache->data + (index % ENTRIES_PER_SECTOR) * DIR_ENTRY_SIZE, entry,
                     DIR_ENTRY_SIZE);
    return store_cached(vol, cache);
}

static bool is_unused(const struct fat16_dir_entry_t *entry)
{
    return entry->name[0] == ENTRY_END_OF_DIR || entry->name[0] == ENTRY_DELETED;
}

// Search the root directory for an in-use entry called name (*match, or -1)
// and for the first unused entry (*slot, or -1). False if the disk fails.
static bool find_name(struct fat16_volume_t *vol, const uint8_t name[SHORT_NAME_LEN],
                      int32_t *match, int32_t *slot)
{
    struct fat16_dir_entry_t entry;

    *match = -1;
    *slot = -1;
    for (uint32_t i = 0; i < vol->root_count; i++) {
        if (!fat16_entry(vol, i, &entry)) {
            return false;
        }
        if (is_unused(&entry)) {
            if (*slot < 0) {
                *slot = (int32_t)i;
            }
            if (entry.name[0] == ENTRY_END_OF_DIR) {
                return true;
            }
        } else if (entry.attributes != FAT16_ATTR_LFN && fat16_has_name(&entry, name)) {
            *match = (int32_t)i;
            return true;
        }
    }
    return true;
}

// An empty regular file called name, with zero dates as mkimg.py writes.
static struct fat16_dir_entry_t new_entry(const uint8_t name[SHORT_NAME_LEN])
{
    struct fat16_dir_entry_t entry;
    uint8_t *bytes = (uint8_t *)&entry;

    for (uint32_t i = 0; i < DIR_ENTRY_SIZE; i++) {
        bytes[i] = 0;
    }
    fat16_copy_bytes(entry.name, name, NAME_LEN);
    fat16_copy_bytes(entry.ext, name + NAME_LEN, EXT_LEN);
    entry.attributes = FAT16_ATTR_ARCHIVE;
    return entry;
}

// Empty the file at index, then free the clusters it had.
static int32_t empty_file(struct fat16_volume_t *vol, uint32_t index)
{
    struct fat16_dir_entry_t entry;

    if (!fat16_entry(vol, index, &entry)) {
        return FAT16_IO_ERROR;
    }
    if (!fat16_is_file(&entry)) {
        return FAT16_INVALID; // the volume label or a directory
    }
    uint32_t first = entry.cluster_index;
    entry.cluster_index = 0;
    entry.file_size = 0;
    if (!store_entry(vol, index, &entry)) {
        return FAT16_IO_ERROR;
    }
    return release(vol, first) ? (int32_t)index : FAT16_IO_ERROR;
}

int32_t fat16_create(struct fat16_volume_t *vol, const char *path)
{
    uint8_t name[SHORT_NAME_LEN];
    int32_t match;
    int32_t slot;

    if (vol->disk.write == NULL) {
        return FAT16_READ_ONLY;
    }
    if (path == NULL || !fat16_short_name(path, name)) {
        return FAT16_INVALID;
    }
    if (!find_name(vol, name, &match, &slot)) {
        return FAT16_IO_ERROR;
    }
    if (match >= 0) {
        return empty_file(vol, (uint32_t)match);
    }
    if (slot < 0) {
        return FAT16_NO_SPACE;
    }
    struct fat16_dir_entry_t entry = new_entry(name);
    return store_entry(vol, (uint32_t)slot, &entry) ? slot : FAT16_IO_ERROR;
}

int32_t fat16_remove(struct fat16_volume_t *vol, const char *path)
{
    struct fat16_dir_entry_t entry;

    if (vol->disk.write == NULL) {
        return FAT16_READ_ONLY;
    }
    int32_t index = fat16_find(vol, path);
    if (index < 0) {
        return index;
    }
    if (!fat16_entry(vol, (uint32_t)index, &entry)) {
        return FAT16_IO_ERROR;
    }
    uint32_t first = entry.cluster_index;
    entry.name[0] = ENTRY_DELETED;
    if (!store_entry(vol, (uint32_t)index, &entry)) {
        return FAT16_IO_ERROR;
    }
    return release(vol, first) ? FAT16_OK : FAT16_IO_ERROR;
}

// ---- writing data -----------------------------------------------------------

// Merge len bytes from in into sector lba at byte skip, through the data cache.
static bool merge_into_sector(struct fat16_volume_t *vol, uint32_t lba, uint32_t skip,
                              const uint8_t *in, uint32_t len)
{
    struct fat16_sector_cache_t *cache = &vol->data_cache;

    if (!fat16_load_sector(vol, cache, lba)) {
        return false;
    }
    fat16_copy_bytes(cache->data + skip, in, len);
    return store_cached(vol, cache);
}

// Copy len bytes from in to byte pos of a data cluster. Whole sectors go
// straight to the disk; partial ones are merged through the data cache.
static bool write_to_cluster(struct fat16_volume_t *vol, uint32_t cluster, uint32_t pos,
                             const uint8_t *in, uint32_t len)
{
    uint32_t lba = fat16_cluster_lba(vol, cluster) + pos / SECTOR_SIZE;
    uint32_t skip = pos % SECTOR_SIZE;

    while (len > 0) {
        uint32_t chunk;

        if (skip == 0 && len >= SECTOR_SIZE) {
            uint32_t count = len / SECTOR_SIZE;
            forget_cached(vol, lba, count);
            if (!write_sectors(vol, lba, count, in)) {
                return false;
            }
            lba += count;
            chunk = count * SECTOR_SIZE;
        } else {
            chunk = SECTOR_SIZE - skip < len ? SECTOR_SIZE - skip : len;
            if (!merge_into_sector(vol, lba, skip, in, chunk)) {
                return false;
            }
            lba++;
            skip = 0;
        }
        in += chunk;
        len -= chunk;
    }
    return true;
}

// Write len bytes at byte pos of the chain starting at cluster.
static bool write_chain(struct fat16_volume_t *vol, uint32_t cluster, uint32_t pos,
                        const uint8_t *in, uint32_t len)
{
    uint32_t cs = vol->cluster_size;

    if (!fat16_follow_chain(vol, &cluster, pos / cs)) {
        return false;
    }
    pos %= cs;
    while (len > 0) {
        uint32_t chunk = cs - pos < len ? cs - pos : len;
        if (!write_to_cluster(vol, cluster, pos, in, chunk)) {
            return false;
        }
        in += chunk;
        len -= chunk;
        pos = 0;
        if (len > 0 && !fat16_follow_chain(vol, &cluster, 1)) {
            return false;
        }
    }
    return true;
}

// Write size bytes at offset: what falls inside the file's have clusters
// through its own chain, the rest from the start of the new chain at head.
static bool write_data(struct fat16_volume_t *vol, const struct fat16_dir_entry_t *entry,
                       uint32_t have, uint32_t head, uint32_t offset, const uint8_t *in,
                       uint32_t size)
{
    uint64_t capacity = (uint64_t)have * vol->cluster_size;
    uint32_t inside = 0;

    if (offset < capacity) {
        inside = capacity - offset < size ? (uint32_t)(capacity - offset) : size;
        if (!write_chain(vol, entry->cluster_index, offset, in, inside)) {
            return false;
        }
    }
    return inside == size || write_chain(vol, head, 0, in + inside, size - inside);
}

// The last of a file's have clusters (0 if it has none), checked to end its
// chain, so a chain that disagrees with the file's size is not extended.
static bool find_last(struct fat16_volume_t *vol, const struct fat16_dir_entry_t *entry,
                      uint32_t have, uint32_t *last)
{
    *last = 0;
    if (have == 0) {
        return true;
    }
    *last = entry->cluster_index;
    return have <= vol->cluster_count && fat16_follow_chain(vol, last, have - 1) &&
           fat16_ends_chain(vol, *last);
}

// Make the write visible: link the new chain at head (if any) onto the file
// after last, and record the size end. On failure the file is as it was.
static bool commit(struct fat16_volume_t *vol, uint32_t index, struct fat16_dir_entry_t entry,
                   uint32_t last, uint32_t head, uint32_t end)
{
    if (end <= entry.file_size) {
        return true; // overwritten in place: the entry does not change
    }
    entry.file_size = end;
    if (head == 0) {
        return store_entry(vol, index, &entry); // grew within its last cluster
    }
    if (last == 0) {
        entry.cluster_index = head; // the file's first clusters
        return store_entry(vol, index, &entry);
    }
    if (!set_fat(vol, last, (uint16_t)head)) {
        return false;
    }
    if (store_entry(vol, index, &entry)) {
        return true;
    }
    (void)set_fat(vol, last, FAT16_EOC_MARK); // undo; the call fails either way
    return false;
}

// Grow the chain if needed, write the data, then commit. Clusters taken are
// given back if a later step fails.
static int32_t write_file(struct fat16_volume_t *vol, uint32_t index,
                          struct fat16_dir_entry_t entry, uint32_t offset, const uint8_t *in,
                          uint32_t size)
{
    uint32_t end = offset + size;
    uint32_t have = clusters_for(vol, entry.file_size);
    uint32_t need = clusters_for(vol, end);
    uint32_t last;
    uint32_t head = 0;

    if (!find_last(vol, &entry, have, &last)) {
        return FAT16_IO_ERROR;
    }
    if (need > vol->cluster_count) {
        return FAT16_NO_SPACE;
    }
    if (need > have) {
        int32_t status = alloc_chain(vol, need - have, &head);
        if (status != FAT16_OK) {
            return status;
        }
    }
    if (write_data(vol, &entry, have, head, offset, in, size) &&
        commit(vol, index, entry, last, head, end)) {
        return FAT16_OK;
    }
    (void)release(vol, head); // undo; the write fails either way
    return FAT16_IO_ERROR;
}

// The regular file at index, if there is one to write to.
static int32_t load_file(struct fat16_volume_t *vol, uint32_t index,
                         struct fat16_dir_entry_t *entry)
{
    if (vol->disk.write == NULL) {
        return FAT16_READ_ONLY;
    }
    if (index >= vol->root_count) {
        return FAT16_NOT_FOUND;
    }
    if (!fat16_entry(vol, index, entry)) {
        return FAT16_IO_ERROR;
    }
    return fat16_is_file(entry) ? FAT16_OK : FAT16_NOT_FOUND;
}

int64_t fat16_write(struct fat16_volume_t *vol, uint32_t index, uint32_t offset,
                    const void *buf, uint32_t size)
{
    struct fat16_dir_entry_t entry;
    int32_t status = load_file(vol, index, &entry);

    if (status != FAT16_OK) {
        return status;
    }
    if (offset > entry.file_size || size > UINT32_MAX - offset) {
        return FAT16_INVALID;
    }
    if (size == 0) {
        return 0;
    }
    status = write_file(vol, index, entry, offset, buf, size);
    return status == FAT16_OK ? (int64_t)size : status;
}
