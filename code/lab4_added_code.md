# Lab4 添加代码总表

学号：**2411839**（所有 `YOUR CODE` 位置均已替换为学号标记 `2411839`）。

代码中添加位置均以醒目注释标记，形如：
`//lab2 2411839` / `//lab3 2411839` / `//LAB4 function1 2411839` / `//LAB4 function2 2411839` / `//LAB4 function3 2411839`。

---

## 一、lab4 本实验新增代码

### 功能模块一：虚拟内存页操作（`kern/mm/pmm.c`，标记 `LAB4 function1`）

| 函数 | 位置 | 作用 |
| --- | --- | --- |
| `page_remove_pte` | pmm.c:289 | 撤销单个页表项：引用计数减一，归零则释放物理页，清空 PTE 并刷新 TLB |
| `page_insert` | pmm.c:305 | 建立/更新线性地址到物理页的映射；处理同页重映射与跨页覆盖，返回 `-E_NO_MEM` / `0` |
| `page_remove` | pmm.c:331 | 幂等地删除线性地址上的映射 |

### 功能模块二：进程/线程创建与初始化（`kern/process/proc.c`，标记 `LAB4 function2`）

| 函数 | 位置 | 作用 |
| --- | --- | --- |
| `alloc_proc` | proc.c:227 | 分配并初始化 PCB：state=UNINIT、pid=-1、context/tf/mm/pgdir 等字段清零 |
| `copy_mm` | proc.c:256 | 复制/共享父进程地址空间；内核线程（oldmm==NULL）直接共享内核页表返回 0 |
| `copy_thread` | proc.c:274 | 在栈顶构造 trapframe，设置 context.ra=forkret、context.sp=tf |
| `do_fork` | proc.c:295 | 完整创建流程：alloc_proc → setup_kstack → copy_mm → copy_thread → 分配 pid/入表 → wakeup |
| `kernel_thread` | proc.c:359 | 构造 trapframe（s0=fn, s1=arg, status/epc），调用 do_fork 创建内核线程 |
| `proc_init` | proc.c:383 | 建立 idleproc（pid=0）与 initproc（init_main），idleproc 不入 proc_list |

### 功能模块三：进程调度

| 函数 | 位置 | 作用 |
| --- | --- | --- |
| `cpu_idle` | proc.c:422 | 空闲循环，`need_resched` 时调用 `schedule()` |
| `proc_run` | proc.c:432 | 关中断更新 current、写 sscratch、`switch_to` 切换上下文 |
| `switch_to` | `kern/process/switch.S` | 汇编：保存/恢复 `struct context`（ra/sp/s0~s11） |
| `schedule` | `kern/schedule/sched.c:13` | FIFO/Round-Robin 查找下一个 RUNNABLE 进程，否则回落 idleproc |

---

## 二、lab2 / lab3 依赖代码（指导书要求补齐）

### lab2 —— Best-Fit 物理内存管理

| 文件 | 函数 / 内容 | 标记 | 作用 |
| --- | --- | --- | --- |
| `kern/mm/default_pmm.c` | `default_init` | `lab2 2411839` | 初始化空闲链表、nr_free=0 |
| 同上 | `default_init_memmap` | `lab2 2411839` | 建立初始空闲块并按地址升序插入链表 |
| 同上 | `default_alloc_pages` | `lab2 2411839` | **Best-Fit**：选 property≥n 且最小的块分配 |
| 同上 | `default_free_pages` | `lab2 2411839` | 释放并合并相邻空闲块 |
| 同上 | `default_nr_free_pages` | `lab2 2411839` | 返回空闲页数 |
| 同上 | `default_pmm_manager` 实例 | `lab2 2411839` | 注册 Best-Fit 管理器（name="best_fit_pmm_manager"） |
| `kern/mm/best_fit_pmm.h` | **新建** 头文件 | `lab4` | 共享 `free_area`，定义 `free_list`/`nr_free` 宏 |
| `kern/mm/pmm.c` | `page_init` | `lab2 2411839` | 依 DTB 探测建立 Page 数组，保留已用页，把空闲页交给分配器 |

### lab3 —— 中断/异常处理

| 文件 | 函数 / 内容 | 标记 | 作用 |
| --- | --- | --- | --- |
| `kern/trap/trap.c` | `SHUTDOWN_AFTER` 宏 | `lab3 2411839` | 累计打印 10 次 "100 ticks" 后关机 |
| 同上 | `instruction_length` | `lab3 2411839` | 依指令编码返回 4/2 字节，用于跳过非法指令/断点 |
| 同上 | `interrupt_handler` | `lab3 2411839` | 处理时钟中断：续设时钟、计数、输出、到点关机 |
| 同上 | `exception_handler` | `lab3 2411839` | 非法指令/断点修正 epc，其余 dump trapframe |
| `kern/trap/trapentry.S` | `RESTORE_ALL` 宏 | `lab3 2411839` | 恢复 sstatus/sepc 与全部通用寄存器（sp 最后恢复） |
| 同上 | `__alltraps` 主体 | `lab3 2411839` | `move a0, sp` + `jal trap` 分发 |

---

## 三、骨架 bug 修复（非实验内容，为通过编译）

| 文件 | 修复 | 说明 |
| --- | --- | --- |
| `kern/mm/kmalloc.c:92` | `kva2page((void *)kva)` | `unsigned long` 传给 `void *` 参数触发 `-Wint-conversion` 错误 |
| `kern/process/proc.c` | `proc->pgdir = 0` | `pgdir` 为 `uintptr_t`，不能赋 `NULL` |

---

## 四、关键设计说明

1. **Best-Fit 而非 First-Fit**：骨架的 `best_fit_check` 断言 `p0 + 4 == p1`，只有 Best-Fit（选最小满足块）能在 `free_pages(p0+1,2)`、`free_pages(p0+4,1)` 后把 1 页块分到 `p0+4` 而不是 first-fit 的 `p0+1`。
2. **idleproc 不入 proc_list**：仅 `do_fork` 会 `list_add` 到 `proc_list`，`idleproc` 手工 `nr_process++` 但不入链表，因此 `schedule` 只会选中 `initproc`，不会切回 idleproc。
3. **内核线程返回路径**：`copy_thread` 设置 `context.ra=forkret`、`context.sp=tf`，首次 `switch_to` 后跳 `forkret → forkrets → __trapret`，经 `sret` 进入 `kernel_thread_entry`，取出 s0(fn)/s1(arg) 执行。
4. **`RESTORE_ALL` 顺序**：必须先恢复 sstatus/sepc，再恢复通用寄存器，最后恢复 sp（因为此前的 `LOAD` 都以 sp 为基址）。
