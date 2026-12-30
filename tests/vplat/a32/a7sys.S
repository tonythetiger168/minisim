@ a7sys.S - the a7's privileged AArch32 state on the bare board: the modes
@ and their banked registers, exception entry and return (SVC, Undefined,
@ Prefetch and Data Abort) from User mode, CPS, SRS / RFE, STM of the User
@ registers, the short-descriptor translation (sections, small pages,
@ domains, the fault status codes), ATS1CPR / PAR, the long-descriptor
@ translation (LPAE), FPEXC.EN. Prints "a7sys: all checks passed", or stops
@ with the number of the check that failed. Built by build.sh (elf/ is
@ checked in): clang --target=armv7a-none-eabi, ld.lld with link.ld.
    .syntax unified
    .arch armv7-a
    .arch_extension sec
    .arch_extension virt
    .fpu vfpv4
    .arm

    .equ UART, 0x09000000
    .equ FINISH, 0x00100000
    .equ L1, 0x40100000          @ short-descriptor first-level table (16 KiB)
    .equ L2, 0x40104000          @ a second-level table (1 KiB)
    .equ LP1, 0x40108000         @ LPAE first-level table (4 entries)
    .equ LP2, 0x40109000         @ LPAE second-level table for 0x80000000
    .equ DATA, 0x40200000        @ the pages the tests map

@ check: r0 == r1, else stop with code n
    .macro check n
    cmp r0, r1
    movne r5, r0
    movne r0, #\n
    bne fail
    .endm
    .macro expect reg, val, n
    mov r0, \reg
    ldr r1, =\val
    check \n
    .endm
@ the next fault returns to label (the handlers switch to SVC mode)
    .macro resume_at label
    ldr r0, =\label
    ldr r1, =resume
    str r0, [r1]
    .endm

    .text
    .global _start
_start:
    ldr sp, =stack_svc
    ldr r0, =vectors
    mcr p15, 0, r0, c12, c0, 0          @ VBAR
    mrc p15, 0, r0, c1, c0, 0
    bic r0, r0, #(1 << 13)              @ SCTLR.V 0: the vectors at VBAR
    mcr p15, 0, r0, c1, c0, 0
    isb

    @ 1: the reset state: Supervisor mode, A32, IRQ and FIQ masked
    mrs r0, cpsr
    and r0, r0, #0xff
    ldr r1, =0xd3
    check 1

    @ 2-5: the banked registers (CPS to IRQ, FIQ, back to SVC)
    ldr r4, =0x11112222
    mov r8, r4
    ldr r5, =stack_svc
    cps #0x12                           @ IRQ
    ldr sp, =stack_irq
    ldr lr, =0x1234
    cps #0x11                           @ FIQ
    ldr r8, =0x88888888
    ldr sp, =stack_fiq
    cps #0x13                           @ SVC
    expect sp, stack_svc, 2
    expect r8, 0x11112222, 3
    cps #0x11
    expect r8, 0x88888888, 4
    cps #0x12
    expect lr, 0x1234, 5
    cps #0x17
    ldr sp, =stack_abt
    cps #0x1b
    ldr sp, =stack_und
    cps #0x13

    @ 6-7: MSR / MRS of SPSR, MSR CPSR_c
    ldr r0, =0x600001d0
    msr spsr_fsxc, r0
    mrs r1, spsr
    check 6
    msr cpsr_c, #0xdf                   @ System mode: User's registers
    ldr sp, =stack_usr
    mrs r0, cpsr
    and r0, r0, #0x1f
    mov r1, #0x1f
    check 7
    msr cpsr_c, #0xd3

    @ 8-10: STM of the User registers from SVC; SRS / RFE
    ldr r2, =ubank
    stm r2, {r13, r14}^
    ldr r0, [r2]
    ldr r1, =stack_usr
    check 8
    ldr r0, =after_rfe
    mov lr, r0
    ldr r0, =0x800001d3                 @ SPSR: N, SVC, IRQ/FIQ masked
    msr spsr_fsxc, r0
    srsdb sp!, #0x13                    @ push LR, SPSR to the SVC stack
    ldr r0, =stack_svc - 8
    mov r1, sp
    check 9
    rfeia sp!                           @ pop PC, CPSR
    b fail
after_rfe:
    mrs r0, cpsr
    ldr r1, =0x800001d3
    check 10
    msr cpsr_f, #0

    @ 11-14: SVC from User mode: SPSR, LR_svc; Undefined from User mode
    resume_at svc_back
    ldr r0, =user_svc
    mov lr, r0
    mov r0, #0x10
    msr spsr_fsxc, r0
    movs pc, lr                         @ to User mode
svc_back:
    ldr r2, =rec
    ldr r0, [r2, #0]                    @ the vector
    mov r1, #2
    check 11
    ldr r0, [r2, #4]                    @ LR: the instruction after the SVC
    ldr r1, =user_svc + 4
    check 12
    ldr r0, [r2, #8]                    @ SPSR: User mode
    and r0, r0, #0x1f
    mov r1, #0x10
    check 13
    resume_at und_back
    ldr r0, =user_und
    mov lr, r0
    mov r0, #0x10
    msr spsr_fsxc, r0
    movs pc, lr
und_back:
    ldr r2, =rec
    ldr r0, [r2, #0]
    mov r1, #1
    check 14
    ldr r0, [r2, #4]                    @ LR_und: the UDF + 4
    ldr r1, =user_und + 4
    check 15
    ldr r0, [r2, #12]                   @ the mode the handler ran in
    mov r1, #0x1b
    check 16

    @ the short-descriptor tables: identity sections (the devices; RAM,
    @ privileged read/write), 0x80000000 through a page table (DATA page 0
    @ RW at any level, page 1 none, page 2 read-only), 0x90000000 a section
    @ in domain 1
    ldr r0, =L1
    mov r1, #0
    mov r2, #4096
1:  str r1, [r0], #4
    subs r2, r2, #1
    bne 1b
    ldr r0, =L1
    ldr r1, =0x00000c02 | (0 << 5)      @ section: AP 11 (any), domain 0
    ldr r1, =0x00100c02
    str r1, [r0, #(0x001 * 4)]          @ 0x00100000: the finisher
    ldr r1, =0x09000c02
    str r1, [r0, #(0x090 * 4)]          @ 0x09000000: the UART
    ldr r1, =0x40000402                 @ RAM: AP 01 (privileged only)
    ldr r3, =(0x400 * 4)
    add r3, r0, r3
    mov r2, #256
2:  str r1, [r3], #4
    add r1, r1, #0x100000
    subs r2, r2, #1
    bne 2b
    ldr r1, =0x40000c02                 @ 0xa0000000: the code's section again, AP 11 (User code runs there)
    add r3, r0, #(0xa00 * 4)
    str r1, [r3]
    ldr r1, =L2 | 1                     @ 0x80000000: a page table, domain 0
    add r3, r0, #(0x800 * 4)
    str r1, [r3]
    ldr r1, =DATA | 0x00000c02 | (1 << 5)  @ 0x90000000: section, domain 1
    add r3, r0, #(0x900 * 4)
    str r1, [r3]
    ldr r0, =L2
    mov r1, #0
    mov r2, #256
3:  str r1, [r0], #4
    subs r2, r2, #1
    bne 3b
    ldr r0, =L2
    ldr r1, =DATA | 0x32                @ small page, AP 11
    str r1, [r0, #0]
    ldr r1, =DATA + 0x2000 | 0x232      @ small page, AP 111 (read-only)
    str r1, [r0, #8]
    ldr r0, =L1
    mcr p15, 0, r0, c2, c0, 0           @ TTBR0
    mov r0, #0
    mcr p15, 0, r0, c2, c0, 2           @ TTBCR: N 0, short descriptors
    ldr r0, =0x1                        @ DACR: domain 0 client, domain 1 no access
    mcr p15, 0, r0, c3, c0, 0
    mcr p15, 0, r0, c8, c7, 0           @ TLBIALL
    mrc p15, 0, r0, c1, c0, 0
    orr r0, r0, #1                      @ the MMU on
    mcr p15, 0, r0, c1, c0, 0
    isb

    @ 17-18: a read and a write through the small page
    ldr r2, =0x80000000
    ldr r0, =0xcafe0001
    str r0, [r2]
    ldr r3, =DATA
    ldr r1, [r3]
    check 17
    ldr r0, [r2, #4]
    ldr r1, [r3, #4]
    check 18

    @ 19-20: a translation fault (page): DFSR 0x007, DFAR
    resume_at dabt1
    ldr r2, =0x80001010
    ldr r0, [r2]
    b fail
dabt1:
    mrc p15, 0, r0, c5, c0, 0
    ldr r1, =0x007
    check 19
    mrc p15, 0, r0, c6, c0, 0
    ldr r1, =0x80001010
    check 20
    @ 21-22: a permission fault (page) on a write: DFSR WnR | 0x00f
    resume_at dabt2
    ldr r2, =0x80002000
    ldr r0, [r2]                        @ (reads are allowed)
    str r0, [r2]
    b fail
dabt2:
    mrc p15, 0, r0, c5, c0, 0
    ldr r1, =0x80f
    check 21
    ldr r2, =rec
    ldr r0, [r2, #0]
    mov r1, #4                          @ the Data Abort vector
    check 22
    @ 23-24: a domain fault (section, domain 1): DFSR 0x019; then manager
    resume_at dabt3
    ldr r2, =0x90000000
    ldr r0, [r2]
    b fail
dabt3:
    mrc p15, 0, r0, c5, c0, 0
    ldr r1, =0x019
    check 23
    ldr r0, =0xd                        @ domain 1 manager
    mcr p15, 0, r0, c3, c0, 0
    ldr r2, =0x90000000
    ldr r0, [r2]                        @ the same RAM as 0x80000000
    ldr r1, =0xcafe0001
    check 24

    @ 25: ATS1CPR: PAR has the physical address
    ldr r0, =0x80000123
    mcr p15, 0, r0, c7, c8, 0
    isb
    mrc p15, 0, r0, c7, c4, 0
    ldr r1, =0xfffff001
    and r0, r0, r1
    ldr r1, =DATA
    check 25
    @ 26-27: User mode reading privileged RAM: a permission fault
    @ (section), from User mode, with the Data Abort's LR
    resume_at dabt4
    ldr r0, =user_load - 0x40000000 + 0xa0000000
    mov lr, r0
    mov r0, #0x10
    msr spsr_fsxc, r0
    movs pc, lr
dabt4:
    mrc p15, 0, r0, c5, c0, 0
    ldr r1, =0x00d
    check 26
    ldr r2, =rec
    ldr r0, [r2, #4]                    @ LR_abt: the load + 8
    ldr r1, =user_ld - 0x40000000 + 0xa0000000 + 8
    check 27
    @ 28: a prefetch abort: User mode branching to privileged code
    @ (the code is in RAM, AP 01) - IFSR 0x00d, LR_abt the address + 4
    resume_at pabt1
    mov r0, #0x10
    msr spsr_fsxc, r0
    ldr lr, =priv_only
    movs pc, lr
pabt1:
    mrc p15, 0, r0, c5, c0, 1
    ldr r1, =0x00d
    check 28
    mrc p15, 0, r0, c6, c0, 2           @ IFAR
    ldr r1, =priv_only
    check 37
    ldr r2, =rec
    ldr r0, [r2, #0]
    mov r1, #3
    check 29

    @ the MMU off; the long-descriptor (LPAE) tables: 1 GiB blocks for
    @ 0x00000000 (devices) and 0x40000000 (RAM), 0x80000000 through a level
    @ 2 table with one 2 MiB block (DATA's), 0xc0000000 not mapped
    mrc p15, 0, r0, c1, c0, 0
    bic r0, r0, #1
    mcr p15, 0, r0, c1, c0, 0
    isb
    ldr r0, =LP1
    ldr r1, =0x00000000 | 0x401 | (1 << 2)  @ block, AF, AttrIndx 1 (Device)
    mov r2, #0
    str r1, [r0, #0]
    str r2, [r0, #4]
    ldr r1, =0x40000000 | 0x401         @ block, AF, AttrIndx 0 (Normal)
    str r1, [r0, #8]
    str r2, [r0, #12]
    ldr r1, =LP2 | 3                    @ table
    str r1, [r0, #16]
    str r2, [r0, #20]
    mov r1, #0
    str r1, [r0, #24]
    str r2, [r0, #28]
    ldr r0, =LP2
    mov r1, #0
    mov r3, #1024
4:  str r1, [r0], #4
    subs r3, r3, #1
    bne 4b
    ldr r0, =LP2
    ldr r1, =DATA & 0xffe00000 | 0x441  @ 2 MiB block, AF, AP 01 (any level, RW)
    str r1, [r0, #0]
    str r2, [r0, #4]
    ldr r0, =0x000000ff                 @ MAIR0: attr 0 Normal WB, attr 1 Device-nGnRnE
    mcr p15, 0, r0, c10, c2, 0
    ldr r0, =LP1
    mov r1, #0
    mcrr p15, 0, r0, r1, c2             @ TTBR0 (64-bit)
    ldr r0, =0x80000000                 @ TTBCR: EAE, T0SZ 0, T1SZ 0
    mcr p15, 0, r0, c2, c0, 2
    mcr p15, 0, r0, c8, c7, 0
    mrc p15, 0, r0, c1, c0, 0
    orr r0, r0, #1
    mcr p15, 0, r0, c1, c0, 0
    isb
    @ 30: a read through the 2 MiB block (0x80200000 -> DATA)
    ldr r2, =0x80000000 | (DATA & 0x1fffff)
    ldr r0, [r2]
    ldr r1, =0xcafe0001
    check 30
    @ 31-32: a level 1 translation fault: DFSR LPAE | 0x05, DFAR
    resume_at dabt5
    ldr r2, =0xc0000040
    ldr r0, [r2]
    b fail
dabt5:
    mrc p15, 0, r0, c5, c0, 0
    ldr r1, =0x205
    check 31
    mrc p15, 0, r0, c6, c0, 0
    ldr r1, =0xc0000040
    check 32
    @ 33: a level 2 translation fault (0x80200000)
    resume_at dabt6
    ldr r2, =0x80200000
    ldr r0, [r2]
    b fail
dabt6:
    mrc p15, 0, r0, c5, c0, 0
    ldr r1, =0x206
    check 33

    @ 34-36: FPEXC.EN: VFP UNDEFINED while clear, works once set
    ldr r0, =(0xf << 20)                @ CPACR: cp10, cp11 full access
    mcr p15, 0, r0, c1, c0, 2
    isb
    mov r0, #0
    vmsr fpexc, r0
    resume_at fpu_off
    vmov.f32 s0, #1.0
    b fail
fpu_off:
    ldr r2, =rec
    ldr r0, [r2, #0]
    mov r1, #1
    check 34
    mov r0, #(1 << 30)
    vmsr fpexc, r0
    vmov.f32 s0, #1.5
    vadd.f32 s1, s0, s0
    vmov r0, s1
    ldr r1, =0x40400000                 @ 3.0
    check 35
    vmrs r0, fpexc
    mov r1, #(1 << 30)
    check 36

    ldr r0, =msg
    bl puts
    ldr r1, =FINISH
    ldr r0, =0x5555
    str r0, [r1]
    b .

fail:                                   @ r0: the check
    mov r4, r0
    ldr r0, =msgf
    bl puts
    ldr r1, =UART                       @ the check's number, two digits
    mov r0, r4
    mov r2, #0
1:  cmp r0, #10
    subhs r0, r0, #10
    addhs r2, r2, #1
    bhs 1b
    add r2, r2, #'0'
    str r2, [r1]
    add r0, r0, #'0'
    str r0, [r1]
    mov r0, #' '                        @ and the value it got, in hex
    str r0, [r1]
    mov r3, #28
2:  lsr r0, r5, r3
    and r0, r0, #15
    cmp r0, #10
    addlo r0, r0, #'0'
    addhs r0, r0, #('a' - 10)
    str r0, [r1]
    subs r3, r3, #4
    bpl 2b
    mov r0, #'\n'
    str r0, [r1]
    ldr r1, =FINISH
    ldr r0, =0x3333
    orr r0, r0, r4, lsl #16
    str r0, [r1]
    b .
puts:
    ldr r1, =UART
1:  ldrb r2, [r0], #1
    cmp r2, #0
    bxeq lr
    str r2, [r1]
    b 1b

@ User mode code: run with the MMU off, or at its alias at 0xa0000000
user_svc:
    svc #1
    b .
user_und:
    udf #0
    b .
user_load:
    ldr r1, =0x40000000
user_ld:
    ldr r0, [r1]
    b .
priv_only:
    b .

@ the vectors: record the vector, LR, SPSR and the mode; then go on in SVC
@ mode at `resume`
    .p2align 5
vectors:
    b fail
    b h_und
    b h_svc
    b h_pabt
    b h_dabt
    b fail
    b fail
    b fail
h_und:  push {r0, r1}
        mov r0, #1
        b record
h_svc:  push {r0, r1}
        mov r0, #2
        b record
h_pabt: push {r0, r1}
        mov r0, #3
        b record
h_dabt: push {r0, r1}
        mov r0, #4
record:
        ldr r1, =rec
        str r0, [r1, #0]
        str lr, [r1, #4]
        mrs r0, spsr
        str r0, [r1, #8]
        mrs r0, cpsr
        and r0, r0, #0x1f
        str r0, [r1, #12]
        pop {r0, r1}
        cps #0x13
        ldr pc, resume

    .ltorg
    .p2align 2
resume: .word fail
rec:    .space 16
ubank:  .space 8
msg:    .asciz "a7sys: all checks passed\n"
msgf:   .asciz "a7sys: FAILED check "
    .bss
    .p2align 3
    .space 1024
stack_usr:
    .space 1024
stack_irq:
    .space 1024
stack_fiq:
    .space 1024
stack_abt:
    .space 1024
stack_und:
    .space 1024
stack_svc:
