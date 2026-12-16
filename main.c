/// @file
/// @brief The kernel's C entry point.
#include <stdint.h>

#include "trap.h"
#include "print.h"  // IWYU pragma: keep
#include "debug.h"  // IWYU pragma: keep
#include "klib.h"   // IWYU pragma: keep
#include "memory.h"
#include "process.h"
#include "syscall.h"
#include "file.h"

// Provided by link.lds. The loader copies only the file contents of the
// kernel, so .bss has to be cleared before anything relies on it.
extern char bss_start;
extern char bss_end;

/// @brief Bring the kernel up; called by kernel.asm in long mode.
///
/// Clears .bss, then sets up interrupts, memory, system calls, the file
/// system and the first processes. On return the caller becomes the idle
/// process.
void kmain(void)
{
    memset(&bss_start, 0, (int)((uint64_t)&bss_end - (uint64_t)&bss_start));

    // Initialize IDT.
    init_idt();
    // Initialize early stage memory subsystem.
    init_memory();
    // Initialize Virt. Memory.
    init_kvm();
    // Initialize our system call interface.
    init_system_call();
    // Mount the FAT16 partition on the ATA boot disk.
    init_fs();
    // Create the idle process (us) and load INIT from disk.
    init_process();

    // Returning drops into the idle loop in kernel.asm.
}
