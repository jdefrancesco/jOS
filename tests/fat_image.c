// fat_image.c - an independent reading of a FAT16 image, for tests.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fat_image.h"

#define DIR_ENTRY_SIZE 32
#define MBR_PART_LBA_OFFSET (0x1BE + 8)
#define MBR_PART_SIZE_OFFSET (0x1BE + 12)
#define BPB_SECTORS_PER_CLUSTER 13
#define BPB_RESERVED 14
#define BPB_FAT_COUNT 16
#define BPB_ROOT_ENTRIES 17
#define BPB_SECTORS16 19
#define BPB_SECTORS_PER_FAT 22
#define BPB_SECTORS32 32
#define FIRST_DATA_CLUSTER 2
#define END_OF_CHAIN 0xFFF8
#define ATTR_VOLUME_ID 0x08
#define ATTR_LFN 0x0F
#define ENTRY_DELETED 0xE5
#define NAME83_LEN 11

uint16_t image_get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

uint32_t image_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void image_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

void image_put_u32(uint8_t *p, uint32_t v)
{
    image_put_u16(p, (uint16_t)v);
    image_put_u16(p + 2, (uint16_t)(v >> 16));
}

struct image_layout_t image_layout(uint8_t *disk)
{
    struct image_layout_t l;
    uint8_t *part = disk + (uint64_t)image_get_u32(disk + MBR_PART_LBA_OFFSET) * IMAGE_SECTOR;
    uint32_t reserved = image_get_u16(part + BPB_RESERVED);
    uint32_t total = image_get_u16(part + BPB_SECTORS16) != 0 ? image_get_u16(part + BPB_SECTORS16)
                                                              : image_get_u32(part + BPB_SECTORS32);
    uint32_t per_cluster = part[BPB_SECTORS_PER_CLUSTER];

    l.partition = part;
    l.partition_sectors = image_get_u32(disk + MBR_PART_SIZE_OFFSET);
    l.fat_count = part[BPB_FAT_COUNT];
    l.fat_bytes = (uint32_t)image_get_u16(part + BPB_SECTORS_PER_FAT) * IMAGE_SECTOR;
    l.root_entries = image_get_u16(part + BPB_ROOT_ENTRIES);
    l.cluster_size = per_cluster * IMAGE_SECTOR;
    l.fat = part + (uint64_t)reserved * IMAGE_SECTOR;
    l.root = l.fat + (uint64_t)l.fat_count * l.fat_bytes;
    uint32_t before_data = reserved + (l.fat_count * l.fat_bytes +
                                       l.root_entries * DIR_ENTRY_SIZE) / IMAGE_SECTOR;
    l.clusters = (total - before_data) / per_cluster;
    return l;
}

uint32_t image_fat_at(const struct image_layout_t *l, uint32_t cluster)
{
    return image_get_u16(l->fat + cluster * 2);
}

uint8_t *image_entry(const struct image_layout_t *l, const char *name83)
{
    for (uint32_t i = 0; i < l->root_entries; i++) {
        uint8_t *e = l->root + i * DIR_ENTRY_SIZE;
        if (memcmp(e, name83, NAME83_LEN) == 0) {
            return e;
        }
    }
    return NULL;
}

uint32_t image_free_clusters(uint8_t *disk)
{
    struct image_layout_t l = image_layout(disk);
    uint32_t count = 0;

    for (uint32_t c = FIRST_DATA_CLUSTER; c < l.clusters + FIRST_DATA_CLUSTER; c++) {
        count += image_fat_at(&l, c) == 0;
    }
    return count;
}

// Mark the clusters of a file of size bytes starting at first. False unless
// the chain holds exactly the file, in clusters no other file has.
static bool claim_chain(const struct image_layout_t *l, uint8_t *owned, uint32_t first,
                        uint32_t size)
{
    uint32_t want = (uint32_t)(((uint64_t)size + l->cluster_size - 1) / l->cluster_size);
    uint32_t cluster = first;

    if (want == 0) {
        return first == 0;
    }
    for (uint32_t n = 1;; n++) {
        if (cluster < FIRST_DATA_CLUSTER || cluster >= l->clusters + FIRST_DATA_CLUSTER ||
            owned[cluster]) {
            return false;
        }
        owned[cluster] = 1;
        uint32_t next = image_fat_at(l, cluster);
        if (next == 0) {
            return false; // the file uses a free cluster
        }
        if (next >= END_OF_CHAIN) {
            return n == want;
        }
        if (n == want) {
            return false; // the chain is longer than the file
        }
        cluster = next;
    }
}

static int count_fat_mismatches(const struct image_layout_t *l)
{
    int mismatches = 0;

    for (uint32_t copy = 1; copy < l->fat_count; copy++) {
        const uint8_t *other = l->fat + (uint64_t)copy * l->fat_bytes;
        for (uint32_t off = 0; off < l->fat_bytes; off += 2) {
            mismatches += image_get_u16(l->fat + off) != image_get_u16(other + off);
        }
    }
    return mismatches;
}

struct image_health_t image_check(uint8_t *disk)
{
    struct image_layout_t l = image_layout(disk);
    uint8_t *owned = calloc(l.clusters + FIRST_DATA_CLUSTER, 1);
    struct image_health_t h = { 0, 0, 0 };

    if (owned == NULL) {
        fprintf(stderr, "out of memory\n");
        exit(2);
    }
    for (uint32_t i = 0; i < l.root_entries; i++) {
        const uint8_t *e = l.root + i * DIR_ENTRY_SIZE;
        if (e[0] == 0) {
            break;
        }
        if (e[0] == ENTRY_DELETED || e[11] == ATTR_LFN || (e[11] & ATTR_VOLUME_ID)) {
            continue;
        }
        h.bad_files += !claim_chain(&l, owned, image_get_u16(e + IMAGE_ENTRY_CLUSTER_OFFSET),
                                    image_get_u32(e + IMAGE_ENTRY_SIZE_OFFSET));
    }
    for (uint32_t c = FIRST_DATA_CLUSTER; c < l.clusters + FIRST_DATA_CLUSTER; c++) {
        h.lost_clusters += image_fat_at(&l, c) != 0 && !owned[c];
    }
    h.fat_mismatches = count_fat_mismatches(&l);
    free(owned);
    return h;
}
