#ifndef _FAT16_INTERNAL_H
#define _FAT16_INTERNAL_H

/// @file
/// fat16_internal - on-disk constants and helpers shared by fat16.c (mount
/// and read) and fat16_write.c. Not for other callers: use fat16.h and
/// fat16_write.h.

#include "fat16.h"

#define SECTOR_SIZE FAT16_SECTOR_SIZE
#define DIR_ENTRY_SIZE 32
#define ENTRIES_PER_SECTOR (SECTOR_SIZE / DIR_ENTRY_SIZE)
#define FAT_ENTRY_SIZE 2
#define FIRST_DATA_CLUSTER 2
#define FAT_FREE 0x0000
#define FAT16_END_OF_CHAIN 0xFFF8 // this and above end a chain
#define FAT16_EOC_MARK 0xFFFF     // what we write to end one (as mkimg.py does)
#define ENTRY_END_OF_DIR 0x00     // this and every later entry are unused
#define ENTRY_DELETED 0xE5
#define NAME_LEN 8
#define EXT_LEN 3
#define SHORT_NAME_LEN (NAME_LEN + EXT_LEN)

/// @brief Read a little-endian 16-bit value.
/// @param p The value's first byte.
/// @return The value.
static inline uint16_t fat16_get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/// @brief Copy n bytes from src to dst.
/// @param[out] dst Destination; must not overlap src.
/// @param src Source.
/// @param n Bytes to copy.
void fat16_copy_bytes(void *dst, const void *src, uint32_t n);

/// @brief Do count sectors from lba lie on the disk?
/// @param vol Volume whose disk is checked.
/// @param lba First sector.
/// @param count Number of sectors.
/// @return true if every sector is below the disk's sector count.
bool fat16_on_disk(const struct fat16_volume_t *vol, uint64_t lba, uint64_t count);

/// @brief Make cache hold sector lba, reading it if it does not already.
/// @param vol Volume to read from.
/// @param[in,out] cache The volume's FAT or data cache.
/// @param lba Sector to load.
/// @return false, leaving the cache invalid, if the sector is off the disk
///         or the read fails.
bool fat16_load_sector(struct fat16_volume_t *vol, struct fat16_sector_cache_t *cache,
                       uint32_t lba);

/// @brief Is cluster a data cluster of the volume?
/// @param vol Mounted volume.
/// @param cluster Cluster number, e.g. read from the disk.
/// @return true if cluster is in 2 .. cluster_count + 1.
bool fat16_is_data_cluster(const struct fat16_volume_t *vol, uint32_t cluster);

/// @brief First sector of a data cluster.
/// @param vol Mounted volume.
/// @param cluster A data cluster.
/// @return The cluster's first LBA.
uint32_t fat16_cluster_lba(const struct fat16_volume_t *vol, uint32_t cluster);

/// @brief The FAT entry for a data cluster, from the first FAT: the next
///        cluster in its chain.
/// @param vol Mounted volume.
/// @param cluster A data cluster.
/// @param[out] next The cluster's FAT entry.
/// @return false if the disk fails.
bool fat16_next_cluster(struct fat16_volume_t *vol, uint32_t cluster, uint32_t *next);

/// @brief Step *cluster along its chain links times.
/// @param vol Mounted volume.
/// @param[in,out] cluster Cluster to start from; the one reached.
/// @param links Number of links to follow.
/// @return false if the disk fails or a cluster reached is not a data
///         cluster.
bool fat16_follow_chain(struct fat16_volume_t *vol, uint32_t *cluster, uint32_t links);

/// @brief Is cluster the last of its chain?
/// @param vol Mounted volume.
/// @param cluster A data cluster.
/// @return true if its FAT entry ends the chain; false otherwise or if the
///         disk fails.
bool fat16_ends_chain(struct fat16_volume_t *vol, uint32_t cluster);

/// @brief Convert "ls" / "kernel.bin" into the space-padded on-disk 8.3
///        name.
/// @param path Name of up to 8 characters, optionally with a 1-3 character
///        extension; letters, digits, '_' and '-'.
/// @param[out] name The upper-cased on-disk name.
/// @return false if path is not a valid 8.3 name.
bool fat16_short_name(const char *path, uint8_t name[SHORT_NAME_LEN]);

/// @brief Is the entry's on-disk name name?
/// @param entry Directory entry.
/// @param name On-disk 8.3 name, as fat16_short_name makes it.
/// @return true if the names match.
bool fat16_has_name(const struct fat16_dir_entry_t *entry, const uint8_t name[SHORT_NAME_LEN]);

#endif
