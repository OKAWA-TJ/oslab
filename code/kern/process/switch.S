#include <riscv.h>

//LAB4 function3 2411839
//====================================================================
// switch_to(struct context *from, struct context *to)
//   保存当前进程的 callee-saved 寄存器到 from，再从 to 恢复目标进程的
//   同一组寄存器。struct context 的字段顺序(见 proc.h)为：
//       ra, sp, s0, s1, s2, s3, s4, s5, s6, s7, s8, s9, s10, s11
//   即依次占用偏移 0*REGBYTES ~ 13*REGBYTES。
//   最后 ret 会跳到 to->context.ra(首次调度时是 forkret)。
//====================================================================

.text
.globl switch_to
switch_to:
    # save from's registers  (a0 = from)
    STORE ra, 0*REGBYTES(a0)
    STORE sp, 1*REGBYTES(a0)
    STORE s0, 2*REGBYTES(a0)
    STORE s1, 3*REGBYTES(a0)
    STORE s2, 4*REGBYTES(a0)
    STORE s3, 5*REGBYTES(a0)
    STORE s4, 6*REGBYTES(a0)
    STORE s5, 7*REGBYTES(a0)
    STORE s6, 8*REGBYTES(a0)
    STORE s7, 9*REGBYTES(a0)
    STORE s8, 10*REGBYTES(a0)
    STORE s9, 11*REGBYTES(a0)
    STORE s10, 12*REGBYTES(a0)
    STORE s11, 13*REGBYTES(a0)

    # restore to's registers  (a1 = to)
    LOAD ra, 0*REGBYTES(a1)
    LOAD sp, 1*REGBYTES(a1)
    LOAD s0, 2*REGBYTES(a1)
    LOAD s1, 3*REGBYTES(a1)
    LOAD s2, 4*REGBYTES(a1)
    LOAD s3, 5*REGBYTES(a1)
    LOAD s4, 6*REGBYTES(a1)
    LOAD s5, 7*REGBYTES(a1)
    LOAD s6, 8*REGBYTES(a1)
    LOAD s7, 9*REGBYTES(a1)
    LOAD s8, 10*REGBYTES(a1)
    LOAD s9, 11*REGBYTES(a1)
    LOAD s10, 12*REGBYTES(a1)
    LOAD s11, 13*REGBYTES(a1)

    ret
