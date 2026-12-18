/* Unit tests for the emulator, assembler and disassembler. */
#include "incir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        checks++;                                                                                  \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);               \
        }                                                                                          \
    } while (0)

#define CHECK_EQ(a, b)                                                                             \
    do {                                                                                           \
        unsigned long long va_ = (unsigned long long)(a), vb_ = (unsigned long long)(b);           \
        checks++;                                                                                  \
        if (va_ != vb_) {                                                                          \
            failures++;                                                                            \
            fprintf(stderr, "%s:%d: %s == %s failed: 0x%llx != 0x%llx\n", __FILE__, __LINE__, #a,  \
                    #b, va_, vb_);                                                                 \
        }                                                                                          \
    } while (0)

#define CHECK_STR(a, b)                                                                            \
    do {                                                                                           \
        const char *sa_ = (a), *sb_ = (b);                                                         \
        checks++;                                                                                  \
        if (strcmp(sa_, sb_) != 0) {                                                               \
            failures++;                                                                            \
            fprintf(stderr, "%s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, sa_, sb_);            \
        }                                                                                          \
    } while (0)

/* ------------------------------------------------------------------------ */
/* Helpers                                                                  */
/* ------------------------------------------------------------------------ */

typedef struct {
    char out[4096];
    size_t len;
} capture;

static int32_t cap_write(void *ctx, int fd, const uint8_t *buf, uint32_t len) {
    capture *c = ctx;
    (void)fd;
    if (c->len + len < sizeof c->out) {
        memcpy(c->out + c->len, buf, len);
        c->len += len;
        c->out[c->len] = 0;
    }
    return (int32_t)len;
}

typedef struct {
    rv_cpu cpu;
    rv_image img;
    capture cap;
    enum rv_stop stop;
} run_t;

/* Assemble `src`, run it for at most a million steps. */
static void run(run_t *r, const char *src) {
    memset(r, 0, sizeof *r);
    if (rv_assemble(src, strlen(src), 0, &r->img) < 0) {
        fprintf(stderr, "assembly failed:\n%s\n--- source:\n%s\n", r->img.errors, src);
        failures++;
        exit(1);
    }
    if (rv_init(&r->cpu, 0, 1 << 16) < 0) abort();
    rv_mem_write(&r->cpu, 0, r->img.bytes, r->img.size);
    rv_reset(&r->cpu, r->img.entry);
    r->cpu.x[2] = 1 << 16;
    r->cpu.host = (rv_host){&r->cap, cap_write, NULL};
    r->stop = rv_run(&r->cpu, 1000000);
}

static void done(run_t *r) {
    rv_free(&r->cpu);
    rv_image_free(&r->img);
}

/* Run and return a0 at exit. */
static uint32_t eval_a0(const char *body) {
    char src[2048];
    snprintf(src, sizeof src, "%s\n .text\n li a7, 93\n ecall\n", body);
    run_t r;
    run(&r, src);
    CHECK_EQ(r.stop, RV_EXITED);
    if (r.stop != RV_EXITED)
        fprintf(stderr, "  stopped with cause %u at %08x running:\n%s\n", r.cpu.fault_cause,
                r.cpu.fault_pc, src);
    uint32_t v = r.cpu.x[10];
    done(&r);
    return v;
}

/* Assemble one line and return the first word, or 0xFFFFFFFF on error. */
static uint32_t enc(const char *line) {
    rv_image img;
    uint32_t w = 0xFFFFFFFFu;
    if (rv_assemble(line, strlen(line), 0, &img) == 0 && img.size >= 4)
        w = (uint32_t)img.bytes[0] | (uint32_t)img.bytes[1] << 8 | (uint32_t)img.bytes[2] << 16 |
            (uint32_t)img.bytes[3] << 24;
    rv_image_free(&img);
    return w;
}

/* Assembly errors for `src` (empty string if none). Caller frees. */
static char *asm_errors(const char *src) {
    rv_image img;
    rv_assemble(src, strlen(src), 0, &img);
    char *e = strdup(img.errors ? img.errors : "");
    rv_image_free(&img);
    return e;
}

static const char *dis(uint32_t w, uint32_t pc, int flags) {
    static char buf[96];
    rv_disasm(w, pc, flags, NULL, NULL, buf, sizeof buf);
    /* collapse the padding after the mnemonic to one space */
    char *s = buf, *d = buf;
    int sp = 0;
    for (; *s; s++) {
        if (*s == ' ') {
            if (!sp) *d++ = ' ';
            sp = 1;
        } else {
            *d++ = *s;
            sp = 0;
        }
    }
    *d = 0;
    return buf;
}

/* ------------------------------------------------------------------------ */
/* CPU                                                                      */
/* ------------------------------------------------------------------------ */

static void test_arithmetic(void) {
    CHECK_EQ(eval_a0("li a0, 7\n li a1, -3\n add a0, a0, a1"), 4);
    CHECK_EQ(eval_a0("li a0, 0x7fffffff\n addi a0, a0, 1"), 0x80000000u);
    CHECK_EQ(eval_a0("li a0, -1\n srli a0, a0, 28"), 0xF);
    CHECK_EQ(eval_a0("li a0, -16\n srai a0, a0, 2"), (uint32_t)-4);
    CHECK_EQ(eval_a0("li a0, 1\n li a1, 33\n sll a0, a0, a1"), 2); /* shift uses low 5 bits */
    CHECK_EQ(eval_a0("li a0, -1\n li a1, 1\n slt a0, a0, a1"), 1);
    CHECK_EQ(eval_a0("li a0, -1\n li a1, 1\n sltu a0, a0, a1"), 0);
    CHECK_EQ(eval_a0("li a0, 5\n sltiu a0, a0, -1"), 1); /* imm sign-extends, then unsigned */
    CHECK_EQ(eval_a0("lui a0, 0xfffff\n srai a0, a0, 12"), (uint32_t)-1);
    CHECK_EQ(eval_a0("1: auipc a0, 0\n la a1, 1b\n sub a0, a0, a1"), 0);
    /* x0 stays zero */
    CHECK_EQ(eval_a0("addi zero, zero, 5\n mv a0, zero"), 0);
}

static void test_m_extension(void) {
    CHECK_EQ(eval_a0("li a0, -7\n li a1, 3\n mul a0, a0, a1"), (uint32_t)-21);
    CHECK_EQ(eval_a0("li a0, -1\n li a1, -1\n mulh a0, a0, a1"), 0);
    CHECK_EQ(eval_a0("li a0, -1\n li a1, -1\n mulhu a0, a0, a1"), 0xFFFFFFFEu);
    CHECK_EQ(eval_a0("li a0, -1\n li a1, -1\n mulhsu a0, a0, a1"), 0xFFFFFFFFu);
    CHECK_EQ(eval_a0("li a0, 0x80000000\n li a1, 2\n mulh a0, a0, a1"), 0xFFFFFFFFu);
    CHECK_EQ(eval_a0("li a0, -7\n li a1, 2\n div a0, a0, a1"), (uint32_t)-3);
    CHECK_EQ(eval_a0("li a0, -7\n li a1, 2\n rem a0, a0, a1"), (uint32_t)-1);
    /* division by zero and overflow never trap */
    CHECK_EQ(eval_a0("li a0, 5\n div a0, a0, zero"), 0xFFFFFFFFu);
    CHECK_EQ(eval_a0("li a0, 5\n divu a0, a0, zero"), 0xFFFFFFFFu);
    CHECK_EQ(eval_a0("li a0, 5\n rem a0, a0, zero"), 5);
    CHECK_EQ(eval_a0("li a0, 5\n remu a0, a0, zero"), 5);
    CHECK_EQ(eval_a0("li a0, 0x80000000\n li a1, -1\n div a0, a0, a1"), 0x80000000u);
    CHECK_EQ(eval_a0("li a0, 0x80000000\n li a1, -1\n rem a0, a0, a1"), 0);
}

static void test_memory(void) {
    const char *data = "  .data\nv: .word 0x80ff7f01\n  .text\n la t0, v\n";
    char src[512];
    snprintf(src, sizeof src, "%s lb a0, 1(t0)", data);
    CHECK_EQ(eval_a0(src), 0x7F);
    snprintf(src, sizeof src, "%s lb a0, 2(t0)", data);
    CHECK_EQ(eval_a0(src), 0xFFFFFFFFu);
    snprintf(src, sizeof src, "%s lbu a0, 2(t0)", data);
    CHECK_EQ(eval_a0(src), 0xFF);
    snprintf(src, sizeof src, "%s lh a0, 2(t0)", data);
    CHECK_EQ(eval_a0(src), 0xFFFF80FFu);
    snprintf(src, sizeof src, "%s lhu a0, 2(t0)", data);
    CHECK_EQ(eval_a0(src), 0x80FF);
    /* misaligned access is supported */
    snprintf(src, sizeof src, "%s lw a0, 1(t0)", data);
    CHECK_EQ(eval_a0(src), 0x0080FF7Fu);
    snprintf(src, sizeof src, "%s li a1, 0x12345678\n sw a1, 1(t0)\n lw a0, 0(t0)", data);
    CHECK_EQ(eval_a0(src), 0x34567801u);
    snprintf(src, sizeof src, "%s li a1, -1\n sh a1, 0(t0)\n lw a0, 0(t0)", data);
    CHECK_EQ(eval_a0(src), 0x80FFFFFFu);
    /* the symbol forms of loads and stores */
    CHECK_EQ(eval_a0("  .data\nv: .word 41\n  .text\n lw a0, v\n addi a0, a0, 1\n sw a0, v, t0\n "
                     "lw a0, v"),
             42);
}

static void test_control_flow(void) {
    CHECK_EQ(eval_a0("li a0, 0\n li t0, 10\n1: add a0, a0, t0\n addi t0, t0, -1\n bnez t0, 1b"),
             55);
    CHECK_EQ(eval_a0("li a0, 1\n j 2f\n li a0, 2\n2: nop"), 1);
    CHECK_EQ(eval_a0("li a0, 3\n call f\n j 9f\nf: addi a0, a0, 4\n ret\n9: nop"), 7);
    CHECK_EQ(eval_a0("li a0, 1\n li a1, 2\n bgt a1, a0, 1f\n li a0, 9\n1: nop"), 1);
    CHECK_EQ(eval_a0("li a0, -1\n li a1, 1\n bleu a1, a0, 1f\n li a0, 9\n1: nop"), (uint32_t)-1);
    CHECK_EQ(eval_a0("la t0, f\n jalr t0\n j 9f\nf: li a0, 5\n ret\n9: nop"), 5);
}

static void test_syscalls(void) {
    run_t r;
    run(&r, "  .data\nmsg: .ascii \"hi\\n\"\n  .text\n li a0, 1\n la a1, msg\n li a2, 3\n li a7, "
            "64\n ecall\n mv s0, a0\n li a0, 7\n li a7, 93\n ecall\n");
    CHECK_EQ(r.stop, RV_EXITED);
    CHECK_EQ(r.cpu.exit_code, 7);
    CHECK_STR(r.cap.out, "hi\n");
    CHECK_EQ(r.cpu.x[8], 3); /* write returned the byte count */
    done(&r);

    /* buffer outside RAM: -EFAULT */
    CHECK_EQ(eval_a0("li a0, 1\n li a1, 0x7fff0000\n li a2, 4\n li a7, 64\n ecall"), (uint32_t)-14);
    /* unknown syscall: -ENOSYS */
    CHECK_EQ(eval_a0("li a7, 999\n ecall"), (uint32_t)-38);
}

static void test_faults(void) {
    run_t r;
    run(&r, "nop\n li t0, 0x40000000\n lw a0, 0(t0)\n");
    CHECK_EQ(r.stop, RV_FAULT);
    CHECK_EQ(r.cpu.fault_cause, RV_CAUSE_LOAD_FAULT);
    CHECK_EQ(r.cpu.fault_pc, 8);
    CHECK_EQ(r.cpu.fault_tval, 0x40000000u);
    done(&r);

    run(&r, "nop\n .word 0xffffffff\n");
    CHECK_EQ(r.stop, RV_FAULT);
    CHECK_EQ(r.cpu.fault_cause, RV_CAUSE_ILLEGAL);
    CHECK_EQ(r.cpu.fault_tval, 0xFFFFFFFFu);
    done(&r);

    /* jumping to a misaligned address faults at the jump, rd unchanged */
    run(&r, "li t0, 6\n li ra, 99\n jalr ra, 0(t0)\n");
    CHECK_EQ(r.stop, RV_FAULT);
    CHECK_EQ(r.cpu.fault_cause, RV_CAUSE_FETCH_MISALIGNED);
    CHECK_EQ(r.cpu.fault_pc, 8);
    CHECK_EQ(r.cpu.x[1], 99);
    done(&r);

    /* running off the end of RAM */
    run(&r, "li t0, 0x10000\n jr t0\n");
    CHECK_EQ(r.stop, RV_FAULT);
    CHECK_EQ(r.cpu.fault_cause, RV_CAUSE_FETCH_FAULT);
    done(&r);

    /* ebreak stops and can be resumed */
    run(&r, "li a0, 1\n ebreak\n li a0, 2\n li a7, 93\n ecall\n");
    CHECK_EQ(r.stop, RV_BREAK);
    CHECK_EQ(r.cpu.fault_pc, 4);
    CHECK_EQ(r.cpu.x[10], 1);
    CHECK_EQ(rv_run(&r.cpu, 100), RV_EXITED);
    CHECK_EQ(r.cpu.exit_code, 2);
    done(&r);
}

/* A trap handler in M-mode, a user-mode program that calls into it. */
static void test_traps_and_privilege(void) {
    run_t r;
    run(&r, "_start:\n"
            "  la t0, handler\n  csrw mtvec, t0\n"
            "  la t0, user\n  csrw mepc, t0\n"
            "  li t0, 0x1800\n  csrc mstatus, t0\n" /* MPP = U */
            "  mret\n"
            "user:\n"
            "  li a0, 20\n  ecall\n" /* -> handler doubles a0 */
            "  csrr a1, mstatus\n"   /* illegal in U-mode */
            "  li a7, 1\n  ecall\n"  /* ask to exit */
            "handler:\n"
            "  csrr t0, mcause\n"
            "  li t1, 8\n  beq t0, t1, 1f\n"
            "  li t1, 2\n  beq t0, t1, 2f\n"
            "  j fail\n"
            "1: li t1, 1\n  beq a7, t1, out\n"
            "  slli a0, a0, 1\n  j skip\n"
            "2: li s1, 1\n" /* saw the illegal instruction */
            "skip: csrr t0, mepc\n  addi t0, t0, 4\n  csrw mepc, t0\n  mret\n"
            "out: csrw mtvec, zero\n  li a7, 93\n  ecall\n"
            "fail: csrw mtvec, zero\n  li a0, -1\n  li a7, 93\n  ecall\n");
    CHECK_EQ(r.stop, RV_EXITED);
    CHECK_EQ(r.cpu.exit_code, 40);
    CHECK_EQ(r.cpu.x[9], 1);
    CHECK_EQ(r.cpu.priv, RV_PRIV_M);
    done(&r);

    /* counters */
    CHECK_EQ(eval_a0("nop\n nop\n rdinstret a0"), 2);
    CHECK_EQ(eval_a0("csrr a0, misa"), 0x40101100u);
    CHECK_EQ(eval_a0("csrr a0, mhartid"), 0);
}

static void test_tohost(void) {
    const char *src = "  .data\n  .word 0\ntohost: .word 0\n  .text\n"
                      "  li t0, 7\n  la t1, tohost\n  sw t0, 0(t1)\n1: j 1b\n";
    run_t r;
    run(&r, src); /* no tohost address set: the store is ordinary, then it spins */
    CHECK_EQ(r.stop, RV_RUNNING);
    uint32_t th = 0;
    CHECK(rv_image_lookup(&r.img, "tohost", &th) == 0);
    rv_reset(&r.cpu, r.img.entry);
    r.cpu.tohost = th;
    CHECK_EQ(rv_run(&r.cpu, 100), RV_EXITED);
    CHECK_EQ(r.cpu.exit_code, 3); /* (3 << 1) | 1: riscv-tests' "test 3 failed" */
    done(&r);
}

/* ------------------------------------------------------------------------ */
/* Assembler                                                                */
/* ------------------------------------------------------------------------ */

static void test_encodings(void) {
    CHECK_EQ(enc("addi a0, zero, 5"), 0x00500513u);
    CHECK_EQ(enc("addi x10, x0, -5"), 0xFFB00513u);
    CHECK_EQ(enc("lui a0, 0x12345"), 0x12345537u);
    CHECK_EQ(enc("sb a0, 3(a1)"), 0x00A581A3u);
    CHECK_EQ(enc("lw a0, -8(sp)"), 0xFF812503u);
    CHECK_EQ(enc("srai a0, a0, 3"), 0x40355513u);
    CHECK_EQ(enc("sub a0, a1, a2"), 0x40C58533u);
    CHECK_EQ(enc("mulhsu a0, a1, a2"), 0x02C5A533u);
    CHECK_EQ(enc("csrrw a0, mstatus, a1"), 0x30059573u);
    CHECK_EQ(enc("csrrwi a0, 0x7c0, 5"), 0x7C02D573u);
    CHECK_EQ(enc("fence"), 0x0FF0000Fu);
    CHECK_EQ(enc("fence r, w"), 0x0210000Fu);
    CHECK_EQ(enc("ecall"), 0x00000073u);
    CHECK_EQ(enc("mret"), 0x30200073u);
    CHECK_EQ(enc("ret"), 0x00008067u);
    CHECK_EQ(enc("jalr ra, -4(a1)"), 0xFFC580E7u);
    CHECK_EQ(enc("jalr a1"), 0x000580E7u);
    CHECK_EQ(enc("mv s0, fp"), 0x00040413u);
    CHECK_EQ(enc("li a0, 'A'"), 0x04100513u);
    CHECK_EQ(enc("li a0, 0x10 + 2 * 3"), 0x01600513u);
    CHECK_EQ(enc("li a0, (1 << 4) | 1"), 0x01100513u);
    CHECK_EQ(enc("x = 40\n addi a0, zero, x + 2"), 0x02A00513u);
    CHECK_EQ(enc(".equ N, 3\n slli a0, a0, N"), 0x00351513u);
    CHECK_EQ(enc("addi a0, a0, %lo(0x12345678)"), 0x67850513u);
    CHECK_EQ(enc("lui a0, %hi(0x12345fff)"), 0x12346537u);
    CHECK_EQ(enc("ADDI A0, ZERO, 1"), 0x00100513u); /* case-insensitive */
    CHECK_EQ(enc("addi a0, zero, 1 # comment"), 0x00100513u);
    CHECK_EQ(enc("addi a0, zero, 1 // comment"), 0x00100513u);
}

static void test_li_sizes(void) {
    rv_image img;
    struct {
        const char *src;
        uint32_t size;
    } cases[] = {
        {"li a0, 2047", 4},       {"li a0, -2048", 4},         {"li a0, 2048", 8},
        {"li a0, 0x12345000", 4}, {"li a0, 0x12345678", 8},    {"li a0, -1", 4},
        {"li a0, 0xffffffff", 4}, {"li a0, later\nlater:", 8}, /* forward: not known in pass 1 */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        CHECK(rv_assemble(cases[i].src, strlen(cases[i].src), 0, &img) == 0);
        if (img.text_size != cases[i].size)
            fprintf(stderr, "li size for '%s': %u\n", cases[i].src, img.text_size);
        CHECK_EQ(img.text_size, cases[i].size);
        rv_image_free(&img);
    }
    /* a value that is only known after pass 1 keeps two instructions */
    CHECK_EQ(eval_a0("li a0, d\n la a1, d\n sub a0, a0, a1\n .data\nd: .word 0"), 0);
    CHECK_EQ(eval_a0("li a0, 0x12345678"), 0x12345678u);
    CHECK_EQ(eval_a0("li a0, 0xfffff800"), 0xFFFFF800u);
    CHECK_EQ(eval_a0("li a0, 0x7ffff800"), 0x7FFFF800u);
}

static void test_layout(void) {
    rv_image img;
    const char *src = "  .text\n  nop\n  .data\na: .byte 1\n  .align 2\nb: .word 2\n"
                      "  .bss\nc: .zero 8\n  .text\n  nop\n  .rodata\ns: .asciz \"x\\ty\"\n";
    CHECK(rv_assemble(src, strlen(src), 0x1000, &img) == 0);
    uint32_t va, vb, vc, vs;
    CHECK(rv_image_lookup(&img, "a", &va) == 0);
    CHECK(rv_image_lookup(&img, "b", &vb) == 0);
    CHECK(rv_image_lookup(&img, "c", &vc) == 0);
    CHECK(rv_image_lookup(&img, "s", &vs) == 0);
    CHECK_EQ(img.text_size, 8);
    CHECK_EQ(va, 0x1010); /* data is 16-byte aligned after text */
    CHECK_EQ(vb, 0x1014);
    CHECK_EQ(vs, 0x1018); /* .rodata goes with .data */
    CHECK_EQ(img.bytes[vs - 0x1000 + 1], '\t');
    CHECK_EQ(vc, img.bss_addr);
    CHECK_EQ(img.bss_size, 8);
    CHECK_EQ(img.entry, 0x1000);
    CHECK_STR(rv_image_symbol_at(&img, vb), "b");
    rv_image_free(&img);

    /* compiler-style source: no _start, but a main */
    run_t r;
    run(&r, "  .text\n  .globl main\n  .p2align 2\n  .type main,@function\nmain:\n"
            "  .cfi_startproc\n  li a0, 42\n  ret\n.Lfunc_end0:\n  .size main, .Lfunc_end0-main\n"
            "  .cfi_endproc\n  .section \".note.GNU-stack\",\"\",@progbits\n");
    CHECK_EQ(r.stop, RV_EXITED);
    CHECK_EQ(r.cpu.exit_code, 42);
    done(&r);

    /* %pcrel_hi / %pcrel_lo pairs, as compilers emit them */
    CHECK_EQ(eval_a0(".Lpc: auipc a0, %pcrel_hi(v)\n lw a0, %pcrel_lo(.Lpc)(a0)\n .data\nv: .word "
                     "1234"),
             1234);
    CHECK_EQ(eval_a0("lui a0, %hi(v)\n lw a0, %lo(v)(a0)\n .data\nv: .word 77"), 77);
}

static void test_errors(void) {
    struct {
        const char *src, *expect;
    } cases[] = {
        {"nop\n add a0, a1", "line 2: too few operands for 'add'\n"},
        {"ad a0, a1, a2", "line 1: unknown instruction 'ad'\n"},
        {"addi a0, a1, 2048", "line 1: immediate out of range -2048..2047 '2048'\n"},
        {"j nowhere", "line 1: undefined symbol 'nowhere'\n"},
        {"x:\nx:", "line 2: label defined twice 'x'\n"},
        {"add a0, a1, q9", "line 1: expected a register, got 'q9'\n"},
        {"slli a0, a0, 32", "line 1: shift amount out of range 0..31 '32'\n"},
        {"beq a0, a1, far\n .zero 8192\nfar:",
         "line 1: branch target out of range (+-4 KiB) 'far'\n"},
        {".bogus 1", "line 1: unknown directive '.bogus'\n"},
        {"j 1f", "line 1: no following local label for this 'f' reference\n"},
        {".bss\n .word 1", "line 2: only zeros may go in .bss\n"},
        {"li a0, 0x100000000", "line 1: constant does not fit in 32 bits '0x100000000'\n"},
        {"a = b\nb = a\n li t0, a", "line 3: symbol defined in terms of itself 'a'\n"},
        {".byte 256", "line 1: value does not fit '256'\n"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char *e = asm_errors(cases[i].src);
        CHECK_STR(e, cases[i].expect);
        free(e);
    }
    /* several errors are all reported */
    char *e = asm_errors("foo\nbar\n");
    CHECK_STR(e, "line 1: unknown instruction 'foo'\nline 2: unknown instruction 'bar'\n");
    free(e);
}

/* ------------------------------------------------------------------------ */
/* Disassembler                                                             */
/* ------------------------------------------------------------------------ */

static void test_disasm(void) {
    int A = RV_DIS_ALIASES;
    CHECK_STR(dis(0x00500513, 0, 0), "addi a0, zero, 5");
    CHECK_STR(dis(0x00500513, 0, A), "li a0, 5");
    CHECK_STR(dis(0x00000013, 0, A), "nop");
    CHECK_STR(dis(0x00008067, 0, A), "ret");
    CHECK_STR(dis(0x00008067, 0, 0), "jalr zero, 0(ra)");
    CHECK_STR(dis(0xFF812503, 0, 0), "lw a0, -8(sp)");
    CHECK_STR(dis(0x12345537, 0, 0), "lui a0, 0x12345");
    CHECK_STR(dis(0x00B50063, 0x100, 0), "beq a0, a1, 0x100");
    CHECK_STR(dis(0x00050463, 0x100, A), "beqz a0, 0x108");
    CHECK_STR(dis(0xFF5FF06F, 0x100, A), "j 0xf4");
    CHECK_STR(dis(0x30059573, 0, 0), "csrrw a0, mstatus, a1");
    CHECK_STR(dis(0xC0002573, 0, A), "rdcycle a0");
    CHECK_STR(dis(0x0FF0000F, 0, A), "fence");
    CHECK_STR(dis(0x0FF0000F, 0, 0), "fence iorw, iorw");
    CHECK_STR(dis(0x40C58533, 0, 0), "sub a0, a1, a2");
    CHECK_STR(dis(0x40B00533, 0, A), "neg a0, a1");
    CHECK_STR(dis(0xC0001073, 0, 0), "unimp");
    CHECK_STR(dis(0x00000000, 0, 0), "unknown");
    CHECK_STR(dis(0xFFFFFFFF, 0, 0), "unknown");
    CHECK_STR(dis(0x0000100F, 0, 0), "fence.i");

    char buf[8];
    rv_disasm(0x40C58533, 0, 0, NULL, NULL, buf, sizeof buf); /* truncates safely */
    CHECK_STR(buf, "sub    ");
}

/* Every valid word disassembles to text that assembles back to the same
 * word. */
static void test_roundtrip(void) {
    uint32_t seed = 12345, valid = 0, bad = 0;
    char text[96];
    for (int i = 0; i < 300000; i++) {
        seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
        uint32_t w = seed;
        /* bias towards real opcodes so most words decode */
        static const uint8_t ops[] = {0x37, 0x17, 0x6F, 0x67, 0x63, 0x03,
                                      0x23, 0x13, 0x33, 0x0F, 0x73};
        if (i % 4) w = (w & ~0x7Fu) | ops[(w >> 7) % sizeof ops];
        uint32_t pc = 0x10000;
        if (!rv_disasm(w, pc, 0, NULL, NULL, text, sizeof text)) continue;
        valid++;
        char src[160];
        snprintf(src, sizeof src, " .zero 0x10000\n%s\n", text);
        rv_image img;
        uint32_t got = 0xDEADBEEF;
        if (rv_assemble(src, strlen(src), 0, &img) == 0 && img.size >= 0x10004)
            got = (uint32_t)img.bytes[0x10000] | (uint32_t)img.bytes[0x10001] << 8 |
                  (uint32_t)img.bytes[0x10002] << 16 | (uint32_t)img.bytes[0x10003] << 24;
        if (got != w && bad++ < 10)
            fprintf(stderr, "roundtrip: %08x -> '%s' -> %08x %s\n", w, text, got,
                    img.errors ? img.errors : "");
        rv_image_free(&img);
    }
    CHECK_EQ(bad, 0);
    CHECK(valid > 100000);
}

int main(void) {
    test_arithmetic();
    test_m_extension();
    test_memory();
    test_control_flow();
    test_syscalls();
    test_faults();
    test_traps_and_privilege();
    test_tohost();
    test_encodings();
    test_li_sizes();
    test_layout();
    test_errors();
    test_disasm();
    test_roundtrip();
    printf("unit tests: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
