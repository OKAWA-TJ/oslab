#include <riscv.h>

//lab4 2411839
//====================================================================
// switch_to(struct context *from, struct context *to)
//   a0 = from : 保存当前进程的 callee-saved 寄存器
//   a1 = to   : 恢复目标进程的 callee-saved 寄存器
//
// struct context 的字段顺序(见 proc.h)：
//   ra, sp, s0..s11 —— 依次位于偏移 0*REGBYTES ~ 13*REGBYTES。
// 最后 ret 会跳转到 to->context.ra：
//   - 首次被调度的进程，ra = forkret，从而进入 __trapret 执行 sret；
//   - 被切走的进程再次被选中时，ra = switch_to 的返回地址，
//     相当于从 schedule() 中继续执行。
//====================================================================

.text
.globl switch_to
switch_to:
    # ---- 保存 from(a0) 的上下文 ----
    STORE ra,  0*REGBYTES(a0)
    STORE sp,  1*REGBYTES(a0)
    STORE s0,  2*REGBYTES(a0)
    STORE s1,  3*REGBYTES(a0)
    STORE s2,  4*REGBYTES(a0)
    STORE s3,  5*REGBYTES(a0)
    STORE s4,  6*REGBYTES(a0)
    STORE s5,  7*REGBYTES(a0)
    STORE s6,  8*REGBYTES(a0)
    STORE s7,  9*REGBYTES(a0)
    STORE s8, 10*REGBYTES(a0)
    STORE s9, 11*REGBYTES(a0)
    STORE s10, 12*REGBYTES(a0)
    STORE s11, 13*REGBYTES(a0)

    # ---- 恢复 to(a1) 的上下文 ----
    LOAD ra,  0*REGBYTES(a1)
    LOAD sp,  1*REGBYTES(a1)
    LOAD s0,  2*REGBYTES(a1)
    LOAD s1,  3*REGBYTES(a1)
    LOAD s2,  4*REGBYTES(a1)
    LOAD s3,  5*REGBYTES(a1)
    LOAD s4,  6*REGBYTES(a1)
    LOAD s5,  7*REGBYTES(a1)
    LOAD s6,  8*REGBYTES(a1)
    LOAD s7,  9*REGBYTES(a1)
    LOAD s8, 10*REGBYTES(a1)
    LOAD s9, 11*REGBYTES(a1)
    LOAD s10, 12*REGBYTES(a1)
    LOAD s11, 13*REGBYTES(a1)

    ret
