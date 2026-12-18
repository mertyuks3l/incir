/* The small runtime the C test programs use. On RISC-V it is rt_riscv.c
   (no libc, output through the write syscall); natively it is rt_native.c.
   Both must print exactly the same thing. */
#ifndef RT_H
#define RT_H

#include <stddef.h>
#include <stdint.h>

void put_str(const char *s);
void put_char(char c);
void put_int(long v);
void put_uint(unsigned long v);
void put_hex(uint32_t v); /* always 8 digits */
void *rt_alloc(size_t n); /* bump allocator, zeroed, never freed */

#endif
