# queens-clang.s: examples/queens.c compiled by clang 18 (see the command in
# that file). Unedited compiler output: incir assembles it as it is.

	.text
	.attribute	4, 16
	.attribute	5, "rv32i2p1_m2p0"
	.file	"queens.c"
	.globl	main                            # -- Begin function main
	.p2align	2
	.type	main,@function
main:                                   # @main
# %bb.0:
	addi	sp, sp, -96
	sw	ra, 92(sp)                      # 4-byte Folded Spill
	sw	s0, 88(sp)                      # 4-byte Folded Spill
	sw	s1, 84(sp)                      # 4-byte Folded Spill
	sw	s2, 80(sp)                      # 4-byte Folded Spill
	sw	s3, 76(sp)                      # 4-byte Folded Spill
	sw	s4, 72(sp)                      # 4-byte Folded Spill
	sw	s5, 68(sp)                      # 4-byte Folded Spill
	sw	s6, 64(sp)                      # 4-byte Folded Spill
	sw	s7, 60(sp)                      # 4-byte Folded Spill
	sw	s8, 56(sp)                      # 4-byte Folded Spill
	sw	s9, 52(sp)                      # 4-byte Folded Spill
	sw	s10, 48(sp)                     # 4-byte Folded Spill
	sw	s11, 44(sp)                     # 4-byte Folded Spill
	li	s0, 1
	addi	s2, sp, 3
	li	s3, 32
	li	s5, 117
	li	s6, 101
	li	s7, 110
	li	s8, 115
	li	s9, 58
	lui	a0, 419430
	addi	s10, a0, 1639
	li	s11, 10
	addi	s1, sp, 4
	li	s4, 18
.LBB0_1:                                # =>This Loop Header: Depth=1
                                        #     Child Loop BB0_2 Depth 2
                                        #     Child Loop BB0_4 Depth 2
	mv	a0, s0
	li	a1, 0
	li	a2, 0
	li	a3, 0
	call	solve
	li	a2, 0
	ori	a1, s0, 48
	sb	a1, 12(sp)
	sb	s3, 13(sp)
	li	a1, 113
	sb	a1, 14(sp)
	sb	s5, 15(sp)
	sb	s6, 16(sp)
	sb	s6, 17(sp)
	sb	s7, 18(sp)
	sb	s8, 19(sp)
	sb	s9, 20(sp)
	sb	s3, 21(sp)
	addi	a3, sp, 4
.LBB0_2:                                #   Parent Loop BB0_1 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	mv	a1, a3
	mulh	a3, a0, s10
	srli	a4, a3, 31
	srai	a3, a3, 2
	add	a4, a3, a4
	mul	a3, a4, s11
	sub	a3, a0, a3
	addi	a3, a3, 48
	add	a5, s1, a2
	addi	a2, a2, 1
	sb	a3, 0(a5)
	addi	a5, a0, 9
	addi	a3, a1, 1
	mv	a0, a4
	bltu	s4, a5, .LBB0_2
# %bb.3:                                #   in Loop: Header=BB0_1 Depth=1
	li	a2, -11
	addi	a0, sp, 22
.LBB0_4:                                #   Parent Loop BB0_1 Depth=1
                                        # =>  This Inner Loop Header: Depth=2
	lbu	a3, 0(a1)
	sb	a3, 0(a0)
	addi	a1, a1, -1
	addi	a2, a2, -1
	addi	a0, a0, 1
	bne	a1, s2, .LBB0_4
# %bb.5:                                #   in Loop: Header=BB0_1 Depth=1
	neg	a2, a2
	sb	s11, 0(a0)
	addi	a1, sp, 12
	li	a7, 64
	li	a0, 1
	#APP
	ecall
	#NO_APP
	addi	s0, s0, 1
	bne	s0, s11, .LBB0_1
# %bb.6:
	li	a0, 0
	lw	ra, 92(sp)                      # 4-byte Folded Reload
	lw	s0, 88(sp)                      # 4-byte Folded Reload
	lw	s1, 84(sp)                      # 4-byte Folded Reload
	lw	s2, 80(sp)                      # 4-byte Folded Reload
	lw	s3, 76(sp)                      # 4-byte Folded Reload
	lw	s4, 72(sp)                      # 4-byte Folded Reload
	lw	s5, 68(sp)                      # 4-byte Folded Reload
	lw	s6, 64(sp)                      # 4-byte Folded Reload
	lw	s7, 60(sp)                      # 4-byte Folded Reload
	lw	s8, 56(sp)                      # 4-byte Folded Reload
	lw	s9, 52(sp)                      # 4-byte Folded Reload
	lw	s10, 48(sp)                     # 4-byte Folded Reload
	lw	s11, 44(sp)                     # 4-byte Folded Reload
	addi	sp, sp, 96
	ret
.Lfunc_end0:
	.size	main, .Lfunc_end0-main
                                        # -- End function
	.p2align	2                               # -- Begin function solve
	.type	solve,@function
solve:                                  # @solve
# %bb.0:
	addi	sp, sp, -32
	sw	ra, 28(sp)                      # 4-byte Folded Spill
	sw	s0, 24(sp)                      # 4-byte Folded Spill
	sw	s1, 20(sp)                      # 4-byte Folded Spill
	sw	s2, 16(sp)                      # 4-byte Folded Spill
	sw	s3, 12(sp)                      # 4-byte Folded Spill
	sw	s4, 8(sp)                       # 4-byte Folded Spill
	sw	s5, 4(sp)                       # 4-byte Folded Spill
	mv	s3, a0
	li	a0, -1
	sll	a0, a0, s3
	not	a0, a0
	li	s4, 1
	beq	a0, a1, .LBB1_3
# %bb.1:
	mv	s0, a3
	mv	s1, a2
	mv	s2, a1
	or	a1, a2, a1
	or	a1, a1, a3
	not	a1, a1
	li	s4, 0
	and	s5, a1, a0
	beqz	s5, .LBB1_3
.LBB1_2:                                # =>This Inner Loop Header: Depth=1
	neg	a0, s5
	and	a0, s5, a0
	sub	s5, s5, a0
	or	a1, a0, s2
	or	a2, a0, s1
	slli	a2, a2, 1
	or	a0, a0, s0
	srli	a3, a0, 1
	mv	a0, s3
	call	solve
	add	s4, a0, s4
	bnez	s5, .LBB1_2
.LBB1_3:
	mv	a0, s4
	lw	ra, 28(sp)                      # 4-byte Folded Reload
	lw	s0, 24(sp)                      # 4-byte Folded Reload
	lw	s1, 20(sp)                      # 4-byte Folded Reload
	lw	s2, 16(sp)                      # 4-byte Folded Reload
	lw	s3, 12(sp)                      # 4-byte Folded Reload
	lw	s4, 8(sp)                       # 4-byte Folded Reload
	lw	s5, 4(sp)                       # 4-byte Folded Reload
	addi	sp, sp, 32
	ret
.Lfunc_end1:
	.size	solve, .Lfunc_end1-solve
                                        # -- End function
	.ident	"Ubuntu clang version 18.1.3 (1ubuntu1)"
	.section	".note.GNU-stack","",@progbits
	.addrsig
