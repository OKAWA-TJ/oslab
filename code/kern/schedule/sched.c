#include <list.h>
#include <sync.h>
#include <proc.h>
#include <sched.h>
#include <assert.h>

void wakeup_proc(struct proc_struct *proc)
{
    assert(proc->state != PROC_ZOMBIE);
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        if (proc->state != PROC_RUNNABLE)
        {
            proc->state = PROC_RUNNABLE;
            proc->wait_state = 0;
        }
        else
        {
            warn("wakeup runnable process.\n");
        }
    }
    local_intr_restore(intr_flag);
}

//lab4 2411839
//====================================================================
// schedule - 进程调度入口（简单的 FIFO / Round-Robin）
//   在 proc_list 中从 current 的下一个进程开始顺序查找第一个
//   PROC_RUNNABLE 进程；找不到就回落到 idleproc。
//   真正的上下文切换由 proc_run -> switch_to 完成。
//====================================================================
void schedule(void)
{
    bool intr_flag;
    list_entry_t *le, *last;
    struct proc_struct *next = NULL;

    local_intr_save(intr_flag); // 选择与切换过程必须关中断
    {
        current->need_resched = 0;

        // idleproc 不在 proc_list 中，从表头开始；否则从 current 的下一个开始，
        // 这样同一优先级的进程可以轮流运行。
        last = (current == idleproc) ? &proc_list : &(current->list_link);
        le = last;
        do
        {
            if ((le = list_next(le)) != &proc_list)
            {
                next = le2proc(le, list_link);
                if (next->state == PROC_RUNNABLE)
                {
                    break;
                }
            }
        } while (le != last);

        // 没有可运行进程时运行 idleproc 空转
        if (next == NULL || next->state != PROC_RUNNABLE)
        {
            next = idleproc;
        }
        next->runs++; // 统计被调度次数

        if (next != current)
        {
            proc_run(next); // 切换上下文
        }
    }
    local_intr_restore(intr_flag);
}
