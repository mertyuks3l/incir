/* RV32IM + Zicsr disassembler.
 *
 * Output follows llvm-objdump: ABI register names, "lw a0, -8(sp)", branch
 * and jump targets as absolute addresses. Immediates are printed in decimal
 * (llvm-objdump 18 uses hex; tests/disasm-fuzz.sh compares the two by value).
 * Valid encodings are exactly those LLVM's disassembler accepts.
 */
#include "incir.h"

#include <string.h>

typedef struct {
    char *p;
    size_t cap, len;
} out_t;

static void put(out_t *o, const char *s) {
    while (*s) {
        if (o->len + 1 < o->cap) o->p[o->len] = *s;
        o->len++;
        s++;
    }
    if (o->cap) o->p[o->len < o->cap ? o->len : o->cap - 1] = 0;
}

static void put_dec(out_t *o, int64_t v) {
    char buf[24], *e = buf + sizeof buf - 1;
    uint64_t u = v < 0 ? (uint64_t)-v : (uint64_t)v;
    *e = 0;
    do *--e = (char)('0' + u % 10);
    while (u /= 10);
    if (v < 0) *--e = '-';
    put(o, e);
}

static void put_hex(out_t *o, uint32_t v) {
    char buf[12], *e = buf + sizeof buf - 1;
    *e = 0;
    do *--e = "0123456789abcdef"[v & 15];
    while (v >>= 4);
    *--e = 'x';
    *--e = '0';
    put(o, e);
}

static void mnem(out_t *o, const char *m) {
    put(o, m);
    size_t n = strlen(m);
    while (n++ < 8) put(o, " ");
}

static void reg(out_t *o, uint32_t r) { put(o, rv_reg_names[r & 31]); }
static void sep(out_t *o) { put(o, ", "); }

static void target(out_t *o, uint32_t addr, rv_symbolizer sym, void *ctx) {
    put_hex(o, addr);
    const char *name = sym ? sym(ctx, addr) : NULL;
    if (name) {
        put(o, " <");
        put(o, name);
        put(o, ">");
    }
}

static const char *csr_name(uint32_t csr) {
    switch (csr) {
    case 0x300: return "mstatus";
    case 0x301: return "misa";
    case 0x304: return "mie";
    case 0x305: return "mtvec";
    case 0x306: return "mcounteren";
    case 0x310: return "mstatush";
    case 0x340: return "mscratch";
    case 0x341: return "mepc";
    case 0x342: return "mcause";
    case 0x343: return "mtval";
    case 0x344: return "mip";
    case 0xB00: return "mcycle";
    case 0xB02: return "minstret";
    case 0xB80: return "mcycleh";
    case 0xB82: return "minstreth";
    case 0xC00: return "cycle";
    case 0xC01: return "time";
    case 0xC02: return "instret";
    case 0xC80: return "cycleh";
    case 0xC81: return "timeh";
    case 0xC82: return "instreth";
    case 0xF11: return "mvendorid";
    case 0xF12: return "marchid";
    case 0xF13: return "mimpid";
    case 0xF14: return "mhartid";
    case 0xF15: return "mconfigptr";
    default: return NULL;
    }
}

static void csr(out_t *o, uint32_t c) {
    const char *n = csr_name(c);
    if (n)
        put(o, n);
    else
        put_hex(o, c);
}

static void fence_set(out_t *o, uint32_t bits) {
    if (!bits) {
        put(o, "0");
        return;
    }
    const char *names = "iorw";
    char s[5];
    size_t n = 0;
    for (int i = 0; i < 4; i++)
        if (bits & (8u >> i)) s[n++] = names[i];
    s[n] = 0;
    put(o, s);
}

static int unknown(out_t *o) {
    o->len = 0;
    put(o, "unknown");
    return 0;
}

int rv_disasm(uint32_t in, uint32_t pc, int flags, rv_symbolizer sym, void *ctx, char *buf,
              size_t bufsz) {
    out_t o = {buf, bufsz, 0};
    if (bufsz) buf[0] = 0;
    int al = flags & RV_DIS_ALIASES;

    uint32_t op = in & 0x7F, rd = (in >> 7) & 31, f3 = (in >> 12) & 7;
    uint32_t rs1 = (in >> 15) & 31, rs2 = (in >> 20) & 31, f7 = in >> 25;
    int32_t ii = (int32_t)in >> 20;
    int32_t si = (int32_t)((uint32_t)((int32_t)in >> 25) << 5) | (int32_t)((in >> 7) & 0x1F);
    int32_t bi = (int32_t)((uint32_t)((int32_t)in >> 31) << 12) | (int32_t)(((in >> 7) & 1) << 11) |
                 (int32_t)(((in >> 25) & 0x3F) << 5) | (int32_t)(((in >> 8) & 0xF) << 1);
    int32_t ji = (int32_t)((uint32_t)((int32_t)in >> 31) << 20) | (int32_t)(in & 0xFF000) |
                 (int32_t)(((in >> 20) & 1) << 11) | (int32_t)(((in >> 21) & 0x3FF) << 1);

    switch (op) {
    case 0x37:
    case 0x17:
        mnem(&o, op == 0x37 ? "lui" : "auipc");
        reg(&o, rd);
        sep(&o);
        put_hex(&o, in >> 12);
        return 1;

    case 0x6F:
        if (al && rd == 0) {
            mnem(&o, "j");
        } else if (al && rd == 1) {
            mnem(&o, "jal");
        } else {
            mnem(&o, "jal");
            reg(&o, rd);
            sep(&o);
        }
        target(&o, pc + (uint32_t)ji, sym, ctx);
        return 1;

    case 0x67:
        if (f3) return unknown(&o);
        if (al && rd == 0 && rs1 == 1 && ii == 0) {
            put(&o, "ret");
            return 1;
        }
        if (al && rd == 0 && ii == 0) {
            mnem(&o, "jr");
            reg(&o, rs1);
            return 1;
        }
        if (al && rd == 1 && ii == 0) {
            mnem(&o, "jalr");
            reg(&o, rs1);
            return 1;
        }
        mnem(&o, "jalr");
        reg(&o, rd);
        sep(&o);
        put_dec(&o, ii);
        put(&o, "(");
        reg(&o, rs1);
        put(&o, ")");
        return 1;

    case 0x63: {
        static const char *const names[8] = {"beq", NULL, NULL, NULL, "blt", "bge", "bltu", "bgeu"};
        const char *m = f3 == 1 ? "bne" : names[f3];
        if (!m) return unknown(&o);
        uint32_t t = pc + (uint32_t)bi;
        if (al && rs2 == 0 && f3 <= 5) {
            static const char *const z[8] = {"beqz", "bnez", 0, 0, "bltz", "bgez", 0, 0};
            mnem(&o, z[f3]);
            reg(&o, rs1);
        } else if (al && rs1 == 0 && (f3 == 4 || f3 == 5)) {
            mnem(&o, f3 == 4 ? "bgtz" : "blez");
            reg(&o, rs2);
        } else {
            mnem(&o, m);
            reg(&o, rs1);
            sep(&o);
            reg(&o, rs2);
        }
        sep(&o);
        target(&o, t, sym, ctx);
        return 1;
    }

    case 0x03:
    case 0x23: {
        static const char *const ld[8] = {"lb", "lh", "lw", NULL, "lbu", "lhu", NULL, NULL};
        static const char *const st[8] = {"sb", "sh", "sw", NULL, NULL, NULL, NULL, NULL};
        const char *m = op == 0x03 ? ld[f3] : st[f3];
        if (!m) return unknown(&o);
        mnem(&o, m);
        reg(&o, op == 0x03 ? rd : rs2);
        sep(&o);
        put_dec(&o, op == 0x03 ? ii : si);
        put(&o, "(");
        reg(&o, rs1);
        put(&o, ")");
        return 1;
    }

    case 0x13: {
        static const char *const names[8] = {"addi", "slli", "slti", "sltiu",
                                             "xori", NULL,   "ori",  "andi"};
        const char *m = names[f3];
        int shift = f3 == 1 || f3 == 5;
        if (f3 == 1 && f7 != 0) return unknown(&o);
        if (f3 == 5) {
            if (f7 == 0)
                m = "srli";
            else if (f7 == 0x20)
                m = "srai";
            else
                return unknown(&o);
        }
        if (al && f3 == 0) {
            if (rd == 0 && rs1 == 0 && ii == 0) {
                put(&o, "nop");
                return 1;
            }
            if (rs1 == 0) {
                mnem(&o, "li");
                reg(&o, rd);
                sep(&o);
                put_dec(&o, ii);
                return 1;
            }
            if (ii == 0) {
                mnem(&o, "mv");
                reg(&o, rd);
                sep(&o);
                reg(&o, rs1);
                return 1;
            }
        }
        if (al && ((f3 == 4 && ii == -1) || (f3 == 3 && ii == 1))) {
            mnem(&o, f3 == 4 ? "not" : "seqz");
            reg(&o, rd);
            sep(&o);
            reg(&o, rs1);
            return 1;
        }
        mnem(&o, m);
        reg(&o, rd);
        sep(&o);
        reg(&o, rs1);
        sep(&o);
        put_dec(&o, shift ? (int32_t)rs2 : ii);
        return 1;
    }

    case 0x33: {
        static const char *const base[8] = {"add", "sll", "slt", "sltu", "xor", "srl", "or", "and"};
        static const char *const mext[8] = {"mul", "mulh", "mulhsu", "mulhu",
                                            "div", "divu", "rem",    "remu"};
        const char *m;
        if (f7 == 0)
            m = base[f3];
        else if (f7 == 1)
            m = mext[f3];
        else if (f7 == 0x20 && f3 == 0)
            m = "sub";
        else if (f7 == 0x20 && f3 == 5)
            m = "sra";
        else
            return unknown(&o);
        if (al && f7 == 0x20 && f3 == 0 && rs1 == 0) {
            mnem(&o, "neg");
            reg(&o, rd);
            sep(&o);
            reg(&o, rs2);
            return 1;
        }
        if (al && f7 == 0 && f3 == 3 && rs1 == 0) {
            mnem(&o, "snez");
            reg(&o, rd);
            sep(&o);
            reg(&o, rs2);
            return 1;
        }
        if (al && f7 == 0 && f3 == 2 && (rs1 == 0 || rs2 == 0)) {
            mnem(&o, rs2 == 0 ? "sltz" : "sgtz");
            reg(&o, rd);
            sep(&o);
            reg(&o, rs2 == 0 ? rs1 : rs2);
            return 1;
        }
        mnem(&o, m);
        reg(&o, rd);
        sep(&o);
        reg(&o, rs1);
        sep(&o);
        reg(&o, rs2);
        return 1;
    }

    case 0x0F:
        if (f3 == 1) {
            if (in != 0x0000100F) return unknown(&o);
            put(&o, "fence.i");
            return 1;
        }
        if (f3 != 0 || rd != 0 || rs1 != 0) return unknown(&o);
        if ((in >> 28) == 8) {
            if (((in >> 20) & 0xFF) != 0x33) return unknown(&o);
            put(&o, "fence.tso");
            return 1;
        }
        if ((in >> 28) != 0) return unknown(&o);
        if (al && ((in >> 20) & 0xFF) == 0xFF) {
            put(&o, "fence");
            return 1;
        }
        mnem(&o, "fence");
        fence_set(&o, (in >> 24) & 15);
        sep(&o);
        fence_set(&o, (in >> 20) & 15);
        return 1;

    case 0x73: {
        uint32_t c = in >> 20;
        if (f3 == 0) {
            if (rd || rs1) return unknown(&o);
            switch (c) {
            case 0x000: put(&o, "ecall"); return 1;
            case 0x001: put(&o, "ebreak"); return 1;
            case 0x302: put(&o, "mret"); return 1;
            case 0x105: put(&o, "wfi"); return 1;
            default: return unknown(&o);
            }
        }
        if (f3 == 4) return unknown(&o);
        if (in == 0xC0001073u) {
            put(&o, "unimp");
            return 1;
        }
        static const char *const names[8] = {NULL, "csrrw",  "csrrs",  "csrrc",
                                             NULL, "csrrwi", "csrrsi", "csrrci"};
        int imm = f3 >= 5;
        if (al) {
            static const char *const nord[8] = {NULL, "csrw",  "csrs",  "csrc",
                                                NULL, "csrwi", "csrsi", "csrci"};
            if (f3 == 2 && rs1 == 0) {
                const char *rdc = NULL;
                switch (c) {
                case 0xC00: rdc = "rdcycle"; break;
                case 0xC01: rdc = "rdtime"; break;
                case 0xC02: rdc = "rdinstret"; break;
                case 0xC80: rdc = "rdcycleh"; break;
                case 0xC81: rdc = "rdtimeh"; break;
                case 0xC82: rdc = "rdinstreth"; break;
                }
                if (rdc) {
                    mnem(&o, rdc);
                    reg(&o, rd);
                    return 1;
                }
                mnem(&o, "csrr");
                reg(&o, rd);
                sep(&o);
                csr(&o, c);
                return 1;
            }
            if (rd == 0) {
                mnem(&o, nord[f3]);
                csr(&o, c);
                sep(&o);
                if (imm)
                    put_dec(&o, rs1);
                else
                    reg(&o, rs1);
                return 1;
            }
        }
        mnem(&o, names[f3]);
        reg(&o, rd);
        sep(&o);
        csr(&o, c);
        sep(&o);
        if (imm)
            put_dec(&o, rs1);
        else
            reg(&o, rs1);
        return 1;
    }
    default: return unknown(&o);
    }
}
