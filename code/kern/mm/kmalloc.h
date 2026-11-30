#ifndef __KERN_MM_KMALLOC_H__
#define __KERN_MM_KMALLOC_H__

#include <defs.h>

#define KMALLOC_MAX_ORDER 10

void kmalloc_init(void);

void *kmalloc(size_t n);
void kfree(void *objp);

size_t kallocated(void);

// 返回 SLOB 从物理内存分配器获得并缓存在内部空闲链表中的页数。
// 这些页仍然可被 kmalloc 复用，并不属于泄漏，做内存检查时需要计入。
size_t slob_cached_pages(void);

#endif /* !__KERN_MM_KMALLOC_H__ */
