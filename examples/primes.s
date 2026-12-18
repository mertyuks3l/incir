# primes.s: sieve of Eratosthenes. Prints the primes below 100 on one line.

        .equ    N, 100

        .text
        .globl _start
_start:
        la      s0, sieve       # sieve[i] = 1 means "i is composite"
        li      s1, 2           # i
outer:
        mul     t0, s1, s1
        li      t1, N
        bge     t0, t1, print   # stop once i*i >= N
        add     t2, s0, s1
        lbu     t2, 0(t2)
        bnez    t2, next        # already crossed out
        li      t3, 1
inner:                          # cross out i*i, i*i+i, ...
        add     t4, s0, t0
        sb      t3, 0(t4)
        add     t0, t0, s1
        blt     t0, t1, inner
next:
        addi    s1, s1, 1
        j       outer

print:
        li      s1, 2
1:
        add     t0, s0, s1
        lbu     t0, 0(t0)
        bnez    t0, 2f
        mv      a0, s1
        call    print_num
2:
        addi    s1, s1, 1
        li      t0, N
        blt     s1, t0, 1b

        la      a1, newline
        li      a2, 1
        li      a0, 1
        li      a7, 64
        ecall
        li      a0, 0
        li      a7, 93
        ecall

# print_num(a0): one or two digits, then a space.
print_num:
        la      a1, out
        li      t0, 10
        divu    t1, a0, t0
        remu    t2, a0, t0
        mv      t3, a1
        beqz    t1, 3f
        addi    t1, t1, '0'
        sb      t1, 0(t3)
        addi    t3, t3, 1
3:
        addi    t2, t2, '0'
        sb      t2, 0(t3)
        li      t2, ' '
        sb      t2, 1(t3)
        addi    t3, t3, 2
        sub     a2, t3, a1
        li      a0, 1
        li      a7, 64
        ecall
        ret

        .data
newline: .byte  '\n'
        .bss
out:    .zero   4
sieve:  .zero   N
