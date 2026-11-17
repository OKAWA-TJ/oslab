#include <list.h>
#include <sync.h>
#include <proc.h>
#include <sched.h>
#include <assert.h>

void
wakeup_proc(struct proc_struct *proc) {
    assert(proc->state != PROC_ZOMBIE && proc->state != PROC_RUNNABLE);
    proc->state = PROC_RUNNABLE;
}

//LAB4 function3 2411839
//====================================================================
// schedule - 进程调度入口：在 proc_list 中从 current 的下一个进程开始
//            顺序查找第一个 PROC_RUNNABLE 进程(FIFO / Round-Robin)，
//            若找不到可运行进程则回落到 idleproc。
//====================================================================
void
schedule(void) {
    bool intr_flag;
    list_entry_t *le, *last;
    struct proc_struct *next = NULL;
    local_intr_save(intr_flag);
    {
        current->need_resched = 0;
        // idleproc 不在 proc_list 中，从链表头开始遍历；
        // 其它情况从 current 的下一项开始，实现简单的轮转。
        last = (current == idleproc) ? &proc_list : &(current->list_link);
        le = last;
        do {
            if ((le = list_next(le)) != &proc_list) {
                next = le2proc(le, list_link);
                if (next->state == PROC_RUNNABLE) {
                    break;
                }
            }
        } while (le != last);

        // 没有可运行进程时回落到空闲线程
        if (next == NULL || next->state != PROC_RUNNABLE) {
            next = idleproc;
        }
        next->runs++;                    // 统计该进程被调度的次数
        if (next != current) {
            proc_run(next);              // 上下文切换到 next
        }
    }
    local_intr_restore(intr_flag);
}


