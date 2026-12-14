#ifndef _FAT16_H
#define _FAT16_H

// fat16 - read-only FAT16 parsing over a disk image held in memory.
//
// Shared by the stage 2 loader, the kernel and the host unit tests, so it
// depends on nothing but <stdint.h>/<stdbool.h>. Every value read from the
// image is treated as untrusted and bounds-checked against the image size.

#include <stdint.h>
#include <stdbool.h>

#define FAT16_NOT_FOUND (-1)
// "NAME.EXT" plus the terminating NUL.
#define FAT16_PRINT_NAME_LEN 13

#define FAT16_ATTR_VOLUME_ID 0x08
#define FAT16_ATTR_DIRECTORY 0x10
#define FAT16_ATTR_LFN 0x0F

struct fat16_bpb_t {
    uint8_t jump[3];
    uint8_t oem[8];
    uint16_t bytes_per_sector;
    uint8_t sectors_per_cluster;
    uint16_t reserved_sector_count;
    uint8_t fat_count;
    uint16_t root_entry_count;
    uint16_t sector_count;
    uint8_t media_type;
    uint16_t sectors_per_fat;
    uint16_t sectors_per_track;
    uint16_t head_count;
    uint32_t hidden_sector_count;
    uint32_t large_sector_count;
    uint8_t drive_number;
    uint8_t flags;
    uint8_t signature;
    uint32_t volume_id;
    uint8_t volume_label[11];
    uint8_t file_system[8];
} __attribute__((packed));

struct fat16_dir_entry_t {
    uint8_t name[8];
    uint8_t ext[3];
    uint8_t attributes;
    uint8_t reserved;
    uint8_t create_ms;
    uint16_t create_time;
    uint16_t create_date;
    uint16_t access_date;
    uint16_t attr_index;
    uint16_t m_time;
    uint16_t m_date;
    uint16_t cluster_index;
    uint32_t file_size;
} __attribute__((packed));

// A mounted volume: pointers into the in-memory image, all validated.
struct fat16_volume_t {
    const uint16_t *fat;
    const struct fat16_dir_entry_t *root;
    const uint8_t *data;        // first byte of cluster 2
    uint32_t root_count;
    uint32_t cluster_size;      // bytes
    uint32_t cluster_count;     // usable data clusters (2 .. cluster_count+1)
};

// Mount the first partition of an MBR-partitioned disk image of disk_size bytes.
bool fat16_mount(struct fat16_volume_t *vol, const uint8_t *disk, uint64_t disk_size);

// Root directory index of the regular file named by path ("ls", "kernel.bin"),
// matched case-insensitively, or FAT16_NOT_FOUND.
int32_t fat16_find(const struct fat16_volume_t *vol, const char *path);

// Root directory entry at index, or NULL if out of range.
const struct fat16_dir_entry_t *fat16_entry(const struct fat16_volume_t *vol, uint32_t index);

// Index of the first listable entry (file or directory) at or after start,
// or FAT16_NOT_FOUND when there are no more.
int32_t fat16_next_entry(const struct fat16_volume_t *vol, uint32_t start);

// True for an in-use regular file entry.
bool fat16_is_file(const struct fat16_dir_entry_t *entry);

// Copy up to size bytes of the file starting at offset into buf.
// Returns the number of bytes copied (0 at or past end of file), or -1 if
// the entry's cluster chain is corrupt.
int64_t fat16_read(const struct fat16_volume_t *vol, const struct fat16_dir_entry_t *entry,
                   uint32_t offset, void *buf, uint32_t size);

// Write the entry's name as "NAME.EXT" (or "NAME") into out.
void fat16_format_name(const struct fat16_dir_entry_t *entry, char out[FAT16_PRINT_NAME_LEN]);

#endif
