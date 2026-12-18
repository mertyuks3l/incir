/* Loader for 32-bit little-endian RISC-V ELF executables. */
#include "incir.h"

#include <string.h>

#define EM_RISCV 243
#define PT_LOAD 1
#define SHT_SYMTAB 2

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Is [off, off+n) inside the file? */
static int in_file(size_t len, uint32_t off, uint64_t n) { return off <= len && n <= len - off; }

static int check_header(const uint8_t *d, size_t len, const char **err) {
    if (len < 52 || memcmp(d,
                           "\x7f"
                           "ELF",
                           4) != 0) {
        *err = "not an ELF file";
        return -1;
    }
    if (d[4] != 1 || d[5] != 1) {
        *err = "not a 32-bit little-endian ELF file (incir is RV32)";
        return -1;
    }
    if (rd16(d + 18) != EM_RISCV) {
        *err = "not a RISC-V ELF file";
        return -1;
    }
    if (rd16(d + 16) != 2) {
        *err = "not an executable (link it first)";
        return -1;
    }
    uint32_t phoff = rd32(d + 28), phentsize = rd16(d + 42), phnum = rd16(d + 44);
    if (phentsize < 32 || !in_file(len, phoff, (uint64_t)phentsize * phnum)) {
        *err = "bad program header table";
        return -1;
    }
    return 0;
}

static int find_symbol(const uint8_t *d, size_t len,
                       void (*fn)(void *ctx, const char *name, uint32_t value), void *ctx) {
    uint32_t shoff = rd32(d + 32), shentsize = rd16(d + 46), shnum = rd16(d + 48);
    if (!shoff || shentsize < 40 || !in_file(len, shoff, (uint64_t)shentsize * shnum)) return 0;
    int count = 0;
    for (uint32_t i = 0; i < shnum; i++) {
        const uint8_t *sh = d + shoff + (size_t)i * shentsize;
        if (rd32(sh + 4) != SHT_SYMTAB) continue;
        uint32_t off = rd32(sh + 16), size = rd32(sh + 20), link = rd32(sh + 24);
        uint32_t entsize = rd32(sh + 36);
        if (link >= shnum || entsize < 16 || !in_file(len, off, size)) continue;
        const uint8_t *strsh = d + shoff + (size_t)link * shentsize;
        uint32_t stroff = rd32(strsh + 16), strsize = rd32(strsh + 20);
        if (!in_file(len, stroff, strsize) || strsize == 0) continue;
        const char *strtab = (const char *)d + stroff;
        for (uint32_t k = 1; k < size / entsize; k++) {
            const uint8_t *s = d + off + (size_t)k * entsize;
            uint32_t name = rd32(s), value = rd32(s + 4), type = s[12] & 15;
            if (name >= strsize || !strtab[name] || type > 2) continue; /* NOTYPE/OBJECT/FUNC */
            if (memchr(strtab + name, 0, strsize - name) == NULL) continue;
            fn(ctx, strtab + name, value);
            count++;
        }
    }
    return count;
}

static void find_tohost(void *ctx, const char *name, uint32_t value) {
    if (!strcmp(name, "tohost")) *(uint32_t *)ctx = value;
}

int rv_elf_probe(const uint8_t *d, size_t len, rv_elf_info *info, const char **err) {
    if (check_header(d, len, err) < 0) return -1;
    uint32_t phoff = rd32(d + 28), phentsize = rd16(d + 42), phnum = rd16(d + 44);
    uint64_t lo = UINT64_MAX, hi = 0;
    for (uint32_t i = 0; i < phnum; i++) {
        const uint8_t *ph = d + phoff + (size_t)i * phentsize;
        if (rd32(ph) != PT_LOAD) continue;
        uint32_t off = rd32(ph + 4), vaddr = rd32(ph + 8), filesz = rd32(ph + 16),
                 memsz = rd32(ph + 20);
        if (filesz > memsz || !in_file(len, off, filesz) ||
            (uint64_t)vaddr + memsz > 0x100000000ull) {
            *err = "bad PT_LOAD segment";
            return -1;
        }
        if (!memsz) continue;
        if (vaddr < lo) lo = vaddr;
        if ((uint64_t)vaddr + memsz > hi) hi = (uint64_t)vaddr + memsz;
    }
    if (hi == 0) {
        *err = "no loadable segments";
        return -1;
    }
    info->entry = rd32(d + 24);
    info->lo = (uint32_t)lo;
    info->hi = (uint32_t)(hi - 1); /* inclusive, so a segment ending at 4 GiB fits */
    info->tohost = 0;
    find_symbol(d, len, find_tohost, &info->tohost);
    return 0;
}

int rv_elf_load(rv_cpu *cpu, const uint8_t *d, size_t len, const char **err) {
    rv_elf_info info;
    if (rv_elf_probe(d, len, &info, err) < 0) return -1;
    uint32_t phoff = rd32(d + 28), phentsize = rd16(d + 42), phnum = rd16(d + 44);
    for (uint32_t i = 0; i < phnum; i++) {
        const uint8_t *ph = d + phoff + (size_t)i * phentsize;
        if (rd32(ph) != PT_LOAD) continue;
        uint32_t off = rd32(ph + 4), vaddr = rd32(ph + 8), filesz = rd32(ph + 16),
                 memsz = rd32(ph + 20);
        if (!memsz) continue;
        uint32_t ram_off = vaddr - cpu->ram_base;
        if (vaddr < cpu->ram_base || ram_off >= cpu->ram_size || memsz > cpu->ram_size - ram_off) {
            *err = "segment does not fit in RAM (try a larger -m)";
            return -1;
        }
        memcpy(cpu->ram + ram_off, d + off, filesz);
        memset(cpu->ram + ram_off + filesz, 0, memsz - filesz);
    }
    return 0;
}

int rv_elf_symbols(const uint8_t *d, size_t len,
                   void (*fn)(void *ctx, const char *name, uint32_t value), void *ctx) {
    const char *err;
    if (check_header(d, len, &err) < 0) return -1;
    return find_symbol(d, len, fn, ctx);
}
