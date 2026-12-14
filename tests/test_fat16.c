// Host-side unit tests for fat16.c.
//
// Built and run by `make test` with the host compiler against a fixture
// image produced by tests/make_fixture.py (which uses tools/mkimg.py).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../fat16.h"

#define SECTOR 512
#define PATTERN_SIZE 3000
#define MBR_PART_LBA_OFFSET (0x1BE + 8)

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
    memcpy(copy, image, image_size);
    return copy;
}

static uint8_t *partition_of(uint8_t *disk)
{
    uint32_t lba;
    memcpy(&lba, disk + MBR_PART_LBA_OFFSET, sizeof(lba));
    return disk + (uint64_t)lba * SECTOR;
}

// Look up a file's entry, recording a failure (and returning NULL) if absent.
static const struct fat16_dir_entry_t *lookup(const struct fat16_volume_t *vol, const char *name)
{
    int32_t index = fat16_find(vol, name);
    CHECK(index >= 0);
    return index >= 0 ? fat16_entry(vol, (uint32_t)index) : NULL;
}

static void test_mount_valid_image(void)
{
    struct fat16_volume_t vol;

    CHECK(fat16_mount(&vol, image, image_size));
    CHECK(vol.cluster_size == SECTOR);
    CHECK(vol.root_count == 512);
    CHECK(vol.cluster_count >= 4085);
}

static void test_find_is_case_insensitive(void)
{
    struct fat16_volume_t vol;
    CHECK(fat16_mount(&vol, image, image_size));

    int32_t upper = fat16_find(&vol, "HELLO.TXT");
    int32_t lower = fat16_find(&vol, "hello.txt");
    CHECK(upper >= 0);
    CHECK(upper == lower);
    CHECK(fat16_find(&vol, "empty") >= 0);
}

static void test_find_rejects_missing_and_malformed_names(void)
{
    struct fat16_volume_t vol;
    CHECK(fat16_mount(&vol, image, image_size));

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
    char buf[64] = {0};
    CHECK(fat16_mount(&vol, image, image_size));

    const struct fat16_dir_entry_t *e = lookup(&vol, "hello.txt");
    if (e == NULL) {
        return;
    }
    CHECK(e->file_size == 11);
    CHECK(fat16_read(&vol, e, 0, buf, sizeof(buf)) == 11);
    CHECK(memcmp(buf, "hello, jOS\n", 11) == 0);
}

static void test_read_spans_clusters_at_any_offset(void)
{
    struct fat16_volume_t vol;
    uint8_t buf[PATTERN_SIZE];
    CHECK(fat16_mount(&vol, image, image_size));
    const struct fat16_dir_entry_t *e = lookup(&vol, "pattern.bin");
    if (e == NULL) {
        return;
    }
    CHECK(e->file_size == PATTERN_SIZE);

    // Whole file in one read.
    memset(buf, 0, sizeof(buf));
    CHECK(fat16_read(&vol, e, 0, buf, PATTERN_SIZE) == PATTERN_SIZE);
    int whole_ok = 1;
    for (uint32_t i = 0; i < PATTERN_SIZE; i++) {
        whole_ok &= buf[i] == pattern_byte(i);
    }
    CHECK(whole_ok);

    // Unaligned reads that straddle cluster boundaries.
    const uint32_t offsets[] = {1, 511, 512, 513, 1000, 2047, 2999};
    for (size_t k = 0; k < sizeof(offsets) / sizeof(offsets[0]); k++) {
        uint32_t off = offsets[k];
        uint32_t want = 700;
        uint32_t expect = (off + want > PATTERN_SIZE) ? PATTERN_SIZE - off : want;
        memset(buf, 0, sizeof(buf));
        CHECK(fat16_read(&vol, e, off, buf, want) == (int64_t)expect);
        int ok = 1;
        for (uint32_t i = 0; i < expect; i++) {
            ok &= buf[i] == pattern_byte(off + i);
        }
        CHECK(ok);
    }
}

static void test_read_at_or_past_eof_returns_zero(void)
{
    struct fat16_volume_t vol;
    uint8_t buf[16];
    CHECK(fat16_mount(&vol, image, image_size));

    const struct fat16_dir_entry_t *pat = lookup(&vol, "pattern.bin");
    const struct fat16_dir_entry_t *empty = lookup(&vol, "empty");
    if (pat == NULL || empty == NULL) {
        return;
    }
    CHECK(fat16_read(&vol, pat, PATTERN_SIZE, buf, sizeof(buf)) == 0);
    CHECK(fat16_read(&vol, pat, PATTERN_SIZE + 100, buf, sizeof(buf)) == 0);
    CHECK(fat16_read(&vol, empty, 0, buf, sizeof(buf)) == 0);
    CHECK(fat16_read(&vol, pat, 0, buf, 0) == 0);
}

static void test_entry_bounds_and_names(void)
{
    struct fat16_volume_t vol;
    char name[FAT16_PRINT_NAME_LEN];
    CHECK(fat16_mount(&vol, image, image_size));

    CHECK(fat16_entry(&vol, vol.root_count) == NULL);
    const struct fat16_dir_entry_t *e = lookup(&vol, "hello.txt");
    if (e != NULL) {
        fat16_format_name(e, name);
        CHECK(strcmp(name, "HELLO.TXT") == 0);
    }
    e = lookup(&vol, "empty");
    if (e != NULL) {
        fat16_format_name(e, name);
        CHECK(strcmp(name, "EMPTY") == 0);
    }
}

static void test_next_entry_lists_files_only(void)
{
    struct fat16_volume_t vol;
    char name[FAT16_PRINT_NAME_LEN];
    int seen = 0;
    CHECK(fat16_mount(&vol, image, image_size));

    for (int32_t i = fat16_next_entry(&vol, 0); i >= 0; i = fat16_next_entry(&vol, (uint32_t)i + 1)) {
        fat16_format_name(fat16_entry(&vol, (uint32_t)i), name);
        CHECK(strcmp(name, "JOS") != 0);
        seen++;
    }
    CHECK(seen == 3);
}

static void test_mount_rejects_bad_signature(void)
{
    struct fat16_volume_t vol;
    uint8_t *disk = clone_image();
    partition_of(disk)[510] = 0;
    CHECK(!fat16_mount(&vol, disk, image_size));
    free(disk);

    disk = clone_image();
    disk[511] = 0;  // MBR signature
    CHECK(!fat16_mount(&vol, disk, image_size));
    free(disk);
}

static void test_mount_rejects_bad_geometry(void)
{
    struct fat16_volume_t vol;
    uint8_t *disk = clone_image();
    partition_of(disk)[11] = 0;  // bytes_per_sector low byte -> 0x200 becomes 0x200 & 0xff00
    partition_of(disk)[12] = 0;
    CHECK(!fat16_mount(&vol, disk, image_size));
    free(disk);

    disk = clone_image();
    partition_of(disk)[13] = 3;  // sectors_per_cluster must be a power of two
    CHECK(!fat16_mount(&vol, disk, image_size));
    free(disk);

    disk = clone_image();
    partition_of(disk)[16] = 0;  // no FATs
    CHECK(!fat16_mount(&vol, disk, image_size));
    free(disk);

    // Partition table pointing past the end of the disk.
    disk = clone_image();
    uint32_t far = 0x00FFFFFF;
    memcpy(disk + MBR_PART_LBA_OFFSET, &far, sizeof(far));
    CHECK(!fat16_mount(&vol, disk, image_size));
    free(disk);

    // A disk truncated so the data area does not fit.
    CHECK(!fat16_mount(&vol, image, image_size / 2));
    CHECK(!fat16_mount(&vol, image, 100));
}

static void test_read_detects_corrupt_chains(void)
{
    struct fat16_volume_t vol;
    uint8_t buf[PATTERN_SIZE];
    uint8_t *disk = clone_image();
    CHECK(fat16_mount(&vol, disk, image_size));
    const struct fat16_dir_entry_t *e = lookup(&vol, "pattern.bin");
    if (e == NULL) {
        free(disk);
        return;
    }
    uint16_t first = e->cluster_index;
    uint16_t *fat = (uint16_t *)(uintptr_t)vol.fat;

    // A chain that loops back on itself must not hang or overrun.
    fat[first + 1] = first;
    CHECK(fat16_read(&vol, e, 0, buf, PATTERN_SIZE) == -1);

    // A chain pointing outside the volume is rejected.
    fat[first + 1] = 0xFFF0;
    CHECK(fat16_read(&vol, e, 0, buf, PATTERN_SIZE) == -1);

    // A chain that ends early (free cluster) is rejected.
    fat[first + 1] = 0;
    CHECK(fat16_read(&vol, e, 0, buf, PATTERN_SIZE) == -1);
    free(disk);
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
    test_mount_rejects_bad_signature();
    test_mount_rejects_bad_geometry();
    test_read_detects_corrupt_chains();

    free(image);
    printf("test_fat16: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
