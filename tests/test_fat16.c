// Host-side unit tests for fat16.c. 
//
// Built and run by `make test` with the host compiler against a fixture
// image produced by tests/make_fixture.py (which uses tools/mkimg.py). The
// image is served through a fake disk that can be told to fail a sector.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../fat16.h"

#define SECTOR 512
#define PATTERN_SIZE 3000
#define MBR_PART_LBA_OFFSET (0x1BE + 8)
#define DIR_ENTRY_SIZE 32
#define NO_FAILURE UINT32_MAX
#define FAR_CLUSTER 300   // its FAT entry is in the FAT's second sector
#define FEW_READS 4       // a cheap rejection reads (almost) nothing

static int failures;
static int checks;

#define CHECK(cond) do {                                                \
    checks++;                                                           \
    if (!(cond)) {                                                      \
        failures++;                                                     \
        fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                   \
} while (0)

static uint8_t *image;
static uint64_t image_size;

static uint8_t pattern_byte(uint32_t i)
{
    return (uint8_t)((i * 7 + 3) & 0xFF);
}

static uint8_t *load_fixture(const char *path, uint64_t *size)
{
    FILE *fh = fopen(path, "rb");
    if (fh == NULL) {
        perror(path);
        exit(2);
    }
    fseek(fh, 0, SEEK_END);
    long len = ftell(fh);
    fseek(fh, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)len);
    if (buf == NULL || fread(buf, 1, (size_t)len, fh) != (size_t)len) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    fclose(fh);
    *size = (uint64_t)len;
    return buf;
}

// A private, mutable copy of the fixture for corruption tests.
static uint8_t *clone_image(void)
{
    uint8_t *copy = malloc(image_size);
    if (copy == NULL) {
        fprintf(stderr, "out of memory cloning the fixture\n");
        exit(2);
    }
    memcpy(copy, image, image_size);
    return copy;
}

static uint8_t *partition_of(uint8_t *bytes)
{
    uint32_t lba;
    memcpy(&lba, bytes + MBR_PART_LBA_OFFSET, sizeof(lba));
    return bytes + (uint64_t)lba * SECTOR;
}

// The fake disk fat16.c reads from.
static struct {
    const uint8_t *bytes;
    uint32_t sectors;
    uint32_t fail_lba;  // reading this sector fails (NO_FAILURE: none)
    int out_of_range;   // reads past the end; fat16.c must never make one
    uint32_t reads;     // calls, to catch runaway chain walks
} disk;

static bool fake_read(uint32_t lba, uint32_t count, void *buffer)
{
    disk.reads++;
    if ((uint64_t)lba + count > disk.sectors) {
        disk.out_of_range++;
        return false;
    }
    if (disk.fail_lba != NO_FAILURE && disk.fail_lba >= lba && disk.fail_lba - lba < count) {
        return false;
    }
    memcpy(buffer, disk.bytes + (uint64_t)lba * SECTOR, (size_t)count * SECTOR);
    return true;
}

// Serve size bytes as the disk, failing fail_lba, and mount it.
static bool mount_failing(struct fat16_volume_t *vol, const uint8_t *bytes, uint64_t size,
                          uint32_t fail_lba)
{
    struct fat16_disk_t fake = { fake_read, (uint32_t)(size / SECTOR), NULL };

    disk.bytes = bytes;
    disk.sectors = fake.sector_count;
    disk.fail_lba = fail_lba;
    return fat16_mount(vol, &fake);
}

static bool mount_bytes(struct fat16_volume_t *vol, const uint8_t *bytes, uint64_t size)
{
    return mount_failing(vol, bytes, size, NO_FAILURE);
}

static bool mount_fixture(struct fat16_volume_t *vol)
{
    return mount_bytes(vol, image, image_size);
}

// Look up a file's entry, recording a failure (and returning false) if absent.
static bool lookup(struct fat16_volume_t *vol, const char *name, struct fat16_dir_entry_t *entry)
{
    int32_t index = fat16_find(vol, name);
    CHECK(index >= 0);
    return index >= 0 && fat16_entry(vol, (uint32_t)index, entry);
}

static void test_mount_valid_image(void)
{
    struct fat16_volume_t vol;

    CHECK(mount_fixture(&vol));
    CHECK(vol.cluster_size == SECTOR);
    CHECK(vol.root_count == 512);
    CHECK(vol.cluster_count >= 4085);
    CHECK(vol.fat_lba < vol.root_lba);
    CHECK(vol.data_lba == vol.root_lba + 512 * DIR_ENTRY_SIZE / SECTOR);
}

static void test_find_is_case_insensitive(void)
{
    struct fat16_volume_t vol;
    CHECK(mount_fixture(&vol));

    int32_t upper = fat16_find(&vol, "HELLO.TXT");
    int32_t lower = fat16_find(&vol, "hello.txt");
    CHECK(upper >= 0);
    CHECK(upper == lower);
    CHECK(fat16_find(&vol, "empty") >= 0);
}

static void test_find_rejects_missing_and_malformed_names(void)
{
    struct fat16_volume_t vol;
    CHECK(mount_fixture(&vol));

    CHECK(fat16_find(&vol, "nope") == FAT16_NOT_FOUND);
    CHECK(fat16_find(&vol, "") == FAT16_NOT_FOUND);
    CHECK(fat16_find(&vol, "hello.txt.bak") == FAT16_NOT_FOUND);
    CHECK(fat16_find(&vol, "toolongname.txt") == FAT16_NOT_FOUND);
    CHECK(fat16_find(&vol, "hello.text") == FAT16_NOT_FOUND);
    CHECK(fat16_find(&vol, "dir/hello.txt") == FAT16_NOT_FOUND);
    CHECK(fat16_find(&vol, ".txt") == FAT16_NOT_FOUND);
    // The volume label "JOS" is not a file.
    CHECK(fat16_find(&vol, "jos") == FAT16_NOT_FOUND);
}

static void test_read_small_file(void)
{
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t e;
    char buf[64] = {0};
    CHECK(mount_fixture(&vol));

    if (!lookup(&vol, "hello.txt", &e)) {
        return;
    }
    CHECK(e.file_size == 11);
    CHECK(fat16_read(&vol, &e, 0, buf, sizeof(buf)) == 11);
    CHECK(memcmp(buf, "hello, jOS\n", 11) == 0);
}

static bool matches_pattern(const uint8_t *buf, uint32_t offset, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        if (buf[i] != pattern_byte(offset + i)) {
            return false;
        }
    }
    return true;
}

static void test_read_spans_clusters_at_any_offset(void)
{
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t e;
    uint8_t buf[PATTERN_SIZE];
    CHECK(mount_fixture(&vol));
    if (!lookup(&vol, "pattern.bin", &e)) {
        return;
    }
    CHECK(e.file_size == PATTERN_SIZE);

    // Whole file in one read.
    memset(buf, 0, sizeof(buf));
    CHECK(fat16_read(&vol, &e, 0, buf, PATTERN_SIZE) == PATTERN_SIZE);
    CHECK(matches_pattern(buf, 0, PATTERN_SIZE));

    // Aligned and unaligned reads, whole and partial sectors, across
    // cluster boundaries.
    const uint32_t offsets[] = {1, 511, 512, 513, 1000, 1024, 2047, 2999};
    const uint32_t sizes[] = {700, 1024};
    for (size_t k = 0; k < sizeof(offsets) / sizeof(offsets[0]); k++) {
        for (size_t n = 0; n < sizeof(sizes) / sizeof(sizes[0]); n++) {
            uint32_t off = offsets[k];
            uint32_t want = sizes[n];
            uint32_t expect = (off + want > PATTERN_SIZE) ? PATTERN_SIZE - off : want;
            memset(buf, 0, sizeof(buf));
            CHECK(fat16_read(&vol, &e, off, buf, want) == (int64_t)expect);
            CHECK(matches_pattern(buf, off, expect));
        }
    }
}

static void test_read_at_or_past_eof_returns_zero(void)
{
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t pat;
    struct fat16_dir_entry_t empty;
    uint8_t buf[16];
    CHECK(mount_fixture(&vol));

    if (!lookup(&vol, "pattern.bin", &pat) || !lookup(&vol, "empty", &empty)) {
        return;
    }
    CHECK(fat16_read(&vol, &pat, PATTERN_SIZE, buf, sizeof(buf)) == 0);
    CHECK(fat16_read(&vol, &pat, PATTERN_SIZE + 100, buf, sizeof(buf)) == 0);
    CHECK(fat16_read(&vol, &empty, 0, buf, sizeof(buf)) == 0);
    CHECK(fat16_read(&vol, &pat, 0, buf, 0) == 0);
}

static void test_entry_bounds_and_names(void)
{
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t e;
    char name[FAT16_PRINT_NAME_LEN];
    CHECK(mount_fixture(&vol));

    CHECK(!fat16_entry(&vol, vol.root_count, &e));
    if (lookup(&vol, "hello.txt", &e)) {
        fat16_format_name(&e, name);
        CHECK(strcmp(name, "HELLO.TXT") == 0);
    }
    if (lookup(&vol, "empty", &e)) {
        fat16_format_name(&e, name);
        CHECK(strcmp(name, "EMPTY") == 0);
    }
}

static void test_next_entry_lists_files_only(void)
{
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t e;
    char name[FAT16_PRINT_NAME_LEN];
    int seen = 0;
    CHECK(mount_fixture(&vol));

    for (int32_t i = fat16_next_entry(&vol, 0); i >= 0; i = fat16_next_entry(&vol, (uint32_t)i + 1)) {
        CHECK(fat16_entry(&vol, (uint32_t)i, &e));
        fat16_format_name(&e, name);
        CHECK(strcmp(name, "JOS") != 0);
        seen++;
    }
    CHECK(seen == 3);
}

// An entry whose name starts with 0x00 ends the directory, so a file after
// the first never-used slot is invisible.
static void test_directory_ends_at_first_unused_entry(void)
{
    struct fat16_volume_t vol;
    uint8_t *bytes = clone_image();
    CHECK(mount_bytes(&vol, bytes, image_size));
    int32_t hello = fat16_find(&vol, "hello.txt");
    int32_t last = -1;
    if (hello < 0) {
        free(bytes);
        return;
    }

    uint8_t *root = bytes + (uint64_t)vol.root_lba * SECTOR;
    uint8_t *late = root + 10 * DIR_ENTRY_SIZE;
    CHECK(late[0] == 0x00 && root[9 * DIR_ENTRY_SIZE] == 0x00);
    memcpy(late, root + hello * DIR_ENTRY_SIZE, DIR_ENTRY_SIZE);
    memcpy(late, "LATE    ", 8);

    CHECK(mount_bytes(&vol, bytes, image_size));
    CHECK(fat16_find(&vol, "late.txt") == FAT16_NOT_FOUND);
    for (int32_t i = fat16_next_entry(&vol, 0); i >= 0; i = fat16_next_entry(&vol, (uint32_t)i + 1)) {
        last = i;
    }
    CHECK(last >= 0 && last < 10);
    free(bytes);
}

static void test_mount_rejects_bad_signature(void)
{
    struct fat16_volume_t vol;
    uint8_t *bytes = clone_image();
    partition_of(bytes)[510] = 0;
    CHECK(!mount_bytes(&vol, bytes, image_size));
    free(bytes);

    bytes = clone_image();
    bytes[511] = 0;  // MBR signature
    CHECK(!mount_bytes(&vol, bytes, image_size));
    free(bytes);
}

static void test_mount_rejects_bad_geometry(void)
{
    struct fat16_volume_t vol;
    uint8_t *bytes = clone_image();
    partition_of(bytes)[11] = 0;  // bytes_per_sector 0x200 -> 0
    partition_of(bytes)[12] = 0;
    CHECK(!mount_bytes(&vol, bytes, image_size));
    free(bytes);

    bytes = clone_image();
    partition_of(bytes)[13] = 3;  // sectors_per_cluster must be a power of two
    CHECK(!mount_bytes(&vol, bytes, image_size));
    free(bytes);

    bytes = clone_image();
    partition_of(bytes)[16] = 0;  // no FATs
    CHECK(!mount_bytes(&vol, bytes, image_size));
    free(bytes);

    // Partition table pointing past the end of the disk.
    bytes = clone_image();
    uint32_t far = 0x00FFFFFF;
    memcpy(bytes + MBR_PART_LBA_OFFSET, &far, sizeof(far));
    CHECK(!mount_bytes(&vol, bytes, image_size));
    free(bytes);

    // A disk truncated so the volume does not fit, or with no sectors at all.
    CHECK(!mount_bytes(&vol, image, image_size / 2));
    CHECK(!mount_bytes(&vol, image, 100));
}

// Corrupt the FAT entry after pattern.bin's first cluster, remount (so no
// cached sector hides the change) and read size bytes from its start.
static int64_t read_with_next_link(uint8_t *bytes, uint16_t link, uint32_t size)
{
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t e;
    uint8_t buf[PATTERN_SIZE];

    CHECK(mount_bytes(&vol, bytes, image_size));
    if (!lookup(&vol, "pattern.bin", &e)) {
        return 0;
    }
    uint8_t *fat = bytes + (uint64_t)vol.fat_lba * SECTOR;
    memcpy(fat + (e.cluster_index + 1u) * sizeof(uint16_t), &link, sizeof(link));

    CHECK(mount_bytes(&vol, bytes, image_size));
    return fat16_read(&vol, &e, 0, buf, size < sizeof(buf) ? size : sizeof(buf));
}

static void test_read_detects_corrupt_chains(void)
{
    uint8_t *bytes = clone_image();
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t e;

    CHECK(mount_bytes(&vol, bytes, image_size));
    if (!lookup(&vol, "pattern.bin", &e)) {
        free(bytes);
        return;
    }
    // A chain that loops back on itself must not hang or overrun.
    CHECK(read_with_next_link(bytes, e.cluster_index, PATTERN_SIZE) == -1);
    // A chain pointing outside the volume is rejected.
    CHECK(read_with_next_link(bytes, 0xFFF0, PATTERN_SIZE) == -1);
    // A chain that ends early (free cluster) is rejected.
    CHECK(read_with_next_link(bytes, 0, PATTERN_SIZE) == -1);
    // A read only follows the links it needs: the first cluster still reads.
    CHECK(read_with_next_link(bytes, 0, vol.cluster_size) == vol.cluster_size);
    free(bytes);
}

// A directory entry claiming more clusters than the volume holds is rejected
// before its chain is followed; with a cycle across two FAT sectors that walk
// would otherwise reload a FAT sector millions of times.
static void test_file_larger_than_the_volume_is_rejected(void)
{
    uint8_t *bytes = clone_image();
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t e;
    uint8_t buf[PATTERN_SIZE];
    int32_t index;

    CHECK(mount_bytes(&vol, bytes, image_size));
    index = fat16_find(&vol, "pattern.bin");
    CHECK(index >= 0);
    if (index < 0 || !fat16_entry(&vol, (uint32_t)index, &e)) {
        free(bytes);
        return;
    }
    uint16_t first = e.cluster_index;
    uint16_t far_cluster = FAR_CLUSTER;
    uint32_t huge = UINT32_MAX;
    uint8_t *fat = bytes + (uint64_t)vol.fat_lba * SECTOR;
    uint8_t *dir_entry = bytes + (uint64_t)vol.root_lba * SECTOR + (uint64_t)index * DIR_ENTRY_SIZE;
    memcpy(fat + first * sizeof(uint16_t), &far_cluster, sizeof(far_cluster));
    memcpy(fat + far_cluster * sizeof(uint16_t), &first, sizeof(first));
    memcpy(dir_entry + offsetof(struct fat16_dir_entry_t, file_size), &huge, sizeof(huge));

    CHECK(mount_bytes(&vol, bytes, image_size));
    CHECK(fat16_entry(&vol, (uint32_t)index, &e));
    CHECK(e.file_size == UINT32_MAX);
    disk.reads = 0;
    CHECK(fat16_read(&vol, &e, 0, buf, PATTERN_SIZE) == -1);
    CHECK(disk.reads < FEW_READS);
    free(bytes);
}

static void test_disk_errors_are_reported(void)
{
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t e;
    uint8_t buf[PATTERN_SIZE];
    uint32_t part_lba;

    memcpy(&part_lba, image + MBR_PART_LBA_OFFSET, sizeof(part_lba));
    CHECK(!mount_failing(&vol, image, image_size, 0));        // MBR
    CHECK(!mount_failing(&vol, image, image_size, part_lba)); // boot sector

    // Root directory: lookups report the error instead of "not found".
    CHECK(mount_fixture(&vol));
    disk.fail_lba = vol.root_lba;
    CHECK(fat16_find(&vol, "hello.txt") == FAT16_IO_ERROR);
    CHECK(fat16_next_entry(&vol, 0) == FAT16_IO_ERROR);
    CHECK(!fat16_entry(&vol, 0, &e));

    // FAT and data sectors: reads fail.
    CHECK(mount_fixture(&vol));
    if (!lookup(&vol, "pattern.bin", &e)) {
        return;
    }
    disk.fail_lba = vol.fat_lba;
    CHECK(fat16_read(&vol, &e, 0, buf, PATTERN_SIZE) == -1);

    CHECK(mount_fixture(&vol));
    disk.fail_lba = vol.data_lba + (e.cluster_index - 2u) * (vol.cluster_size / SECTOR);
    CHECK(fat16_read(&vol, &e, 0, buf, PATTERN_SIZE) == -1);
    CHECK(fat16_read(&vol, &e, 0, buf, 10) == -1);  // a partial-sector read too
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s fixture.img\n", argv[0]);
        return 2;
    }
    image = load_fixture(argv[1], &image_size);

    test_mount_valid_image();
    test_find_is_case_insensitive();
    test_find_rejects_missing_and_malformed_names();
    test_read_small_file();
    test_read_spans_clusters_at_any_offset();
    test_read_at_or_past_eof_returns_zero();
    test_entry_bounds_and_names();
    test_next_entry_lists_files_only();
    test_directory_ends_at_first_unused_entry();
    test_mount_rejects_bad_signature();
    test_mount_rejects_bad_geometry();
    test_read_detects_corrupt_chains();
    test_file_larger_than_the_volume_is_rejected();
    test_disk_errors_are_reported();
    CHECK(disk.out_of_range == 0);

    free(image);
    printf("test_fat16: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
