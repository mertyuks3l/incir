# factorial.s: recursive factorial with a real stack frame.
# Computes 10! = 3628800 and exits with 0 if that is what came back.

        .text
        .globl _start
_start:
        li      a0, 10
        call    fact
        li      t0, 3628800
        sub     a0, a0, t0
        snez    a0, a0          # 0 if right, 1 if wrong
        li      a7, 93
        ecall

# fact(n) = n <= 1 ? 1 : n * fact(n - 1)
fact:
        li      t0, 1
        bgt     a0, t0, 1f
        li      a0, 1
        ret
1:
        addi    sp, sp, -16
        sw      ra, 12(sp)
        sw      s0, 8(sp)
        mv      s0, a0
        addi    a0, a0, -1
        call    fact
        mul     a0, a0, s0
        lw      s0, 8(sp)
        lw      ra, 12(sp)
        addi    sp, sp, 16
        ret
