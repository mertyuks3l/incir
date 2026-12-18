/* incir - a RISC-V RV32IM emulator, assembler and disassembler.
 *
 * The core (cpu.c, asm.c, disasm.c, elf.c) uses no operating system services:
 * only memcpy/memset/strlen-style helpers and malloc/realloc/free. That is
 * what lets the same files run natively and, compiled to WebAssembly, in a
 * browser.
 */
#ifndef INCIR_H
#define INCIR_H

#include <stddef.h>
#include <stdint.h>

#define INCIR_VERSION "0.1.0"

/* ------------------------------------------------------------------------ */
/* CPU                                                                      */
/* ------------------------------------------------------------------------ */

/* Why rv_run()/rv_step() returned. */
enum rv_stop {
    RV_RUNNING = 0, /* step limit reached, still runnable */
    RV_EXITED,      /* exit syscall, or a value written to tohost */
    RV_BREAK,       /* ebreak with no trap handler installed */
    RV_FAULT,       /* exception with no trap handler installed */
    RV_WFI,         /* wfi: nothing can wake a hart with no interrupts */
};

/* Exception causes (mcause), from the privileged spec. */
enum rv_cause {
    RV_CAUSE_FETCH_MISALIGNED = 0,
    RV_CAUSE_FETCH_FAULT = 1,
    RV_CAUSE_ILLEGAL = 2,
    RV_CAUSE_BREAKPOINT = 3,
    RV_CAUSE_LOAD_MISALIGNED = 4,
    RV_CAUSE_LOAD_FAULT = 5,
    RV_CAUSE_STORE_MISALIGNED = 6,
    RV_CAUSE_STORE_FAULT = 7,
    RV_CAUSE_ECALL_U = 8,
    RV_CAUSE_ECALL_M = 11,
};

enum rv_priv { RV_PRIV_U = 0, RV_PRIV_M = 3 };

typedef struct rv_cpu rv_cpu;

/* Host side of the syscalls a program makes when it has no trap handler.
 * Both may be NULL. They return bytes written/read, or a negative errno. */
typedef struct rv_host {
    void *ctx;
    int32_t (*write)(void *ctx, int fd, const uint8_t *buf, uint32_t len);
    int32_t (*read)(void *ctx, int fd, uint8_t *buf, uint32_t len);
} rv_host;

struct rv_cpu {
    uint32_t x[32];
    uint32_t pc;
    int priv;

    /* RAM is one flat block at [ram_base, ram_base + ram_size). */
    uint8_t *ram;
    uint32_t ram_base;
    uint32_t ram_size;

    /* Machine-mode CSRs. */
    uint32_t mstatus, mtvec, mepc, mcause, mtval, mscratch, mie, mcounteren;
    uint64_t cycle, instret;

    /* If non-zero, a store of a non-zero word here ends the run, the way the
     * riscv-tests suites report a result: 1 = pass, (n << 1) | 1 = test n
     * failed. */
    uint32_t tohost;

    rv_host host;

    /* Result of the last stop. */
    enum rv_stop stop;
    int32_t exit_code;
    uint32_t fault_cause, fault_pc, fault_tval;

    /* Last memory write, for front ends that highlight it. */
    uint32_t last_store_addr, last_store_len;
};

/* Set up a hart with `ram_size` bytes of zeroed RAM at `ram_base`.
 * Returns 0, or -1 if the allocation failed. */
int rv_init(rv_cpu *cpu, uint32_t ram_base, uint32_t ram_size);
void rv_free(rv_cpu *cpu);

/* Reset registers and CSRs (RAM is left alone), start at `pc` in M-mode. */
void rv_reset(rv_cpu *cpu, uint32_t pc);

/* Execute one instruction. Returns RV_RUNNING, or why the hart stopped. */
enum rv_stop rv_step(rv_cpu *cpu);

/* Execute up to `max_steps` instructions. */
enum rv_stop rv_run(rv_cpu *cpu, uint64_t max_steps);

/* Copy bytes in or out of guest memory. Return 0, or -1 if any byte is
 * outside RAM. */
int rv_mem_write(rv_cpu *cpu, uint32_t addr, const void *src, uint32_t len);
int rv_mem_read(const rv_cpu *cpu, uint32_t addr, void *dst, uint32_t len);

/* Read a CSR the way csrr would in M-mode. Returns 0, or -1 if the CSR
 * does not exist. */
int rv_csr_peek(const rv_cpu *cpu, uint32_t csr, uint32_t *out);

const char *rv_cause_name(uint32_t cause);

/* ABI register names: "zero", "ra", "sp", ... */
extern const char *const rv_reg_names[32];

/* ------------------------------------------------------------------------ */
/* Disassembler                                                             */
/* ------------------------------------------------------------------------ */

/* Look up a symbol name for an address, for branch and jump targets. */
typedef const char *(*rv_symbolizer)(void *ctx, uint32_t addr);

enum {
    RV_DIS_ALIASES = 1, /* print nop, li, mv, ret, j, beqz ... like objdump */
};

/* Disassemble one instruction at `pc` into `out` (always NUL-terminated).
 * Returns 1 if the word is a valid RV32IM/Zicsr instruction, 0 if not
 * (then `out` holds "unknown"). */
int rv_disasm(uint32_t insn, uint32_t pc, int flags, rv_symbolizer sym, void *sym_ctx, char *out,
              size_t outsz);

/* ------------------------------------------------------------------------ */
/* Assembler                                                                */
/* ------------------------------------------------------------------------ */

typedef struct rv_symbol {
    char *name;
    uint32_t value;
    int global;
} rv_symbol;

typedef struct rv_image {
    /* One contiguous blob: text at `base`, then data, then zeroed bss. */
    uint32_t base;
    uint8_t *bytes;
    uint32_t size; /* text + data (what to load) */
    uint32_t bss_size;
    uint32_t text_size, data_addr, bss_addr;
    uint32_t entry;

    rv_symbol *syms;
    uint32_t nsyms;

    /* Source line of every 4-byte word of text, 0 for none. */
    uint32_t *line_of_word;

    /* Diagnostics, one per line: "line 12: unknown instruction 'ad'". */
    char *errors;
    uint32_t nerrors;
} rv_image;

/* Assemble `src` (len bytes, not necessarily NUL-terminated) for an image
 * that starts at `base`. Returns 0, or -1 if there were errors (they are in
 * img->errors). Always call rv_image_free(). */
int rv_assemble(const char *src, size_t len, uint32_t base, rv_image *img);
void rv_image_free(rv_image *img);

/* Find a symbol by name (returns -1 if absent) or by address (NULL). */
int rv_image_lookup(const rv_image *img, const char *name, uint32_t *value);
const char *rv_image_symbol_at(const rv_image *img, uint32_t addr);

/* ------------------------------------------------------------------------ */
/* ELF loading                                                              */
/* ------------------------------------------------------------------------ */

typedef struct rv_elf_info {
    uint32_t entry;
    uint32_t lo, hi; /* address range covered by PT_LOAD segments */
    uint32_t tohost; /* address of the `tohost` symbol, or 0 */
} rv_elf_info;

/* Check a 32-bit little-endian RISC-V executable and find its extent.
 * Returns 0, or -1 with a message in `err`. */
int rv_elf_probe(const uint8_t *data, size_t len, rv_elf_info *info, const char **err);

/* Copy its PT_LOAD segments into guest memory (zero-filling bss). */
int rv_elf_load(rv_cpu *cpu, const uint8_t *data, size_t len, const char **err);

/* Iterate over the ELF symbol table (functions and objects with a name).
 * Calls fn for each; returns the number of symbols, or -1. */
int rv_elf_symbols(const uint8_t *data, size_t len,
                   void (*fn)(void *ctx, const char *name, uint32_t value), void *ctx);

#endif
