# IOP CPU test (MIPS I). Results go to 0x1000 onward; ends with syscall 0x1234.
        .set noreorder
        .set noat
        .text
        .globl _start
_start:
        li    $s0, 0x1000          # results
        li    $t0, 0x2000
        li    $t1, 0x11223344
        sw    $t1, 0($t0)
        li    $t2, 7
        lw    $t2, 0($t0)          # load delay: next instruction sees old t2 (7)
        move  $t3, $t2             # t3 = 7
        move  $t4, $t2             # t4 = 0x11223344
        sw    $t3, 0($s0)
        sw    $t4, 4($s0)
        # branch delay slot executes
        li    $t5, 0
        beq   $zero, $zero, 1f
        addiu $t5, $t5, 5          # delay slot
        addiu $t5, $t5, 100        # skipped
1:      sw    $t5, 8($s0)          # 5
        # unaligned LWL/LWR reads 0x22334455..? store bytes 00..07 at 0x2010
        li    $t0, 0x2010
        li    $t1, 0x03020100
        sw    $t1, 0($t0)
        li    $t1, 0x07060504
        sw    $t1, 4($t0)
        lwl   $t6, 4($t0)          # address 0x2014, k=0... read word at 0x2011 via pair
        lwr   $t6, 1($t0)
        nop
        sw    $t6, 12($s0)         # 0x04030201
        # signed division and mfhi/mflo
        li    $t0, -7
        li    $t1, 2
        div   $zero, $t0, $t1
        mflo  $t2
        mfhi  $t3
        sw    $t2, 16($s0)         # -3
        sw    $t3, 20($s0)         # -1
        # jal / jr with delay slot
        jal   sub
        li    $a0, 9               # delay slot
        sw    $v0, 24($s0)         # 18
        # SWL/SWR unaligned store of 0xAABBCCDD at 0x2023
        li    $t0, 0x2020
        sw    $zero, 0($t0)
        sw    $zero, 4($t0)
        li    $t1, 0xAABBCCDD
        swl   $t1, 6($t0)
        swr   $t1, 3($t0)
        lw    $t2, 0($t0)
        lw    $t3, 4($t0)
        nop
        sw    $t2, 28($s0)         # 0xDD000000
        sw    $t3, 32($s0)         # 0x00AABBCC
        # sltiu / sra
        li    $t0, -16
        sra   $t1, $t0, 2
        sw    $t1, 36($s0)         # -4
        sltiu $t2, $t0, 5
        sw    $t2, 40($s0)         # 0 (unsigned compare)
        syscall 0x1234
        nop
sub:    jr    $ra
        addu  $v0, $a0, $a0        # delay slot
