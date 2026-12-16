#ifndef _TRAP_H
#define _TRAP_H

/// @file
/// @brief Interrupts and exceptions: the IDT, the trap frame and the entry
///        stubs in trap_asm.asm. The C functions are documented in trap.c.

#include <stdint.h>

struct idt_entry {
    uint16_t low;
    uint16_t selector;
    uint8_t res0;
    uint8_t attr;
    uint16_t mid;
    uint32_t high;
    uint32_t res1;
};

struct idt_ptr {
    uint16_t limit;
    uint64_t addr;
} __attribute__((packed));

struct trap_frame_t {
    int64_t r15; // low addr
    int64_t r14;
    int64_t r13;
    int64_t r12;
    int64_t r11;
    int64_t r10;
    int64_t r9;
    int64_t r8;
    int64_t rbp;
    int64_t rdi;
    int64_t rsi;
    int64_t rdx;
    int64_t rcx;
    int64_t rbx;
    int64_t rax;
    int64_t trapno;
    int64_t errorcode;
    int64_t rip;
    int64_t cs;
    int64_t rflags;
    int64_t rsp;
    int64_t ss; // high addr
};

/// @name Trap entry stubs (trap_asm.asm)
/// Installed in the IDT by init_idt(); not for C callers. Each pushes its
/// vector number (and a 0 error code where the CPU pushes none), saves the
/// registers as a trap_frame_t and calls handler().
/// @{
void vector0(void);  ///< #DE divide error.
void vector1(void);  ///< #DB debug.
void vector2(void);  ///< NMI.
void vector3(void);  ///< #BP breakpoint.
void vector4(void);  ///< #OF overflow.
void vector5(void);  ///< #BR bound range exceeded.
void vector6(void);  ///< #UD invalid opcode.
void vector7(void);  ///< #NM device not available.
void vector8(void);  ///< #DF double fault.
void vector9(void);  ///< Coprocessor segment overrun: no stub, not installed.
void vector10(void); ///< #TS invalid TSS.
void vector11(void); ///< #NP segment not present.
void vector12(void); ///< #SS stack-segment fault.
void vector13(void); ///< #GP general protection fault.
void vector14(void); ///< #PF page fault.
void vector15(void); ///< Reserved: no stub, not installed.
void vector16(void); ///< #MF x87 floating-point error.
void vector17(void); ///< #AC alignment check.
void vector18(void); ///< #MC machine check.
void vector19(void); ///< #XM SIMD floating-point exception.
void vector32(void); ///< IRQ 0, the timer.
void vector33(void); ///< IRQ 1, the keyboard.
void vector39(void); ///< IRQ 7, possibly spurious.
/// @}

/// @brief Entry stub for system calls, int 0x80 (trap_asm.asm).
///
/// Its IDT gate has DPL 3, so user mode can call it.
void sysint(void);
void init_idt(void);
/// @brief Acknowledge an interrupt to the master PIC (trap_asm.asm).
void eoi(void);
/// @brief Load the IDT register (trap_asm.asm).
/// @param ptr Limit and address of the IDT.
void load_idt(struct idt_ptr *ptr);
/// @brief Read the master PIC's in-service register (trap_asm.asm).
/// @return The ISR; bit 7 is clear for a spurious IRQ 7.
uint8_t read_isr(void);
/// @brief Read CR2 (trap_asm.asm).
/// @return The address that caused the last page fault.
uint64_t read_cr2(void);
/// @brief Restore the registers of the trap frame on the stack and iretq
///        (trap_asm.asm).
///
/// Not called: a new process's kernel stack "returns" here from swap() to
/// enter user mode.
void trap_return(void);
uint64_t get_ticks(void);
void handler(struct trap_frame_t *tf);

#endif
