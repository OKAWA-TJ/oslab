#include <riscv.h>

    .altmacro
    .align 2
    .macro SAVE_ALL
    LOCAL _restore_kernel_sp
    LOCAL _save_context

    # If coming from userspace, preserve the user stack pointer and load
    # the kernel stack pointer. If we came from the kernel, sscratch
    # will contain 0, and we should continue on the current stack.
    csrrw sp, sscratch, sp
    bnez sp, _save_context

_restore_kernel_sp:
    csrr sp, sscratch
_save_context:
    addi sp, sp, -36 * REGBYTES
    # save x registers
    STORE x0, 0*REGBYTES(sp)
    STORE x1, 1*REGBYTES(sp)
    STORE x3, 3*REGBYTES(sp)
    STORE x4, 4*REGBYTES(sp)
    STORE x5, 5*REGBYTES(sp)
    STORE x6, 6*REGBYTES(sp)
    STORE x7, 7*REGBYTES(sp)
    STORE x8, 8*REGBYTES(sp)
    STORE x9, 9*REGBYTES(sp)
    STORE x10, 10*REGBYTES(sp)
    STORE x11, 11*REGBYTES(sp)
    STORE x12, 12*REGBYTES(sp)
    STORE x13, 13*REGBYTES(sp)
    STORE x14, 14*REGBYTES(sp)
    STORE x15, 15*REGBYTES(sp)
    STORE x16, 16*REGBYTES(sp)
    STORE x17, 17*REGBYTES(sp)
    STORE x18, 18*REGBYTES(sp)
    STORE x19, 19*REGBYTES(sp)
    STORE x20, 20*REGBYTES(sp)
    STORE x21, 21*REGBYTES(sp)
    STORE x22, 22*REGBYTES(sp)
    STORE x23, 23*REGBYTES(sp)
    STORE x24, 24*REGBYTES(sp)
    STORE x25, 25*REGBYTES(sp)
    STORE x26, 26*REGBYTES(sp)
    STORE x27, 27*REGBYTES(sp)
    STORE x28, 28*REGBYTES(sp)
    STORE x29, 29*REGBYTES(sp)
    STORE x30, 30*REGBYTES(sp)
    STORE x31, 31*REGBYTES(sp)

    # get sr, epc, tval, cause
    # Set sscratch register to 0, so that if a recursive exception
    # occurs, the exception vector knows it came from the kernel
    csrrw s0, sscratch, x0
    csrr s1, sstatus
    csrr s2, sepc
    csrr s3, 0x143
    csrr s4, scause

    STORE s0, 2*REGBYTES(sp)
    STORE s1, 32*REGBYTES(sp)
    STORE s2, 33*REGBYTES(sp)
    STORE s3, 34*REGBYTES(sp)
    STORE s4, 35*REGBYTES(sp)
    .endm

    .macro RESTORE_ALL

    #lab3 2411839
    #================================================================
    # RESTORE_ALL —— 从内核栈上的 trapframe 恢复处理器状态。
    #
    # 与 SAVE_ALL 严格对应，并扩展 lab5 的“返回 U 态 / 返回 S 态”两种情形：
    #   - 返回 S 态(内核线程/内核中断返回)：SPP=1，sscratch 保持 0；
    #   - 返回 U 态(用户进程)：SPP=0，必须把释放栈帧后的内核栈顶写入
    #     sscratch，下一次从 U 陷入时 SAVE_ALL 才能找到内核栈。
    #
    # 恢复顺序：先判断 SPP 并设置 sscratch，再恢复 sstatus/sepc，
    # 最后恢复通用寄存器(x1、x3~x31)与 sp(x2)。因为前面的 LOAD
    # 都以 sp 为基址，sp 必须最后恢复。
    #================================================================
    LOAD s1, 32*REGBYTES(sp)        # s1 = 保存的 sstatus
    andi s2, s1, SSTATUS_SPP        # 取 SPP 位
    bnez s2, 1f                     # SPP != 0 -> 返回 S 态，跳过 sscratch 设置

    # SPP == 0：将返回 U 态。释放当前 trapframe 后的内核栈顶写入 sscratch，
    # 供下一次用户态陷入时 SAVE_ALL 换取内核栈。
    addi s2, sp, 36*REGBYTES
    csrw sscratch, s2
1:
    csrw sstatus, s1                # 恢复 sstatus(SIE/SPP/SPIE/SUM 等)
    LOAD s2, 33*REGBYTES(sp)
    csrw sepc, s2                   # 恢复 sepc，sret 跳回该地址

    # 恢复除 x2(sp) 外的全部通用寄存器
    LOAD x1,  1*REGBYTES(sp)        # ra
    LOAD x3,  3*REGBYTES(sp)        # gp
    LOAD x4,  4*REGBYTES(sp)        # tp
    LOAD x5,  5*REGBYTES(sp)        # t0
    LOAD x6,  6*REGBYTES(sp)        # t1
    LOAD x7,  7*REGBYTES(sp)        # t2
    LOAD x8,  8*REGBYTES(sp)        # s0
    LOAD x9,  9*REGBYTES(sp)        # s1
    LOAD x10, 10*REGBYTES(sp)       # a0
    LOAD x11, 11*REGBYTES(sp)       # a1
    LOAD x12, 12*REGBYTES(sp)       # a2
    LOAD x13, 13*REGBYTES(sp)       # a3
    LOAD x14, 14*REGBYTES(sp)       # a4
    LOAD x15, 15*REGBYTES(sp)       # a5
    LOAD x16, 16*REGBYTES(sp)       # a6
    LOAD x17, 17*REGBYTES(sp)       # a7
    LOAD x18, 18*REGBYTES(sp)       # s2
    LOAD x19, 19*REGBYTES(sp)       # s3
    LOAD x20, 20*REGBYTES(sp)       # s4
    LOAD x21, 21*REGBYTES(sp)       # s5
    LOAD x22, 22*REGBYTES(sp)       # s6
    LOAD x23, 23*REGBYTES(sp)       # s7
    LOAD x24, 24*REGBYTES(sp)       # s8
    LOAD x25, 25*REGBYTES(sp)       # s9
    LOAD x26, 26*REGBYTES(sp)       # s10
    LOAD x27, 27*REGBYTES(sp)       # s11
    LOAD x28, 28*REGBYTES(sp)       # t3
    LOAD x29, 29*REGBYTES(sp)       # t4
    LOAD x30, 30*REGBYTES(sp)       # t5
    LOAD x31, 31*REGBYTES(sp)       # t6

    # 最后恢复 sp(x2)；执行后 sp 已不再指向 trapframe
    LOAD x2,  2*REGBYTES(sp)        # sp
    .endm

    .globl __alltraps
__alltraps:
    SAVE_ALL

    #lab3 2411839
    # SAVE_ALL 之后 sp 指向内核栈上的 trapframe，
    # 把它作为参数交给 C 函数 trap() 进行中断/异常分发。
    move a0, sp
    jal trap
    # sp should be the same as before "jal trap"

    .globl __trapret
__trapret:
    RESTORE_ALL
    # return from supervisor call
    sret
 
    .globl forkrets
forkrets:
    # set stack to this new process's trapframe
    move sp, a0
    j __trapret
