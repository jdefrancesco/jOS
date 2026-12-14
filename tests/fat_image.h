#ifndef FAT_IMAGE_H
#define FAT_IMAGE_H

// fat_image - reads a FAT16 disk image (MBR, partition 0) directly, without
// fat16.c, so tests can check what the driver left on the disk against an
// independent reading of the format.

#include <stdint.h>

#define IMAGE_SECTOR 512
#define IMAGE_ENTRY_CLUSTER_OFFSET 26 // in a directory entry
#define IMAGE_ENTRY_SIZE_OFFSET 28

uint16_t image_get_u16(const uint8_t *p);
uint32_t image_get_u32(const uint8_t *p);
void image_put_u16(uint8_t *p, uint16_t v);
void image_put_u32(uint8_t *p, uint32_t v);

struct image_layout_t {
    uint8_t *partition;
    uint32_t partition_sectors;
    uint8_t *fat;           // the first copy
    uint8_t *root;
    uint32_t fat_count;
    uint32_t fat_bytes;     // one copy
    uint32_t root_entries;
    uint32_t cluster_size;
    uint32_t clusters;      // data clusters, numbered from 2
};

// Where everything is in the disk image starting at disk.
struct image_layout_t image_layout(uint8_t *disk);

// The FAT entry of cluster, from the first copy.
uint32_t image_fat_at(const struct image_layout_t *l, uint32_t cluster);

// The root directory entry with this 11-byte on-disk name, or NULL.
uint8_t *image_entry(const struct image_layout_t *l, const char *name83);

uint32_t image_free_clusters(uint8_t *disk);

struct image_health_t {
    int bad_files;      // chain not exactly the file's size, or through free, shared or invalid clusters
    int lost_clusters;  // in use, but in no file's chain
    int fat_mismatches; // entries where a later FAT copy differs from the first
};

struct image_health_t image_check(uint8_t *disk);

#endif
