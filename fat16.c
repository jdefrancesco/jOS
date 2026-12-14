// fat16.c - read-only FAT16, reading the disk through vol->disk.read.
//
// The disk is not trusted: mount validates the MBR and BPB against the disk
// size, and reads validate each cluster chain before following it. Every
// sector number is checked against the disk before it is read.
#include <stddef.h>

#include "fat16.h"

#define SECTOR_SIZE FAT16_SECTOR_SIZE
#define MBR_LBA 0
#define MBR_SIGNATURE_OFFSET 510
#define MBR_PART0_LBA_OFFSET (0x1BE + 8)
#define MBR_PART0_SIZE_OFFSET (0x1BE + 12)
#define DIR_ENTRY_SIZE 32
#define ENTRIES_PER_SECTOR (SECTOR_SIZE / DIR_ENTRY_SIZE)
#define FAT_ENTRY_SIZE 2
#define MAX_SECTORS_PER_CLUSTER 128
#define MAX_FAT_COUNT 4
#define FAT16_MIN_CLUSTERS 4085
#define FAT16_MAX_CLUSTERS 65524
#define FIRST_DATA_CLUSTER 2
#define FAT16_END_OF_CHAIN 0xFFF8
#define ENTRY_END_OF_DIR 0x00 // this and every later entry are unused
#define ENTRY_DELETED 0xE5
#define NAME_LEN 8
#define EXT_LEN 3

static uint16_t read_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool has_boot_signature(const uint8_t *sector)
{
    return sector[MBR_SIGNATURE_OFFSET] == 0x55 && sector[MBR_SIGNATURE_OFFSET + 1] == 0xAA;
}

static bool is_power_of_two(uint32_t v)
{
    return v != 0 && (v & (v - 1)) == 0;
}

static void copy_bytes(void *dst, const void *src, uint32_t n)
{
    uint8_t *to = dst;
    const uint8_t *from = src;

    for (uint32_t i = 0; i < n; i++) {
        to[i] = from[i];
    }
}

static bool on_disk(const struct fat16_volume_t *vol, uint64_t lba, uint64_t count)
{
    return lba + count <= vol->disk.sector_count;
}

// Read count whole sectors straight into buf.
static bool read_sectors(struct fat16_volume_t *vol, uint32_t lba, uint32_t count, void *buf)
{
    return on_disk(vol, lba, count) && vol->disk.read(lba, count, buf);
}

// Make cache hold sector lba.
static bool load_sector(struct fat16_volume_t *vol, struct fat16_sector_cache_t *cache, uint32_t lba)
{
    if (cache->valid && cache->lba == lba) {
        return true;
    }
    cache->valid = read_sectors(vol, lba, 1, cache->data);
    cache->lba = lba;
    return cache->valid;
}

static bool bpb_is_sane(const struct fat16_bpb_t *bpb)
{
    return bpb->bytes_per_sector == SECTOR_SIZE &&
           is_power_of_two(bpb->sectors_per_cluster) &&
           bpb->sectors_per_cluster <= MAX_SECTORS_PER_CLUSTER &&
           bpb->reserved_sector_count != 0 &&
           bpb->fat_count != 0 && bpb->fat_count <= MAX_FAT_COUNT &&
           bpb->root_entry_count != 0 &&
           bpb->root_entry_count % ENTRIES_PER_SECTOR == 0 &&
           bpb->sectors_per_fat != 0;
}

// Find partition 0 in the MBR. Its sectors must lie on the disk.
static bool find_partition(struct fat16_volume_t *vol, uint32_t *lba, uint32_t *sectors)
{
    const uint8_t *mbr = vol->data_cache.data;

    if (!load_sector(vol, &vol->data_cache, MBR_LBA) || !has_boot_signature(mbr)) {
        return false;
    }
    *lba = read_u32(mbr + MBR_PART0_LBA_OFFSET);
    *sectors = read_u32(mbr + MBR_PART0_SIZE_OFFSET);
    return *lba != 0 && *sectors != 0 && on_disk(vol, *lba, *sectors);
}

// Lay out the volume described by bpb inside the partition.
static bool set_geometry(struct fat16_volume_t *vol, const struct fat16_bpb_t *bpb,
                         uint32_t part_lba, uint32_t part_sectors)
{
    uint64_t total = bpb->sector_count != 0 ? bpb->sector_count : bpb->large_sector_count;
    uint64_t fat_lba = (uint64_t)part_lba + bpb->reserved_sector_count;
    uint64_t root_lba = fat_lba + (uint64_t)bpb->fat_count * bpb->sectors_per_fat;
    uint64_t data_lba = root_lba + bpb->root_entry_count / ENTRIES_PER_SECTOR;
    uint64_t end_lba = (uint64_t)part_lba + total;

    if (total > part_sectors || data_lba >= end_lba) {
        return false;
    }

    uint64_t cluster_count = (end_lba - data_lba) / bpb->sectors_per_cluster;
    uint64_t fat_entries = (uint64_t)bpb->sectors_per_fat * SECTOR_SIZE / FAT_ENTRY_SIZE;
    if (cluster_count < FAT16_MIN_CLUSTERS || cluster_count > FAT16_MAX_CLUSTERS ||
        fat_entries < cluster_count + FIRST_DATA_CLUSTER) {
        return false;
    }

    // All below end_lba, which find_partition checked is on the disk.
    vol->fat_lba = (uint32_t)fat_lba;
    vol->root_lba = (uint32_t)root_lba;
    vol->data_lba = (uint32_t)data_lba;
    vol->root_count = bpb->root_entry_count;
    vol->sectors_per_cluster = bpb->sectors_per_cluster;
    vol->cluster_size = (uint32_t)bpb->sectors_per_cluster * SECTOR_SIZE;
    vol->cluster_count = (uint32_t)cluster_count;
    return true;
}

bool fat16_mount(struct fat16_volume_t *vol, const struct fat16_disk_t *disk)
{
    struct fat16_bpb_t bpb;
    uint32_t part_lba;
    uint32_t part_sectors;

    vol->disk = *disk;
    vol->fat_cache.valid = false;
    vol->data_cache.valid = false;

    if (!find_partition(vol, &part_lba, &part_sectors) ||
        !load_sector(vol, &vol->data_cache, part_lba) ||
        !has_boot_signature(vol->data_cache.data)) {
        return false;
    }
    copy_bytes(&bpb, vol->data_cache.data, sizeof(bpb));
    return bpb_is_sane(&bpb) && set_geometry(vol, &bpb, part_lba, part_sectors);
}

static bool is_name_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static char to_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

// Copy up to max name characters from path into out (upper-cased).
// Returns how many were consumed, or -1 on an invalid character or overflow.
static int take_component(const char *path, uint8_t *out, int max)
{
    int i = 0;
    for (; path[i] != '\0' && path[i] != '.'; i++) {
        if (i == max || !is_name_char(path[i])) {
            return -1;
        }
        out[i] = (uint8_t)to_upper(path[i]);
    }
    return i;
}

// Convert "ls" / "kernel.bin" into the space-padded 8.3 on-disk form.
static bool to_short_name(const char *path, uint8_t name[NAME_LEN], uint8_t ext[EXT_LEN])
{
    for (int i = 0; i < NAME_LEN; i++) {
        name[i] = ' ';
    }
    for (int i = 0; i < EXT_LEN; i++) {
        ext[i] = ' ';
    }

    int name_len = take_component(path, name, NAME_LEN);
    if (name_len <= 0) {
        return false;
    }
    if (path[name_len] == '\0') {
        return true;
    }

    const char *ext_part = path + name_len + 1;
    int ext_len = take_component(ext_part, ext, EXT_LEN);
    return ext_len > 0 && ext_part[ext_len] == '\0';
}

static bool bytes_equal(const uint8_t *a, const uint8_t *b, int n)
{
    for (int i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

static bool is_listable(const struct fat16_dir_entry_t *entry)
{
    return entry->name[0] != ENTRY_END_OF_DIR && entry->name[0] != ENTRY_DELETED &&
           entry->attributes != FAT16_ATTR_LFN &&
           (entry->attributes & FAT16_ATTR_VOLUME_ID) == 0;
}

bool fat16_is_file(const struct fat16_dir_entry_t *entry)
{
    return entry != NULL && is_listable(entry) && (entry->attributes & FAT16_ATTR_DIRECTORY) == 0;
}

bool fat16_entry(struct fat16_volume_t *vol, uint32_t index, struct fat16_dir_entry_t *out)
{
    if (index >= vol->root_count ||
        !load_sector(vol, &vol->data_cache, vol->root_lba + index / ENTRIES_PER_SECTOR)) {
        return false;
    }
    copy_bytes(out, vol->data_cache.data + (index % ENTRIES_PER_SECTOR) * DIR_ENTRY_SIZE,
               DIR_ENTRY_SIZE);
    return true;
}

// Visit root directory entries from start until match accepts one. Returns
// its index, FAT16_NOT_FOUND at the end of the directory, or FAT16_IO_ERROR.
static int32_t scan_root(struct fat16_volume_t *vol, uint32_t start,
                         bool (*match)(const struct fat16_dir_entry_t *, const void *),
                         const void *wanted)
{
    struct fat16_dir_entry_t entry;

    for (uint32_t i = start; i < vol->root_count; i++) {
        if (!fat16_entry(vol, i, &entry)) {
            return FAT16_IO_ERROR;
        }
        if (entry.name[0] == ENTRY_END_OF_DIR) {
            break;
        }
        if (match(&entry, wanted)) {
            return (int32_t)i;
        }
    }
    return FAT16_NOT_FOUND;
}

// wanted is the 8.3 name: NAME_LEN + EXT_LEN bytes.
static bool is_file_named(const struct fat16_dir_entry_t *entry, const void *wanted)
{
    const uint8_t *name = wanted;
    return fat16_is_file(entry) && bytes_equal(entry->name, name, NAME_LEN) &&
           bytes_equal(entry->ext, name + NAME_LEN, EXT_LEN);
}

static bool is_listable_entry(const struct fat16_dir_entry_t *entry, const void *unused)
{
    (void)unused;
    return is_listable(entry);
}

int32_t fat16_find(struct fat16_volume_t *vol, const char *path)
{
    uint8_t name[NAME_LEN + EXT_LEN];

    if (path == NULL || !to_short_name(path, name, name + NAME_LEN)) {
        return FAT16_NOT_FOUND;
    }
    return scan_root(vol, 0, is_file_named, name);
}

int32_t fat16_next_entry(struct fat16_volume_t *vol, uint32_t start)
{
    return scan_root(vol, start, is_listable_entry, NULL);
}

static bool is_data_cluster(const struct fat16_volume_t *vol, uint32_t cluster)
{
    return cluster >= FIRST_DATA_CLUSTER && cluster < vol->cluster_count + FIRST_DATA_CLUSTER;
}

// The FAT entry for a data cluster: the next cluster in its chain. Mount
// checked that the FAT has an entry for every data cluster.
static bool next_cluster(struct fat16_volume_t *vol, uint32_t cluster, uint32_t *next)
{
    uint32_t offset = cluster * FAT_ENTRY_SIZE;

    if (!load_sector(vol, &vol->fat_cache, vol->fat_lba + offset / SECTOR_SIZE)) {
        return false;
    }
    *next = read_u16(vol->fat_cache.data + offset % SECTOR_SIZE);
    return true;
}

// Step *cluster along its chain links times. Every cluster reached must be
// a data cluster, so a broken chain (free, reserved or out-of-range link)
// fails instead of sending reads outside the data area.
static bool follow_chain(struct fat16_volume_t *vol, uint32_t *cluster, uint32_t links)
{
    for (uint32_t i = 0; i < links; i++) {
        if (!next_cluster(vol, *cluster, cluster)) {
            return false;
        }
    }
    return is_data_cluster(vol, *cluster);
}

// A file's last cluster must end its chain: a longer chain, or a loop,
// means the FAT and the directory entry disagree.
static bool ends_chain(struct fat16_volume_t *vol, uint32_t cluster)
{
    uint32_t next;
    return next_cluster(vol, cluster, &next) && next >= FAT16_END_OF_CHAIN;
}

// Copy len bytes starting pos bytes into a data cluster. Whole sectors go
// straight into out; partial ones through the data cache.
static bool read_from_cluster(struct fat16_volume_t *vol, uint32_t cluster, uint32_t pos,
                              uint8_t *out, uint32_t len)
{
    uint32_t lba = vol->data_lba + (cluster - FIRST_DATA_CLUSTER) * vol->sectors_per_cluster +
                   pos / SECTOR_SIZE;
    uint32_t skip = pos % SECTOR_SIZE;

    while (len > 0) {
        uint32_t chunk;

        if (skip == 0 && len >= SECTOR_SIZE) {
            uint32_t count = len / SECTOR_SIZE;
            if (!read_sectors(vol, lba, count, out)) {
                return false;
            }
            lba += count;
            chunk = count * SECTOR_SIZE;
        } else {
            if (!load_sector(vol, &vol->data_cache, lba)) {
                return false;
            }
            chunk = SECTOR_SIZE - skip < len ? SECTOR_SIZE - skip : len;
            copy_bytes(out, vol->data_cache.data + skip, chunk);
            lba++;
            skip = 0;
        }
        out += chunk;
        len -= chunk;
    }
    return true;
}

int64_t fat16_read(struct fat16_volume_t *vol, const struct fat16_dir_entry_t *entry,
                   uint32_t offset, void *buf, uint32_t size)
{
    if (!fat16_is_file(entry)) {
        return -1;
    }
    if (offset >= entry->file_size || size == 0) {
        return 0;
    }

    // A file cannot hold more clusters than the volume; checking first also
    // bounds every chain walk below by the volume size.
    uint32_t cs = vol->cluster_size;
    uint32_t clusters = (uint32_t)(((uint64_t)entry->file_size + cs - 1) / cs);
    if (clusters > vol->cluster_count) {
        return -1;
    }

    // Only the links this read needs are followed and checked, so reading a
    // file piece by piece does not re-walk its whole chain each time.
    uint32_t remaining = entry->file_size - offset;
    uint32_t total = size < remaining ? size : remaining;
    uint32_t cluster = entry->cluster_index;
    if (!follow_chain(vol, &cluster, offset / cs)) {
        return -1;
    }

    uint8_t *out = buf;
    uint32_t in_cluster = offset % cs;
    uint32_t done = 0;
    while (done < total) {
        uint32_t chunk = cs - in_cluster;
        if (chunk > total - done) {
            chunk = total - done;
        }
        if (!read_from_cluster(vol, cluster, in_cluster, out + done, chunk)) {
            return -1;
        }
        done += chunk;
        in_cluster = 0;
        if (done < total && !follow_chain(vol, &cluster, 1)) {
            return -1;
        }
    }
    if (total == remaining && !ends_chain(vol, cluster)) {
        return -1;
    }
    return done;
}

void fat16_format_name(const struct fat16_dir_entry_t *entry, char out[FAT16_PRINT_NAME_LEN])
{
    int len = 0;
    for (int i = 0; i < NAME_LEN && entry->name[i] != ' '; i++) {
        out[len++] = (char)entry->name[i];
    }
    if (entry->ext[0] != ' ') {
        out[len++] = '.';
        for (int i = 0; i < EXT_LEN && entry->ext[i] != ' '; i++) {
            out[len++] = (char)entry->ext[i];
        }
    }
    out[len] = '\0';
}
