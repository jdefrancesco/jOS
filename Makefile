# jOS build.
#
#   make            build the bootable disk image (build/jos.img)
#   make run        boot it in QEMU
#   make bochs      boot it in Bochs (see bochsrc)
#   make test       host unit tests + QEMU end-to-end tests
#   make coverage   line coverage of the host-tested code (fat16.c)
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
KERNEL_C   := main.c trap.c print.c debug.c memory.c process.c syscall.c \
              klib.c keyboard.c fat16.c file.c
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
               $(BUILD)/kernel/fat16.o $(BUILD)/kernel/print.o $(BUILD)/kernel/klib_asm.o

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
USER_PROGS := init sh ls totalmem proctest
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
IMAGE_FILES := $(KERNEL_BIN)=KERNEL.BIN $(foreach p,$(USER_PROGS),$(BUILD)/user/$(p).bin=$(p))

$(IMAGE): $(BUILD)/boot/boot.bin $(BUILD)/boot/loader.bin $(KERNEL_BIN) $(USER_BINS) tools/mkimg.py
	$(PYTHON) tools/mkimg.py --out $@ --mbr $(BUILD)/boot/boot.bin \
	    --stage2 $(BUILD)/boot/loader.bin --cylinders $(DISK_CYLINDERS) $(IMAGE_FILES)

run: $(IMAGE)
	$(QEMU) $(QEMU_FLAGS)

bochs: $(IMAGE)
	$(BOCHS) -q -f bochsrc

# ---- tests ---------------------------------------------------------------
FIXTURE := $(BUILD)/test/fixture.img
TEST_FAT16 := $(BUILD)/test/test_fat16

$(FIXTURE): tests/make_fixture.py tools/mkimg.py
	@mkdir -p $(@D)
	$(PYTHON) tests/make_fixture.py $@

$(TEST_FAT16): tests/test_fat16.c fat16.c fat16.h
	@mkdir -p $(@D)
	$(HOSTCC) $(HOST_CFLAGS) tests/test_fat16.c fat16.c -o $@

test: test-unit test-e2e

test-unit: $(TEST_FAT16) $(FIXTURE)
	$(TEST_FAT16) $(FIXTURE)
	$(PYTHON) tests/test_mkimg.py

test-e2e: $(IMAGE)
	JOS_IMAGE=$(IMAGE) QEMU_CPU=$(QEMU_CPU) $(PYTHON) tests/test_e2e.py

coverage: $(FIXTURE)
	@mkdir -p $(BUILD)/coverage
	$(HOSTCC) -std=c99 -g -fprofile-instr-generate -fcoverage-mapping \
	    tests/test_fat16.c fat16.c -o $(BUILD)/coverage/test_fat16
	LLVM_PROFILE_FILE=$(BUILD)/coverage/fat16.profraw $(BUILD)/coverage/test_fat16 $(FIXTURE)
	xcrun llvm-profdata merge -o $(BUILD)/coverage/fat16.profdata $(BUILD)/coverage/fat16.profraw
	xcrun llvm-cov report $(BUILD)/coverage/test_fat16 \
	    -instr-profile=$(BUILD)/coverage/fat16.profdata fat16.c

clean:
	rm -rf $(BUILD)

-include $(shell find $(BUILD) -name '*.d' 2>/dev/null)
