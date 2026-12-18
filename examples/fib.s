# fib.s: the first 20 Fibonacci numbers, one per line.
# Shows a loop, a function call and a small itoa routine.

        .text
        .globl _start
_start:
        li      s0, 0           # fib(i)
        li      s1, 1           # fib(i+1)
        li      s2, 20          # how many
1:
        mv      a0, s0
        call    print_uint
        add     t0, s0, s1
        mv      s0, s1
        mv      s1, t0
        addi    s2, s2, -1
        bnez    s2, 1b

        li      a0, 0
        li      a7, 93
        ecall

# print_uint(a0): writes a0 in decimal followed by a newline.
print_uint:
        la      t1, buf + 11    # fill the buffer backwards
        li      t2, '\n'
        sb      t2, 0(t1)
        li      t3, 10
2:
        addi    t1, t1, -1
        remu    t2, a0, t3
        addi    t2, t2, '0'
        sb      t2, 0(t1)
        divu    a0, a0, t3
        bnez    a0, 2b

        mv      a1, t1          # buffer start
        la      a2, buf + 12
        sub     a2, a2, a1      # length
        li      a0, 1
        li      a7, 64
        ecall
        ret

        .bss
buf:    .zero   12
