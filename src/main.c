/* incir command-line front end. */
#include "incir.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_RAM (16u << 20)
#define EXIT_FAULT 134
#define EXIT_BREAK 133

static const char *prog = "incir";

static void usage(FILE *f) {
    fprintf(f,
            "incir %s - a RISC-V RV32IM emulator, assembler and disassembler\n"
            "\n"
            "usage:\n"
            "  incir run [options] FILE   run an assembly file (.s) or RV32 ELF executable\n"
            "      -t, --trace            print each instruction to stderr as it runs\n"
            "      -r, --regs             print the registers when the program stops\n"
            "      -s, --stats            print instruction count and speed to stderr\n"
            "      -m, --memory SIZE      RAM size, e.g. 64K, 16M (default 16M)\n"
            "      -n, --max-steps N      stop after N instructions\n"
            "  incir asm FILE -o OUT      assemble to a flat binary (text, then data)\n"
            "      -l, --listing          print address, encoding and source line\n"
            "  incir dis [options] FILE   disassemble an ELF, an assembly file, or raw words\n"
            "      --no-aliases           print base instructions only (addi, not li)\n"
            "      --raw ADDR             FILE is a flat binary loaded at ADDR\n"
            "  incir --version\n"
            "\n"
            "Programs talk to the outside through ecall with Linux numbers in a7:\n"
            "write (64), read (63) and exit (93). The exit status of `incir run` is\n"
            "the program's exit code.\n",
            INCIR_VERSION);
}

static void die(const char *fmt, const char *arg) {
    fprintf(stderr, "%s: ", prog);
    fprintf(stderr, fmt, arg);
    fputc('\n', stderr);
    exit(2);
}

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = strcmp(path, "-") ? fopen(path, "rb") : stdin;
    if (!f) die("cannot open %s", path);
    size_t cap = 1 << 16, n = 0;
    uint8_t *buf = malloc(cap + 1);
    for (;;) {
        if (!buf) die("out of memory reading %s", path);
        size_t r = fread(buf + n, 1, cap - n, f);
        n += r;
        if (r == 0) break;
        if (n == cap) buf = realloc(buf, (cap *= 2) + 1);
    }
    if (ferror(f)) die("cannot read %s", path);
    if (f != stdin) fclose(f);
    buf[n] = 0;
    *len = n;
    return buf;
}

static int is_elf(const uint8_t *d, size_t n) {
    return n >= 4 && !memcmp(d,
                             "\x7f"
                             "ELF",
                             4);
}

static uint32_t parse_size(const char *s) {
    char *end;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 0);
    if (*end == 'K' || *end == 'k')
        v <<= 10, end++;
    else if (*end == 'M' || *end == 'm')
        v <<= 20, end++;
    else if (*end == 'G' || *end == 'g')
        v <<= 30, end++;
    if (errno || *end || v == 0 || v > 0xFFFFF000ull) die("bad size: %s", s);
    return (uint32_t)v;
}

static uint32_t parse_u32(const char *s) {
    char *end;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 0);
    if (errno || *end || v > 0xFFFFFFFFull) die("bad number: %s", s);
    return (uint32_t)v;
}

/* Assemble or die with the assembler's messages. */
static void assemble(const char *path, const char *src, size_t len, uint32_t base, rv_image *img) {
    if (rv_assemble(src, len, base, img) < 0) {
        const char *p = img->errors;
        while (p && *p) {
            const char *nl = strchr(p, '\n');
            int n = nl ? (int)(nl - p) : (int)strlen(p);
            fprintf(stderr, "%s: %.*s\n", path, n, p);
            p = nl ? nl + 1 : p + n;
        }
        exit(1);
    }
}

/* ------------------------------------------------------------------------ */
/* Symbols for traces and disassembly                                       */
/* ------------------------------------------------------------------------ */

typedef struct {
    char *name;
    uint32_t addr;
} named;

typedef struct {
    named *v;
    size_t n, cap;
} symtab;

static void symtab_add(void *ctx, const char *name, uint32_t addr) {
    symtab *t = ctx;
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 64;
        t->v = realloc(t->v, t->cap * sizeof *t->v);
        if (!t->v) die("%s", "out of memory");
    }
    t->v[t->n].name = strdup(name);
    t->v[t->n].addr = addr;
    t->n++;
}

static const char *symtab_at(void *ctx, uint32_t addr) {
    symtab *t = ctx;
    const char *best = NULL;
    for (size_t i = 0; i < t->n; i++) {
        if (t->v[i].addr != addr) continue;
        const char *nm = t->v[i].name;
        if (!best || (best[0] == '.' && nm[0] != '.') || (!strncmp(best, "$x", 2))) best = nm;
    }
    return best;
}

static void symtab_free(symtab *t) {
    for (size_t i = 0; i < t->n; i++) free(t->v[i].name);
    free(t->v);
}

static void symtab_from_image(symtab *t, const rv_image *img) {
    for (uint32_t i = 0; i < img->nsyms; i++) symtab_add(t, img->syms[i].name, img->syms[i].value);
}

/* ------------------------------------------------------------------------ */
/* run                                                                      */
/* ------------------------------------------------------------------------ */

static int32_t host_write(void *ctx, int fd, const uint8_t *buf, uint32_t len) {
    (void)ctx;
    FILE *f = fd == 1 ? stdout : fd == 2 ? stderr : NULL;
    if (!f) return -9; /* EBADF */
    if (fd == 2) fflush(stdout);
    return (int32_t)fwrite(buf, 1, len, f);
}

static int32_t host_read(void *ctx, int fd, uint8_t *buf, uint32_t len) {
    (void)ctx;
    if (fd != 0) return -9;
    fflush(stdout);
    ssize_t r = read(0, buf, len);
    return r < 0 ? -5 : (int32_t)r;
}

static void print_regs(const rv_cpu *cpu, FILE *f) {
    for (int i = 0; i < 32; i++) {
        fprintf(f, "%-4s %08x%s", rv_reg_names[i], cpu->x[i], i % 4 == 3 ? "\n" : "   ");
    }
    fprintf(f, "pc   %08x   instret %llu\n", cpu->pc, (unsigned long long)cpu->instret);
}

static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int cmd_run(int argc, char **argv) {
    int trace = 0, regs = 0, stats = 0;
    uint32_t mem = DEFAULT_RAM;
    uint64_t max_steps = UINT64_MAX;
    const char *path = NULL;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-t") || !strcmp(a, "--trace"))
            trace = 1;
        else if (!strcmp(a, "-r") || !strcmp(a, "--regs"))
            regs = 1;
        else if (!strcmp(a, "-s") || !strcmp(a, "--stats"))
            stats = 1;
        else if ((!strcmp(a, "-m") || !strcmp(a, "--memory")) && i + 1 < argc)
            mem = parse_size(argv[++i]);
        else if ((!strcmp(a, "-n") || !strcmp(a, "--max-steps")) && i + 1 < argc)
            max_steps = parse_u32(argv[++i]);
        else if (a[0] == '-' && a[1])
            die("unknown option for run: %s", a);
        else if (path)
            die("run takes one file, got another: %s", a);
        else
            path = a;
    }
    if (!path) die("%s", "run: missing FILE");

    size_t len;
    uint8_t *data = read_file(path, &len);
    rv_cpu cpu;
    rv_image img;
    memset(&img, 0, sizeof img);
    symtab syms = {0};
    const char *err;

    if (is_elf(data, len)) {
        rv_elf_info info;
        if (rv_elf_probe(data, len, &info, &err) < 0) die(err, "");
        uint32_t base = info.lo & ~0xFFFu;
        uint64_t need = (uint64_t)info.hi - base + 1;
        if (need > mem) die("program needs more RAM than -m gives (%s)", path);
        if ((uint64_t)base + mem > 0x100000000ull) mem = (uint32_t)(0x100000000ull - base);
        if (rv_init(&cpu, base, mem) < 0) die("%s", "out of memory");
        if (rv_elf_load(&cpu, data, len, &err) < 0) die(err, "");
        rv_reset(&cpu, info.entry);
        cpu.tohost = info.tohost;
        rv_elf_symbols(data, len, symtab_add, &syms);
        for (size_t i = 0; i < syms.n; i++)
            if (!strcmp(syms.v[i].name, "__global_pointer$")) cpu.x[3] = syms.v[i].addr;
    } else {
        assemble(path, (const char *)data, len, 0, &img);
        if ((uint64_t)img.bss_addr + img.bss_size > mem)
            die("program does not fit in RAM (%s)", path);
        if (rv_init(&cpu, 0, mem) < 0) die("%s", "out of memory");
        rv_mem_write(&cpu, img.base, img.bytes, img.size);
        rv_reset(&cpu, img.entry);
        symtab_from_image(&syms, &img);
    }
    cpu.x[2] = (uint32_t)((uint64_t)cpu.ram_base + cpu.ram_size - 16) & ~15u; /* sp */
    cpu.host = (rv_host){NULL, host_write, host_read};

    double t0 = now();
    enum rv_stop r = RV_RUNNING;
    if (trace) {
        char text[96];
        for (uint64_t n = 0; n < max_steps; n++) {
            uint32_t w = 0;
            rv_mem_read(&cpu, cpu.pc, &w, 4);
            rv_disasm(w, cpu.pc, RV_DIS_ALIASES, symtab_at, &syms, text, sizeof text);
            const char *at = symtab_at(&syms, cpu.pc);
            if (at) fprintf(stderr, "%s:\n", at);
            fprintf(stderr, "  %08x  %08x  %s\n", cpu.pc, w, text);
            if ((r = rv_step(&cpu)) != RV_RUNNING) break;
        }
    } else {
        r = rv_run(&cpu, max_steps);
    }
    double dt = now() - t0;
    fflush(stdout);

    int status;
    switch (r) {
    case RV_EXITED: status = cpu.exit_code & 0xFF; break;
    case RV_RUNNING:
        fprintf(stderr, "%s: stopped after %llu instructions (--max-steps)\n", prog,
                (unsigned long long)cpu.instret);
        status = EXIT_FAULT;
        break;
    case RV_BREAK:
        fprintf(stderr, "%s: ebreak at %08x\n", prog, cpu.fault_pc);
        status = EXIT_BREAK;
        break;
    case RV_WFI:
        fprintf(stderr, "%s: wfi at %08x with no interrupts to wait for\n", prog, cpu.pc - 4);
        status = 0;
        break;
    case RV_FAULT:
    default: {
        uint32_t w = 0;
        char text[96] = "?";
        if (rv_mem_read(&cpu, cpu.fault_pc, &w, 4) == 0)
            rv_disasm(w, cpu.fault_pc, RV_DIS_ALIASES, symtab_at, &syms, text, sizeof text);
        fprintf(stderr, "%s: %s at %08x (%s), mtval %08x\n", prog, rv_cause_name(cpu.fault_cause),
                cpu.fault_pc, text, cpu.fault_tval);
        status = EXIT_FAULT;
        break;
    }
    }
    if (regs) print_regs(&cpu, stderr);
    if (stats)
        fprintf(stderr, "%s: %llu instructions in %.3f s (%.1f MIPS)\n", prog,
                (unsigned long long)cpu.instret, dt, dt > 0 ? (double)cpu.instret / dt / 1e6 : 0.0);

    symtab_free(&syms);
    rv_image_free(&img);
    rv_free(&cpu);
    free(data);
    return status;
}

/* ------------------------------------------------------------------------ */
/* asm                                                                      */
/* ------------------------------------------------------------------------ */

static int cmd_asm(int argc, char **argv) {
    const char *path = NULL, *out = NULL;
    int listing = 0;
    uint32_t base = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-o") && i + 1 < argc)
            out = argv[++i];
        else if (!strcmp(a, "-l") || !strcmp(a, "--listing"))
            listing = 1;
        else if (!strcmp(a, "--base") && i + 1 < argc)
            base = parse_u32(argv[++i]);
        else if (a[0] == '-' && a[1])
            die("unknown option for asm: %s", a);
        else if (path)
            die("asm takes one file, got another: %s", a);
        else
            path = a;
    }
    if (!path) die("%s", "asm: missing FILE");
    if (!out && !listing) die("%s", "asm: give -o OUT and/or -l");

    size_t len;
    uint8_t *src = read_file(path, &len);
    rv_image img;
    assemble(path, (const char *)src, len, base, &img);

    if (out) {
        FILE *f = fopen(out, "wb");
        if (!f || fwrite(img.bytes, 1, img.size, f) != img.size || fclose(f) != 0)
            die("cannot write %s", out);
    }
    if (listing) {
        symtab syms = {0};
        symtab_from_image(&syms, &img);
        char text[96];
        for (uint32_t off = 0; off + 4 <= img.text_size; off += 4) {
            uint32_t addr = img.base + off;
            uint32_t w = (uint32_t)img.bytes[off] | (uint32_t)img.bytes[off + 1] << 8 |
                         (uint32_t)img.bytes[off + 2] << 16 | (uint32_t)img.bytes[off + 3] << 24;
            const char *at = symtab_at(&syms, addr);
            if (at) printf("%s:\n", at);
            rv_disasm(w, addr, RV_DIS_ALIASES, symtab_at, &syms, text, sizeof text);
            printf("  %08x  %08x  %-40s", addr, w, text);
            if (img.line_of_word[off / 4]) printf("  # line %u", img.line_of_word[off / 4]);
            putchar('\n');
        }
        printf("text %u bytes at %08x, data %u bytes at %08x, bss %u bytes at %08x, entry %08x\n",
               img.text_size, img.base,
               img.size > img.data_addr - img.base ? img.size - (img.data_addr - img.base) : 0,
               img.data_addr, img.bss_size, img.bss_addr, img.entry);
        symtab_free(&syms);
    }
    rv_image_free(&img);
    free(src);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* dis                                                                      */
/* ------------------------------------------------------------------------ */

static void dis_range(const uint8_t *p, uint32_t n, uint32_t addr, int flags, symtab *syms) {
    char text[96];
    for (uint32_t off = 0; off + 4 <= n; off += 4) {
        uint32_t w = (uint32_t)p[off] | (uint32_t)p[off + 1] << 8 | (uint32_t)p[off + 2] << 16 |
                     (uint32_t)p[off + 3] << 24;
        const char *at = symtab_at(syms, addr + off);
        if (at) printf("\n%08x <%s>:\n", addr + off, at);
        rv_disasm(w, addr + off, flags, symtab_at, syms, text, sizeof text);
        printf("%8x: %08x  %s\n", addr + off, w, text);
    }
}

static int cmd_dis(int argc, char **argv) {
    const char *path = NULL;
    int flags = RV_DIS_ALIASES, raw = 0;
    uint32_t raw_addr = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--no-aliases"))
            flags &= ~RV_DIS_ALIASES;
        else if (!strcmp(a, "--raw") && i + 1 < argc)
            raw = 1, raw_addr = parse_u32(argv[++i]);
        else if (a[0] == '-' && a[1])
            die("unknown option for dis: %s", a);
        else if (path)
            die("dis takes one file, got another: %s", a);
        else
            path = a;
    }
    if (!path) die("%s", "dis: missing FILE");
    size_t len;
    uint8_t *d = read_file(path, &len);
    symtab syms = {0};

    if (raw) {
        dis_range(d, (uint32_t)len, raw_addr, flags, &syms);
    } else if (is_elf(d, len)) {
        rv_elf_info info;
        const char *err;
        if (rv_elf_probe(d, len, &info, &err) < 0) die(err, "");
        rv_elf_symbols(d, len, symtab_add, &syms);
        uint32_t phoff =
            (uint32_t)d[28] | (uint32_t)d[29] << 8 | (uint32_t)d[30] << 16 | (uint32_t)d[31] << 24;
        uint32_t phentsize = (uint32_t)d[42] | (uint32_t)d[43] << 8;
        uint32_t phnum = (uint32_t)d[44] | (uint32_t)d[45] << 8;
        for (uint32_t i = 0; i < phnum; i++) {
            const uint8_t *ph = d + phoff + (size_t)i * phentsize;
            uint32_t type = (uint32_t)ph[0] | (uint32_t)ph[1] << 8 | (uint32_t)ph[2] << 16 |
                            (uint32_t)ph[3] << 24; /* same test as rv_elf_probe */
            uint32_t off = (uint32_t)ph[4] | (uint32_t)ph[5] << 8 | (uint32_t)ph[6] << 16 |
                           (uint32_t)ph[7] << 24;
            uint32_t vaddr = (uint32_t)ph[8] | (uint32_t)ph[9] << 8 | (uint32_t)ph[10] << 16 |
                             (uint32_t)ph[11] << 24;
            uint32_t filesz = (uint32_t)ph[16] | (uint32_t)ph[17] << 8 | (uint32_t)ph[18] << 16 |
                              (uint32_t)ph[19] << 24;
            uint32_t pflags = ph[24];
            if (type == 1 && (pflags & 1)) dis_range(d + off, filesz, vaddr, flags, &syms);
        }
    } else {
        rv_image img;
        assemble(path, (const char *)d, len, 0, &img);
        symtab_from_image(&syms, &img);
        dis_range(img.bytes, img.text_size, img.base, flags, &syms);
        rv_image_free(&img);
    }
    symtab_free(&syms);
    free(d);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage(stderr);
        return 2;
    }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "run")) return cmd_run(argc - 2, argv + 2);
    if (!strcmp(cmd, "asm")) return cmd_asm(argc - 2, argv + 2);
    if (!strcmp(cmd, "dis")) return cmd_dis(argc - 2, argv + 2);
    if (!strcmp(cmd, "--version") || !strcmp(cmd, "-V")) {
        printf("incir %s\n", INCIR_VERSION);
        return 0;
    }
    if (!strcmp(cmd, "--help") || !strcmp(cmd, "-h")) {
        usage(stdout);
        return 0;
    }
    /* `incir FILE` is short for `incir run FILE`. */
    if (cmd[0] != '-') return cmd_run(argc - 1, argv + 1);
    usage(stderr);
    return 2;
}
