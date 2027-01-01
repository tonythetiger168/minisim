@ a7t.S - micro-benchmarks for the AArch32 cycle model (-cpumodel a7, on a
@ platform whose counter runs at the core clock: CNTVCT is the cycle). Each
@ kernel is 256 copies of one instruction pattern; the cycles it takes, less
@ the empty kernel's, divided by 256, is printed in hundredths of a cycle as
@ "NAME N"; tests/mvplat.sh compares them with the model's rules.
    .syntax unified
    .arch armv7-a
    .arch_extension idiv
    .fpu vfpv4
    .arm

    .equ UART, 0x09000000
    .equ FINISH, 0x00100000

    .text
    .global _start
_start:
    ldr sp, =0x48000000
    ldr r0, =(0xf << 20)                @ CPACR: cp10, cp11
    mcr p15, 0, r0, c1, c0, 2
    isb
    mov r0, #(1 << 30)                  @ FPEXC.EN
    vmsr fpexc, r0
    vmov.f64 d1, #1.0
    vmov.f64 d2, #1.0
    vmov.f64 d0, #1.0
    bl k_empty
    mov r4, r0                          @ the empty kernel
    .irp k, indep2, dep, load, mul, div, fadd, fmla, fdiv, ldst, tdep
    ldr r0, =chain                      @ (the load kernel's pointer chases itself)
    str r0, [r0]
    mov r1, #7
    mov r2, #3
    bl k_\k
    sub r0, r0, r4
    mov r1, #100
    mul r0, r0, r1
    add r0, r0, #128
    lsr r0, r0, #8                      @ / 256, rounded
    ldr r1, =n_\k
    bl report
    .endr
    ldr r0, =done
    bl puts
    ldr r1, =FINISH
    ldr r0, =0x5555
    str r0, [r1]
    b .

@ "NAME N\n": r1 the name, r0 the number
report:
    push {r4, r5, lr}
    mov r4, r0
    mov r0, r1
    bl puts
    ldr r1, =UART
    mov r0, #' '
    str r0, [r1]
    sub sp, sp, #16
    mov r5, sp
    add r5, r5, #15
    mov r0, #0
    strb r0, [r5]
1:  mov r2, #10
    udiv r3, r4, r2
    mls r0, r3, r2, r4
    add r0, r0, #'0'
    strb r0, [r5, #-1]!
    movs r4, r3
    bne 1b
    mov r0, r5
    bl puts
    add sp, sp, #16
    ldr r1, =UART
    mov r0, #'\n'
    str r0, [r1]
    pop {r4, r5, pc}
puts:
    ldr r1, =UART
1:  ldrb r2, [r0], #1
    cmp r2, #0
    bxeq lr
    str r2, [r1]
    b 1b
    .ltorg

@ r0 <- the best of three runs of the kernel's body, in cycles (r4, r5
@ start as r0)
    .macro kernel name, i1, i2
k_\name:
    push {r4-r11, lr}
    mov r11, #3
    mvn r10, #0
    mov r4, r0
    mov r5, r0
1:  isb
    mrrc p15, 1, r8, r9, c14
    isb
    .rept 256
    \i1
    \i2
    .endr
    isb
    mrrc p15, 1, r6, r9, c14
    isb
    sub r6, r6, r8
    cmp r6, r10
    movlo r10, r6
    subs r11, r11, #1
    bne 1b
    mov r0, r10
    pop {r4-r11, pc}
    .endm
    kernel empty
    kernel indep2, "add r4, r4, #1", "add r5, r5, #1"   @ 2 a cycle
    kernel dep, "add r4, r4, #1"   @ ALU to ALU: 1
    kernel load, "ldr r4, [r4]"   @ load to use
    kernel mul, "mul r4, r4, r4"   @ MUL
    kernel div, "sdiv r4, r4, r2"   @ SDIV
    kernel fadd, "vadd.f64 d0, d0, d1"   @ FP
    kernel fmla, "vmla.f64 d0, d1, d2"   @ VFP multiply-accumulate
    kernel fdiv, "vdiv.f64 d0, d0, d1"   @ FDIV D
    kernel ldst, "ldr r6, [r5]", "str r7, [r5, #4]"   @ one memory pipe
    .ltorg
    .thumb
    .thumb_func
k_tdep:                                              @ T32: ALU to ALU, 16-bit
    push {r4-r11, lr}
    mov r11, #3
    mvn r10, #0
1:  isb
    mrrc p15, 1, r8, r9, c14
    isb
    .rept 256
    adds r4, r4, #1
    .endr
    isb
    mrrc p15, 1, r6, r9, c14
    isb
    sub r6, r6, r8
    cmp r6, r10
    it lo
    movlo r10, r6
    subs r11, r11, #1
    bne 1b
    mov r0, r10
    pop {r4-r11, pc}
    .ltorg
    .arm

    .p2align 2
n_indep2: .asciz "indep2"
n_dep:    .asciz "dep"
n_load:   .asciz "load"
n_mul:    .asciz "mul"
n_div:    .asciz "div"
n_fadd:   .asciz "fadd"
n_fmla:   .asciz "fmla"
n_fdiv:   .asciz "fdiv"
n_ldst:   .asciz "ldst"
n_tdep:   .asciz "tdep"
done:     .asciz "a7t: done\n"
    .p2align 6
chain:    .word 0
    .space 60
