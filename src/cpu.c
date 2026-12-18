/* RV32IM + Zicsr interpreter with machine and user mode.
 *
 * Exceptions trap to mtvec the way real hardware does. A program that never
 * sets mtvec (a plain assembly program, or C linked with a minimal crt0) gets
 * a few Linux-style system calls from the emulator instead: write, read and
 * exit. That covers both the official riscv-tests, which bring their own trap
 * handler, and small programs, which don't.
 */
#include "incir.h"

#include <stdlib.h>
#include <string.h>

const char *const rv_reg_names[32] = {
    "zero", "ra", "sp", "gp", "tp",  "t0",  "t1", "t2", "s0", "s1", "a0",
    "a1",   "a2", "a3", "a4", "a5",  "a6",  "a7", "s2", "s3", "s4", "s5",
    "s6",   "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6",
};

/* mstatus bits we implement. */
#define MSTATUS_MIE (1u << 3)
#define MSTATUS_MPIE (1u << 7)
#define MSTATUS_MPP (3u << 11)
#define MIE_MASK 0x888u /* MSIE, MTIE, MEIE */

/* misa: MXL=1 (32-bit), extensions I, M and U-mode. */
#define MISA_VALUE ((1u << 30) | (1u << ('I' - 'A')) | (1u << ('M' - 'A')) | (1u << ('U' - 'A')))

/* Linux system call numbers used by the RISC-V ABI. */
enum { SYS_READ = 63, SYS_WRITE = 64, SYS_EXIT = 93, SYS_EXIT_GROUP = 94 };
#define RV_EFAULT 14
#define RV_ENOSYS 38

int rv_init(rv_cpu *cpu, uint32_t ram_base, uint32_t ram_size) {
    memset(cpu, 0, sizeof *cpu);
    if (ram_size == 0 || (uint64_t)ram_base + ram_size > 0x100000000ull) return -1;
    cpu->ram = calloc(1, ram_size);
    if (!cpu->ram) return -1;
    cpu->ram_base = ram_base;
    cpu->ram_size = ram_size;
    rv_reset(cpu, ram_base);
    return 0;
}

void rv_free(rv_cpu *cpu) {
    free(cpu->ram);
    cpu->ram = NULL;
    cpu->ram_size = 0;
}

void rv_reset(rv_cpu *cpu, uint32_t pc) {
    memset(cpu->x, 0, sizeof cpu->x);
    cpu->pc = pc;
    cpu->priv = RV_PRIV_M;
    cpu->mstatus = cpu->mtvec = cpu->mepc = cpu->mcause = cpu->mtval = 0;
    cpu->mscratch = cpu->mie = cpu->mcounteren = 0;
    cpu->cycle = cpu->instret = 0;
    cpu->stop = RV_RUNNING;
    cpu->exit_code = 0;
    cpu->fault_cause = cpu->fault_pc = cpu->fault_tval = 0;
    cpu->last_store_addr = cpu->last_store_len = 0;
}

/* Offset of [addr, addr+len) in RAM, or -1 if any of it is outside. */
static int64_t ram_offset(const rv_cpu *cpu, uint32_t addr, uint32_t len) {
    uint32_t off = addr - cpu->ram_base;
    if (off >= cpu->ram_size || len > cpu->ram_size - off) return -1;
    return off;
}

int rv_mem_write(rv_cpu *cpu, uint32_t addr, const void *src, uint32_t len) {
    if (len == 0) return 0;
    int64_t off = ram_offset(cpu, addr, len);
    if (off < 0) return -1;
    memcpy(cpu->ram + off, src, len);
    return 0;
}

int rv_mem_read(const rv_cpu *cpu, uint32_t addr, void *dst, uint32_t len) {
    if (len == 0) return 0;
    int64_t off = ram_offset(cpu, addr, len);
    if (off < 0) return -1;
    memcpy(dst, cpu->ram + off, len);
    return 0;
}

/* Little-endian loads and stores, byte by byte so the host's byte order and
 * alignment never matter. Misaligned guest accesses are allowed. */
static int load(const rv_cpu *cpu, uint32_t addr, uint32_t len, uint32_t *out) {
    int64_t off = ram_offset(cpu, addr, len);
    if (off < 0) return -1;
    const uint8_t *p = cpu->ram + off;
    uint32_t v = 0;
    for (uint32_t i = 0; i < len; i++) v |= (uint32_t)p[i] << (8 * i);
    *out = v;
    return 0;
}

static int store(rv_cpu *cpu, uint32_t addr, uint32_t len, uint32_t v) {
    int64_t off = ram_offset(cpu, addr, len);
    if (off < 0) return -1;
    uint8_t *p = cpu->ram + off;
    for (uint32_t i = 0; i < len; i++) p[i] = (uint8_t)(v >> (8 * i));
    cpu->last_store_addr = addr;
    cpu->last_store_len = len;
    return 0;
}

const char *rv_cause_name(uint32_t cause) {
    switch (cause) {
    case RV_CAUSE_FETCH_MISALIGNED: return "instruction address misaligned";
    case RV_CAUSE_FETCH_FAULT: return "instruction access fault";
    case RV_CAUSE_ILLEGAL: return "illegal instruction";
    case RV_CAUSE_BREAKPOINT: return "breakpoint";
    case RV_CAUSE_LOAD_MISALIGNED: return "load address misaligned";
    case RV_CAUSE_LOAD_FAULT: return "load access fault";
    case RV_CAUSE_STORE_MISALIGNED: return "store address misaligned";
    case RV_CAUSE_STORE_FAULT: return "store access fault";
    case RV_CAUSE_ECALL_U: return "environment call from U-mode";
    case RV_CAUSE_ECALL_M: return "environment call from M-mode";
    default: return "unknown exception";
    }
}

/* Internal step status: an exception was taken to mtvec (the instruction did
 * not retire, but the hart keeps running). */
#define TRAPPED 100

/* Take an exception. With no handler installed, stop and report it. */
static int trap(rv_cpu *cpu, uint32_t cause, uint32_t tval) {
    if (cpu->mtvec == 0) {
        cpu->fault_cause = cause;
        cpu->fault_pc = cpu->pc;
        cpu->fault_tval = tval;
        return cpu->stop = RV_FAULT;
    }
    cpu->mepc = cpu->pc;
    cpu->mcause = cause;
    cpu->mtval = tval;
    uint32_t s = cpu->mstatus & ~(MSTATUS_MPIE | MSTATUS_MPP | MSTATUS_MIE);
    if (cpu->mstatus & MSTATUS_MIE) s |= MSTATUS_MPIE;
    s |= (uint32_t)cpu->priv << 11;
    cpu->mstatus = s;
    cpu->priv = RV_PRIV_M;
    cpu->pc = cpu->mtvec & ~3u; /* vectored mode only differs for interrupts */
    return TRAPPED;
}

/* ------------------------------------------------------------------------ */
/* CSRs                                                                     */
/* ------------------------------------------------------------------------ */

enum {
    CSR_MSTATUS = 0x300,
    CSR_MISA = 0x301,
    CSR_MIE = 0x304,
    CSR_MTVEC = 0x305,
    CSR_MCOUNTEREN = 0x306,
    CSR_MSTATUSH = 0x310,
    CSR_MSCRATCH = 0x340,
    CSR_MEPC = 0x341,
    CSR_MCAUSE = 0x342,
    CSR_MTVAL = 0x343,
    CSR_MIP = 0x344,
    CSR_MCYCLE = 0xB00,
    CSR_MINSTRET = 0xB02,
    CSR_MCYCLEH = 0xB80,
    CSR_MINSTRETH = 0xB82,
    CSR_CYCLE = 0xC00,
    CSR_TIME = 0xC01,
    CSR_INSTRET = 0xC02,
    CSR_CYCLEH = 0xC80,
    CSR_TIMEH = 0xC81,
    CSR_INSTRETH = 0xC82,
    CSR_MVENDORID = 0xF11,
    CSR_MARCHID = 0xF12,
    CSR_MIMPID = 0xF13,
    CSR_MHARTID = 0xF14,
    CSR_MCONFIGPTR = 0xF15,
};

int rv_csr_peek(const rv_cpu *cpu, uint32_t csr, uint32_t *out) {
    switch (csr) {
    case CSR_MSTATUS: *out = cpu->mstatus; return 0;
    case CSR_MISA: *out = MISA_VALUE; return 0;
    case CSR_MIE: *out = cpu->mie; return 0;
    case CSR_MTVEC: *out = cpu->mtvec; return 0;
    case CSR_MCOUNTEREN: *out = cpu->mcounteren; return 0;
    case CSR_MSTATUSH: *out = 0; return 0;
    case CSR_MSCRATCH: *out = cpu->mscratch; return 0;
    case CSR_MEPC: *out = cpu->mepc; return 0;
    case CSR_MCAUSE: *out = cpu->mcause; return 0;
    case CSR_MTVAL: *out = cpu->mtval; return 0;
    case CSR_MIP: *out = 0; return 0; /* no interrupt sources */
    case CSR_MCYCLE:
    case CSR_CYCLE:
    case CSR_TIME: *out = (uint32_t)cpu->cycle; return 0;
    case CSR_MCYCLEH:
    case CSR_CYCLEH:
    case CSR_TIMEH: *out = (uint32_t)(cpu->cycle >> 32); return 0;
    case CSR_MINSTRET:
    case CSR_INSTRET: *out = (uint32_t)cpu->instret; return 0;
    case CSR_MINSTRETH:
    case CSR_INSTRETH: *out = (uint32_t)(cpu->instret >> 32); return 0;
    case CSR_MVENDORID:
    case CSR_MARCHID:
    case CSR_MIMPID:
    case CSR_MHARTID:
    case CSR_MCONFIGPTR: *out = 0; return 0;
    default: return -1;
    }
}

static void csr_write(rv_cpu *cpu, uint32_t csr, uint32_t v) {
    switch (csr) {
    case CSR_MSTATUS: {
        uint32_t mpp = (v >> 11) & 3;
        if (mpp != RV_PRIV_M) mpp = RV_PRIV_U; /* WARL: only U and M exist */
        cpu->mstatus = (v & (MSTATUS_MIE | MSTATUS_MPIE)) | (mpp << 11);
        break;
    }
    case CSR_MIE: cpu->mie = v & MIE_MASK; break;
    case CSR_MTVEC: cpu->mtvec = v & ~2u; break;
    case CSR_MCOUNTEREN: cpu->mcounteren = v & 7; break; /* CY, TM, IR */
    case CSR_MSCRATCH: cpu->mscratch = v; break;
    case CSR_MEPC: cpu->mepc = v & ~3u; break;
    case CSR_MCAUSE: cpu->mcause = v; break;
    case CSR_MTVAL: cpu->mtval = v; break;
    case CSR_MCYCLE: cpu->cycle = (cpu->cycle & 0xFFFFFFFF00000000ull) | v; break;
    case CSR_MCYCLEH: cpu->cycle = (cpu->cycle & 0xFFFFFFFFull) | ((uint64_t)v << 32); break;
    case CSR_MINSTRET: cpu->instret = (cpu->instret & 0xFFFFFFFF00000000ull) | v; break;
    case CSR_MINSTRETH: cpu->instret = (cpu->instret & 0xFFFFFFFFull) | ((uint64_t)v << 32); break;
    default: break; /* misa, mstatush, mip: writes are ignored */
    }
}

/* ------------------------------------------------------------------------ */
/* System calls for programs without a trap handler                         */
/* ------------------------------------------------------------------------ */

static int host_syscall(rv_cpu *cpu) {
    uint32_t *a = &cpu->x[10];
    uint32_t nr = cpu->x[17];
    switch (nr) {
    case SYS_EXIT:
    case SYS_EXIT_GROUP:
        cpu->exit_code = (int32_t)a[0];
        cpu->pc += 4;
        cpu->instret++;
        return cpu->stop = RV_EXITED;
    case SYS_WRITE:
    case SYS_READ: {
        int64_t off = ram_offset(cpu, a[1], a[2]);
        if (a[2] == 0) {
            a[0] = 0;
        } else if (off < 0) {
            a[0] = (uint32_t)-RV_EFAULT;
        } else if (nr == SYS_WRITE) {
            a[0] = cpu->host.write
                       ? (uint32_t)cpu->host.write(cpu->host.ctx, (int)a[0], cpu->ram + off, a[2])
                       : a[2];
        } else {
            a[0] = cpu->host.read
                       ? (uint32_t)cpu->host.read(cpu->host.ctx, (int)a[0], cpu->ram + off, a[2])
                       : 0;
        }
        break;
    }
    default: a[0] = (uint32_t)-RV_ENOSYS; break;
    }
    cpu->pc += 4;
    cpu->instret++;
    return RV_RUNNING;
}

/* ------------------------------------------------------------------------ */
/* Execute                                                                  */
/* ------------------------------------------------------------------------ */

static inline int32_t imm_i(uint32_t in) { return (int32_t)in >> 20; }
static inline int32_t imm_s(uint32_t in) {
    return (int32_t)((uint32_t)((int32_t)in >> 25) << 5) | (int32_t)((in >> 7) & 0x1F);
}
static inline int32_t imm_b(uint32_t in) {
    return (int32_t)((uint32_t)((int32_t)in >> 31) << 12) | (int32_t)(((in >> 7) & 1) << 11) |
           (int32_t)(((in >> 25) & 0x3F) << 5) | (int32_t)(((in >> 8) & 0xF) << 1);
}
static inline int32_t imm_j(uint32_t in) {
    return (int32_t)((uint32_t)((int32_t)in >> 31) << 20) | (int32_t)(in & 0xFF000) |
           (int32_t)(((in >> 20) & 1) << 11) | (int32_t)(((in >> 21) & 0x3FF) << 1);
}

static uint32_t mulh(int32_t a, int32_t b) { return (uint32_t)(((int64_t)a * b) >> 32); }
static uint32_t mulhsu(int32_t a, uint32_t b) { return (uint32_t)(((int64_t)a * b) >> 32); }
static uint32_t mulhu(uint32_t a, uint32_t b) { return (uint32_t)(((uint64_t)a * b) >> 32); }

static uint32_t div_s(uint32_t a, uint32_t b) {
    if (b == 0) return 0xFFFFFFFFu;
    if (a == 0x80000000u && b == 0xFFFFFFFFu) return a; /* overflow */
    return (uint32_t)((int32_t)a / (int32_t)b);
}
static uint32_t rem_s(uint32_t a, uint32_t b) {
    if (b == 0) return a;
    if (a == 0x80000000u && b == 0xFFFFFFFFu) return 0;
    return (uint32_t)((int32_t)a % (int32_t)b);
}

/* Jump to `target`, linking into rd. Misaligned targets trap before rd is
 * written. */
static int jump(rv_cpu *cpu, uint32_t rd, uint32_t target) {
    if (target & 3) return trap(cpu, RV_CAUSE_FETCH_MISALIGNED, target);
    uint32_t link = cpu->pc + 4;
    cpu->pc = target;
    if (rd) cpu->x[rd] = link;
    return RV_RUNNING;
}

static int exec_system(rv_cpu *cpu, uint32_t in, int *retired) {
    uint32_t f3 = (in >> 12) & 7, rd = (in >> 7) & 31, rs1 = (in >> 15) & 31;
    uint32_t csr = in >> 20;

    if (f3 == 0) {
        if (rd != 0 || rs1 != 0) return trap(cpu, RV_CAUSE_ILLEGAL, in);
        switch (in >> 20) {
        case 0x000: /* ecall */
            if (cpu->mtvec == 0) {
                *retired = 0; /* host_syscall() retires it */
                return host_syscall(cpu);
            }
            return trap(cpu, cpu->priv == RV_PRIV_M ? RV_CAUSE_ECALL_M : RV_CAUSE_ECALL_U, 0);
        case 0x001: /* ebreak */
            if (cpu->mtvec == 0) {
                cpu->fault_cause = RV_CAUSE_BREAKPOINT;
                cpu->fault_pc = cpu->fault_tval = cpu->pc;
                cpu->pc += 4; /* resume after it */
                return cpu->stop = RV_BREAK;
            }
            return trap(cpu, RV_CAUSE_BREAKPOINT, cpu->pc);
        case 0x302: /* mret */
            if (cpu->priv != RV_PRIV_M) return trap(cpu, RV_CAUSE_ILLEGAL, in);
            cpu->priv = (int)((cpu->mstatus >> 11) & 3);
            cpu->mstatus &= ~(MSTATUS_MIE | MSTATUS_MPP);
            if (cpu->mstatus & MSTATUS_MPIE) cpu->mstatus |= MSTATUS_MIE;
            cpu->mstatus |= MSTATUS_MPIE;
            cpu->pc = cpu->mepc;
            return RV_RUNNING;
        case 0x105: /* wfi: with no interrupt sources, nothing would wake us */
            cpu->pc += 4;
            return cpu->stop = RV_WFI;
        default: return trap(cpu, RV_CAUSE_ILLEGAL, in);
        }
    }
    if (f3 == 4) return trap(cpu, RV_CAUSE_ILLEGAL, in);

    /* Zicsr. Bits 9:8 of the address are the lowest privilege that may
     * access it; bits 11:10 == 3 mean read-only. */
    uint32_t old;
    if (rv_csr_peek(cpu, csr, &old) < 0 || (uint32_t)cpu->priv < ((csr >> 8) & 3))
        return trap(cpu, RV_CAUSE_ILLEGAL, in);
    /* U-mode may read cycle, time and instret only if mcounteren allows. */
    if (cpu->priv == RV_PRIV_U && (csr & 0xF7F) >= CSR_CYCLE && (csr & 0xF7F) <= CSR_INSTRET &&
        !(cpu->mcounteren & (1u << (csr & 3))))
        return trap(cpu, RV_CAUSE_ILLEGAL, in);
    uint32_t src = (f3 & 4) ? rs1 : cpu->x[rs1]; /* uimm or register */
    int writes = (f3 & 3) == 1 || rs1 != 0;      /* csrrs/c with x0/0 only read */
    if (writes && (csr >> 10) == 3) return trap(cpu, RV_CAUSE_ILLEGAL, in);
    if (writes) {
        uint32_t v = (f3 & 3) == 1 ? src : (f3 & 3) == 2 ? old | src : old & ~src;
        csr_write(cpu, csr, v);
        if (csr == CSR_MINSTRET || csr == CSR_MINSTRETH) *retired = 0;
    }
    if (rd) cpu->x[rd] = old;
    cpu->pc += 4;
    return RV_RUNNING;
}

enum rv_stop rv_step(rv_cpu *cpu) {
    if (cpu->stop == RV_EXITED || cpu->stop == RV_FAULT) return cpu->stop;
    cpu->stop = RV_RUNNING;

    uint32_t pc = cpu->pc, in;
    uint32_t *x = cpu->x;
    int r = RV_RUNNING;
    int retired = 1;
    cpu->cycle++;

    if (load(cpu, pc, 4, &in) < 0) {
        r = trap(cpu, RV_CAUSE_FETCH_FAULT, pc);
        return cpu->stop = (r == TRAPPED ? RV_RUNNING : (enum rv_stop)r);
    }

    uint32_t op = in & 0x7F, rd = (in >> 7) & 31, f3 = (in >> 12) & 7;
    uint32_t rs1 = (in >> 15) & 31, rs2 = (in >> 20) & 31, f7 = in >> 25;
    uint32_t a = x[rs1], b = x[rs2];

    switch (op) {
    case 0x37: /* lui */
        if (rd) x[rd] = in & 0xFFFFF000u;
        cpu->pc += 4;
        break;
    case 0x17: /* auipc */
        if (rd) x[rd] = pc + (in & 0xFFFFF000u);
        cpu->pc += 4;
        break;
    case 0x6F: /* jal */ r = jump(cpu, rd, pc + (uint32_t)imm_j(in)); break;
    case 0x67: /* jalr */
        if (f3 != 0) goto illegal;
        r = jump(cpu, rd, (a + (uint32_t)imm_i(in)) & ~1u);
        break;
    case 0x63: { /* branches */
        int take;
        switch (f3) {
        case 0: take = a == b; break;
        case 1: take = a != b; break;
        case 4: take = (int32_t)a < (int32_t)b; break;
        case 5: take = (int32_t)a >= (int32_t)b; break;
        case 6: take = a < b; break;
        case 7: take = a >= b; break;
        default: goto illegal;
        }
        if (take) {
            uint32_t target = pc + (uint32_t)imm_b(in);
            if (target & 3) {
                r = trap(cpu, RV_CAUSE_FETCH_MISALIGNED, target);
                break;
            }
            cpu->pc = target;
        } else {
            cpu->pc += 4;
        }
        break;
    }
    case 0x03: { /* loads */
        static const uint8_t size[8] = {1, 2, 4, 0, 1, 2, 0, 0};
        if (!size[f3]) goto illegal;
        uint32_t addr = a + (uint32_t)imm_i(in), v;
        if (load(cpu, addr, size[f3], &v) < 0) {
            r = trap(cpu, RV_CAUSE_LOAD_FAULT, addr);
            break;
        }
        if (f3 == 0) v = (uint32_t)(int32_t)(int8_t)v;
        if (f3 == 1) v = (uint32_t)(int32_t)(int16_t)v;
        if (rd) x[rd] = v;
        cpu->pc += 4;
        break;
    }
    case 0x23: { /* stores */
        if (f3 > 2) goto illegal;
        uint32_t addr = a + (uint32_t)imm_s(in), len = 1u << f3;
        if (store(cpu, addr, len, b) < 0) {
            r = trap(cpu, RV_CAUSE_STORE_FAULT, addr);
            break;
        }
        cpu->pc += 4;
        if (cpu->tohost && addr == cpu->tohost && len == 4 && b != 0) {
            cpu->exit_code = (int32_t)(b >> 1);
            cpu->instret++;
            return cpu->stop = RV_EXITED;
        }
        break;
    }
    case 0x13: { /* OP-IMM */
        uint32_t imm = (uint32_t)imm_i(in), v;
        switch (f3) {
        case 0: v = a + imm; break;
        case 2: v = (int32_t)a < (int32_t)imm; break;
        case 3: v = a < imm; break;
        case 4: v = a ^ imm; break;
        case 6: v = a | imm; break;
        case 7: v = a & imm; break;
        case 1:
            if (f7 != 0) goto illegal;
            v = a << rs2;
            break;
        case 5:
            if (f7 == 0x00)
                v = a >> rs2;
            else if (f7 == 0x20)
                v = (uint32_t)((int32_t)a >> rs2);
            else
                goto illegal;
            break;
        default: goto illegal;
        }
        if (rd) x[rd] = v;
        cpu->pc += 4;
        break;
    }
    case 0x33: { /* OP */
        uint32_t v;
        if (f7 == 0x01) {
            switch (f3) {
            case 0: v = a * b; break;
            case 1: v = mulh((int32_t)a, (int32_t)b); break;
            case 2: v = mulhsu((int32_t)a, b); break;
            case 3: v = mulhu(a, b); break;
            case 4: v = div_s(a, b); break;
            case 5: v = b ? a / b : 0xFFFFFFFFu; break;
            case 6: v = rem_s(a, b); break;
            default: v = b ? a % b : a; break;
            }
        } else if (f7 == 0x00) {
            switch (f3) {
            case 0: v = a + b; break;
            case 1: v = a << (b & 31); break;
            case 2: v = (int32_t)a < (int32_t)b; break;
            case 3: v = a < b; break;
            case 4: v = a ^ b; break;
            case 5: v = a >> (b & 31); break;
            case 6: v = a | b; break;
            default: v = a & b; break;
            }
        } else if (f7 == 0x20 && f3 == 0) {
            v = a - b;
        } else if (f7 == 0x20 && f3 == 5) {
            v = (uint32_t)((int32_t)a >> (b & 31));
        } else {
            goto illegal;
        }
        if (rd) x[rd] = v;
        cpu->pc += 4;
        break;
    }
    case 0x0F: /* fence, fence.i: one hart, no caches, nothing to order */
        if (f3 > 1) goto illegal;
        cpu->pc += 4;
        break;
    case 0x73: r = exec_system(cpu, in, &retired); break;
    default: goto illegal;
    }

    if (r == TRAPPED) return cpu->stop = RV_RUNNING;
    if (retired && r != RV_BREAK && r != RV_FAULT) cpu->instret++;
    return cpu->stop = (enum rv_stop)r;

illegal:
    r = trap(cpu, RV_CAUSE_ILLEGAL, in);
    return cpu->stop = (r == TRAPPED ? RV_RUNNING : (enum rv_stop)r);
}

enum rv_stop rv_run(rv_cpu *cpu, uint64_t max_steps) {
    for (uint64_t i = 0; i < max_steps; i++) {
        enum rv_stop r = rv_step(cpu);
        if (r != RV_RUNNING) return r;
    }
    return RV_RUNNING;
}
