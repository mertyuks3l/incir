# sort.s: insertion sort on a word array, then prints it.
# The exit status is 0 when the result is sorted, 1 otherwise.

        .data
array:  .word   42, -7, 19, 0, 88, 3, -100, 55, 23, 7, 61, -1
        .equ    COUNT, (. - array) / 4

        .text
        .globl _start
_start:
        la      a0, array
        li      a1, COUNT
        call    insertion_sort

        la      s0, array
        li      s1, COUNT
1:
        lw      a0, 0(s0)
        call    print_int
        addi    s0, s0, 4
        addi    s1, s1, -1
        bnez    s1, 1b

        # Check the order and exit with 0 or 1.
        la      t0, array
        li      t1, COUNT - 1
        li      a0, 0
2:
        lw      t2, 0(t0)
        lw      t3, 4(t0)
        ble     t2, t3, 3f
        li      a0, 1
3:
        addi    t0, t0, 4
        addi    t1, t1, -1
        bnez    t1, 2b
        li      a7, 93
        ecall

# insertion_sort(a0 = array, a1 = count)
insertion_sort:
        li      t0, 1                   # i
outer:
        bge     t0, a1, done
        slli    t1, t0, 2
        add     t1, a0, t1
        lw      t2, 0(t1)               # key
        addi    t3, t0, -1              # j
inner:
        bltz    t3, place
        slli    t4, t3, 2
        add     t4, a0, t4
        lw      t5, 0(t4)
        ble     t5, t2, place
        sw      t5, 4(t4)               # shift right
        addi    t3, t3, -1
        j       inner
place:
        slli    t4, t3, 2
        add     t4, a0, t4
        sw      t2, 4(t4)
        addi    t0, t0, 1
        j       outer
done:
        ret

# print_int(a0): signed decimal and a newline.
print_int:
        la      t1, buf + 15
        li      t2, '\n'
        sb      t2, 0(t1)
        mv      t5, a0
        bgez    a0, 4f
        neg     a0, a0
4:
        li      t3, 10
5:
        addi    t1, t1, -1
        remu    t2, a0, t3
        addi    t2, t2, '0'
        sb      t2, 0(t1)
        divu    a0, a0, t3
        bnez    a0, 5b
        bgez    t5, 6f
        addi    t1, t1, -1
        li      t2, '-'
        sb      t2, 0(t1)
6:
        mv      a1, t1
        la      a2, buf + 16
        sub     a2, a2, a1
        li      a0, 1
        li      a7, 64
        ecall
        ret

        .bss
buf:    .zero   16
