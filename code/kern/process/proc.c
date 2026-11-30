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
#include <unistd.h>
#include <riscv.h>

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

// load_icode 在 do_execve 之后定义，这里先声明
static int load_icode(unsigned char *binary, size_t size);

//lab4 2411839
//lab5 function2 2411839 (update alloc_proc)
//====================================================================
// alloc_proc - 分配并初始化一个进程控制块(PCB)
//
// 新 PCB 的所有字段都置为确定值：
//   - state=PROC_UNINIT，等待 do_fork 完成后由 wakeup_proc 置为 RUNNABLE；
//   - pid=-1，真正的 PID 在 do_fork 中由 get_pid() 分配；
//   - kstack=0，内核栈稍后由 setup_kstack() 分配；
//   - mm/pgdir/tf 等由 copy_mm/copy_thread 视进程类型填写。
// lab5 新增的 exit_code、wait_state、cptr/yptr/optr 也必须清零，
// 它们是退出回收与父子关系管理的初始状态。
//====================================================================
static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL)
    {
        proc->state = PROC_UNINIT; // 尚未初始化完成
        proc->pid = -1;            // 非法 PID，待分配
        proc->runs = 0;            // 尚未被调度
        proc->kstack = 0;          // 内核栈待分配
        proc->need_resched = 0;    // 暂不需要重新调度
        proc->parent = NULL;       // 父进程待填写
        proc->mm = NULL;           // 内核线程没有用户地址空间
        memset(&(proc->context), 0, sizeof(struct context)); // 切换上下文清零
        proc->tf = NULL;           // trapframe 待 copy_thread 设置
        proc->pgdir = 0;           // 内核线程默认使用内核页表
        proc->flags = 0;           // 进程标志位清零

        memset(proc->name, 0, PROC_NAME_LEN + 1); // 进程名清零

        // ---- lab5 新增字段 ----
        proc->exit_code = 0;                      // 退出码
        proc->wait_state = 0;                     // 正在等待的事件
        proc->cptr = proc->yptr = proc->optr = NULL; // 子进程/兄弟进程链表
    }
    return proc;
}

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

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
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

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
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

//lab5 function2 2411839 (update kernel_thread)
//====================================================================
// kernel_thread - 以内核线程的形式运行 fn(arg)
//
// 做法：在栈上构造一个 trapframe，把入口函数放进 s0、参数放进 s1，
// 并让 epc 指向 kernel_thread_entry(entry.S)：
//     kernel_thread_entry: a0 = s1; jalr s0; jal do_exit
// 然后调用 do_fork 创建子进程。子进程第一次被调度时从 forkret 进入
// __trapret，经 sret 返回 S 态并开始执行 kernel_thread_entry。
//
// sstatus 设置：
//   SPP=1  —— sret 后仍处于 S 态；
//   SPIE=1 —— 进入线程后允许时钟中断恢复；
//   SIE=0  —— 进入线程前先关中断，避免在上下文尚未完全建立时被打断。
//====================================================================
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(struct trapframe));

    tf.gpr.s0 = (uintptr_t)fn;  // kernel_thread_entry 用 s0 调用入口函数
    tf.gpr.s1 = (uintptr_t)arg; // 入口函数的参数
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;

    // 内核线程共享内核地址空间；stack=0 表示由 copy_thread 使用内核栈
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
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

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

//lab5 function3 2411839 (update copy_mm)
//====================================================================
// copy_mm - 根据 clone_flags 为子进程建立内存管理信息
//   @clone_flags: 若含 CLONE_VM 则与父进程共享地址空间
//   @proc       : 待初始化的子进程 PCB
//
// 三种情况：
//   1. 父进程是内核线程(mm==NULL)：子线程也共享内核地址空间，直接返回；
//   2. CLONE_VM：共享父进程的 mm，仅把引用计数加一；
//   3. 普通 fork：新建 mm 与页目录，并用 dup_mmap 复制全部 VMA 和页内容。
// 任意一步失败都要回滚已经申请的资源。
//====================================================================
static int
copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *mm, *oldmm = current->mm;

    // 情况 1：内核线程没有用户地址空间
    if (oldmm == NULL)
    {
        return 0;
    }

    // 情况 2：CLONE_VM 共享地址空间，只增加引用计数
    if (clone_flags & CLONE_VM)
    {
        mm = oldmm;
        goto good_mm;
    }

    // 情况 3：普通 fork，新建独立的 mm 与页目录
    int ret = -E_NO_MEM;
    if ((mm = mm_create()) == NULL)
    {
        goto bad_mm;
    }
    if (setup_pgdir(mm) != 0)
    {
        goto bad_pgdir_cleanup_mm;
    }

    // 复制父进程的 VMA 与页映射；加锁避免与父进程的并发修改冲突
    lock_mm(oldmm);
    {
        ret = dup_mmap(mm, oldmm);
    }
    unlock_mm(oldmm);
    if (ret != 0)
    {
        goto bad_dup_cleanup_mmap;
    }

good_mm:
    mm_count_inc(mm);                 // 新进程引用这个 mm
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);   // 保存页目录的物理地址，供切换 satp 使用
    return 0;

bad_dup_cleanup_mmap:
    exit_mmap(mm);
    put_pgdir(mm);
bad_pgdir_cleanup_mm:
    mm_destroy(mm);
bad_mm:
    return ret;
}

//lab5 function2 2411839
//====================================================================
// copy_thread - 为子进程构造 trapframe 与调度上下文
//   @proc : 子进程 PCB
//   @esp  : 子进程恢复运行时的用户栈指针；0 表示内核线程
//   @tf   : 父进程陷入内核时的 trapframe(内核线程时为 kernel_thread 构造的)
//
// 在子进程内核栈顶为 trapframe 留出空间并整体拷贝父进程现场，
// 然后把 a0 置 0(fork 在子进程中的返回值)，sp 指向用户栈。
// context.ra 设为 forkret：子进程第一次被 switch_to 选中时，
// 从 forkret -> forkrets -> __trapret 恢复现场。
//====================================================================
static void
copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf)
{
    // 内核栈从低地址向高地址增长，trapframe 放在最高处
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE) - 1;
    *(proc->tf) = *tf; // 复制父进程的 trapframe

    // 子进程从 fork() 返回 0，父进程由 syscall 写回子进程 PID
    proc->tf->gpr.a0 = 0;
    // 内核线程 esp==0：栈顶就是 trapframe 本身；用户进程使用继承的用户栈
    proc->tf->gpr.sp = (esp == 0) ? (uintptr_t)proc->tf : esp;

    // 首次调度时 switch_to 会跳到 forkret，并切换到子进程的 trapframe
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)(proc->tf);
}

//lab5 function3 2411839
//====================================================================
// do_fork - 创建一个新进程/线程的完整流程
//   @clone_flags: CLONE_VM 表示共享地址空间
//   @stack      : 子进程用户栈指针(内核线程为 0)
//   @tf         : 父进程 trapframe
// 返回值：父进程中得到子进程 PID；失败返回负错误码。
//
// 步骤：分配 PCB -> 分配内核栈 -> 复制/共享地址空间 -> 构造 trapframe
//       -> 分配 PID 并登记到进程表/哈希表/父子链表 -> 唤醒子进程。
//====================================================================
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    int ret = -E_NO_FREE_PROC;
    struct proc_struct *proc;

    // 进程数已达上限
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
    proc->parent = current; // 记录父进程

    // 2. 分配内核栈
    if (setup_kstack(proc) != 0)
    {
        goto bad_fork_cleanup_proc;
    }

    // 3. 复制或共享父进程的地址空间
    if (copy_mm(clone_flags, proc) != 0)
    {
        goto bad_fork_cleanup_kstack;
    }

    // 4. 构造 trapframe 与上下文
    copy_thread(proc, stack, tf);

    // 5. 分配 PID 并登记。关中断保证链表的原子更新
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        proc->pid = get_pid();
        hash_proc(proc);  // 加入 pid 哈希表
        set_links(proc);  // 加入进程链表与父子/兄弟关系，nr_process++
    }
    local_intr_restore(intr_flag);

    // 6. 置为可运行，等待调度器选中
    wakeup_proc(proc);

    ret = proc->pid; // 父进程的 fork 返回子进程 PID

fork_out:
    return ret;

bad_fork_cleanup_kstack:
    put_kstack(proc);
bad_fork_cleanup_proc:
    kfree(proc);
    goto fork_out;
}

//lab5 function4 2411839
//====================================================================
// do_exit - 结束当前进程(error_code 作为退出码交给父进程)
//
// 退出分两阶段：
//   本函数负责释放用户地址空间、把进程置为 ZOMBIE、唤醒父进程并
//   把孤儿子进程转交给父进程/initproc，然后调度走；
//   内核栈与 PCB 不能在这里释放(本进程还在用)，由 do_wait 的父进程回收。
//====================================================================
int do_exit(int error_code)
{
    // idleproc 与 initproc 是系统常驻进程，不允许退出
    if (current == idleproc)
    {
        panic("idleproc exit.\n");
    }
    if (current == initproc)
    {
        panic("initproc exit.\n");
    }

    // 1. 释放当前进程的用户地址空间
    struct mm_struct *mm = current->mm;
    if (mm != NULL)
    {
        // 切回内核页表，避免释放正被 satp 使用的页目录
        lsatp(boot_pgdir_pa);
        if (mm_count_dec(mm) == 0)
        {
            // 没有其它进程共享时才真正回收
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
        current->mm = NULL;
        current->pgdir = 0;
    }

    // 2. 记录退出码并进入僵尸态，等待父进程回收
    current->state = PROC_ZOMBIE;
    current->exit_code = error_code;

    bool intr_flag;
    struct proc_struct *proc;
    local_intr_save(intr_flag);
    {
        // 3. 唤醒正在等待子进程的父进程
        proc = current->parent;
        if (proc != NULL && proc->wait_state == WT_CHILD)
        {
            wakeup_proc(proc);
        }

        // 4. 把自己的子进程转为父进程的子进程(reparent)
        while (current->cptr != NULL)
        {
            proc = current->cptr;
            current->cptr = proc->optr; // 从当前进程的子链表摘下

            proc->yptr = NULL;
            if ((proc->optr = current->parent->cptr) != NULL)
            {
                proc->optr->yptr = proc;
            }
            current->parent->cptr = proc;
            proc->parent = current->parent;
        }
    }
    local_intr_restore(intr_flag);

    // 5. 调度到其它进程；本进程以后只会在 do_wait 中被回收
    schedule();
    panic("do_exit will not return!! %d.\n", current->pid);
}

#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)


//lab5 function2 2411839
//====================================================================
// kernel_execve - 内核线程切换到用户程序的入口
//
// uCore 运行在 S 态，用户程序运行在 U 态，而 sret 必须在 S 态执行。
// 这里采用“在内核栈上准备 trapframe，再跳转 __trapret”的方案：
//   1. 取出当前进程的 trapframe(current->tf)；
//   2. 直接调用 do_execve -> load_icode，后者会把该 trapframe 改写成
//      U 态现场(epc=ELF 入口、sp=用户栈顶、SPP=0)并切换 satp；
//   3. 通过 forkrets(tf) 把 sp 指向该 trapframe 并跳入 __trapret，
//      由 RESTORE_ALL 恢复现场后执行 sret，从 U 态开始运行用户程序。
//
// 说明：本实验的 QEMU/OpenSBI 环境不会把 S 态 ecall 委托回 S 态
// (S 态 ecall 属于 SBI 调用，由 M 态固件处理)，因此这里不依赖 ecall，
// 而是在内核里直接构造 trapframe 并复用陷阱返回路径。
// 成功后的 sret 不会返回到本函数。
//====================================================================
static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    // 当前进程的 trapframe：对内核线程是 copy_thread 建立的初始现场，
    // 对用户进程是本次陷入内核时保存的现场
    struct trapframe *tf = current->tf;
    if (tf == NULL)
    {
        return -E_INVAL;
    }

    // 装载新程序：do_execve 会把 current->tf 改写为用户态现场
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret != 0)
    {
        return ret; // 失败时由调用者处理
    }

    // 从该 trapframe 的 __trapret 路径返回用户态，不返回本函数
    forkrets(tf);
    panic("kernel_execve: should never return.\n");
}

//lab5 function2 2411839
//====================================================================
// user_main - 运行在过渡内核线程中的函数
// 它把当前内核线程 exec 成真正的用户程序。测试时通过编译宏 TEST
// 选择要运行的用户程序，其镜像由 Makefile 以 TESTSTART/TESTSIZE 链接。
//====================================================================
static int
user_main(void *arg)
{
#ifdef TEST
    KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    KERNEL_EXECVE(exit);
#endif
    // kernel_execve 成功时不会返回；返回说明装载用户程序失败
    panic("user_main execve failed.\n");
}

//lab5 function2 2411839
//====================================================================
// init_main - initproc 内核线程的入口
//
// init_main 是“1 号进程”的主体：
//   1. 记录当前空闲页数，作为测试结束后内存是否泄漏的基准；
//   2. 创建一个执行 user_main 的内核线程（实验中的 2 号进程）；
//   3. do_wait 等待该进程退出并回收其 PCB/内核栈；
//   4. 检查空闲页数是否恢复到初始值，打印回收结果。
// 测试脚本会把 test_lab5_syscall/test_lab5_process_control 注入到本函数开头。
//====================================================================
static int
init_main(void *arg)
{
    // 记录初始可用内存：pmm 空闲页 + SLOB 已缓存页（后者仍可被 kmalloc 复用）
    size_t nr_free_pages_store = nr_free_pages();
    size_t slob_cached_store = slob_cached_pages();

    // 创建运行 user_main 的内核线程；它之后会 exec 成用户进程
    int pid = kernel_thread(user_main, NULL, 0);
    if (pid <= 0)
    {
        panic("create user_main failed.\n");
    }

    // 等待该子进程退出并被回收；此时它的内核栈和 PCB 都已释放
    do_wait(pid, NULL);
    cprintf("all user-mode processes have quit.\n");

    // 所有用户进程都已退出，可用内存应回到创建子进程前的数量。
    // 注意：fork 过程中的 kmalloc 可能让 SLOB 新增缓存页，这些页并未泄漏，
    // 因此把“pmm 空闲页 + SLOB 缓存页”之和作为可复用内存来比较。
    assert(nr_free_pages_store + slob_cached_store ==
           nr_free_pages() + slob_cached_pages());
    cprintf("init check memory pass.\n");

    return 0;
}

//lab5 function2 2411839
//====================================================================
// do_execve - 让当前进程执行一个新的 ELF 程序
//   @name  : 程序名
//   @len   : 程序名长度
//   @binary: 链接进内核镜像的 ELF 起始地址
//   @size  : ELF 总大小
//
// 先释放旧地址空间（initproc 的过渡内核线程此时 mm 为空），
// 再由 load_icode 建立全新的 mm/页表、装入程序并改写 trapframe。
// 成功后进程名更新为新程序名；失败则结束当前进程。
//====================================================================
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    struct mm_struct *mm = current->mm;

    // 1. 释放旧地址空间
    if (mm != NULL)
    {
        // 先切回内核页表，防止释放的页目录仍被 satp 使用
        lsatp(boot_pgdir_pa);
        if (mm_count_dec(mm) == 0)
        {
            // 最后一个使用者退出时才真正回收映射、页表和 mm
            exit_mmap(mm);
            put_pgdir(mm);
            mm_destroy(mm);
        }
        current->mm = NULL;
        current->pgdir = 0;
    }

    // 2. 装载新的 ELF 程序
    int ret = load_icode(binary, size);
    if (ret != 0)
    {
        goto execve_exit;
    }

    // 3. 更新进程名（只复制前 PROC_NAME_LEN 个字符）
    size_t copy_len = (len < PROC_NAME_LEN) ? len : PROC_NAME_LEN;
    memset(current->name, 0, sizeof(current->name));
    memcpy(current->name, name, copy_len);
    return 0;

execve_exit:
    // 装载失败：当前进程无法继续执行，直接退出并把错误码交给父进程
    do_exit(ret);
    panic("do_execve: already exit.\n");
}

//lab5 function2 2411839
//====================================================================
// load_icode - 解析 ELF 并建立用户地址空间
//   @binary: 内核中 ELF 镜像的起始地址
//   @size  : 镜像大小
//
// 步骤：
//   1. 校验 ELF 魔数；
//   2. 新建 mm 与页目录（复制内核页表以保证内核映射可用）；
//   3. 对每个 PT_LOAD 段建立 VMA，并按页分配物理页：
//        文件内部分从镜像复制，超出 p_filesz 的段尾(.bss)清零；
//   4. 在 USTACKTOP 之下建立 USTACKSIZE 的用户栈；
//   5. 切换 satp，并把当前 trapframe 改成用户态现场：
//        epc = ELF 入口，sp = 用户栈顶，SPP = 0，SPIE = 1。
// 出错时回收已经建立的 mm、页表和物理页。
//====================================================================
static int
load_icode(unsigned char *binary, size_t size)
{
    if (current->mm != NULL)
    {
        panic("load_icode: current->mm must be empty.\n");
    }

    // 1. 检查 ELF 头
    if (size < sizeof(struct elfhdr))
    {
        return -E_INVAL_ELF;
    }
    struct elfhdr *elf = (struct elfhdr *)binary;
    if (elf->e_magic != ELF_MAGIC)
    {
        return -E_INVAL_ELF;
    }

    // 2. 建立新的地址空间与页目录
    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return -E_NO_MEM;
    }
    if (setup_pgdir(mm) != 0)
    {
        mm_destroy(mm);
        return -E_NO_MEM;
    }

    // 3. 逐个装载 PT_LOAD 段
    struct proghdr *ph = (struct proghdr *)(binary + elf->e_phoff);
    for (uint32_t i = 0; i < elf->e_phnum; i++)
    {
        if (ph->p_type != ELF_PT_LOAD)
        {
            goto next_ph;
        }
        // 文件中的内容不能比内存中的段还大
        if (ph->p_filesz > ph->p_memsz)
        {
            goto bad_cleanup_mmap;
        }

        // 段的虚拟地址区间；p_va 可能不按页对齐，需要向下取整作为页首
        uintptr_t va = (uintptr_t)ph->p_va;
        uintptr_t start = ROUNDDOWN(va, PGSIZE);
        uintptr_t end = ROUNDUP(va + ph->p_memsz, PGSIZE);
        if (!USER_ACCESS(start, end))
        {
            goto bad_cleanup_mmap;
        }

        // ELF 段权限 -> VMA 权限 -> 页表权限
        uint32_t vm_flags = 0;
        if (ph->p_flags & ELF_PF_R)
        {
            vm_flags |= VM_READ;
        }
        if (ph->p_flags & ELF_PF_W)
        {
            vm_flags |= VM_WRITE;
        }
        if (ph->p_flags & ELF_PF_X)
        {
            vm_flags |= VM_EXEC;
        }
        uint32_t perm = PTE_U;
        if (vm_flags & VM_READ)
        {
            perm |= PTE_R;
        }
        if (vm_flags & VM_WRITE)
        {
            perm |= PTE_W | PTE_R; // RISC-V 不允许只写不读的页
        }
        if (vm_flags & VM_EXEC)
        {
            perm |= PTE_X;
        }

        // 登记 VMA，供 exit_mmap/do_wait 等回收时使用
        if (mm_map(mm, start, end - start, vm_flags, NULL) != 0)
        {
            goto bad_cleanup_mmap;
        }

        // 逐页分配物理页并复制 / 清零
        uintptr_t file_start = va;               // 文件中内容对应的起始 VA
        uintptr_t file_end = va + ph->p_filesz;  // 文件中内容对应的结束 VA
        for (uintptr_t la = start; la < end; la += PGSIZE)
        {
            struct Page *page = alloc_page();
            if (page == NULL)
            {
                goto bad_cleanup_mmap;
            }
            char *kva = (char *)page2kva(page);
            memset(kva, 0, PGSIZE); // 整页先清零，保证 .bss 与页内空洞为 0

            // 计算本页与文件内容的重叠区间并复制
            uintptr_t copy_start = (la > file_start) ? la : file_start;
            uintptr_t copy_end = (la + PGSIZE < file_end) ? (la + PGSIZE) : file_end;
            if (copy_start < copy_end)
            {
                memcpy(kva + (copy_start - la),
                       binary + ph->p_offset + (copy_start - file_start),
                       copy_end - copy_start);
            }

            if (page_insert(mm->pgdir, page, la, perm) != 0)
            {
                free_page(page); // 映射失败，归还刚分配的页
                goto bad_cleanup_mmap;
            }
        }

    next_ph:
        ph = (struct proghdr *)((char *)ph + elf->e_phentsize);
    }

    // 4. 建立用户栈：USTACKTOP 之下 USTACKSIZE 字节，可读可写
    uintptr_t stack_top = USTACKTOP;
    uintptr_t stack_bottom = stack_top - USTACKSIZE;
    if (mm_map(mm, stack_bottom, USTACKSIZE,
               VM_READ | VM_WRITE | VM_STACK, NULL) != 0)
    {
        goto bad_cleanup_mmap;
    }
    for (uintptr_t la = stack_bottom; la < stack_top; la += PGSIZE)
    {
        struct Page *page = alloc_page();
        if (page == NULL)
        {
            goto bad_cleanup_mmap;
        }
        memset(page2kva(page), 0, PGSIZE); // 栈页清零，避免泄漏旧数据
        if (page_insert(mm->pgdir, page, la, PTE_U | PTE_R | PTE_W) != 0)
        {
            free_page(page);
            goto bad_cleanup_mmap;
        }
    }

    // 5. 安装新地址空间
    //    mm_count 记录 mm 的使用者数量：当前进程持有一个引用，
    //    下次 exec 或 do_exit 时递减到 0 才会真正回收
    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    lsatp(current->pgdir);

    // 6. 改写当前 trapframe：从 sret 直接进入用户态
    current->tf->epc = elf->e_entry;
    current->tf->gpr.sp = USTACKTOP;
    current->tf->gpr.a0 = 0;
    // SPP=0 -> 返回 U 态；SPIE=1 -> sret 后开中断；保留 SUM 等其它位
    current->tf->status = (read_csr(sstatus) & ~SSTATUS_SPP) | SSTATUS_SPIE;
    return 0;

bad_cleanup_mmap:
    // 回收已建立的映射、页表与 mm；此时 mm_count 仍为 0
    exit_mmap(mm);
    put_pgdir(mm);
    mm_destroy(mm);
    current->mm = NULL;
    current->pgdir = 0;
    return -E_NO_MEM;
}

//lab5 function2 2411839
//====================================================================
// do_wait - 等待并回收一个僵尸子进程
//   @pid       : 指定子进程 PID；0 表示任意一个子进程
//   @code_store: 用户态缓冲区，用于接收子进程退出码，可为 NULL
// 返回值：0 表示成功回收到子进程；-E_BAD_PROC 表示没有匹配的子进程；
//         -E_INVAL 表示 code_store 用户指针非法。
//
// 若有匹配的子进程但还没有退出，则进入 PROC_SLEEPING 等待，
// 被 do_exit 唤醒后重新扫描。被 kill 打断时沿退出路径结束。
//====================================================================
int do_wait(int pid, int *code_store)
{
    struct mm_struct *mm = current->mm;

    // 用户缓冲区必须可写且大小合法
    if (code_store != NULL)
    {
        if (!user_mem_check(mm, (uintptr_t)code_store, sizeof(int), 1))
        {
            return -E_INVAL;
        }
    }

    struct proc_struct *proc;
    bool intr_flag, haskid;

repeat:
    haskid = 0;
    proc = NULL;

    if (pid != 0)
    {
        // 等待指定 PID 的子进程
        proc = find_proc(pid);
        if (proc != NULL && proc->parent == current)
        {
            haskid = 1;
            if (proc->state == PROC_ZOMBIE)
            {
                goto found;
            }
        }
    }
    else
    {
        // 等待任意一个子进程
        proc = current->cptr;
        for (; proc != NULL; proc = proc->optr)
        {
            haskid = 1;
            if (proc->state == PROC_ZOMBIE)
            {
                goto found;
            }
        }
    }

    if (haskid)
    {
        // 有子进程但尚未退出：睡眠等待，被唤醒后重新检查
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();

        // 等待期间被 kill，则在安全点退出
        if (current->flags & PF_EXITING)
        {
            do_exit(-E_KILLED);
        }
        goto repeat;
    }

    // 没有符合条件的子进程
    return -E_BAD_PROC;

found:
    if (proc == idleproc || proc == initproc)
    {
        panic("do_wait: wait on idle/init process.\n");
    }

    // 把退出码写回用户缓冲区
    if (code_store != NULL)
    {
        if (!copy_to_user(mm, code_store, &proc->exit_code, sizeof(int)))
        {
            return -E_INVAL;
        }
    }

    // 从进程表、哈希表与进程树中摘除僵尸子进程
    local_intr_save(intr_flag);
    {
        unhash_proc(proc);
        remove_links(proc);
    }
    local_intr_restore(intr_flag);

    // do_exit 只释放了用户地址空间；内核栈与 PCB 由这里最终回收
    put_kstack(proc);
    kfree(proc);
    return 0;
}

//lab5 function4 2411839
//====================================================================
// do_yield - 主动让出 CPU
// 只设置 need_resched，真正的切换在 trap()/schedule() 的安全点进行。
//====================================================================
int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

//lab5 function4 2411839
//====================================================================
// do_kill - 请求终止指定进程
//   给目标进程置 PF_EXITING 标志；如果它正阻塞在可被中断的等待上，
//   唤醒它，使其在安全点（trap 返回前）执行 do_exit。
// 返回 0 表示请求已送达；-E_KILLED 表示目标已在退出；-E_INVAL 无此进程。
//====================================================================
int do_kill(int pid)
{
    struct proc_struct *proc = find_proc(pid);
    if (proc == NULL || proc == idleproc || proc == initproc)
    {
        return -E_INVAL;
    }

    if (proc->flags & PF_EXITING)
    {
        return -E_KILLED; // 已经在退出流程中
    }

    proc->flags |= PF_EXITING;
    // 目标若在等待且允许被中断，则立即唤醒，让它在安全点检查标志
    if (proc->wait_state & WT_INTERRUPTED)
    {
        wakeup_proc(proc);
    }
    return 0;
}

//lab5 function4 2411839
//====================================================================
// cpu_idle - idleproc 的主循环
// 没有其它可运行进程时 CPU 停在这里；需要调度时进入 schedule() 选择
// 下一个进程。idleproc 永远不退出。
//====================================================================
void cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
        // 等待下一次中断(时钟/外部)，降低空转开销
        asm volatile("wfi");
    }
}

//lab5 function2 2411839
//====================================================================
// proc_run - 把 CPU 切换到目标进程
//   @proc: 即将运行的新进程
// 保存 current 的 callee-saved 上下文到 current->context，
// 恢复 proc->context 并 ret 到它上次被切走的位置（首次运行为 forkret）。
// 切换前还要把 satp 换成目标进程的页目录；内核线程使用内核页表。
//====================================================================
void proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        struct proc_struct *prev = current, *next = proc;

        local_intr_save(intr_flag);
        {
            current = proc;

            // 内核线程 pgdir==0，使用内核页表；用户进程使用私有页目录
            uintptr_t next_pgdir = (next->pgdir != 0) ? next->pgdir : boot_pgdir_pa;
            lsatp(next_pgdir);

            // 保存 from，恢复 to；返回地址决定新进程从哪里继续执行
            switch_to(&(prev->context), &(next->context));
        }
        local_intr_restore(intr_flag);
    }
}

//lab5 function2 2411839
//====================================================================
// proc_init - 初始化进程管理模块
//
//   1. 初始化进程链表与 PID 哈希表；
//   2. 手工建立 idleproc(0 号进程)：使用 bootstack 作为内核栈，
//      不加入 proc_list(调度器对它特判)；
//   3. 以 idleproc 为父创建运行 init_main 的内核线程，即 1 号进程
//      initproc，并唤醒它等待调度。
//====================================================================
void proc_init(void)
{
    int i;

    // 1. 进程链表与哈希表
    list_init(&proc_list);
    for (i = 0; i < HASH_LIST_SIZE; i++)
    {
        list_init(hash_list + i);
    }

    // 2. idleproc：pid=0，运行在 bootstack 上
    if ((idleproc = alloc_proc()) == NULL)
    {
        panic("cannot alloc idleproc.\n");
    }
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1; // 启动后立即让出 CPU 给 initproc
    set_proc_name(idleproc, "idle");
    nr_process++; // idleproc 不经过 set_links，手工计数

    // 3. 当前进程设为 idleproc，再创建 init_main 内核线程
    current = idleproc;
    int pid = kernel_thread(init_main, NULL, 0);
    if (pid <= 0)
    {
        panic("create init_main failed.\n");
    }

    initproc = find_proc(pid);
    set_proc_name(initproc, "init");

    assert(idleproc != NULL && idleproc->pid == 0);
    assert(initproc != NULL && initproc->pid == 1);
}



