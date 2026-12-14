# jOS build.
#
#   make            build the bootable disk image (build/jos.img)
#   make run        boot it in QEMU
#   make bochs      boot it in Bochs (see bochsrc)
#   make test       host unit tests + QEMU end-to-end tests
#   make coverage   line coverage of the host-tested code (fat16*.c, exec_args.c, ata.c,
#                   vm.c, acpi.c)
#   make clean

AS      := nasm
CC      := x86_64-elf-gcc
LD      := x86_64-elf-ld
OBJCOPY := x86_64-elf-objcopy
AR      := x86_64-elf-ar
HOSTCC  := cc
PYTHON  := python3
QEMU    := qemu-system-x86_64
BOCHS   := bochs

BUILD := build
IMAGE := $(BUILD)/jos.img
DISK_CYLINDERS := 16

QEMU_MEM := 1024
# The boot page tables use 1 GiB pages, which QEMU's default CPU model lacks.
QEMU_CPU := qemu64,+pdpe1gb
# Console output is mirrored to port 0xe9; -debugcon shows it in this terminal.
QEMU_FLAGS := -drive file=$(IMAGE),format=raw -m $(QEMU_MEM) -cpu $(QEMU_CPU) -debugcon stdio

CFLAGS := -std=c99 -nostdlib -mcmodel=large -ffreestanding -fno-stack-protector \
          -mno-red-zone -fno-asynchronous-unwind-tables \
          -Wall -Wextra -pedantic -Werror -MMD -MP
LDFLAGS := -nostdlib --no-warn-rwx-segments
HOST_CFLAGS := -std=c99 -Wall -Wextra -pedantic -Werror -g -fsanitize=address,undefined

.PHONY: all run bochs test test-unit test-e2e coverage clean
# Keep intermediate objects and ELF files (useful for debugging, faster rebuilds).
.SECONDARY:
all: $(IMAGE)

# ---- kernel ------------------------------------------------------------
# kernel.asm must come first: the loader jumps to the start of the image.
KERNEL_ASM := kernel.asm trap_asm.asm klib_asm.asm
KERNEL_C   := main.c trap.c print.c debug.c memory.c vm.c process.c syscall.c \
              klib.c keyboard.c ata.c fat16.c fat16_write.c file.c exec_args.c acpi.c
KERNEL_OBJS := $(KERNEL_ASM:%.asm=$(BUILD)/kernel/%.o) $(KERNEL_C:%.c=$(BUILD)/kernel/%.o)
KERNEL_BIN := $(BUILD)/kernel/kernel.bin

$(BUILD)/kernel/%.o: %.asm
	@mkdir -p $(@D)
	$(AS) -felf64 -o $@ $<

$(BUILD)/kernel/%.o: %.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/kernel/kernel.elf: $(KERNEL_OBJS) link.lds
	$(LD) $(LDFLAGS) -T link.lds -o $@ $(KERNEL_OBJS)

$(KERNEL_BIN): $(BUILD)/kernel/kernel.elf
	$(OBJCOPY) -O binary $< $@

# ---- boot sector and stage 2 loader -------------------------------------
# The loader's C stage reuses the kernel's FAT16, printk and mem* objects.
LOADER_OBJS := $(BUILD)/boot/entry.o $(BUILD)/boot/loader_main.o \
               $(BUILD)/kernel/ata.o $(BUILD)/kernel/fat16.o $(BUILD)/kernel/print.o \
               $(BUILD)/kernel/klib_asm.o

$(BUILD)/boot/boot.bin: boot/boot.asm boot/boot.inc
	@mkdir -p $(@D)
	$(AS) -fbin -Iboot/ -o $@ $<

$(BUILD)/boot/stage2.bin: boot/loader/loader.asm boot/boot.inc
	@mkdir -p $(@D)
	$(AS) -fbin -Iboot/ -o $@ $<

$(BUILD)/boot/entry.o: boot/loader/entry.asm
	@mkdir -p $(@D)
	$(AS) -felf64 -o $@ $<

$(BUILD)/boot/loader_main.o: boot/loader/main.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/boot/loader_c.elf: $(LOADER_OBJS) boot/loader/link.lds
	$(LD) $(LDFLAGS) -T boot/loader/link.lds -o $@ $(LOADER_OBJS)

$(BUILD)/boot/loader_c.bin: $(BUILD)/boot/loader_c.elf
	$(OBJCOPY) -O binary $< $@

# loader.asm ends with the label its long mode code copies from.
$(BUILD)/boot/loader.bin: $(BUILD)/boot/stage2.bin $(BUILD)/boot/loader_c.bin
	cat $^ > $@

# ---- user space ----------------------------------------------------------
USER_PROGS := init sh ls totalmem proctest echo cat ps rm filetest memtest clear shutdown
USER_CFLAGS := $(CFLAGS) -Ilib
LIB_OBJS := $(BUILD)/lib/print.o $(BUILD)/lib/string.o $(BUILD)/lib/syscall.o $(BUILD)/lib/lib.o
USER_LIB := $(BUILD)/lib/libjos.a
USER_BINS := $(USER_PROGS:%=$(BUILD)/user/%.bin)

$(BUILD)/lib/%.o: lib/%.c
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/lib/%.o: lib/%.asm
	@mkdir -p $(@D)
	$(AS) -felf64 -o $@ $<

$(USER_LIB): $(LIB_OBJS)
	rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/user/start.o: user/start.asm
	@mkdir -p $(@D)
	$(AS) -felf64 -o $@ $<

$(BUILD)/user/%/main.o: user/%/main.c
	@mkdir -p $(@D)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/user/%.elf: $(BUILD)/user/start.o $(BUILD)/user/%/main.o $(USER_LIB) user/link.lds
	$(LD) $(LDFLAGS) -T user/link.lds -o $@ $(BUILD)/user/start.o $(BUILD)/user/$*/main.o $(USER_LIB)

$(BUILD)/user/%.bin: $(BUILD)/user/%.elf
	$(OBJCOPY) -O binary $< $@

# ---- disk image ----------------------------------------------------------
# Regular files directly under rootfs/ are copied as-is (names must fit
# FAT 8.3; subdirectories and dotfiles are skipped).
ROOTFS_FILES := $(sort $(shell find rootfs -maxdepth 1 -type f ! -name '.*'))
IMAGE_FILES := $(KERNEL_BIN)=KERNEL.BIN $(foreach p,$(USER_PROGS),$(BUILD)/user/$(p).bin=$(p)) \
               $(ROOTFS_FILES)

$(IMAGE): $(BUILD)/boot/boot.bin $(BUILD)/boot/loader.bin $(KERNEL_BIN) $(USER_BINS) $(ROOTFS_FILES) tools/mkimg.py
	$(PYTHON) tools/mkimg.py --out $@ --mbr $(BUILD)/boot/boot.bin \
	    --stage2 $(BUILD)/boot/loader.bin --cylinders $(DISK_CYLINDERS) $(IMAGE_FILES)

run: $(IMAGE)
	$(QEMU) $(QEMU_FLAGS)

bochs: $(IMAGE)
	$(BOCHS) -q -f bochsrc

# ---- tests ---------------------------------------------------------------
FIXTURE := $(BUILD)/test/fixture.img
# Host unit tests: tests/test_NAME.c exercises NAME.c (plus any .c files
# listed as extra prerequisites below).
UNIT_TESTS := fat16 fat16_write exec_args ata vm acpi
# Partitions test_fat16_write saves for an outside check with fsck. The test
# writes the same names every run, so nothing old is left to check.
FSCK_DIR := $(BUILD)/test/fsck
FSCK := $(shell command -v fsck_msdos || command -v fsck.fat)
COV := $(BUILD)/coverage
COV_CFLAGS := -std=c99 -g -fprofile-instr-generate -fcoverage-mapping

$(FIXTURE): tests/make_fixture.py tools/mkimg.py
	@mkdir -p $(@D)
	$(PYTHON) tests/make_fixture.py $@

$(BUILD)/test/test_%: tests/test_%.c %.c %.h
	@mkdir -p $(@D)
	$(HOSTCC) $(HOST_CFLAGS) $(filter %.c,$^) -o $@

$(COV)/test_%: tests/test_%.c %.c %.h
	@mkdir -p $(@D)
	$(HOSTCC) $(COV_CFLAGS) $(filter %.c,$^) -o $@

# The ATA test fakes the port I/O and printk that ata.c calls.
$(BUILD)/test/test_ata $(COV)/test_ata: io.h print.h
# The write side mounts and reads through fat16.c; tests/fat_image.c reads
# the image independently to check it.
$(BUILD)/test/test_fat16_write $(COV)/test_fat16_write: fat16.c fat16.h fat16_internal.h \
    tests/fat_image.c tests/fat_image.h
$(BUILD)/test/test_fat16 $(COV)/test_fat16: fat16_internal.h
# The VM test supplies kalloc/kfree and error_check itself.
$(BUILD)/test/test_vm $(COV)/test_vm: memory.h debug.h
# The ACPI test fakes physical memory and the port I/O acpi.c calls.
$(BUILD)/test/test_acpi $(COV)/test_acpi: io.h

test: test-unit test-e2e

test-unit: $(UNIT_TESTS:%=$(BUILD)/test/test_%) $(FIXTURE)
	$(BUILD)/test/test_fat16 $(FIXTURE)
	@mkdir -p $(FSCK_DIR)
	$(BUILD)/test/test_fat16_write $(FIXTURE) $(FSCK_DIR)
	@if [ -z "$(FSCK)" ]; then \
	    echo "fsck: neither fsck_msdos nor fsck.fat found; skipping the outside check"; \
	else \
	    for img in $(FSCK_DIR)/*.img; do \
	        $(FSCK) -n $$img > $$img.log 2>&1 || { cat $$img.log; echo "fsck failed: $$img"; exit 1; }; \
	    done; \
	    echo "fsck: $$(ls $(FSCK_DIR)/*.img | wc -l | tr -d ' ') images written by fat16_write.c are clean"; \
	fi
	$(BUILD)/test/test_exec_args
	$(BUILD)/test/test_ata
	$(BUILD)/test/test_vm
	$(BUILD)/test/test_acpi
	$(PYTHON) tests/test_mkimg.py

test-e2e: $(IMAGE)
	JOS_IMAGE=$(IMAGE) QEMU_CPU=$(QEMU_CPU) $(PYTHON) tests/test_e2e.py

coverage: $(UNIT_TESTS:%=$(COV)/test_%) $(FIXTURE)
	rm -f $(COV)/*.profraw
	LLVM_PROFILE_FILE=$(COV)/fat16.profraw $(COV)/test_fat16 $(FIXTURE)
	LLVM_PROFILE_FILE=$(COV)/fat16_write.profraw $(COV)/test_fat16_write $(FIXTURE)
	LLVM_PROFILE_FILE=$(COV)/exec_args.profraw $(COV)/test_exec_args
	LLVM_PROFILE_FILE=$(COV)/ata.profraw $(COV)/test_ata
	LLVM_PROFILE_FILE=$(COV)/vm.profraw $(COV)/test_vm
	LLVM_PROFILE_FILE=$(COV)/acpi.profraw $(COV)/test_acpi
	xcrun llvm-profdata merge -o $(COV)/unit.profdata $(COV)/*.profraw
	xcrun llvm-cov report $(COV)/test_fat16 -object $(COV)/test_fat16_write \
	    -object $(COV)/test_exec_args -object $(COV)/test_ata -object $(COV)/test_vm \
	    -object $(COV)/test_acpi \
	    -instr-profile=$(COV)/unit.profdata $(UNIT_TESTS:%=%.c)

clean:
	rm -rf $(BUILD)

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
