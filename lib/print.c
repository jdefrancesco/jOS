
/// @file
/// print.c is part of the jOS kernel project.
///
/// This file implements basic string formatting and conversion tasks.
/// The code is a bit sloppy, I will make it more elegant as I progress.
///
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#include "lib.h"


// the row, col = 0, 0
// NOTE: AFTER we turn on memory manager, we need to use the Virtual Address of 0xb8000

#define DEC_DIGITS "0123456789"
#define HEX_DIGITS "0123456789ABCDEF"


#define LINE_SIZE 160
#define MAX_BUFF_SIZE 1024
#define DIGITS_BUFF_SIZE 25


/// @brief Unsigned decimal to string formatting function.
/// @param[out] buffer Output buffer; not NUL-terminated.
/// @param pos Index in buffer where the digits go.
/// @param digits Value to format.
/// @return Number of characters written.
static size_t udec_to_string(char *buffer, size_t pos, uint64_t digits)
{
    // const char * const kDecDigits = DEC_DIGITS;
    const char digits_map[] = DEC_DIGITS;
    char digits_buffer[DIGITS_BUFF_SIZE] = {0};
    int sz = 0;

    do {
        digits_buffer[sz++] = digits_map[digits % 10];
        digits /= 10;
    } while ((digits != 0) && (sz < DIGITS_BUFF_SIZE));

    // Reverse, digits would have been backwards
    for(int i = (sz - 1); i >= 0; i--) {
        buffer[pos++] = digits_buffer[i];
    }

    return sz;
}


/// @brief Signed decimal to string formatting function.
/// @param[out] buffer Output buffer; not NUL-terminated.
/// @param pos Index in buffer where the number goes.
/// @param digits Value to format, with a '-' if negative.
/// @return Number of characters written.
static size_t dec_to_string(char *buffer, size_t pos, int64_t digits)
{
    size_t sz = 0;
    uint64_t magnitude = (uint64_t)digits;

    if (digits < 0) {
        magnitude = 0 - magnitude;
        buffer[pos++] = '-';
        sz = 1;
    }

    sz += udec_to_string(buffer, pos, magnitude);
    return sz;
}


/// @brief Copy a string into a buffer, without its NUL.
/// @param[out] buffer Output buffer.
/// @param pos Index in buffer where the string goes.
/// @param str NUL-terminated string.
/// @return Number of characters read into buffer.
static size_t read_string(char *buffer, size_t pos, const char *str)
{
    size_t i = 0;
    for ( ; str[i] != '\0'; i++) {
        buffer[pos++] = str[i];
    }

    return i;
}

/// @brief Format a value as upper-case hex digits followed by 'h'.
/// @param[out] buffer Output buffer; not NUL-terminated.
/// @param pos Index in buffer where the digits go.
/// @param digits Value to format.
/// @return Number of characters written, the 'h' included.
static int hex_to_string(char *buffer, size_t pos, uint64_t digits)
{
    char digits_buffer[DIGITS_BUFF_SIZE];
    const char * const kHexTable = HEX_DIGITS;
    size_t sz = 0;

    do {
        digits_buffer[sz++] = kHexTable[digits % 16];
        digits /= 16;
    } while ((digits != 0) && (sz < DIGITS_BUFF_SIZE));

    // Reverse, digits would have been backwards
    for(int i = (sz - 1); i >= 0; i--) {
        buffer[pos++] = digits_buffer[i];
    }

    buffer[pos++] = 'h';

    return sz+1;

}

/// @brief Format into a buffer and write it to fd.
///
/// Will add more format specifiers as we move along.
/// @param fd Descriptor to write to.
/// @param format Format string, as for printf.
/// @param args One argument per conversion.
/// @return Number of characters written, or -1.
static int vdprintf(int fd, const char *format, va_list args)
{
    char buffer[MAX_BUFF_SIZE] = {0};
    size_t buff_size = 0;
    int64_t integer = 0;
    char *string = 0;

    for (size_t i = 0; format[i] != '\0'; i++) {
        if (format[i] != '%') {
            buffer[buff_size++] = format[i];
        } else {
            switch (format[++i]) {
                case 'x':
                    integer = va_arg(args, int64_t);
                    buff_size += hex_to_string(buffer, buff_size, (uint64_t)integer);
                    break;

                case 'u':
                    integer = va_arg(args, int64_t);
                    buff_size += udec_to_string(buffer, buff_size, (uint64_t)integer);
                    break;

                case 'd':
                    integer = va_arg(args, int64_t);
                    buff_size += dec_to_string(buffer, buff_size, integer);
                    break;

                case 's':
                    string =  va_arg(args, char *);
                    buff_size += read_string(buffer, buff_size, string);
                    break;

                default:
                    buffer[buff_size++] = '%';
                    i--;
            }
        }
    }

    return (int)writeu(fd, buffer, (uint32_t)buff_size);
}

int printf(const char *format, ...)
{
    va_list args;
    int count;

    va_start(args, format);
    count = vdprintf(STDOUT_FILENO, format, args);
    va_end(args);
    return count;
}

int dprintf(int fd, const char *format, ...)
{
    va_list args;
    int count;

    va_start(args, format);
    count = vdprintf(fd, format, args);
    va_end(args);
    return count;
}
