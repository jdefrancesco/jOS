#ifndef _IO_H
#define _IO_H

/// @file
/// io - x86 port I/O, implemented in klib_asm.asm.

#include <stdint.h>

/// @brief Write a byte to an I/O port (outb).
/// @param port I/O port.
/// @param value Byte to write.
void out_byte(uint16_t port, uint8_t value);
/// @brief Read a byte from an I/O port (inb).
/// @param port I/O port.
/// @return The byte read.
uint8_t in_byte(uint16_t port);
/// @brief Write a 16-bit word to an I/O port (outw).
/// @param port I/O port.
/// @param value Word to write.
void out_word(uint16_t port, uint16_t value);
/// @brief Read a 16-bit word from an I/O port (inw).
/// @param port I/O port.
/// @return The word read.
uint16_t in_word(uint16_t port);
/// @brief Read count 16-bit words from port into buffer (rep insw).
/// @param port I/O port.
/// @param[out] buffer Room for count words.
/// @param count Number of words.
void in_words(uint16_t port, void *buffer, uint32_t count);
/// @brief Write count 16-bit words from buffer to port (outsw, one word at a
///        time).
/// @param port I/O port.
/// @param buffer count words to write.
/// @param count Number of words.
void out_words(uint16_t port, const void *buffer, uint32_t count);

#endif
