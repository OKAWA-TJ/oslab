#ifndef __KERN_MM_BEST_FIT_PMM_H__
#define __KERN_MM_BEST_FIT_PMM_H__

#include <pmm.h>

//====================================================================
// [lab4] 新增头文件：Best-Fit 分配器共享的空闲区。
// free_area 在 default_pmm.c 中定义（Best-Fit 算法），这里通过宏让
// default_pmm.c 内的分配算法与测试函数(basic_check / best_fit_check)
// 使用同一份 free_list / nr_free。
//====================================================================
extern free_area_t free_area;

#define free_list (free_area.free_list)
#define nr_free (free_area.nr_free)

#endif /* !__KERN_MM_BEST_FIT_PMM_H__ */
