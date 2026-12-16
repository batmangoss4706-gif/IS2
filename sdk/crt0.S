# Minimal start-up code for homebrew built with sdk/build.sh. Mirrors what the
# real PS2 SDK does: clear BSS, ask the kernel for a stack and our arguments,
# then call main(argc, argv).
    .set noreorder
    .section .text.start, "ax"
    .globl _start
_start:
    la    $gp, _gp
    la    $sp, _stack_top
    la    $t0, _bss_start
    la    $t1, _end
1:  beq   $t0, $t1, 2f
    nop
    sb    $zero, 0($t0)
    b     1b
    addiu $t0, $t0, 1
2:  la    $a0, _gp            # SetupThread(gp, stack=-1 (top of RAM), size, args, root)
    li    $a1, -1
    li    $a2, 0x10000
    la    $a3, _args
    move  $t0, $zero
    li    $v1, 0x3C
    syscall
    move  $sp, $v0
    la    $t1, _args
    lw    $a0, 0($t1)         # argc
    jal   main
    addiu $a1, $t1, 4         # argv (in the delay slot)
    move  $a0, $v0
    li    $v1, 4              # kernel Exit()
    syscall
3:  b     3b
    nop

    .section .data
    .align 4
    .globl _args
_args:                        # { int argc; char* argv[16]; char payload[256]; }
    .space 4 + 16 * 4 + 256
