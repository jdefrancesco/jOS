#ifndef _FAT16_INTERNAL_H
#define _FAT16_INTERNAL_H

// fat16_internal - on-disk constants and helpers shared by fat16.c (mount
// and read) and fat16_write.c. Not for other callers: use fat16.h and
// fat16_write.h.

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

static inline uint16_t fat16_get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

void fat16_copy_bytes(void *dst, const void *src, uint32_t n);

// True if count sectors from lba lie on the disk.
bool fat16_on_disk(const struct fat16_volume_t *vol, uint64_t lba, uint64_t count);

// Make cache hold sector lba, reading it if it does not already.
bool fat16_load_sector(struct fat16_volume_t *vol, struct fat16_sector_cache_t *cache,
                       uint32_t lba);

bool fat16_is_data_cluster(const struct fat16_volume_t *vol, uint32_t cluster);

// First sector of a data cluster.
uint32_t fat16_cluster_lba(const struct fat16_volume_t *vol, uint32_t cluster);

// The FAT entry for a data cluster, from the first FAT.
bool fat16_next_cluster(struct fat16_volume_t *vol, uint32_t cluster, uint32_t *next);

// Step *cluster along its chain links times; every cluster reached must be a
// data cluster.
bool fat16_follow_chain(struct fat16_volume_t *vol, uint32_t *cluster, uint32_t links);

// True if cluster is the last of its chain.
bool fat16_ends_chain(struct fat16_volume_t *vol, uint32_t cluster);

// Convert "ls" / "kernel.bin" into the space-padded on-disk 8.3 name.
bool fat16_short_name(const char *path, uint8_t name[SHORT_NAME_LEN]);

// True if the entry's on-disk name is name.
bool fat16_has_name(const struct fat16_dir_entry_t *entry, const uint8_t name[SHORT_NAME_LEN]);

#endif
