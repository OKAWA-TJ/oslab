#include <defs.h>
#include <mmu.h>
#include <memlayout.h>
#include <clock.h>
#include <trap.h>
#include <riscv.h>
#include <stdio.h>
#include <assert.h>
#include <console.h>
#include <vmm.h>
#include <kdebug.h>
#include <unistd.h>
#include <syscall.h>
#include <error.h>
#include <sched.h>
#include <sync.h>
#include <sbi.h>

#define TICK_NUM 100

static void print_ticks()
{
    cprintf("%d ticks\n", TICK_NUM);
#ifdef DEBUG_GRADE
    cprintf("End of Test.\n");
    panic("EOT: kernel seems ok.");
#endif
}

/* idt_init - initialize IDT to each of the entry points in kern/trap/vectors.S */
void idt_init(void)
{
    extern void __alltraps(void);
    /* Set sscratch register to 0, indicating to exception vector that we are
     * presently executing in the kernel */
    write_csr(sscratch, 0);
    /* Set the exception vector address */
    write_csr(stvec, &__alltraps);
    /* Allow kernel to access user memory */
    set_csr(sstatus, SSTATUS_SUM);
}

/* trap_in_kernel - test if trap happened in kernel */
bool trap_in_kernel(struct trapframe *tf)
{
    return (tf->status & SSTATUS_SPP) != 0;
}

void print_trapframe(struct trapframe *tf)
{
    cprintf("trapframe at %p\n", tf);
    // cprintf("trapframe at 0x%x\n", tf);
    print_regs(&tf->gpr);
    cprintf("  status   0x%08x\n", tf->status);
    cprintf("  epc      0x%08x\n", tf->epc);
    cprintf("  tval 0x%08x\n", tf->tval);
    cprintf("  cause    0x%08x\n", tf->cause);
}

void print_regs(struct pushregs *gpr)
{
    cprintf("  zero     0x%08x\n", gpr->zero);
    cprintf("  ra       0x%08x\n", gpr->ra);
    cprintf("  sp       0x%08x\n", gpr->sp);
    cprintf("  gp       0x%08x\n", gpr->gp);
    cprintf("  tp       0x%08x\n", gpr->tp);
    cprintf("  t0       0x%08x\n", gpr->t0);
    cprintf("  t1       0x%08x\n", gpr->t1);
    cprintf("  t2       0x%08x\n", gpr->t2);
    cprintf("  s0       0x%08x\n", gpr->s0);
    cprintf("  s1       0x%08x\n", gpr->s1);
    cprintf("  a0       0x%08x\n", gpr->a0);
    cprintf("  a1       0x%08x\n", gpr->a1);
    cprintf("  a2       0x%08x\n", gpr->a2);
    cprintf("  a3       0x%08x\n", gpr->a3);
    cprintf("  a4       0x%08x\n", gpr->a4);
    cprintf("  a5       0x%08x\n", gpr->a5);
    cprintf("  a6       0x%08x\n", gpr->a6);
    cprintf("  a7       0x%08x\n", gpr->a7);
    cprintf("  s2       0x%08x\n", gpr->s2);
    cprintf("  s3       0x%08x\n", gpr->s3);
    cprintf("  s4       0x%08x\n", gpr->s4);
    cprintf("  s5       0x%08x\n", gpr->s5);
    cprintf("  s6       0x%08x\n", gpr->s6);
    cprintf("  s7       0x%08x\n", gpr->s7);
    cprintf("  s8       0x%08x\n", gpr->s8);
    cprintf("  s9       0x%08x\n", gpr->s9);
    cprintf("  s10      0x%08x\n", gpr->s10);
    cprintf("  s11      0x%08x\n", gpr->s11);
    cprintf("  t3       0x%08x\n", gpr->t3);
    cprintf("  t4       0x%08x\n", gpr->t4);
    cprintf("  t5       0x%08x\n", gpr->t5);
    cprintf("  t6       0x%08x\n", gpr->t6);
}

extern struct mm_struct *check_mm_struct;

//lab3 2411839
//====================================================================
// lab3：interrupt_handler / exception_handler
//   instruction_length —— 按指令编码判断长度，用于跳过触发异常的指令
//   interrupt_handler  —— 中断处理(scause 最高位为 1)，重点是时钟中断
//   exception_handler  —— 异常处理(scause 最高位为 0)，lab5 扩展了
//                          用户态 ecall 与用户态访存错误
//====================================================================

// instruction_length - 返回 epc 处指令的字节长度
//   RISC-V 指令最低 2 位 == 0b11 表示 4 字节指令，否则为 2 字节压缩指令。
//   非法指令/断点既可能是 4 字节也可能被压缩，因此不能一律 +4。
static inline uintptr_t
instruction_length(uintptr_t epc)
{
    uint16_t instr = *(volatile uint16_t *)epc;
    return (instr & 0x3) == 0x3 ? 4 : 2;
}

// interrupt_handler - 处理中断（scause 最高位为 1）
void interrupt_handler(struct trapframe *tf)
{
    // 去掉 scause 的 bit63(中断标志)，得到纯中断编号
    intptr_t cause = (tf->cause << 1) >> 1;

    switch (cause)
    {
        case IRQ_U_SOFT:
            cprintf("User software interrupt\n");
            break;
        case IRQ_S_SOFT:
            cprintf("Supervisor software interrupt\n");
            break;
        case IRQ_H_SOFT:
            cprintf("Hypervisor software interrupt\n");
            break;
        case IRQ_M_SOFT:
            cprintf("Machine software interrupt\n");
            break;
        case IRQ_U_TIMER:
            cprintf("User timer interrupt\n");
            break;
        case IRQ_S_TIMER: // S 态时钟中断
            // 1) 设置下一次时钟事件，否则时钟中断只触发一次
            clock_set_next_event();
            // 2) 累计 tick 数
            ticks++;
            // 3) 每 TICK_NUM 次(约 1 秒)打印一次统计
            if (ticks % TICK_NUM == 0)
            {
                print_ticks();
            }
            // 4) 标记需要重新调度，让调度器在陷阱返回前选择新进程
            if (current != NULL)
            {
                current->need_resched = 1;
            }
            break;
        case IRQ_H_TIMER:
            cprintf("Hypervisor timer interrupt\n");
            break;
        case IRQ_M_TIMER:
            cprintf("Machine timer interrupt\n");
            break;
        case IRQ_U_EXT:
            cprintf("User external interrupt\n");
            break;
        case IRQ_S_EXT:
            cprintf("Supervisor external interrupt\n");
            break;
        case IRQ_H_EXT:
            cprintf("Hypervisor external interrupt\n");
            break;
        case IRQ_M_EXT:
            cprintf("Machine external interrupt\n");
            break;
        default:
            cprintf("Unknown interrupt: cause %ld\n", cause);
            print_trapframe(tf);
            break;
    }
}

// 用户态发生无法恢复的访存/取指错误时，终止该进程：
//   在用户态触发 -> do_exit(-E_KILLED)，由父进程回收；
//   在内核态触发 -> 说明内核自身有 bug，dump 现场后 panic。
static void
kill_current_on_fault(struct trapframe *tf, const char *msg)
{
    cprintf("%s at 0x%lx\n", msg, tf->tval);
    if (!trap_in_kernel(tf))
    {
        do_exit(-E_KILLED);
    }
    print_trapframe(tf);
    panic("kernel fault: %s", msg);
}

/* exception_handler - 处理异常（scause 最高位为 0）
 * lab5 的关键扩展：
 *   - CAUSE_USER_ECALL      : 用户态 ecall，epc + 4 后进入 syscall()；
 *   - CAUSE_SUPERVISOR_ECALL: 内核态 ecall（kernel_execve 使用），同样分发；
 *   - 用户态 load/store 访问错误：直接终止进程，而不是死循环重试。
 */
void exception_handler(struct trapframe *tf)
{
    switch (tf->cause)
    {
        case CAUSE_MISALIGNED_FETCH:
            cprintf("Instruction address misaligned at 0x%lx\n", tf->epc);
            tf->epc += instruction_length(tf->epc);
            break;
        case CAUSE_FETCH_ACCESS:
            kill_current_on_fault(tf, "Instruction access fault");
            break;
        case CAUSE_ILLEGAL_INSTRUCTION:
            cprintf("Illegal instruction at 0x%lx\n", tf->epc);
            tf->epc += instruction_length(tf->epc); // 跳过非法指令
            break;
        case CAUSE_BREAKPOINT:
            cprintf("Breakpoint at 0x%lx\n", tf->epc);
            tf->epc += instruction_length(tf->epc); // 跳过 ebreak
            break;
        case CAUSE_MISALIGNED_LOAD:
            kill_current_on_fault(tf, "Load address misaligned");
            break;
        case CAUSE_LOAD_ACCESS:
            kill_current_on_fault(tf, "Load access fault");
            break;
        case CAUSE_MISALIGNED_STORE:
            kill_current_on_fault(tf, "Store address misaligned");
            break;
        case CAUSE_STORE_ACCESS:
            kill_current_on_fault(tf, "Store access fault");
            break;

        case CAUSE_USER_ECALL: // 用户态系统调用
            // ecall 是 4 字节指令；epc 指向它，返回时应指向下一条指令
            tf->epc += 4;
            syscall(); // 根据 a0 中的系统调用号分发，结果写回 tf->gpr.a0
            break;

        case CAUSE_SUPERVISOR_ECALL: // 内核态 ecall（kernel_execve）
            tf->epc += 4;
            syscall();
            break;

        default:
            // 未知异常：打印现场；用户进程直接终止，内核态则 panic
            cprintf("Unknown exception: cause %ld\n", (long)tf->cause);
            if (!trap_in_kernel(tf))
            {
                do_exit(-E_KILLED);
            }
            print_trapframe(tf);
            panic("unknown kernel exception");
            break;
    }
}


static inline void trap_dispatch(struct trapframe *tf)
{
    if ((intptr_t)tf->cause < 0)
    {
        // interrupts
        interrupt_handler(tf);
    }
    else
    {
        // exceptions
        exception_handler(tf);
    }
}

/* *
 * trap - handles or dispatches an exception/interrupt. if and when trap() returns,
 * the code in kern/trap/trapentry.S restores the old CPU state saved in the
 * trapframe and then uses the iret instruction to return from the exception.
 * */
void trap(struct trapframe *tf)
{
    // dispatch based on what type of trap occurred
    //    cputs("some trap");
    if (current == NULL)
    {
        trap_dispatch(tf);
    }
    else
    {
        struct trapframe *otf = current->tf;
        current->tf = tf;

        bool in_kernel = trap_in_kernel(tf);

        trap_dispatch(tf);

        current->tf = otf;
        if (!in_kernel)
        {
            if (current->flags & PF_EXITING)
            {
                do_exit(-E_KILLED);
            }
            if (current->need_resched)
            {
                schedule();
            }
        }
    }
}
