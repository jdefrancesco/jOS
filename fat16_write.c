/// @file
/// fat16_write.c - create, write and remove files on a mounted FAT16 volume,
/// through vol->disk.write. fat16_write.h describes what callers can rely on.
///
/// Every change goes to the disk at once. The volume's two sector caches
/// always match the disk: a sector is changed in its cache and then written
/// back, and a cache is dropped if that write fails or if data is written
/// past it. The FAT is changed in every copy by set_fat(), which keeps the
/// copies in step even when a write fails.
///
/// Order of writes: new clusters are allocated as a chain no file reaches,
/// the data is written, and only then is the chain linked onto the file and
/// its size recorded. Removing a file marks its entry deleted before freeing
/// its clusters. So a file never points at a free cluster.
#include <stddef.h>

#include "fat16_internal.h"
#include "fat16_write.h"

#define FAT16_OK 0

/// @brief Store a 16-bit value little-endian.
/// @param[out] p Where its first byte goes.
/// @param v Value to store.
static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/// @brief Write count whole sectors straight from buf.
/// @param vol Volume whose disk is written.
/// @param lba First sector.
/// @param count Number of sectors.
/// @param buf Data of count sectors.
/// @return false if the sectors are off the disk or the write fails.
static bool write_sectors(struct fat16_volume_t *vol, uint32_t lba, uint32_t count,
                          const void *buf)
{
    return fat16_on_disk(vol, lba, count) && vol->disk.write(lba, count, buf);
}

/// @brief Write a cached sector back.
///
/// If that fails, the disk may no longer match the cache, so the cache is
/// dropped.
/// @param vol Volume whose disk is written.
/// @param[in,out] cache A valid cache of the volume.
/// @return false if the write fails.
static bool store_cached(struct fat16_volume_t *vol, struct fat16_sector_cache_t *cache)
{
    if (write_sectors(vol, cache->lba, 1, cache->data)) {
        return true;
    }
    cache->valid = false;
    return false;
}

/// @brief Drop the data cache if it holds one of count sectors from lba.
///
/// Called when data is about to be written straight to those sectors.
/// @param vol Volume whose data cache is checked.
/// @param lba First sector to be written.
/// @param count Number of sectors to be written.
static void forget_cached(struct fat16_volume_t *vol, uint32_t lba, uint32_t count)
{
    struct fat16_sector_cache_t *cache = &vol->data_cache;

    if (cache->valid && cache->lba >= lba && cache->lba - lba < count) {
        cache->valid = false;
    }
}

/// @brief How many clusters hold bytes bytes?
/// @param vol Mounted volume.
/// @param bytes A file size.
/// @return bytes divided by the cluster size, rounded up.
static uint32_t clusters_for(const struct fat16_volume_t *vol, uint32_t bytes)
{
    return (uint32_t)(((uint64_t)bytes + vol->cluster_size - 1) / vol->cluster_size);
}

// ---- the FAT ----------------------------------------------------------------

/// @brief Write the cached FAT sector to the first copies copies of the FAT.
/// @param vol Volume whose FAT cache holds the sector.
/// @param sector The sector's offset within a FAT.
/// @param copies How many copies to write, from the first.
/// @return How many it wrote before a write failed (copies if none did).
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

/// @brief Set the FAT entry of a data cluster to value in every copy of the
///        FAT.
///
/// All or nothing: if a copy cannot be written, the copies already written
/// get the old value back (as far as the disk allows) and the call fails.
/// @param vol Volume to change.
/// @param cluster A data cluster.
/// @param value New FAT entry: FAT_FREE, the next cluster or FAT16_EOC_MARK.
/// @return false if the disk fails.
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

/// @brief Find a free data cluster, searching on from where the last search
///        stopped.
/// @param vol Volume to search.
/// @param[out] out The free cluster.
/// @return FAT16_OK, FAT16_NO_SPACE or FAT16_IO_ERROR.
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

/// @brief Free the chain starting at cluster.
///
/// Clusters are freed as they are passed, so a looping chain ends at the
/// first one freed twice.
/// @param vol Volume to change.
/// @param cluster First cluster of the chain.
/// @return false, leaving the rest of the chain allocated, at a disk error
///         or a link that is neither a data cluster nor the end of the
///         chain.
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

/// @brief Free the chain starting at first, if there is one.
/// @param vol Volume to change.
/// @param first First cluster of the chain, or 0 for none.
/// @return false if free_chain() fails.
static bool release(struct fat16_volume_t *vol, uint32_t first)
{
    return first == 0 || free_chain(vol, first);
}

/// @brief Make a free cluster the new end of a chain.
/// @param vol Volume to change.
/// @param cluster A free data cluster.
/// @param tail Last cluster of the chain to extend, or 0 to start a new
///        chain.
/// @return false if the disk fails; the FAT is then as it was.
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

/// @brief Allocate count clusters as a new chain, which no file reaches
///        until it is attached.
/// @param vol Volume to change.
/// @param count Number of clusters.
/// @param[out] head First cluster of the chain, or 0 on failure.
/// @return FAT16_OK, or FAT16_NO_SPACE or FAT16_IO_ERROR with the clusters
///         taken freed again.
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

/// @brief Write entry into the root directory at index.
/// @param vol Volume to change.
/// @param index Root directory index, below vol->root_count.
/// @param entry Directory entry to store.
/// @return false if the disk fails.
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

/// @brief Is a directory entry free for a new file?
/// @param entry Directory entry.
/// @return true if it is deleted or past the end of the directory.
static bool is_unused(const struct fat16_dir_entry_t *entry)
{
    return entry->name[0] == ENTRY_END_OF_DIR || entry->name[0] == ENTRY_DELETED;
}

/// @brief Search the root directory for an entry called name and for the
///        first unused entry.
/// @param vol Volume to search.
/// @param name On-disk 8.3 name.
/// @param[out] match Index of the in-use entry called name, or -1.
/// @param[out] slot Index of the first unused entry, or -1.
/// @return false if the disk fails.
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

/// @brief Make the directory entry of an empty regular file.
/// @param name On-disk 8.3 name.
/// @return The entry, with zero dates as mkimg.py writes.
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

/// @brief Empty the file at index, then free the clusters it had.
/// @param vol Volume to change.
/// @param index Root directory index of an in-use entry.
/// @return index, or FAT16_INVALID (the volume label or a directory) or
///         FAT16_IO_ERROR.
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

/// @brief Merge len bytes from in into sector lba at byte skip, through the
///        data cache.
/// @param vol Volume to change.
/// @param lba Sector to change.
/// @param skip Byte offset in the sector.
/// @param in Data to merge.
/// @param len Bytes to merge; skip + len is at most a sector.
/// @return false if the disk fails.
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

/// @brief Copy len bytes from in to byte pos of a data cluster.
///
/// Whole sectors go straight to the disk; partial ones are merged through
/// the data cache.
/// @param vol Volume to change.
/// @param cluster A data cluster.
/// @param pos Byte offset in the cluster.
/// @param in Data to write.
/// @param len Bytes to write; pos + len is at most the cluster size.
/// @return false if the disk fails.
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

/// @brief Write len bytes at byte pos of the chain starting at cluster.
/// @param vol Volume to change.
/// @param cluster First cluster of the chain.
/// @param pos Byte offset in the chain.
/// @param in Data to write.
/// @param len Bytes to write; the chain must be long enough.
/// @return false if the disk fails or the chain is broken.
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

/// @brief Write size bytes at offset of a file.
///
/// What falls inside the file's have clusters goes through its own chain,
/// the rest from the start of the new chain at head.
/// @param vol Volume to change.
/// @param entry The file's directory entry.
/// @param have Clusters the file has now.
/// @param head First cluster of the new chain, or 0 if none is needed.
/// @param offset Byte offset in the file.
/// @param in Data to write.
/// @param size Bytes to write.
/// @return false if the disk fails or a chain is broken.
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

/// @brief Find the last of a file's clusters, checked to end its chain, so a
///        chain that disagrees with the file's size is not extended.
/// @param vol Mounted volume.
/// @param entry The file's directory entry.
/// @param have Clusters the file's size needs.
/// @param[out] last The last cluster, or 0 if the file has none.
/// @return false if the disk fails or the chain is not have clusters long.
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

/// @brief Make a write visible: link the new chain onto the file and record
///        its new size.
/// @param vol Volume to change.
/// @param index The file's root directory index.
/// @param entry The file's directory entry before the write.
/// @param last The file's last cluster, or 0 if it has none.
/// @param head First cluster of the new chain, or 0 if there is none.
/// @param end Offset just past the written bytes.
/// @return false if the disk fails; the file is then as it was.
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

/// @brief Grow the chain if needed, write the data, then commit.
///
/// Clusters taken are given back if a later step fails.
/// @param vol Volume to change.
/// @param index The file's root directory index.
/// @param entry The file's directory entry.
/// @param offset Byte offset in the file, at most its size.
/// @param in Data to write.
/// @param size Bytes to write; offset + size does not overflow.
/// @return FAT16_OK, FAT16_NO_SPACE or FAT16_IO_ERROR.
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

/// @brief Load the regular file at index, if there is one to write to.
/// @param vol Mounted volume.
/// @param index Root directory index.
/// @param[out] entry The file's directory entry.
/// @return FAT16_OK, FAT16_READ_ONLY, FAT16_NOT_FOUND or FAT16_IO_ERROR.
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
