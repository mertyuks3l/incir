/* The browser front end's view of incir.
 *
 * cpu.c, asm.c, disasm.c and elf.c are compiled unchanged with
 * clang --target=wasm32. This file gives them the eight libc functions they
 * use, and exports a small API that web/incir.js calls: load a program,
 * run or step it, and read registers, memory and disassembly back.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../src/incir.h"

#define EXPORT(name) __attribute__((export_name(#name)))

/* ------------------------------------------------------------------------ */
/* libc                                                                     */
/* ------------------------------------------------------------------------ */

void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = dst;
    const unsigned char *s = src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        while (n--) d[n] = s[n];
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    unsigned char *d = dst;
    while (n--) *d++ = (unsigned char)c;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *p = a, *q = b;
    for (; n; n--, p++, q++)
        if (*p != *q) return *p - *q;
    return 0;
}

void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = s;
    for (; n; n--, p++)
        if (*p == (unsigned char)c) return (void *)p;
    return NULL;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

/* A bump allocator. Every allocation belongs to one loaded program, so
 * load() simply resets the heap instead of freeing piece by piece. Each
 * block records its size, which realloc needs. */
extern unsigned char __heap_base;
static uintptr_t heap_top;

static void heap_reset(void) { heap_top = (uintptr_t)&__heap_base; }

void *malloc(size_t n) {
    if (!heap_top) heap_reset();
    uintptr_t p = (heap_top + 15) & ~(uintptr_t)15;
    uintptr_t end = p + 16 + n;
    if (end < p) return NULL;
    size_t have = __builtin_wasm_memory_size(0) * 65536;
    if (end > have) {
        size_t pages = (end - have + 65535) / 65536;
        if (__builtin_wasm_memory_grow(0, pages) == (size_t)-1) return NULL;
    }
    *(size_t *)p = n;
    heap_top = end;
    return (void *)(p + 16);
}

void *calloc(size_t n, size_t size) {
    if (size && n > (size_t)-1 / size) return NULL;
    void *p = malloc(n * size);
    if (p) memset(p, 0, n * size); /* grown memory is zero, reused memory is not */
    return p;
}

void *realloc(void *old, size_t n) {
    if (!old) return malloc(n);
    size_t had = *(size_t *)((unsigned char *)old - 16);
    if ((uintptr_t)old + had == heap_top) { /* the newest block can grow in place */
        uintptr_t end = (uintptr_t)old + n;
        size_t have = __builtin_wasm_memory_size(0) * 65536;
        if (end > have && __builtin_wasm_memory_grow(0, (end - have + 65535) / 65536) == (size_t)-1)
            return NULL;
        *(size_t *)((unsigned char *)old - 16) = n;
        heap_top = end;
        return old;
    }
    void *p = malloc(n);
    if (p) memcpy(p, old, had < n ? had : n);
    return p;
}

void free(void *p) { (void)p; }

/* ------------------------------------------------------------------------ */
/* State                                                                    */
/* ------------------------------------------------------------------------ */

enum { RAM_BASE = 0, RAM_SIZE = 1 << 20, SRC_MAX = 256 * 1024, CON_MAX = 64 * 1024 };

static rv_cpu cpu;
static rv_image img;
static int loaded;

static char src_buf[SRC_MAX];
static char text[4096]; /* out-parameter for strings: errors, disassembly */

static char con[CON_MAX]; /* program output not yet read by JS */
static uint32_t con_len;
static uint64_t con_total;

static unsigned char in_buf[4096]; /* what the program's read() returns */
static uint32_t in_len, in_pos;

static int32_t host_write(void *ctx, int fd, const uint8_t *buf, uint32_t len) {
    (void)ctx;
    if (fd != 1 && fd != 2) return -9; /* EBADF */
    for (uint32_t i = 0; i < len && con_len < CON_MAX; i++) con[con_len++] = (char)buf[i];
    con_total += len;
    return (int32_t)len;
}

static int32_t host_read(void *ctx, int fd, uint8_t *buf, uint32_t len) {
    (void)ctx;
    if (fd != 0) return -9;
    uint32_t n = 0;
    while (n < len && in_pos < in_len) buf[n++] = in_buf[in_pos++];
    return (int32_t)n;
}

/* ------------------------------------------------------------------------ */
/* Exports                                                                  */
/* ------------------------------------------------------------------------ */

EXPORT(src_ptr) char *src_ptr(void) { return src_buf; }
EXPORT(src_max) uint32_t src_max(void) { return SRC_MAX; }
EXPORT(text_ptr) char *text_ptr(void) { return text; }
EXPORT(in_ptr) unsigned char *in_ptr(void) { return in_buf; }
EXPORT(in_max) uint32_t in_max(void) { return sizeof in_buf; }

static void copy_text(const char *s) {
    size_t i = 0;
    for (; s && s[i] && i + 1 < sizeof text; i++) text[i] = s[i];
    text[i] = 0;
}

/* Assemble `len` bytes of src_buf and load the program, with `stdin_len`
 * bytes of in_buf as its standard input. Returns the number of errors (their
 * text is in text_ptr()), or -1 if memory ran out. */
EXPORT(load) int load(uint32_t len, uint32_t stdin_len) {
    loaded = 0;
    heap_reset();
    memset(&cpu, 0, sizeof cpu);
    memset(&img, 0, sizeof img);
    con_len = 0;
    con_total = 0;
    in_len = stdin_len < sizeof in_buf ? stdin_len : sizeof in_buf;
    in_pos = 0;
    text[0] = 0;
    if (len > SRC_MAX) len = SRC_MAX;
    if (rv_assemble(src_buf, len, RAM_BASE, &img) < 0) {
        copy_text(img.errors ? img.errors : "out of memory\n");
        return img.nerrors ? (int)img.nerrors : -1;
    }
    if ((uint64_t)img.size + img.bss_size > RAM_SIZE - 4096) {
        copy_text("line 0: program does not fit in the 1 MiB of RAM\n");
        return 1;
    }
    if (rv_init(&cpu, RAM_BASE, RAM_SIZE) < 0) return -1;
    rv_mem_write(&cpu, img.base, img.bytes, img.size);
    rv_reset(&cpu, img.entry);
    cpu.x[2] = RAM_BASE + RAM_SIZE - 16; /* sp */
    uint32_t gp;
    if (rv_image_lookup(&img, "__global_pointer$", &gp) == 0) cpu.x[3] = gp;
    cpu.host = (rv_host){NULL, host_write, host_read};
    loaded = 1;
    return 0;
}

/* Run up to n instructions. Returns enum rv_stop. */
EXPORT(run) int run(uint32_t n) {
    if (!loaded) return RV_FAULT;
    /* An ebreak with no handler pauses; running again continues after it. */
    if (cpu.stop != RV_RUNNING && cpu.stop != RV_BREAK) return cpu.stop;
    return rv_run(&cpu, n);
}

EXPORT(step) int step(void) { return run(1); }

EXPORT(reg) uint32_t reg(int i) { return i >= 0 && i < 32 ? cpu.x[i] : 0; }
EXPORT(pc) uint32_t pc(void) { return cpu.pc; }
EXPORT(priv) int priv(void) { return cpu.priv; }
EXPORT(instret) double instret(void) { return (double)cpu.instret; }
EXPORT(exit_code) int32_t exit_code(void) { return cpu.exit_code; }
EXPORT(stop_reason) int stop_reason(void) { return cpu.stop; }
EXPORT(last_store) uint32_t last_store(void) { return cpu.last_store_addr; }
EXPORT(last_store_len) uint32_t last_store_len(void) { return cpu.last_store_len; }

EXPORT(csr) uint32_t csr(uint32_t n) {
    uint32_t v = 0;
    rv_csr_peek(&cpu, n, &v);
    return v;
}

/* The fault, as "illegal instruction at 0x00000010 (mtval 0x00000000)". */
EXPORT(fault_text) char *fault_text(void) {
    static const char hex[] = "0123456789abcdef";
    char *p = text;
    const char *name = rv_cause_name(cpu.fault_cause);
    while (*name) *p++ = *name++;
    const char *mid[] = {" at 0x", " (mtval 0x"};
    uint32_t vals[] = {cpu.fault_pc, cpu.fault_tval};
    for (int k = 0; k < 2; k++) {
        for (const char *m = mid[k]; *m;) *p++ = *m++;
        for (int s = 28; s >= 0; s -= 4) *p++ = hex[(vals[k] >> s) & 15];
    }
    *p++ = ')';
    *p = 0;
    return text;
}

EXPORT(ram_ptr) uint8_t *ram_ptr(void) { return cpu.ram; }
EXPORT(ram_size) uint32_t ram_size(void) { return loaded ? cpu.ram_size : 0; }

EXPORT(con_ptr) char *con_ptr(void) { return con; }
EXPORT(con_len) uint32_t con_len_get(void) { return con_len; }
EXPORT(con_clear) void con_clear(void) { con_len = 0; }
EXPORT(con_dropped) double con_dropped(void) { return (double)con_total; }

EXPORT(text_size) uint32_t text_size(void) { return img.text_size; }
EXPORT(data_addr) uint32_t data_addr(void) { return img.data_addr; }
EXPORT(data_size) uint32_t data_size(void) {
    return img.size > img.data_addr - img.base ? img.size - (img.data_addr - img.base) : 0;
}
EXPORT(bss_addr) uint32_t bss_addr(void) { return img.bss_addr; }
EXPORT(bss_size) uint32_t bss_size(void) { return img.bss_size; }
EXPORT(entry) uint32_t entry(void) { return img.entry; }

/* Source line (1-based) of the instruction at addr, or 0. */
EXPORT(line_of) uint32_t line_of(uint32_t addr) {
    if (!loaded || addr < img.base || addr - img.base >= img.text_size || (addr & 3)) return 0;
    return img.line_of_word[(addr - img.base) / 4];
}

static const char *symbolize(void *ctx, uint32_t addr) {
    (void)ctx;
    return rv_image_symbol_at(&img, addr);
}

/* Disassemble the word at addr into text_ptr(). Returns 1 if valid. */
EXPORT(dis) int dis(uint32_t addr, int aliases) {
    uint32_t w = 0;
    if (!loaded || rv_mem_read(&cpu, addr, &w, 4) < 0) {
        copy_text("");
        return 0;
    }
    return rv_disasm(w, addr, aliases ? RV_DIS_ALIASES : 0, symbolize, NULL, text, sizeof text);
}

EXPORT(word_at) uint32_t word_at(uint32_t addr) {
    uint32_t w = 0;
    if (loaded) rv_mem_read(&cpu, addr, &w, 4);
    return w;
}

/* Symbol at exactly addr, into text_ptr(); returns 1 if there is one. */
EXPORT(sym_at) int sym_at(uint32_t addr) {
    const char *s = loaded ? rv_image_symbol_at(&img, addr) : NULL;
    copy_text(s ? s : "");
    return s != NULL;
}

EXPORT(nsyms) uint32_t nsyms(void) { return img.nsyms; }
EXPORT(sym_value) uint32_t sym_value(uint32_t i) { return i < img.nsyms ? img.syms[i].value : 0; }
EXPORT(sym_name) char *sym_name(uint32_t i) {
    copy_text(i < img.nsyms ? img.syms[i].name : "");
    return text;
}

EXPORT(version) char *version(void) {
    copy_text(INCIR_VERSION);
    return text;
}
