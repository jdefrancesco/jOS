// fat16.c - read-only FAT16 over an in-memory disk image.
//
// The image comes from disk, so nothing in it is trusted: mount validates
// the MBR and BPB against the image size, and reads validate each cluster
// chain before following it.
#include <stddef.h>

#include "fat16.h"

#define SECTOR_SIZE 512
#define MBR_SIGNATURE_OFFSET 510
#define MBR_PART0_LBA_OFFSET (0x1BE + 8)
#define MBR_PART0_SIZE_OFFSET (0x1BE + 12)
#define DIR_ENTRY_SIZE 32
#define MAX_SECTORS_PER_CLUSTER 128
#define MAX_FAT_COUNT 4
#define FAT16_MIN_CLUSTERS 4085
#define FAT16_MAX_CLUSTERS 65524
#define FIRST_DATA_CLUSTER 2
#define FAT16_END_OF_CHAIN 0xFFF8
#define ENTRY_FREE 0x00
#define ENTRY_DELETED 0xE5
#define NAME_LEN 8
#define EXT_LEN 3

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

static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        dst[i] = src[i];
    }
}

// Locate partition 0 and return its first byte, or NULL if it does not fit.
static const uint8_t *find_partition(const uint8_t *disk, uint64_t disk_size, uint64_t *part_size)
{
    if (disk_size < SECTOR_SIZE || !has_boot_signature(disk)) {
        return NULL;
    }

    uint64_t lba = read_u32(disk + MBR_PART0_LBA_OFFSET);
    uint64_t sectors = read_u32(disk + MBR_PART0_SIZE_OFFSET);
    if (lba == 0 || sectors == 0 || (lba + sectors) * SECTOR_SIZE > disk_size) {
        return NULL;
    }

    *part_size = sectors * SECTOR_SIZE;
    return disk + lba * SECTOR_SIZE;
}

static bool bpb_is_sane(const struct fat16_bpb_t *bpb)
{
    return bpb->bytes_per_sector == SECTOR_SIZE &&
           is_power_of_two(bpb->sectors_per_cluster) &&
           bpb->sectors_per_cluster <= MAX_SECTORS_PER_CLUSTER &&
           bpb->reserved_sector_count != 0 &&
           bpb->fat_count != 0 && bpb->fat_count <= MAX_FAT_COUNT &&
           bpb->root_entry_count != 0 &&
           (bpb->root_entry_count * DIR_ENTRY_SIZE) % SECTOR_SIZE == 0 &&
           bpb->sectors_per_fat != 0;
}

bool fat16_mount(struct fat16_volume_t *vol, const uint8_t *disk, uint64_t disk_size)
{
    uint64_t part_size = 0;
    const uint8_t *part = find_partition(disk, disk_size, &part_size);
    if (part == NULL || !has_boot_signature(part)) {
        return false;
    }

    const struct fat16_bpb_t *bpb = (const struct fat16_bpb_t *)part;
    if (!bpb_is_sane(bpb)) {
        return false;
    }

    uint64_t total_sectors = bpb->sector_count != 0 ? bpb->sector_count : bpb->large_sector_count;
    uint64_t fat_offset = (uint64_t)bpb->reserved_sector_count * SECTOR_SIZE;
    uint64_t root_offset = fat_offset + (uint64_t)bpb->fat_count * bpb->sectors_per_fat * SECTOR_SIZE;
    uint64_t data_offset = root_offset + (uint64_t)bpb->root_entry_count * DIR_ENTRY_SIZE;
    uint64_t volume_size = total_sectors * SECTOR_SIZE;
    if (volume_size > part_size || data_offset >= volume_size) {
        return false;
    }

    uint32_t cluster_size = (uint32_t)bpb->sectors_per_cluster * SECTOR_SIZE;
    uint64_t cluster_count = (volume_size - data_offset) / cluster_size;
    uint64_t fat_entries = (uint64_t)bpb->sectors_per_fat * SECTOR_SIZE / sizeof(uint16_t);
    if (cluster_count < FAT16_MIN_CLUSTERS || cluster_count > FAT16_MAX_CLUSTERS ||
        fat_entries < cluster_count + FIRST_DATA_CLUSTER) {
        return false;
    }

    vol->fat = (const uint16_t *)(part + fat_offset);
    vol->root = (const struct fat16_dir_entry_t *)(part + root_offset);
    vol->data = part + data_offset;
    vol->root_count = bpb->root_entry_count;
    vol->cluster_size = cluster_size;
    vol->cluster_count = (uint32_t)cluster_count;
    return true;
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
    return entry->name[0] != ENTRY_FREE && entry->name[0] != ENTRY_DELETED &&
           entry->attributes != FAT16_ATTR_LFN &&
           (entry->attributes & FAT16_ATTR_VOLUME_ID) == 0;
}

bool fat16_is_file(const struct fat16_dir_entry_t *entry)
{
    return entry != NULL && is_listable(entry) && (entry->attributes & FAT16_ATTR_DIRECTORY) == 0;
}

int32_t fat16_find(const struct fat16_volume_t *vol, const char *path)
{
    uint8_t name[NAME_LEN];
    uint8_t ext[EXT_LEN];

    if (path == NULL || !to_short_name(path, name, ext)) {
        return FAT16_NOT_FOUND;
    }

    for (uint32_t i = 0; i < vol->root_count; i++) {
        const struct fat16_dir_entry_t *entry = &vol->root[i];
        if (fat16_is_file(entry) && bytes_equal(entry->name, name, NAME_LEN) &&
            bytes_equal(entry->ext, ext, EXT_LEN)) {
            return (int32_t)i;
        }
    }
    return FAT16_NOT_FOUND;
}

const struct fat16_dir_entry_t *fat16_entry(const struct fat16_volume_t *vol, uint32_t index)
{
    return index < vol->root_count ? &vol->root[index] : NULL;
}

int32_t fat16_next_entry(const struct fat16_volume_t *vol, uint32_t start)
{
    for (uint32_t i = start; i < vol->root_count; i++) {
        if (is_listable(&vol->root[i])) {
            return (int32_t)i;
        }
    }
    return FAT16_NOT_FOUND;
}

static bool is_data_cluster(const struct fat16_volume_t *vol, uint32_t cluster)
{
    return cluster >= FIRST_DATA_CLUSTER && cluster < vol->cluster_count + FIRST_DATA_CLUSTER;
}

// A file of n clusters must have exactly n in-range links ending in EOC.
// This also rules out loops, since a loop never reaches end-of-chain.
static bool chain_is_valid(const struct fat16_volume_t *vol, uint32_t first, uint32_t clusters)
{
    uint32_t cluster = first;
    for (uint32_t i = 0; i < clusters; i++) {
        if (!is_data_cluster(vol, cluster)) {
            return false;
        }
        cluster = vol->fat[cluster];
    }
    return cluster >= FAT16_END_OF_CHAIN;
}

static const uint8_t *cluster_data(const struct fat16_volume_t *vol, uint32_t cluster)
{
    return vol->data + (uint64_t)(cluster - FIRST_DATA_CLUSTER) * vol->cluster_size;
}

int64_t fat16_read(const struct fat16_volume_t *vol, const struct fat16_dir_entry_t *entry,
                   uint32_t offset, void *buf, uint32_t size)
{
    if (!fat16_is_file(entry)) {
        return -1;
    }
    if (offset >= entry->file_size || size == 0) {
        return 0;
    }

    uint32_t cs = vol->cluster_size;
    uint32_t clusters = (uint32_t)(((uint64_t)entry->file_size + cs - 1) / cs);
    if (!chain_is_valid(vol, entry->cluster_index, clusters)) {
        return -1;
    }

    uint32_t remaining = entry->file_size - offset;
    uint32_t total = size < remaining ? size : remaining;
    uint32_t cluster = entry->cluster_index;
    for (uint32_t skip = offset / cs; skip > 0; skip--) {
        cluster = vol->fat[cluster];
    }

    uint8_t *out = buf;
    uint32_t in_cluster = offset % cs;
    uint32_t done = 0;
    while (done < total) {
        uint32_t chunk = cs - in_cluster;
        if (chunk > total - done) {
            chunk = total - done;
        }
        copy_bytes(out + done, cluster_data(vol, cluster) + in_cluster, chunk);
        done += chunk;
        in_cluster = 0;
        cluster = vol->fat[cluster];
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
