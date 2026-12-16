/// @file
/// fat16.c - mounting and reading FAT16, through vol->disk.read. Writing is
/// in fat16_write.c.
///
/// The disk is not trusted: mount validates the MBR and BPB against the disk
/// size, and reads validate each cluster chain before following it. Every
/// sector number is checked against the disk before it is read.
#include <stddef.h>

#include "fat16_internal.h"

#define MBR_LBA 0
#define MBR_SIGNATURE_OFFSET 510
#define MBR_PART0_LBA_OFFSET (0x1BE + 8)
#define MBR_PART0_SIZE_OFFSET (0x1BE + 12)
#define MAX_SECTORS_PER_CLUSTER 128
#define MAX_FAT_COUNT 4
#define FAT16_MIN_CLUSTERS 4085
#define FAT16_MAX_CLUSTERS 65524

/// @brief Read a little-endian 32-bit value.
/// @param p The value's first byte.
/// @return The value.
static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/// @brief Does a sector end with the 0x55 0xAA boot signature?
/// @param sector A whole sector (MBR or boot sector).
/// @return true if the signature is there.
static bool has_boot_signature(const uint8_t *sector)
{
    return sector[MBR_SIGNATURE_OFFSET] == 0x55 && sector[MBR_SIGNATURE_OFFSET + 1] == 0xAA;
}

/// @brief Is v a power of two?
/// @param v Value to test.
/// @return true if exactly one bit of v is set.
static bool is_power_of_two(uint32_t v)
{
    return v != 0 && (v & (v - 1)) == 0;
}

void fat16_copy_bytes(void *dst, const void *src, uint32_t n)
{
    uint8_t *to = dst;
    const uint8_t *from = src;

    for (uint32_t i = 0; i < n; i++) {
        to[i] = from[i];
    }
}

bool fat16_on_disk(const struct fat16_volume_t *vol, uint64_t lba, uint64_t count)
{
    return lba + count <= vol->disk.sector_count;
}

/// @brief Read count whole sectors straight into buf.
/// @param vol Volume whose disk is read.
/// @param lba First sector.
/// @param count Number of sectors.
/// @param[out] buf Buffer of count sectors.
/// @return false if the sectors are off the disk or the read fails.
static bool read_sectors(struct fat16_volume_t *vol, uint32_t lba, uint32_t count, void *buf)
{
    return fat16_on_disk(vol, lba, count) && vol->disk.read(lba, count, buf);
}

bool fat16_load_sector(struct fat16_volume_t *vol, struct fat16_sector_cache_t *cache,
                       uint32_t lba)
{
    if (cache->valid && cache->lba == lba) {
        return true;
    }
    cache->valid = read_sectors(vol, lba, 1, cache->data);
    cache->lba = lba;
    return cache->valid;
}

/// @brief Check the BPB fields that the volume layout is computed from.
/// @param bpb BIOS parameter block from the partition's boot sector.
/// @return true if every field is one jOS can use.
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

/// @brief Find partition 0 in the MBR.
/// @param vol Volume whose disk is read.
/// @param[out] lba The partition's first sector.
/// @param[out] sectors The partition's size in sectors.
/// @return false if the MBR is invalid, the partition is empty or its
///         sectors do not all lie on the disk.
static bool find_partition(struct fat16_volume_t *vol, uint32_t *lba, uint32_t *sectors)
{
    const uint8_t *mbr = vol->data_cache.data;

    if (!fat16_load_sector(vol, &vol->data_cache, MBR_LBA) || !has_boot_signature(mbr)) {
        return false;
    }
    *lba = read_u32(mbr + MBR_PART0_LBA_OFFSET);
    *sectors = read_u32(mbr + MBR_PART0_SIZE_OFFSET);
    return *lba != 0 && *sectors != 0 && fat16_on_disk(vol, *lba, *sectors);
}

/// @brief Lay out the volume described by bpb inside the partition.
/// @param[out] vol Gets the FAT, root directory and data area locations.
/// @param bpb A BPB that passed bpb_is_sane().
/// @param part_lba The partition's first sector.
/// @param part_sectors The partition's size in sectors.
/// @return false if the volume does not fit the partition or does not have
///         a FAT16 cluster count.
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
    vol->fat_count = bpb->fat_count;
    vol->sectors_per_fat = bpb->sectors_per_fat;
    vol->root_lba = (uint32_t)root_lba;
    vol->data_lba = (uint32_t)data_lba;
    vol->root_count = bpb->root_entry_count;
    vol->sectors_per_cluster = bpb->sectors_per_cluster;
    vol->cluster_size = (uint32_t)bpb->sectors_per_cluster * SECTOR_SIZE;
    vol->cluster_count = (uint32_t)cluster_count;
    vol->next_free = FIRST_DATA_CLUSTER;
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
        !fat16_load_sector(vol, &vol->data_cache, part_lba) ||
        !has_boot_signature(vol->data_cache.data)) {
        return false;
    }
    fat16_copy_bytes(&bpb, vol->data_cache.data, sizeof(bpb));
    return bpb_is_sane(&bpb) && set_geometry(vol, &bpb, part_lba, part_sectors);
}

/// @brief May c appear in a short name?
/// @param c Character to test.
/// @return true for a letter, a digit, '_' or '-'.
static bool is_name_char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

/// @brief Upper-case an ASCII letter.
/// @param c Character to convert.
/// @return c in upper case, or c unchanged if it is not a lower-case letter.
static char to_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

/// @brief Copy the name characters before the next '.' or the end of path
///        into out, upper-cased.
/// @param path Name or extension part of an 8.3 name.
/// @param[out] out Gets up to max characters.
/// @param max Most characters the component may have.
/// @return How many were consumed, or -1 on an invalid character or
///         overflow.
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

bool fat16_short_name(const char *path, uint8_t name[SHORT_NAME_LEN])
{
    uint8_t *ext = name + NAME_LEN;

    for (int i = 0; i < SHORT_NAME_LEN; i++) {
        name[i] = ' ';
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

bool fat16_has_name(const struct fat16_dir_entry_t *entry, const uint8_t name[SHORT_NAME_LEN])
{
    for (int i = 0; i < NAME_LEN; i++) {
        if (entry->name[i] != name[i]) {
            return false;
        }
    }
    for (int i = 0; i < EXT_LEN; i++) {
        if (entry->ext[i] != name[NAME_LEN + i]) {
            return false;
        }
    }
    return true;
}

/// @brief Should ls show entry?
/// @param entry Directory entry.
/// @return true for an in-use file or directory; false for unused and
///         deleted entries, long name pieces and the volume label.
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
        !fat16_load_sector(vol, &vol->data_cache, vol->root_lba + index / ENTRIES_PER_SECTOR)) {
        return false;
    }
    fat16_copy_bytes(out, vol->data_cache.data + (index % ENTRIES_PER_SECTOR) * DIR_ENTRY_SIZE,
                     DIR_ENTRY_SIZE);
    return true;
}

/// @brief Visit root directory entries from start until match accepts one.
/// @param vol Mounted volume.
/// @param start Root directory index to start at.
/// @param match Predicate called with each entry and wanted.
/// @param wanted Passed through to match.
/// @return The accepted entry's index, FAT16_NOT_FOUND at the end of the
///         directory, or FAT16_IO_ERROR.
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

/// @brief scan_root() predicate: a regular file with the wanted name.
/// @param entry Directory entry.
/// @param wanted The on-disk 8.3 name: SHORT_NAME_LEN bytes.
/// @return true if entry is a regular file called wanted.
static bool is_file_named(const struct fat16_dir_entry_t *entry, const void *wanted)
{
    return fat16_is_file(entry) && fat16_has_name(entry, wanted);
}

/// @brief scan_root() predicate: any entry ls should show.
/// @param entry Directory entry.
/// @param unused Ignored.
/// @return is_listable(entry).
static bool is_listable_entry(const struct fat16_dir_entry_t *entry, const void *unused)
{
    (void)unused;
    return is_listable(entry);
}

int32_t fat16_find(struct fat16_volume_t *vol, const char *path)
{
    uint8_t name[SHORT_NAME_LEN];

    if (path == NULL || !fat16_short_name(path, name)) {
        return FAT16_NOT_FOUND;
    }
    return scan_root(vol, 0, is_file_named, name);
}

int32_t fat16_next_entry(struct fat16_volume_t *vol, uint32_t start)
{
    return scan_root(vol, start, is_listable_entry, NULL);
}

bool fat16_is_data_cluster(const struct fat16_volume_t *vol, uint32_t cluster)
{
    return cluster >= FIRST_DATA_CLUSTER && cluster < vol->cluster_count + FIRST_DATA_CLUSTER;
}

uint32_t fat16_cluster_lba(const struct fat16_volume_t *vol, uint32_t cluster)
{
    return vol->data_lba + (cluster - FIRST_DATA_CLUSTER) * vol->sectors_per_cluster;
}

// The FAT entry for a data cluster: the next cluster in its chain. Mount
// checked that the FAT has an entry for every data cluster.
bool fat16_next_cluster(struct fat16_volume_t *vol, uint32_t cluster, uint32_t *next)
{
    uint32_t offset = cluster * FAT_ENTRY_SIZE;

    if (!fat16_load_sector(vol, &vol->fat_cache, vol->fat_lba + offset / SECTOR_SIZE)) {
        return false;
    }
    *next = fat16_get_u16(vol->fat_cache.data + offset % SECTOR_SIZE);
    return true;
}

// Step *cluster along its chain links times. Every cluster reached must be
// a data cluster, so a broken chain (free, reserved or out-of-range link)
// fails instead of sending reads outside the data area.
bool fat16_follow_chain(struct fat16_volume_t *vol, uint32_t *cluster, uint32_t links)
{
    for (uint32_t i = 0; i < links; i++) {
        if (!fat16_next_cluster(vol, *cluster, cluster)) {
            return false;
        }
    }
    return fat16_is_data_cluster(vol, *cluster);
}

// A file's last cluster must end its chain: a longer chain, or a loop,
// means the FAT and the directory entry disagree.
bool fat16_ends_chain(struct fat16_volume_t *vol, uint32_t cluster)
{
    uint32_t next;
    return fat16_next_cluster(vol, cluster, &next) && next >= FAT16_END_OF_CHAIN;
}

/// @brief Copy len bytes starting pos bytes into a data cluster.
///
/// Whole sectors go straight into out; partial ones through the data cache.
/// @param vol Mounted volume.
/// @param cluster A data cluster.
/// @param pos Byte offset in the cluster.
/// @param[out] out Buffer of len bytes.
/// @param len Bytes to copy; pos + len is at most the cluster size.
/// @return false if the disk fails.
static bool read_from_cluster(struct fat16_volume_t *vol, uint32_t cluster, uint32_t pos,
                              uint8_t *out, uint32_t len)
{
    uint32_t lba = fat16_cluster_lba(vol, cluster) + pos / SECTOR_SIZE;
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
            if (!fat16_load_sector(vol, &vol->data_cache, lba)) {
                return false;
            }
            chunk = SECTOR_SIZE - skip < len ? SECTOR_SIZE - skip : len;
            fat16_copy_bytes(out, vol->data_cache.data + skip, chunk);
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
    if (!fat16_follow_chain(vol, &cluster, offset / cs)) {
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
        if (done < total && !fat16_follow_chain(vol, &cluster, 1)) {
            return -1;
        }
    }
    if (total == remaining && !fat16_ends_chain(vol, cluster)) {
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
