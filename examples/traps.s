# traps.s: machine mode and user mode.
# Installs a trap handler, drops to user mode with mret, and serves the
# user program's ecalls itself. An illegal instruction in user mode is
# caught too: the handler reports it and skips the instruction.

        .equ    CAUSE_ILLEGAL, 2
        .equ    CAUSE_ECALL_U, 8

        .text
        .globl _start
_start:
        la      t0, handler
        csrw    mtvec, t0
        la      t0, user
        csrw    mepc, t0
        li      t0, 3 << 11     # MPP field of mstatus
        csrc    mstatus, t0     # MPP = 0: mret goes to user mode
        mret

handler:
        csrr    t0, mcause
        li      t1, CAUSE_ECALL_U
        beq     t0, t1, syscall
        li      t1, CAUSE_ILLEGAL
        beq     t0, t1, illegal
        li      a0, 99          # anything else: give up
        j       host_exit

syscall:                        # a7 = 1: print string a0, a7 = 2: exit a0
        li      t1, 2
        beq     a7, t1, host_exit
        mv      a1, a0
        mv      a2, zero
1:      add     t2, a1, a2      # strlen
        lbu     t2, 0(t2)
        beqz    t2, 2f
        addi    a2, a2, 1
        j       1b
2:      li      a0, 1
        li      a7, 64
        csrw    mtvec, zero     # with no handler, ecall goes to the host
        ecall
        la      t0, handler
        csrw    mtvec, t0
        j       resume

illegal:
        la      a0, msg_illegal
        mv      a1, a0
        li      a2, msg_illegal_len
        li      a0, 1
        li      a7, 64
        csrw    mtvec, zero
        ecall
        la      t0, handler
        csrw    mtvec, t0

resume:
        csrr    t0, mepc
        addi    t0, t0, 4       # skip the ecall or the bad instruction
        csrw    mepc, t0
        mret

host_exit:
        csrw    mtvec, zero
        li      a7, 93
        ecall

user:
        la      a0, hello
        li      a7, 1
        ecall
        csrr    t0, mstatus     # not allowed in user mode
        la      a0, bye
        li      a7, 1
        ecall
        li      a0, 0
        li      a7, 2
        ecall

        .data
hello:  .asciz  "user mode: hello through the trap handler\n"
bye:    .asciz  "user mode: still running after the illegal instruction\n"
msg_illegal:
        .ascii  "machine mode: caught an illegal instruction\n"
        .equ    msg_illegal_len, . - msg_illegal
