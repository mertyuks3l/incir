#!/usr/bin/env python3
"""Cross-check incir against LLVM.

1. Encodings: a few thousand randomly generated instructions (and the
   pseudo-instructions both assemblers expand the same way) are assembled by
   llvm-mc and by `incir asm`; the bytes must be identical.
2. Disassembly: 200,000 random 32-bit words are disassembled by
   llvm-objdump -M no-aliases and by `incir dis --no-aliases`; every line must
   agree on validity, mnemonic and operands (numbers compared by value, CSR
   operands skipped: LLVM names every standard CSR, incir only the ones it
   implements).

usage: tests/llvm-check.py path/to/incir
"""
import os
import random
import re
import subprocess
import sys
import tempfile

INCIR = os.path.abspath(sys.argv[1])
MC = os.environ.get("LLVM_MC", "llvm-mc")
OBJCOPY = os.environ.get("LLVM_OBJCOPY", "llvm-objcopy")
OBJDUMP = os.environ.get("LLVM_OBJDUMP", "llvm-objdump")
ATTRS = ["-triple=riscv32", "-mattr=+m,+zicsr,+zifencei"]

rng = random.Random(2026)
REGS = ["zero", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0", "a1", "a2", "a3",
        "a4", "a5", "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11",
        "t3", "t4", "t5", "t6"]
CSRS = ["mstatus", "misa", "mie", "mtvec", "mscratch", "mepc", "mcause", "mtval", "mip",
        "mcycle", "minstret", "cycle", "time", "instret", "mhartid", "0x7c0", "0x800"]


def r():
    return rng.choice(REGS)


def imm12():
    return rng.choice([rng.randint(-2048, 2047), 0, -1, 2047, -2048])


CUR = [0]


def label():
    # Stay within a few hundred instructions so branches (+-4 KiB) always reach.
    n = rng.randint(max(0, CUR[0] - 2), min(39, CUR[0] + 2))
    return rng.choice(["L%d" % n, "1b", "1f"])


def gen_instr():
    k = rng.randrange(20)
    if k == 0:
        return "%s %s, %s, %s" % (rng.choice(["add", "sub", "sll", "slt", "sltu", "xor", "srl",
                                               "sra", "or", "and", "mul", "mulh", "mulhsu",
                                               "mulhu", "div", "divu", "rem", "remu"]), r(), r(), r())
    if k == 1:
        return "%s %s, %s, %d" % (rng.choice(["addi", "slti", "sltiu", "xori", "ori", "andi"]),
                                  r(), r(), imm12())
    if k == 2:
        return "%s %s, %s, %d" % (rng.choice(["slli", "srli", "srai"]), r(), r(),
                                  rng.randint(0, 31))
    if k == 3:
        return "%s %s, %d(%s)" % (rng.choice(["lb", "lh", "lw", "lbu", "lhu"]), r(), imm12(), r())
    if k == 4:
        return "%s %s, %d(%s)" % (rng.choice(["sb", "sh", "sw"]), r(), imm12(), r())
    if k == 5:
        return "%s %s, %s, %s" % (rng.choice(["beq", "bne", "blt", "bge", "bltu", "bgeu", "bgt",
                                               "ble", "bgtu", "bleu"]), r(), r(), label())
    if k == 6:
        return "%s %s, %s" % (rng.choice(["beqz", "bnez", "bltz", "bgez", "blez", "bgtz"]), r(),
                              label())
    if k == 7:
        return rng.choice(["jal %s, %s" % (r(), label()), "jal %s" % label(), "j %s" % label()])
    if k == 8:
        return rng.choice(["jalr %s, %d(%s)" % (r(), imm12(), r()), "jalr %s" % r(),
                           "jr %s" % r(), "ret"])
    if k == 9:
        return "%s %s, 0x%x" % (rng.choice(["lui", "auipc"]), r(), rng.randint(0, 0xFFFFF))
    if k == 10:
        return "%s %s, %s, %s" % (rng.choice(["csrrw", "csrrs", "csrrc"]), r(), rng.choice(CSRS),
                                  r())
    if k == 11:
        return "%s %s, %s, %d" % (rng.choice(["csrrwi", "csrrsi", "csrrci"]), r(),
                                  rng.choice(CSRS), rng.randint(0, 31))
    if k == 12:
        return rng.choice(["csrr %s, %s" % (r(), rng.choice(CSRS)),
                           "csrw %s, %s" % (rng.choice(CSRS), r()),
                           "csrs %s, %s" % (rng.choice(CSRS), r()),
                           "csrci %s, %d" % (rng.choice(CSRS), rng.randint(0, 31)),
                           "rdcycle %s" % r(), "rdinstreth %s" % r(), "rdtime %s" % r()])
    if k == 13:
        v = rng.choice([rng.randint(-2048, 2047), rng.randint(-2**31, 2**32 - 1),
                        rng.randint(0, 0xFFFFF) << 12, 0x800, 0x7FFFF800, -1, 0xFFFFFFFF,
                        0x80000000])
        return "li %s, %d" % (r(), v)
    if k == 14:
        return rng.choice(["mv %s, %s" % (r(), r()), "not %s, %s" % (r(), r()),
                           "neg %s, %s" % (r(), r()), "seqz %s, %s" % (r(), r()),
                           "snez %s, %s" % (r(), r()), "sltz %s, %s" % (r(), r()),
                           "sgtz %s, %s" % (r(), r()), "nop"])
    if k == 15:
        return rng.choice(["la %s, %s" % (r(), label()), "lla %s, %s" % (r(), label()),
                           "lw %s, %s" % (r(), label()), "lbu %s, %s" % (r(), label()),
                           "sw %s, %s, %s" % (r(), label(), r())])
    if k == 16:
        p = "".join(c for c in "iorw" if rng.random() < 0.6) or "r"
        s = "".join(c for c in "iorw" if rng.random() < 0.6) or "w"
        return rng.choice(["fence %s, %s" % (p, s), "fence", "fence.i", "fence.tso"])
    if k == 17:
        return rng.choice(["ecall", "ebreak", "mret", "wfi", "unimp"])
    if k == 18:
        return "addi %s, %s, %%lo(0x%x)" % (r(), r(), rng.randint(0, 2**32 - 1))
    return "lui %s, %%hi(0x%x)" % (r(), rng.randint(0, 2**32 - 1))


def check_encodings(tmp):
    lines = [".option norelax", ".text", "1:"]
    for i in range(4000):
        if i % 100 == 0:
            lines.append("L%d:" % (i // 100))
            CUR[0] = i // 100
        if i % 37 == 0:
            lines.append("1:")
        lines.append("    " + gen_instr())
    lines.append("1: nop")
    src = os.path.join(tmp, "enc.s")
    with open(src, "w") as f:
        f.write("\n".join(lines) + "\n")
    obj, llvm_bin, our_bin = (os.path.join(tmp, n) for n in ("enc.o", "llvm.bin", "incir.bin"))
    subprocess.run([MC, *ATTRS, "-filetype=obj", src, "-o", obj], check=True)
    subprocess.run([OBJCOPY, "-O", "binary", "-j", ".text", obj, llvm_bin], check=True)
    subprocess.run([INCIR, "asm", src, "-o", our_bin], check=True)
    a, b = open(llvm_bin, "rb").read(), open(our_bin, "rb").read()
    if a == b:
        print("llvm-check: %d instructions, %d bytes: encodings identical to llvm-mc" %
              (len(lines) - 3, len(a)))
        return True
    n = min(len(a), len(b))
    off = next((i for i in range(0, n, 4) if a[i:i + 4] != b[i:i + 4]), n)
    print("llvm-check: encodings differ at offset %#x (llvm %d bytes, incir %d bytes)" %
          (off, len(a), len(b)))
    listing = subprocess.run([INCIR, "asm", "-l", src], capture_output=True, text=True).stdout
    print("\n".join(l for l in listing.splitlines() if ("%08x" % off) in l))
    print("llvm: %s" % a[off:off + 4].hex())
    return False


NUM = re.compile(r"-?0x[0-9a-f]+|-?\b\d+\b")


def normalize(text, is_csr):
    text = re.sub(r"<[^>]*>", "", text).strip()
    if text in ("<unknown>", "unknown", ""):
        return "unknown"
    parts = text.split(None, 1)
    mn, ops = parts[0], (parts[1] if len(parts) > 1 else "")
    ops = [o.strip() for o in ops.split(",")] if ops else []
    if is_csr and len(ops) == 3:
        ops[1] = "CSR"
    out = []
    for o in ops:
        out.append(NUM.sub(lambda m: str(int(m.group(0), 0)), o))
    return mn + " " + ",".join(out)


SUPERVISOR = {"sret", "sfence.vma", "hfence.vvma", "hfence.gvma", "sinval.vma",
              "sfence.w.inval", "sfence.inval.ir", "dret", "mnret", "wrs.nto", "wrs.sto"}


def check_disasm(tmp):
    words = []
    ops = [0x37, 0x17, 0x6F, 0x67, 0x63, 0x03, 0x23, 0x13, 0x33, 0x0F, 0x73]
    for i in range(200000):
        w = rng.getrandbits(32) | 3  # 32-bit encodings only; llvm skips 2 bytes otherwise
        if i % 4:
            w = (w & ~0x7F) | rng.choice(ops)
        if i % 16 == 1:  # SYSTEM with zero fields, to hit ecall/mret/wfi
            w = (rng.choice([0, 1, 0x302, 0x105, 0x102]) << 20) | 0x73
        words.append(w)
    src, obj, stripped, raw = (os.path.join(tmp, n) for n in ("d.s", "d.o", "d2.o", "d.bin"))
    with open(src, "w") as f:
        f.write(".text\n" + "".join(".word 0x%08x\n" % w for w in words))
    subprocess.run([MC, *ATTRS, "-filetype=obj", src, "-o", obj], check=True)
    subprocess.run([OBJCOPY, "--strip-all", obj, stripped], check=True)
    out = subprocess.run([OBJDUMP, "-d", "-M", "no-aliases", "--no-show-raw-insn",
                          "--mattr=+m,+zicsr,+zifencei", stripped],
                         capture_output=True, text=True, check=True).stdout
    llvm = {}
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-f]+):\s+(.*)$", line)
        if m:
            llvm[int(m.group(1), 16)] = m.group(2)
    with open(raw, "wb") as f:
        for w in words:
            f.write(w.to_bytes(4, "little"))
    ours = {}
    out = subprocess.run([INCIR, "dis", "--raw", "0", "--no-aliases", raw], capture_output=True,
                         text=True, check=True).stdout
    for line in out.splitlines():
        m = re.match(r"\s*([0-9a-f]+): [0-9a-f]{8}  (.*)$", line)
        if m:
            ours[int(m.group(1), 16)] = m.group(2)
    bad = 0
    valid = 0
    for i, w in enumerate(words):
        is_csr = (w & 0x7F) == 0x73 and (w >> 12) & 7 not in (0, 4)
        a = normalize(llvm.get(4 * i, "missing"), is_csr)
        if a.split(" ")[0] in SUPERVISOR:  # incir has no S-mode
            a = "unknown"
        # llvm-objdump accepts shift amounts >= 32, which RV32 reserves.
        if a.split(" ")[0] in ("slli", "srli", "srai") and int(a.split(",")[-1]) >= 32:
            a = "unknown"
        b = normalize(ours.get(4 * i, "missing"), is_csr)
        valid += a != "unknown"
        if a != b:
            bad += 1
            if bad <= 20:
                print("  %08x: llvm '%s'  incir '%s'" % (w, llvm.get(4 * i), ours.get(4 * i)))
    print("llvm-check: %d random words (%d valid): %d disagree with llvm-objdump" %
          (len(words), valid, bad))
    return bad == 0


with tempfile.TemporaryDirectory() as tmp:
    ok = check_encodings(tmp)
    ok = check_disasm(tmp) and ok
sys.exit(0 if ok else 1)
