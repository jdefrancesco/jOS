#ifndef _IO_H
#define _IO_H

// io - x86 port I/O, implemented in klib_asm.asm.

#include <stdint.h>

void out_byte(uint16_t port, uint8_t value);
uint8_t in_byte(uint16_t port);
void out_word(uint16_t port, uint16_t value);
uint16_t in_word(uint16_t port);
// Read count 16-bit words from port into buffer (rep insw).
void in_words(uint16_t port, void *buffer, uint32_t count);
// Write count 16-bit words from buffer to port (outsw, one word at a time).
void out_words(uint16_t port, const void *buffer, uint32_t count);

#endif
