// Host unit tests for fat16_write.c (linked with fat16.c, which mounts and
// reads).
//
// Every test works on a private copy of the fixture image built by
// tests/make_fixture.py, served through a fake disk that counts writes and
// can fail one chosen write. Results are checked by reading the files back,
// both through the same mount and after a fresh one, and by image_check(),
// which parses the FAT and root directory itself rather than through
// fat16.c. Given a directory as a second argument, the test saves a few
// finished partitions there for an outside check with fsck (see Makefile).
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../fat16_write.h"
#include "fat_image.h"

#define SECTOR 512
#define ATTR_ARCHIVE 0x20
#define NO_FAILURE UINT32_MAX
#define PATTERN_SIZE 3000
#define FIXTURE_ENTRIES 4  // the volume label, HELLO.TXT, PATTERN.BIN, EMPTY
#define UNUSED_CLUSTER 4000 // free in the fixture
#define PATH_LEN 512

static int checks;
static int failures;

#define CHECK(cond) do {                                                \
    checks++;                                                           \
    if (!(cond)) {                                                      \
        failures++;                                                     \
        fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                                   \
} while (0)

static uint8_t *fixture;
static uint64_t fixture_size;
static const char *dump_dir; // where to save partitions for fsck, or NULL
static uint32_t pattern_index; // PATTERN.BIN's root directory index

static void *must_alloc(size_t size)
{
    void *p = malloc(size);
    if (p == NULL) {
        fprintf(stderr, "out of memory\n");
        exit(2);
    }
    return p;
}

static uint8_t pattern_byte(uint32_t i)
{
    return (uint8_t)((i * 7 + 3) & 0xFF);
}

// Test data unlike the fixture's, different for each seed.
static void fill(uint8_t *buf, uint32_t len, uint32_t seed)
{
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)((i + seed) * 31 + (i >> 9));
    }
}

// ---- the fake disk ----------------------------------------------------------

static struct {
    uint8_t *bytes;
    uint32_t sectors;
    uint32_t reads;        // read calls so far
    uint32_t writes;       // write calls so far
    uint32_t fail_read;    // the read call (counting from 0) that fails, once
    uint32_t fail_write;   // the write call (counting from 0) that fails, once
    uint32_t out_of_range; // reads or writes past the end; must stay 0
} disk;

static bool fake_read(uint32_t lba, uint32_t count, void *buffer)
{
    uint32_t call = disk.reads++;

    if ((uint64_t)lba + count > disk.sectors) {
        disk.out_of_range++;
        return false;
    }
    if (call == disk.fail_read) {
        return false;
    }
    memcpy(buffer, disk.bytes + (uint64_t)lba * SECTOR, (size_t)count * SECTOR);
    return true;
}

static bool fake_write(uint32_t lba, uint32_t count, const void *buffer)
{
    uint32_t call = disk.writes++;

    if ((uint64_t)lba + count > disk.sectors) {
        disk.out_of_range++;
        return false;
    }
    if (call == disk.fail_write) {
        return false;
    }
    memcpy(disk.bytes + (uint64_t)lba * SECTOR, buffer, (size_t)count * SECTOR);
    return true;
}

static bool mount_disk(struct fat16_volume_t *vol, fat16_write_fn write)
{
    struct fat16_disk_t fake = { fake_read, disk.sectors, write };
    return fat16_mount(vol, &fake);
}

// Serve a fresh, writable copy of the fixture and mount it.
static bool mount_copy(struct fat16_volume_t *vol)
{
    free(disk.bytes);
    disk.bytes = must_alloc(fixture_size);
    memcpy(disk.bytes, fixture, fixture_size);
    disk.sectors = (uint32_t)(fixture_size / SECTOR);
    disk.reads = 0;
    disk.writes = 0;
    disk.fail_read = NO_FAILURE;
    disk.fail_write = NO_FAILURE;
    return mount_disk(vol, fake_write);
}

// Mount the same bytes again: nothing cached, so reads see only the disk.
static bool remount(struct fat16_volume_t *vol)
{
    return mount_disk(vol, fake_write);
}

// Read file name into buf. Its size, or -1 if missing, unreadable or larger than max.
static int64_t read_file(struct fat16_volume_t *vol, const char *name, uint8_t *buf, uint32_t max)
{
    struct fat16_dir_entry_t entry;
    int32_t index = fat16_find(vol, name);

    if (index < 0 || !fat16_entry(vol, (uint32_t)index, &entry) || entry.file_size > max) {
        return -1;
    }
    return fat16_read(vol, &entry, 0, buf, max);
}

// File name holds exactly len bytes of data, read through vol's caches and
// again after a remount.
static void expect_file(struct fat16_volume_t *vol, const char *name, const uint8_t *data,
                        uint32_t len)
{
    uint8_t *back = must_alloc((size_t)len + 1);

    CHECK(read_file(vol, name, back, len + 1) == (int64_t)len);
    CHECK(len == 0 || memcmp(back, data, len) == 0);
    CHECK(remount(vol));
    CHECK(read_file(vol, name, back, len + 1) == (int64_t)len);
    CHECK(len == 0 || memcmp(back, data, len) == 0);
    free(back);
}

static bool healthy(void)
{
    struct image_health_t h = image_check(disk.bytes);
    return h.bad_files == 0 && h.lost_clusters == 0 && h.fat_mismatches == 0;
}

static uint32_t free_clusters(void)
{
    return image_free_clusters(disk.bytes);
}

// Save the current partition as dump_dir/name.img for fsck.
static void dump_for_fsck(const char *name)
{
    char path[PATH_LEN];
    struct image_layout_t l = image_layout(disk.bytes);

    if (dump_dir == NULL) {
        return;
    }
    snprintf(path, sizeof(path), "%s/%s.img", dump_dir, name);
    FILE *fh = fopen(path, "wb");
    CHECK(fh != NULL);
    if (fh == NULL) {
        perror(path);
        return;
    }
    CHECK(fwrite(l.partition, SECTOR, l.partition_sectors, fh) == l.partition_sectors);
    CHECK(fclose(fh) == 0);
}

// ---- the checker itself -----------------------------------------------------

static void test_the_fixture_is_healthy(void)
{
    struct fat16_volume_t vol;

    CHECK(mount_copy(&vol));
    CHECK(healthy());
    CHECK(vol.cluster_size == SECTOR);
    CHECK(vol.fat_count == 2);
}

static void test_the_health_check_finds_damage(void)
{
    struct fat16_volume_t vol;
    struct image_layout_t l;
    struct image_health_t h;

    CHECK(mount_copy(&vol));
    l = image_layout(disk.bytes);
    image_put_u16(l.fat + UNUSED_CLUSTER * 2, 0xFFFF); // in use by nothing, in one copy only
    h = image_check(disk.bytes);
    CHECK(h.lost_clusters == 1 && h.fat_mismatches == 1 && h.bad_files == 0);

    CHECK(mount_copy(&vol));
    l = image_layout(disk.bytes);
    uint8_t *pattern = image_entry(&l, "PATTERN BIN");
    CHECK(pattern != NULL);
    if (pattern != NULL) {
        image_put_u32(pattern + IMAGE_ENTRY_SIZE_OFFSET, 2000); // 4 clusters' worth; the chain has 6
        h = image_check(disk.bytes);
        CHECK(h.bad_files == 1);
    }
}

// ---- creating ---------------------------------------------------------------

static void test_create_makes_an_empty_file(void)
{
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t entry;

    CHECK(mount_copy(&vol));
    uint32_t free_before = free_clusters();
    int32_t index = fat16_create(&vol, "notes.txt");
    CHECK(index == FIXTURE_ENTRIES); // the first unused entry
    CHECK(fat16_find(&vol, "NOTES.TXT") == index);
    CHECK(fat16_next_entry(&vol, FIXTURE_ENTRIES) == index);
    expect_file(&vol, "notes.txt", NULL, 0);
    CHECK(fat16_entry(&vol, (uint32_t)index, &entry));
    CHECK(entry.attributes == ATTR_ARCHIVE);
    CHECK(entry.cluster_index == 0);
    CHECK(free_clusters() == free_before);
    CHECK(healthy());
}

static void test_create_rejects_bad_names(void)
{
    static const char *const bad[] = {
        "", "toolongname.txt", "notes.text", "dir/a.txt", ".txt", "a.", "sp ace",
        "jos", // the volume label: the name is taken, but not by a file
    };
    struct fat16_volume_t vol;

    CHECK(mount_copy(&vol));
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(fat16_create(&vol, bad[i]) == FAT16_INVALID);
    }
    CHECK(fat16_create(&vol, NULL) == FAT16_INVALID);
    CHECK(disk.writes == 0);
}

static void test_create_empties_an_existing_file(void)
{
    struct fat16_volume_t vol;
    struct fat16_dir_entry_t entry;

    CHECK(mount_copy(&vol));
    uint32_t free_before = free_clusters();
    CHECK(fat16_create(&vol, "Pattern.Bin") == (int32_t)pattern_index);
    expect_file(&vol, "pattern.bin", NULL, 0);
    CHECK(fat16_entry(&vol, pattern_index, &entry));
    CHECK(entry.cluster_index == 0);
    CHECK(free_clusters() == free_before + (PATTERN_SIZE + SECTOR - 1) / SECTOR);
    CHECK(healthy());
}

static void test_a_full_root_directory_refuses_new_files(void)
{
    struct fat16_volume_t vol;
    char name[16];
    uint32_t made = 0;

    CHECK(mount_copy(&vol));
    for (uint32_t i = 0; i < vol.root_count; i++) {
        snprintf(name, sizeof(name), "f%u", i);
        int32_t index = fat16_create(&vol, name);
        if (index < 0) {
            CHECK(index == FAT16_NO_SPACE);
            break;
        }
        made++;
    }
    CHECK(made == vol.root_count - FIXTURE_ENTRIES);
    CHECK(fat16_create(&vol, "hello.txt") >= 0); // emptying needs no new entry
    CHECK(healthy());
    dump_for_fsck("full_root");
}

// ---- writing ----------------------------------------------------------------

static void test_write_then_read_back(void)
{
    struct fat16_volume_t vol;
    static uint8_t data[5000];

    CHECK(mount_copy(&vol));
    uint32_t free_before = free_clusters();
    int32_t index = fat16_create(&vol, "data.bin");
    fill(data, sizeof(data), 1);
    CHECK(fat16_write(&vol, (uint32_t)index, 0, data, sizeof(data)) == sizeof(data));
    expect_file(&vol, "data.bin", data, sizeof(data));
    CHECK(free_clusters() == free_before - (sizeof(data) + SECTOR - 1) / SECTOR);
    CHECK(healthy());
}

static void test_appends_in_uneven_pieces(void)
{
    static const uint32_t pieces[] = { 1, 511, 1, 512, 513, 1000, 2, 1024, 37 };
    static uint8_t data[4096];
    struct fat16_volume_t vol;
    uint32_t offset = 0;

    CHECK(mount_copy(&vol));
    int32_t index = fat16_create(&vol, "log.txt");
    fill(data, sizeof(data), 2);
    for (size_t i = 0; i < sizeof(pieces) / sizeof(pieces[0]); i++) {
        CHECK(fat16_write(&vol, (uint32_t)index, offset, data + offset, pieces[i]) == pieces[i]);
        offset += pieces[i];
    }
    expect_file(&vol, "log.txt", data, offset);
    CHECK(healthy());
}

// PATTERN.BIN with size bytes of patch written at offset.
static void expect_patched_pattern(struct fat16_volume_t *vol, uint32_t offset,
                                   const uint8_t *patch, uint32_t size)
{
    uint32_t len = offset + size > PATTERN_SIZE ? offset + size : PATTERN_SIZE;
    uint8_t *want = must_alloc(len);

    for (uint32_t i = 0; i < len; i++) {
        want[i] = i >= offset && i < offset + size ? patch[i - offset] : pattern_byte(i);
    }
    expect_file(vol, "pattern.bin", want, len);
    free(want);
}

static void test_overwriting_in_place_takes_no_clusters(void)
{
    struct fat16_volume_t vol;
    uint8_t patch[100];

    CHECK(mount_copy(&vol));
    uint32_t free_before = free_clusters();
    fill(patch, sizeof(patch), 3);
    CHECK(fat16_write(&vol, pattern_index, 1000, patch, sizeof(patch)) == sizeof(patch));
    expect_patched_pattern(&vol, 1000, patch, sizeof(patch));
    CHECK(free_clusters() == free_before);
    CHECK(healthy());
}

static void test_overwriting_past_the_end_grows_the_file(void)
{
    struct fat16_volume_t vol;
    uint8_t patch[300];

    CHECK(mount_copy(&vol));
    uint32_t free_before = free_clusters();
    fill(patch, sizeof(patch), 4);
    CHECK(fat16_write(&vol, pattern_index, 2900, patch, sizeof(patch)) == sizeof(patch));
    expect_patched_pattern(&vol, 2900, patch, sizeof(patch));
    CHECK(free_clusters() == free_before - 1); // 3200 bytes need a seventh cluster
    CHECK(healthy());
}

static void test_a_small_write_shows_up_in_the_same_mount(void)
{
    struct fat16_volume_t vol;
    uint8_t buf[16];

    CHECK(mount_copy(&vol));
    CHECK(read_file(&vol, "hello.txt", buf, sizeof(buf)) == 11); // fills the caches
    int32_t index = fat16_find(&vol, "hello.txt");
    CHECK(fat16_write(&vol, (uint32_t)index, 0, "HELLO", 5) == 5);
    CHECK(read_file(&vol, "hello.txt", buf, sizeof(buf)) == 11);
    CHECK(memcmp(buf, "HELLO, jOS\n", 11) == 0);
    CHECK(healthy());
}

static void test_write_rejects_bad_requests(void)
{
    struct fat16_volume_t vol;
    const uint8_t byte = 'x';

    CHECK(mount_copy(&vol));
    uint32_t hello = (uint32_t)fat16_find(&vol, "hello.txt");
    uint32_t empty = (uint32_t)fat16_find(&vol, "empty");
    uint32_t too_big = (vol.cluster_count + 1) * vol.cluster_size; // more than the volume holds
    CHECK(fat16_write(&vol, empty, 0, &byte, too_big) == FAT16_NO_SPACE);
    CHECK(fat16_write(&vol, hello, 12, &byte, 1) == FAT16_INVALID);          // a hole
    CHECK(fat16_write(&vol, hello, 11, &byte, UINT32_MAX) == FAT16_INVALID); // past 4 GiB
    CHECK(fat16_write(&vol, 0, 0, &byte, 1) == FAT16_NOT_FOUND);             // the volume label
    CHECK(fat16_write(&vol, FIXTURE_ENTRIES, 0, &byte, 1) == FAT16_NOT_FOUND); // unused
    CHECK(fat16_write(&vol, vol.root_count, 0, &byte, 1) == FAT16_NOT_FOUND);
    CHECK(fat16_write(&vol, hello, 5, &byte, 0) == 0);
    CHECK(disk.writes == 0);
}

static void test_writing_a_file_with_a_broken_chain_fails(void)
{
    struct fat16_volume_t vol;
    struct image_layout_t l;
    const uint8_t byte = 'x';

    CHECK(mount_copy(&vol));
    l = image_layout(disk.bytes);
    uint8_t *pattern = image_entry(&l, "PATTERN BIN");
    CHECK(pattern != NULL);
    if (pattern == NULL) {
        return;
    }
    image_put_u32(pattern + IMAGE_ENTRY_SIZE_OFFSET, 8000); // far more than its 6-cluster chain holds
    CHECK(remount(&vol));
    CHECK(fat16_write(&vol, pattern_index, 8000, &byte, 1) == FAT16_IO_ERROR);
    CHECK(disk.writes == 0);
}

static void test_a_full_disk_refuses_a_write_it_cannot_finish(void)
{
    struct fat16_volume_t vol;
    const uint8_t byte = 'x';

    CHECK(mount_copy(&vol));
    uint32_t free_count = free_clusters();
    uint32_t capacity = free_count * vol.cluster_size;
    uint8_t *data = must_alloc((size_t)capacity + 1);
    fill(data, capacity + 1, 5);
    int32_t index = fat16_create(&vol, "big.bin");

    CHECK(fat16_write(&vol, (uint32_t)index, 0, data, capacity + 1) == FAT16_NO_SPACE);
    CHECK(free_clusters() == free_count); // everything taken was given back
    CHECK(healthy());
    CHECK(fat16_write(&vol, (uint32_t)index, 0, data, capacity) == capacity);
    CHECK(free_clusters() == 0);
    CHECK(fat16_write(&vol, (uint32_t)index, capacity, &byte, 1) == FAT16_NO_SPACE);
    CHECK(fat16_create(&vol, "more.txt") >= 0); // an empty file needs no cluster
    expect_file(&vol, "big.bin", data, capacity);
    CHECK(healthy());
    dump_for_fsck("full_disk");
    free(data);
}

// ---- removing ---------------------------------------------------------------

static void test_remove_frees_the_file(void)
{
    struct fat16_volume_t vol;
    uint8_t buf[16];

    CHECK(mount_copy(&vol));
    uint32_t free_before = free_clusters();
    CHECK(fat16_remove(&vol, "PATTERN.BIN") == 0);
    CHECK(fat16_find(&vol, "pattern.bin") == FAT16_NOT_FOUND);
    CHECK(remount(&vol));
    CHECK(fat16_find(&vol, "pattern.bin") == FAT16_NOT_FOUND);
    CHECK(free_clusters() == free_before + (PATTERN_SIZE + SECTOR - 1) / SECTOR);
    CHECK(read_file(&vol, "hello.txt", buf, sizeof(buf)) == 11);
    CHECK(healthy());

    CHECK(fat16_remove(&vol, "pattern.bin") == FAT16_NOT_FOUND);
    CHECK(fat16_remove(&vol, "jos") == FAT16_NOT_FOUND); // the volume label
    CHECK(fat16_remove(&vol, "bad/name") == FAT16_NOT_FOUND);
    CHECK(fat16_create(&vol, "again.txt") == (int32_t)pattern_index); // the slot is reused
    CHECK(healthy());
}

static void test_remove_an_empty_file(void)
{
    struct fat16_volume_t vol;

    CHECK(mount_copy(&vol));
    uint32_t free_before = free_clusters();
    CHECK(fat16_remove(&vol, "empty") == 0);
    CHECK(fat16_find(&vol, "empty") == FAT16_NOT_FOUND);
    CHECK(free_clusters() == free_before);
    CHECK(healthy());
}

static void test_removing_a_broken_chain_reports_it(void)
{
    struct fat16_volume_t vol;
    struct image_layout_t l;

    CHECK(mount_copy(&vol));
    l = image_layout(disk.bytes);
    uint8_t *pattern = image_entry(&l, "PATTERN BIN");
    CHECK(pattern != NULL);
    if (pattern == NULL) {
        return;
    }
    // Make the file's second cluster link to a free one.
    uint32_t second = image_fat_at(&l, image_get_u16(pattern + IMAGE_ENTRY_CLUSTER_OFFSET));
    for (uint32_t copy = 0; copy < l.fat_count; copy++) {
        image_put_u16(l.fat + (uint64_t)copy * l.fat_bytes + second * 2, UNUSED_CLUSTER);
    }
    CHECK(remount(&vol));
    CHECK(fat16_remove(&vol, "pattern.bin") == FAT16_IO_ERROR);
    CHECK(fat16_find(&vol, "pattern.bin") == FAT16_NOT_FOUND); // the entry is gone anyway
    CHECK(image_check(disk.bytes).bad_files == 0);
}

static void test_a_read_only_volume_refuses_changes(void)
{
    struct fat16_volume_t vol;
    const uint8_t byte = 'x';

    CHECK(mount_copy(&vol));
    CHECK(mount_disk(&vol, NULL));
    CHECK(fat16_create(&vol, "new.txt") == FAT16_READ_ONLY);
    CHECK(fat16_write(&vol, pattern_index, 0, &byte, 1) == FAT16_READ_ONLY);
    CHECK(fat16_remove(&vol, "hello.txt") == FAT16_READ_ONLY);
    CHECK(memcmp(disk.bytes, fixture, fixture_size) == 0);
}

// ---- several changes together, for fsck -------------------------------------

static void test_a_mix_of_changes(void)
{
    static uint8_t data[6000];
    struct fat16_volume_t vol;

    CHECK(mount_copy(&vol));
    fill(data, sizeof(data), 6);
    int32_t a = fat16_create(&vol, "a.txt");
    CHECK(fat16_write(&vol, (uint32_t)a, 0, data, 5000) == 5000);
    int32_t b = fat16_create(&vol, "b.bin");
    CHECK(fat16_write(&vol, (uint32_t)b, 0, data, 1) == 1);
    // a's new clusters come after b's: its chain is no longer contiguous.
    CHECK(fat16_write(&vol, (uint32_t)a, 5000, data + 5000, 1000) == 1000);
    CHECK(fat16_remove(&vol, "hello.txt") == 0);
    CHECK(fat16_create(&vol, "pattern.bin") == (int32_t)pattern_index);
    int32_t c = fat16_create(&vol, "c.dat"); // takes HELLO.TXT's old entry
    CHECK(fat16_write(&vol, (uint32_t)c, 0, data, 3000) == 3000);

    expect_file(&vol, "a.txt", data, 6000);
    expect_file(&vol, "b.bin", data, 1);
    expect_file(&vol, "c.dat", data, 3000);
    expect_file(&vol, "pattern.bin", NULL, 0);
    CHECK(fat16_find(&vol, "hello.txt") == FAT16_NOT_FOUND);
    CHECK(healthy());
    dump_for_fsck("mixed");
}

// ---- a disk read or write failing at each step -------------------------------

typedef int64_t (*op_fn)(struct fat16_volume_t *vol);

enum fault_t { FAIL_READ, FAIL_WRITE };

static uint8_t fault_data[2000];
static enum fault_t fault_kind;
static uint32_t fault_at = NO_FAILURE;

// Called by an operation once set up: count reads and writes from here,
// failing the chosen one.
static void arm(void)
{
    disk.reads = 0;
    disk.writes = 0;
    disk.fail_read = fault_kind == FAIL_READ ? fault_at : NO_FAILURE;
    disk.fail_write = fault_kind == FAIL_WRITE ? fault_at : NO_FAILURE;
}

static int64_t append_to_pattern(struct fat16_volume_t *vol)
{
    arm();
    return fat16_write(vol, pattern_index, PATTERN_SIZE, fault_data, sizeof(fault_data));
}

static int64_t fill_empty_file(struct fat16_volume_t *vol)
{
    int32_t index = fat16_find(vol, "empty");
    arm();
    return fat16_write(vol, (uint32_t)index, 0, fault_data, sizeof(fault_data));
}

static int64_t create_new_file(struct fat16_volume_t *vol)
{
    arm();
    return fat16_create(vol, "new.txt");
}

static int64_t empty_pattern(struct fat16_volume_t *vol)
{
    arm();
    return fat16_create(vol, "pattern.bin");
}

static int64_t remove_pattern(struct fat16_volume_t *vol)
{
    arm();
    return fat16_remove(vol, "pattern.bin");
}

static bool pattern_intact(struct fat16_volume_t *vol)
{
    uint8_t buf[PATTERN_SIZE + 1];

    if (!remount(vol) || read_file(vol, "pattern.bin", buf, sizeof(buf)) != PATTERN_SIZE) {
        return false;
    }
    for (uint32_t i = 0; i < PATTERN_SIZE; i++) {
        if (buf[i] != pattern_byte(i)) {
            return false;
        }
    }
    return true;
}

static bool append_undone(struct fat16_volume_t *vol)
{
    return healthy() && pattern_intact(vol);
}

static bool fill_undone(struct fat16_volume_t *vol)
{
    uint8_t buf[1];
    return healthy() && remount(vol) && read_file(vol, "empty", buf, sizeof(buf)) == 0;
}

static bool create_undone(struct fat16_volume_t *vol)
{
    return healthy() && remount(vol) && fat16_find(vol, "new.txt") == FAT16_NOT_FOUND;
}

// Freeing can stop part way, losing clusters, but no file may be damaged.
// PATTERN.BIN is either untouched or emptied (or gone) as asked.
static bool pattern_untouched_or_done(struct fat16_volume_t *vol)
{
    struct image_health_t h = image_check(disk.bytes);
    uint8_t buf[1];

    if (h.bad_files != 0 || h.fat_mismatches != 0) {
        return false;
    }
    if (pattern_intact(vol)) {
        return true;
    }
    int64_t size = read_file(vol, "pattern.bin", buf, sizeof(buf));
    return size == 0 || (size < 0 && fat16_find(vol, "pattern.bin") == FAT16_NOT_FOUND);
}

// Run op on a fresh copy, failing its read or write (kind) number fail
// (NO_FAILURE: none). Returns op's result and sets *calls to the reads or
// writes it made.
static int64_t run_failing(struct fat16_volume_t *vol, op_fn op, enum fault_t kind,
                           uint32_t fail, uint32_t *calls)
{
    CHECK(mount_copy(vol));
    fault_kind = kind;
    fault_at = fail;
    int64_t result = op(vol);
    *calls = kind == FAIL_READ ? disk.reads : disk.writes;
    disk.fail_read = NO_FAILURE;
    disk.fail_write = NO_FAILURE;
    fault_at = NO_FAILURE;
    return result;
}

// Fail each of op's reads or writes in turn: every run must report
// FAT16_IO_ERROR and leave the volume as survived() expects.
static void fail_each(enum fault_t kind, op_fn op, int64_t ok_result,
                      bool (*survived)(struct fat16_volume_t *vol))
{
    struct fat16_volume_t vol;
    uint32_t total;
    uint32_t calls;

    CHECK(run_failing(&vol, op, kind, NO_FAILURE, &total) == ok_result);
    CHECK(total > 0);
    for (uint32_t n = 0; n < total; n++) {
        CHECK(run_failing(&vol, op, kind, n, &calls) == FAT16_IO_ERROR);
        CHECK(survived(&vol));
    }
}

// Each operation, with what must hold after it fails part way.
static void fail_every_step(enum fault_t kind)
{
    fail_each(kind, append_to_pattern, sizeof(fault_data), append_undone);
    fail_each(kind, fill_empty_file, sizeof(fault_data), fill_undone);
    fail_each(kind, create_new_file, FIXTURE_ENTRIES, create_undone);
    // Freeing can stop part way, but must damage no file.
    fail_each(kind, empty_pattern, pattern_index, pattern_untouched_or_done);
    fail_each(kind, remove_pattern, 0, pattern_untouched_or_done);
}

static void test_a_failed_disk_write_is_undone(void)
{
    fill(fault_data, sizeof(fault_data), 7);
    fail_every_step(FAIL_WRITE);
}

static void test_a_failed_disk_read_is_undone(void)
{
    fill(fault_data, sizeof(fault_data), 8);
    fail_every_step(FAIL_READ);
}

// ---------------------------------------------------------------------------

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
    uint8_t *buf = must_alloc((size_t)len);
    if (fread(buf, 1, (size_t)len, fh) != (size_t)len) {
        fprintf(stderr, "cannot read %s\n", path);
        exit(2);
    }
    fclose(fh);
    *size = (uint64_t)len;
    return buf;
}

int main(int argc, char **argv)
{
    struct fat16_volume_t vol;

    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: %s FIXTURE.img [FSCK_DIR]\n", argv[0]);
        return 2;
    }
    fixture = load_fixture(argv[1], &fixture_size);
    dump_dir = argc == 3 ? argv[2] : NULL;
    if (!mount_copy(&vol) || fat16_find(&vol, "pattern.bin") < 0) {
        fprintf(stderr, "%s: not the expected fixture\n", argv[1]);
        return 2;
    }
    pattern_index = (uint32_t)fat16_find(&vol, "pattern.bin");

    test_the_fixture_is_healthy();
    test_the_health_check_finds_damage();
    test_create_makes_an_empty_file();
    test_create_rejects_bad_names();
    test_create_empties_an_existing_file();
    test_a_full_root_directory_refuses_new_files();
    test_write_then_read_back();
    test_appends_in_uneven_pieces();
    test_overwriting_in_place_takes_no_clusters();
    test_overwriting_past_the_end_grows_the_file();
    test_a_small_write_shows_up_in_the_same_mount();
    test_write_rejects_bad_requests();
    test_writing_a_file_with_a_broken_chain_fails();
    test_a_full_disk_refuses_a_write_it_cannot_finish();
    test_remove_frees_the_file();
    test_remove_an_empty_file();
    test_removing_a_broken_chain_reports_it();
    test_a_read_only_volume_refuses_changes();
    test_a_mix_of_changes();
    test_a_failed_disk_write_is_undone();
    test_a_failed_disk_read_is_undone();
    CHECK(disk.out_of_range == 0);

    free(disk.bytes);
    free(fixture);
    printf("test_fat16_write: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
