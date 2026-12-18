# hello.s: the smallest useful program. Prints a line, exits with status 0.
#
#   incir run examples/hello.s

        .data
msg:    .ascii "Hello from RISC-V!\n"
        .equ len, . - msg

        .text
        .globl _start
_start:
        li      a0, 1           # fd 1 = stdout
        la      a1, msg         # buffer
        li      a2, len         # length
        li      a7, 64          # write
        ecall

        li      a0, 0           # status
        li      a7, 93          # exit
        ecall
