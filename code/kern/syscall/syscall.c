#include <unistd.h>
#include <proc.h>
#include <syscall.h>
#include <trap.h>
#include <stdio.h>
#include <pmm.h>
#include <assert.h>
#include <error.h>
#include <console.h>

// 各系统调用处理函数的声明：约定统一接收参数数组
static int sys_exit(uint64_t arg[]);
static int sys_fork(uint64_t arg[]);
static int sys_wait(uint64_t arg[]);
static int sys_exec(uint64_t arg[]);
static int sys_yield(uint64_t arg[]);
static int sys_kill(uint64_t arg[]);
static int sys_getpid(uint64_t arg[]);
static int sys_putc(uint64_t arg[]);
static int sys_pgdir(uint64_t arg[]);

// 系统调用分发表：下标即系统调用号(libs/unistd.h)
static int (*syscalls[])(uint64_t arg[]) = {
    [SYS_exit]              sys_exit,
    [SYS_fork]              sys_fork,
    [SYS_wait]              sys_wait,
    [SYS_exec]              sys_exec,
    [SYS_yield]             sys_yield,
    [SYS_kill]              sys_kill,
    [SYS_getpid]            sys_getpid,
    [SYS_putc]              sys_putc,
    [SYS_pgdir]             sys_pgdir,
};

#define NUM_SYSCALLS        ((sizeof(syscalls)) / (sizeof(syscalls[0])))

//lab5 function1 2411839
//====================================================================
// lab5：系统调用接口
//
// 用户库(user/libs/syscall.c)的约定：
//   a0 = 系统调用号，a1 ~ a5 = 最多 5 个参数，ecall 进入内核。
// 内核在 exception_handler() 中处理 CAUSE_USER_ECALL：
//   tf->epc += 4;  syscall();
// syscall() 从 current->tf 取出参数，按编号分发，并把返回值写回 a0，
// 这样 sret 回到用户态时 a0 就是系统调用的结果。
//====================================================================

// sys_exit - 结束当前进程，error_code 交给父进程
static int
sys_exit(uint64_t arg[])
{
    return do_exit((int)arg[0]);
}

// sys_fork - 复制当前进程
//   stack : 子进程恢复运行时的用户栈指针(继承父进程的 sp)
//   tf    : 父进程陷入内核时保存的 trapframe，子进程将从它恢复现场
static int
sys_fork(uint64_t arg[])
{
    struct trapframe *tf = current->tf;
    uintptr_t stack = tf->gpr.sp;
    return do_fork(0, stack, tf);
}

// sys_wait - 等待子进程退出
//   arg[0]: 指定 pid；0 表示任意子进程
//   arg[1]: 用户态退出码缓冲区指针，可为 NULL
static int
sys_wait(uint64_t arg[])
{
    int pid = (int)arg[0];
    int *store = (int *)arg[1];
    return do_wait(pid, store);
}

// sys_exec - 装载并执行新的 ELF 程序
//   arg[0]: 程序名(内核地址)
//   arg[1]: 程序名长度
//   arg[2]: ELF 镜像起始地址
//   arg[3]: ELF 镜像大小
static int
sys_exec(uint64_t arg[])
{
    const char *name = (const char *)arg[0];
    size_t len = (size_t)arg[1];
    unsigned char *binary = (unsigned char *)arg[2];
    size_t size = (size_t)arg[3];
    return do_execve(name, len, binary, size);
}

// sys_yield - 主动让出 CPU
static int
sys_yield(uint64_t arg[])
{
    return do_yield();
}

// sys_kill - 请求终止指定进程
static int
sys_kill(uint64_t arg[])
{
    return do_kill((int)arg[0]);
}

// sys_getpid - 返回当前进程 PID
static int
sys_getpid(uint64_t arg[])
{
    return current->pid;
}

// sys_putc - 通过内核控制台输出一个字符(用户态 cprintf 的底层)
static int
sys_putc(uint64_t arg[])
{
    cons_putc((int)arg[0]);
    return 0;
}

// sys_pgdir - 打印当前进程页表，用于观察虚拟地址映射
static int
sys_pgdir(uint64_t arg[])
{
    print_pgdir();
    return 0;
}

// syscall - 系统调用总入口
//   由 exception_handler() 在处理 CAUSE_USER_ECALL/CAUSE_SUPERVISOR_ECALL 时调用。
//   从 current->tf 的 a0 取系统调用号，a1~a5 取参数；
//   非法/未实现的编号返回 -E_INVAL，结果统一写回 a0。
void syscall(void)
{
    struct trapframe *tf = current->tf;
    uint64_t arg[5];
    int num = (int)tf->gpr.a0;

    if (num >= 0 && num < NUM_SYSCALLS && syscalls[num] != NULL)
    {
        // 取出 a1 ~ a5 五个参数
        arg[0] = tf->gpr.a1;
        arg[1] = tf->gpr.a2;
        arg[2] = tf->gpr.a3;
        arg[3] = tf->gpr.a4;
        arg[4] = tf->gpr.a5;

        // 分发并写回返回值(可能是负的错误码)
        tf->gpr.a0 = syscalls[num](arg);
    }
    else
    {
        // 编号越界或该编号没有注册处理函数
        tf->gpr.a0 = -E_INVAL;
    }
}
