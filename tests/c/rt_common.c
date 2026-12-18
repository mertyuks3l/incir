/* Number formatting shared by both runtimes. */
#include "rt.h"

void put_uint(unsigned long v) {
    char buf[24];
    int i = 0;
    do {
        buf[i++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (i) put_char(buf[--i]);
}

void put_int(long v) {
    if (v < 0) {
        put_char('-');
        put_uint(0UL - (unsigned long)v);
    } else {
        put_uint((unsigned long)v);
    }
}

void put_hex(uint32_t v) {
    for (int s = 28; s >= 0; s -= 4) put_char("0123456789abcdef"[(v >> s) & 15]);
}

void put_str(const char *s) {
    while (*s) put_char(*s++);
}
