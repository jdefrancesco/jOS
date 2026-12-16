#ifndef _FAT16_H
#define _FAT16_H

/// @file
/// fat16 - FAT16 on an MBR-partitioned disk, read sector by sector through a
/// caller-supplied function (the ATA driver, or a fake in tests). This header
/// covers mounting and reading; fat16_write.h adds creating, writing and
/// removing files.
///
/// Shared by the stage 2 loader, the kernel and the host unit tests, so it
/// depends on nothing but <stdint.h>/<stdbool.h>. Every value read from the
/// disk is treated as untrusted and bounds-checked against the disk size.

#include <stdint.h>
#include <stdbool.h>

#define FAT16_SECTOR_SIZE 512
#define FAT16_NOT_FOUND (-1)
#define FAT16_IO_ERROR (-2)
// "NAME.EXT" plus the terminating NUL.
#define FAT16_PRINT_NAME_LEN 13

#define FAT16_ATTR_VOLUME_ID 0x08
#define FAT16_ATTR_DIRECTORY 0x10
#define FAT16_ATTR_ARCHIVE 0x20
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

// Read count sectors starting at lba into buffer. Returns false on error.
typedef bool (*fat16_read_fn)(uint32_t lba, uint32_t count, void *buffer);
// Write count sectors from buffer starting at lba. Returns false on error.
typedef bool (*fat16_write_fn)(uint32_t lba, uint32_t count, const void *buffer);

struct fat16_disk_t {
    fat16_read_fn read;
    uint32_t sector_count; // the volume never reads or writes at or beyond this
    fat16_write_fn write;  // NULL for a read-only volume
};

// The last sector read for one purpose.
struct fat16_sector_cache_t {
    bool valid;
    uint32_t lba;
    uint8_t data[FAT16_SECTOR_SIZE];
};

// A mounted volume. Sector numbers are absolute LBAs on the disk, all
// validated against its size at mount.
struct fat16_volume_t {
    struct fat16_disk_t disk;
    uint32_t fat_lba;             // the first FAT; the others follow it
    uint32_t fat_count;
    uint32_t sectors_per_fat;
    uint32_t root_lba;
    uint32_t data_lba;            // first sector of cluster 2
    uint32_t root_count;
    uint32_t sectors_per_cluster;
    uint32_t cluster_size;        // bytes
    uint32_t cluster_count;       // usable data clusters (2 .. cluster_count+1)
    uint32_t next_free;           // where the search for a free cluster starts
    struct fat16_sector_cache_t fat_cache;
    struct fat16_sector_cache_t data_cache; // directory and partial data sectors
};

/// @brief Mount the first partition of an MBR-partitioned disk.
/// @param[out] vol The mounted volume.
/// @param disk Disk to read (and maybe write) the volume through.
/// @return false if the MBR, the partition or the BPB is invalid, or the
///         disk fails.
bool fat16_mount(struct fat16_volume_t *vol, const struct fat16_disk_t *disk);

/// @brief Find a regular file in the root directory.
/// @param vol Mounted volume.
/// @param path 8.3 name ("ls", "kernel.bin"), matched case-insensitively.
/// @return The file's root directory index, or FAT16_NOT_FOUND, or
///         FAT16_IO_ERROR.
int32_t fat16_find(struct fat16_volume_t *vol, const char *path);

/// @brief Copy the root directory entry at index into out.
/// @param vol Mounted volume.
/// @param index Root directory index.
/// @param[out] out The entry, whatever it holds.
/// @return false if index is out of range or the disk fails.
bool fat16_entry(struct fat16_volume_t *vol, uint32_t index, struct fat16_dir_entry_t *out);

/// @brief Find the next listable entry (file or directory).
/// @param vol Mounted volume.
/// @param start Root directory index to start at.
/// @return Index of the first listable entry at or after start, or
///         FAT16_NOT_FOUND when there are no more, or FAT16_IO_ERROR.
int32_t fat16_next_entry(struct fat16_volume_t *vol, uint32_t start);

/// @brief Is entry an in-use regular file?
/// @param entry Directory entry, or NULL.
/// @return true for an in-use regular file entry.
bool fat16_is_file(const struct fat16_dir_entry_t *entry);

/// @brief Copy up to size bytes of the file starting at offset into buf.
/// @param vol Mounted volume.
/// @param entry Directory entry of a regular file.
/// @param offset Byte offset in the file to start at.
/// @param[out] buf Buffer of size bytes.
/// @param size Most bytes to copy.
/// @return The number of bytes copied (0 at or past end of file), or -1 if
///         entry is not a file, its cluster chain is corrupt or the disk
///         fails.
int64_t fat16_read(struct fat16_volume_t *vol, const struct fat16_dir_entry_t *entry,
                   uint32_t offset, void *buf, uint32_t size);

/// @brief Write the entry's name as "NAME.EXT" (or "NAME") into out.
/// @param entry Directory entry.
/// @param[out] out NUL-terminated name.
void fat16_format_name(const struct fat16_dir_entry_t *entry, char out[FAT16_PRINT_NAME_LEN]);

#endif
