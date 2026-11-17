#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}


// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}


// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}


// do_exit - called by sys_exit
//   1. call exit_mmap & put_pgdir & mm_destroy to free the almost all memory space of process
//   2. set process' state as PROC_ZOMBIE, then call wakeup_proc(parent) to ask parent reclaim itself.
//   3. call scheduler to switch to other process
int do_exit(int error_code)
{
    panic("process exit!!.\n");
}

// init_main - the second kernel thread used to create user_main kernel threads
static int
init_main(void *arg)
{
    cprintf("this initproc, pid = %d, name = \"%s\"\n", current->pid, get_proc_name(current));
    cprintf("To U: \"%s\".\n", (const char *)arg);
    cprintf("To U: \"en.., Bye, Bye. :)\"\n");
    return 0;
}

//LAB4 function2 2411839
//====================================================================
// 功能模块二：进程/线程的创建与初始化
//   alloc_proc    —— 分配并初始化一个进程控制块(PCB)
//   proc_init     —— 建立 idleproc、initproc 两个内核线程
//   kernel_thread —— 构造 trapframe，通过 do_fork 创建一个内核线程
//   do_fork       —— 内核线程创建的完整流程
//   copy_thread   —— 设置子进程的 trapframe 与上下文
//   copy_mm       —— 复制/共享父进程的内存管理信息
//====================================================================

// alloc_proc - allocate a proc_struct & initialize its fields
static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL)
    {
        // 以下初始化保证了：即便创建失败/中途出错，PCB 各字段也处于确定状态
        proc->state = PROC_UNINIT;      // 尚未初始化
        proc->pid = -1;                 // 非法 pid，待 do_fork 分配
        proc->runs = 0;                 // 尚未被调度运行
        proc->kstack = 0;               // 内核栈由 setup_kstack 分配
        proc->need_resched = 0;         // 暂不需要重新调度
        proc->parent = NULL;            // 父进程待赋值
        proc->mm = NULL;                // 内核线程无独立地址空间
        memset(&(proc->context), 0, sizeof(struct context));  // 上下文清零
        proc->tf = NULL;                // trapframe 待 copy_thread 设置
        proc->pgdir = 0;                // 内核线程共享内核页表
        proc->flags = 0;
        memset(proc->name, 0, PROC_NAME_LEN + 1);   // 清空名字
    }
    return proc;
}

// copy_mm - build/duplicate process's mm according to clone_flags
static int
copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *oldmm = current->mm;

    // 父进程是内核线程(mm == NULL)：内核线程不拥有独立地址空间，子线程直接共享内核页表
    if (oldmm == NULL)
    {
        return 0;
    }

    // 本实验(lab4)只创建内核线程，不会走到这里。用户进程地址空间的复制
    // (mm_create / setup_pgdir / dup_mmap 等)将在 lab5 中引入。
    return -E_NO_MEM;
}

// copy_thread - setup the trapframe & context for a new thread, so that when
//               the thread is first scheduled it runs from forkret() then
//               forkrets() restores the trapframe and jumps to kernel_thread_entry.
static void
copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf)
{
    // 在内核栈顶部向低地址方向留出一个 trapframe
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *(proc->tf) = *tf;                  // 拷贝父进程构造的 trapframe

    // fork 系统调用的返回值：子进程为 0
    proc->tf->gpr.a0 = 0;
    // esp == 0 表示内核线程，栈顶即 trapframe 自身；否则使用用户栈地址
    proc->tf->gpr.sp = (esp == 0) ? (uintptr_t)proc->tf : esp;

    // 首次被调度时 switch_to 恢复该上下文：
    //   ra = forkret  -> 跳到 forkret，进而 forkrets -> __trapret
    //   sp = proc->tf -> 让 __trapret 从这块 trapframe 恢复现场
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)(proc->tf);
}

// do_fork - the complete flow of creating a new kernel thread/process
int
do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    int ret = -E_NO_FREE_PROC;
    struct proc_struct *proc;

    // 进程数量已达上限
    if (nr_process >= MAX_PROCESS)
    {
        goto fork_out;
    }

    ret = -E_NO_MEM;
    // 1. 分配并初始化 PCB
    if ((proc = alloc_proc()) == NULL)
    {
        goto fork_out;
    }
    proc->parent = current;              // 记录父进程

    // 2. 为子进程分配内核栈
    if (setup_kstack(proc) != 0)
    {
        goto bad_fork_cleanup_proc;
    }

    // 3. 复制/共享父进程的内存管理信息(内核线程直接共享)
    if (copy_mm(clone_flags, proc) != 0)
    {
        goto bad_fork_cleanup_kstack;
    }

    // 4. 设置 trapframe 与上下文，使子进程首次被调度时从 forkret 开始执行
    copy_thread(proc, stack, tf);

    // 5. 分配 pid 并插入进程链表 / 哈希表(关中断保证原子性)
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        proc->pid = get_pid();
        hash_proc(proc);
        list_add(&proc_list, &(proc->list_link));
        nr_process++;
    }
    local_intr_restore(intr_flag);

    // 6. 唤醒子进程，等待被调度
    wakeup_proc(proc);

    ret = proc->pid;                     // 父进程得到子进程的 pid

fork_out:
    return ret;

bad_fork_cleanup_kstack:
    put_kstack(proc);                    // 释放内核栈
bad_fork_cleanup_proc:
    kfree(proc);                         // 释放 PCB
    goto fork_out;
}

// kernel_thread - create a kernel thread using fn(arg)
int
kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(struct trapframe));

    // 入口函数指针放入 s0，参数放入 s1，由 kernel_thread_entry 取出调用
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;

    // 构造 sstatus：SPP=1(异常返回后运行在 S 态)、SPIE=1(之后可恢复中断使能)、
    // SIE=0(进入线程前先关中断)。经 __trapret 的 sret 从 trapframe 返回后，
    // 内核线程即运行在 S 态，并能被时钟中断打断。
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;

    // sret 返回后从 kernel_thread_entry 开始执行
    tf.epc = (uintptr_t)kernel_thread_entry;

    // 内核线程共享父进程(内核)地址空间，栈由 copy_thread 依 esp==0 分配
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}

// proc_init - setup the first two kernel threads: idleproc & initproc
void
proc_init(void)
{
    int i;

    // 初始化进程链表与 pid 哈希表
    list_init(&proc_list);
    for (i = 0; i < HASH_LIST_SIZE; i++)
    {
        list_init(hash_list + i);
    }

    // 创建第 0 个进程 idleproc(内核空闲线程)，复用开机引导栈 bootstack
    if ((idleproc = alloc_proc()) == NULL)
    {
        panic("cannot alloc idleproc.\n");
    }
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;          // 需要尽快让出 CPU 给 initproc
    set_proc_name(idleproc, "idle");
    nr_process++;                        // 仅计数；idleproc 不加入 proc_list，不会被调度选中

    current = idleproc;

    // 创建第 1 个进程 initproc
    int pid = kernel_thread(init_main, "Hello world!!", 0);
    if (pid <= 0)
    {
        panic("create init_main failed.\n");
    }
    initproc = find_proc(pid);
    set_proc_name(initproc, "init");

    assert(idleproc->pid == 0);
}


//LAB4 function3 2411839
//====================================================================
// 功能模块三：进程调度
//   cpu_idle —— 空闲线程，一旦当前进程需要让出 CPU 就触发 schedule
//   proc_run —— 上下文切换到目标进程并投入运行
//====================================================================

// cpu_idle - at the end of kern_init, run the idle loop forever
void
cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}

// proc_run - make process "proc" running on cpu
// note: the previous process will be switched out and saved in its context
void
proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        struct proc_struct *prev = current, *next = proc;
        local_intr_save(intr_flag);      // 切换过程不可被中断打断
        {
            current = proc;              // 先更新 current
            // 将新进程内核栈顶存入 sscratch，供陷入/返回时使用(为 lab5 用户态做准备)
            write_csr(sscratch, next->kstack + KSTACKSIZE);
            // 切换上下文：保存 prev 现场，恢复 next 现场，返回到 next 的 ra
            switch_to(&(prev->context), &(next->context));
        }
        local_intr_restore(intr_flag);
    }
}
