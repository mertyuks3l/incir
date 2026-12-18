/* Bare-metal runtime for incir: no libc, output through ecall. */
#include "rt.h"

static long sys(long n, long a0, long a1, long a2) {
    register long r0 __asm__("a0") = a0;
    register long r1 __asm__("a1") = a1;
    register long r2 __asm__("a2") = a2;
    register long r7 __asm__("a7") = n;
    __asm__ volatile("ecall" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

static char outbuf[256];
static size_t outlen;

static void flush(void) {
    if (outlen) sys(64, 1, (long)outbuf, (long)outlen);
    outlen = 0;
}

void put_char(char c) {
    outbuf[outlen++] = c;
    if (outlen == sizeof outbuf || c == '\n') flush();
}

extern char _end[];
static char *heap = _end;

void *rt_alloc(size_t n) {
    char *p = (char *)(((uintptr_t)heap + 15) & ~(uintptr_t)15);
    heap = p + n;
    for (size_t i = 0; i < n; i++) p[i] = 0; /* fresh RAM is zero, but be sure */
    return p;
}

/* clang may turn loops into calls to these. */
void *memset(void *d, int c, size_t n) {
    unsigned char *p = d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *p = d;
    const unsigned char *q = s;
    while (n--) *p++ = *q++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    unsigned char *p = d;
    const unsigned char *q = s;
    if (p < q) {
        while (n--) *p++ = *q++;
    } else {
        while (n--) p[n] = q[n];
    }
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *p = a, *q = b;
    for (; n; n--, p++, q++)
        if (*p != *q) return *p - *q;
    return 0;
}

int test_main(void);

__attribute__((noreturn)) void rt_start(void) {
    int status = test_main();
    flush();
    sys(93, status, 0, 0);
    for (;;) {
    }
}

__asm__(".section .text.start\n"
        ".globl _start\n"
        "_start:\n"
        "  .option push\n"
        "  .option norelax\n"
        "  la gp, __global_pointer$\n"
        "  .option pop\n"
        "  call rt_start\n");
