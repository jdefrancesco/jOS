#ifndef _FAT16_WRITE_H
#define _FAT16_WRITE_H

/// @file
/// fat16_write - create, write and remove files in the root directory of a
/// volume mounted by fat16_mount from a disk that has a write function.
///
/// Every change goes straight to the disk, to every copy of the FAT. Each call
/// orders its writes so a file never points at a free cluster: if a disk
/// write fails, fat16_write gives back the clusters it took, and the file is
/// left as it was (apart from bytes it overwrote in place). A failure while
/// freeing clusters can leave some unreachable ("lost") until fsck reclaims
/// them, but never in use by two files.
///
/// Not supported: subdirectories, long names, timestamps (new entries get
/// zero dates, as tools/mkimg.py writes them), and files with holes.

#include "fat16.h"

#define FAT16_NO_SPACE  (-3) // no free cluster, or the root directory is full
#define FAT16_INVALID   (-4) // a bad name, offset or size, or the name is not a file's
#define FAT16_READ_ONLY (-5) // the disk has no write function

/// @brief Create an empty file, or empty the existing file of that name and
///        free its clusters.
/// @param vol Volume mounted from a writable disk.
/// @param path 8.3 name ("notes.txt"), matched case-insensitively.
/// @return Its root directory index, or FAT16_INVALID (bad name, or it
///         names the volume label or a directory), FAT16_NO_SPACE (root
///         directory full), FAT16_READ_ONLY or FAT16_IO_ERROR.
int32_t fat16_create(struct fat16_volume_t *vol, const char *path);

/// @brief Write size bytes from buf into the file at root directory index.
///
/// The file grows as needed. All or nothing.
/// @param vol Volume mounted from a writable disk.
/// @param index Root directory index of a regular file.
/// @param offset Byte offset to start at; at most the file's size.
/// @param buf Data to write.
/// @param size Bytes to write.
/// @return size, or FAT16_NOT_FOUND (no file at index), FAT16_INVALID
///         (offset past the end, or the file would pass 4 GiB),
///         FAT16_NO_SPACE (not enough free clusters), FAT16_READ_ONLY or
///         FAT16_IO_ERROR (disk failure or corrupt cluster chain).
int64_t fat16_write(struct fat16_volume_t *vol, uint32_t index, uint32_t offset,
                    const void *buf, uint32_t size);

/// @brief Remove the file named path and free its clusters.
/// @param vol Volume mounted from a writable disk.
/// @param path 8.3 name, matched case-insensitively.
/// @return 0, or FAT16_NOT_FOUND, FAT16_READ_ONLY or FAT16_IO_ERROR.
int32_t fat16_remove(struct fat16_volume_t *vol, const char *path);

#endif
