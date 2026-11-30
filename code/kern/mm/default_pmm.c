#include <pmm.h>
#include <list.h>
#include <string.h>
#include <default_pmm.h>

//lab2 2411839
//====================================================================
// lab2：首次适配(First-Fit)物理内存分配器
//
// 空闲物理页按“连续块”组织成一条按物理地址升序排列的双向链表：
//   free_area.free_list  —— 链表头
//   free_area.nr_free    —— 空闲页总数
// 每个连续块的首个 Page 的 property 字段记录该块包含的页数，并设置
// PG_property 标志位；块内其余 Page 的 property 为 0。
//
// 下面的宏把 free_list / nr_free 映射到 free_area 的成员，
// 使本文件内的分配算法与 basic_check/default_check 共享同一份数据。
//====================================================================
free_area_t free_area;

#define free_list (free_area.free_list)
#define nr_free (free_area.nr_free)

// default_init - 初始化空闲页链表与空闲页计数
static void
default_init(void)
{
    list_init(&free_list);
    nr_free = 0;
}

// default_init_memmap - 把 [base, base+n) 这段连续物理页登记为空闲块
//   @base: 连续物理页的首个 Page 描述符
//   @n   : 页数
// 调用前这些页应处于 Reserved 状态（由 page_init 预留），调用后：
//   - 清掉 Reserved 以外的标志、引用计数置 0；
//   - base 作为块头，property 记录块大小并置 PG_property；
//   - 把块头插入空闲链表。
static void
default_init_memmap(struct Page *base, size_t n)
{
    assert(n > 0);
    struct Page *p = base;
    for (; p != base + n; p++)
    {
        // 进入空闲管理前，所有页都应是“保留”状态
        assert(PageReserved(p));
        p->flags = p->property = 0; // 清空标志与 property
        set_page_ref(p, 0);         // 没有进程引用这些页
    }
    base->property = n;             // 块头记录连续块大小
    SetPageProperty(base);          // 标记为“空闲块头”
    nr_free += n;

    // 目前 page_init 一次就把全部空闲内存交进来，直接插到表头即可；
    // 若将来多次调用，仍能保持链表可用（顺序不影响首次适配的正确性）。
    list_add(&free_list, &(base->page_link));
}

// default_alloc_pages - 首次适配分配 n 个连续物理页
//   @n: 请求的页数
// 返回值：分配到的连续块首 Page；失败返回 NULL。
// 算法：从头遍历空闲链表，找到第一个 property >= n 的块——
// 若块比需求大，则把块首 n 页摘出，剩余部分作为新块留在原位置。
static struct Page *
default_alloc_pages(size_t n)
{
    assert(n > 0);
    if (n > nr_free)
    {
        return NULL; // 空闲页总量不足
    }

    struct Page *page = NULL;
    list_entry_t *le = &free_list;
    while ((le = list_next(le)) != &free_list)
    {
        struct Page *p = le2page(le, page_link);
        if (p->property >= n) // 首次适配：第一个足够大的块
        {
            page = p;
            break;
        }
    }

    if (page != NULL)
    {
        // 先记住前驱，便于把剩余块插回它后面
        list_entry_t *prev = list_prev(&(page->page_link));
        list_del(&(page->page_link));
        if (page->property > n)
        {
            // 大块分裂：后 n 页被分配，剩余部分成为新块头
            struct Page *p = page + n;
            p->property = page->property - n;
            SetPageProperty(p);
            list_add(prev, &(p->page_link));
        }
        nr_free -= n;
        ClearPageProperty(page); // 被分配的块头不再是空闲块
    }
    return page;
}

// default_free_pages - 释放 [base, base+n) 连续物理页并尝试合并相邻空闲块
static void
default_free_pages(struct Page *base, size_t n)
{
    assert(n > 0);
    struct Page *p = base;
    for (; p != base + n; p++)
    {
        assert(!PageReserved(p) && !PageProperty(p));
        p->flags = 0;
        set_page_ref(p, 0);
    }
    base->property = n;
    SetPageProperty(base);
    nr_free += n;

    // 按物理地址升序把该块插入空闲链表
    list_entry_t *le = &free_list;
    while ((le = list_next(le)) != &free_list)
    {
        struct Page *page = le2page(le, page_link);
        if (base < page)
        {
            // 找到第一个物理地址更大的空闲块，插在它前面
            list_add_before(le, &(base->page_link));
            break;
        }
    }
    if (le == &free_list)
    {
        // 链表为空，或 base 比所有空闲块都大：追加到链表尾部
        list_add_before(&free_list, &(base->page_link));
    }

    // 与前一个空闲块合并：前块结尾正好接上 base
    le = list_prev(&(base->page_link));
    if (le != &free_list)
    {
        p = le2page(le, page_link);
        if (p + p->property == base)
        {
            p->property += base->property;
            ClearPageProperty(base);
            list_del(&(base->page_link));
            base = p;
        }
    }

    // 与后一个空闲块合并：base 块结尾正好接上后块
    le = list_next(&(base->page_link));
    if (le != &free_list)
    {
        p = le2page(le, page_link);
        if (base + base->property == p)
        {
            base->property += p->property;
            ClearPageProperty(p);
            list_del(&(p->page_link));
        }
    }
}

// default_nr_free_pages - 返回当前空闲物理页数
static size_t
default_nr_free_pages(void)
{
    return nr_free;
}

static void
basic_check(void)
{
    struct Page *p0, *p1, *p2;
    p0 = p1 = p2 = NULL;
    assert((p0 = alloc_page()) != NULL);
    assert((p1 = alloc_page()) != NULL);
    assert((p2 = alloc_page()) != NULL);

    assert(p0 != p1 && p0 != p2 && p1 != p2);
    assert(page_ref(p0) == 0 && page_ref(p1) == 0 && page_ref(p2) == 0);

    assert(page2pa(p0) < npage * PGSIZE);
    assert(page2pa(p1) < npage * PGSIZE);
    assert(page2pa(p2) < npage * PGSIZE);

    list_entry_t free_list_store = free_list;
    list_init(&free_list);
    assert(list_empty(&free_list));

    unsigned int nr_free_store = nr_free;
    nr_free = 0;

    assert(alloc_page() == NULL);

    free_page(p0);
    free_page(p1);
    free_page(p2);
    assert(nr_free == 3);

    assert((p0 = alloc_page()) != NULL);
    assert((p1 = alloc_page()) != NULL);
    assert((p2 = alloc_page()) != NULL);

    assert(alloc_page() == NULL);

    free_page(p0);
    assert(!list_empty(&free_list));

    struct Page *p;
    assert((p = alloc_page()) == p0);
    assert(alloc_page() == NULL);

    assert(nr_free == 0);
    free_list = free_list_store;
    nr_free = nr_free_store;

    free_page(p);
    free_page(p1);
    free_page(p2);
}

// below code is used to check the first fit allocation algorithm (your EXERCISE 1)
// NOTICE: You SHOULD NOT CHANGE basic_check, default_check functions!
static void
default_check(void)
{
    int count = 0, total = 0;
    list_entry_t *le = &free_list;
    while ((le = list_next(le)) != &free_list)
    {
        struct Page *p = le2page(le, page_link);
        assert(PageProperty(p));
        count++, total += p->property;
    }
    assert(total == nr_free_pages());

    basic_check();

    struct Page *p0 = alloc_pages(5), *p1, *p2;
    assert(p0 != NULL);
    assert(!PageProperty(p0));

    list_entry_t free_list_store = free_list;
    list_init(&free_list);
    assert(list_empty(&free_list));
    assert(alloc_page() == NULL);

    unsigned int nr_free_store = nr_free;
    nr_free = 0;

    free_pages(p0 + 2, 3);
    assert(alloc_pages(4) == NULL);
    assert(PageProperty(p0 + 2) && p0[2].property == 3);
    assert((p1 = alloc_pages(3)) != NULL);
    assert(alloc_page() == NULL);
    assert(p0 + 2 == p1);

    p2 = p0 + 1;
    free_page(p0);
    free_pages(p1, 3);
    assert(PageProperty(p0) && p0->property == 1);
    assert(PageProperty(p1) && p1->property == 3);

    assert((p0 = alloc_page()) == p2 - 1);
    free_page(p0);
    assert((p0 = alloc_pages(2)) == p2 + 1);

    free_pages(p0, 2);
    free_page(p2);

    assert((p0 = alloc_pages(5)) != NULL);
    assert(alloc_page() == NULL);

    assert(nr_free == 0);
    nr_free = nr_free_store;

    free_list = free_list_store;
    free_pages(p0, 5);

    le = &free_list;
    while ((le = list_next(le)) != &free_list)
    {
        struct Page *p = le2page(le, page_link);
        count--, total -= p->property;
    }
    assert(count == 0);
    assert(total == 0);
}

// default_pmm_manager - 首次适配物理内存管理器实例，供 pmm.c 使用
const struct pmm_manager default_pmm_manager = {
    .name = "default_pmm_manager",
    .init = default_init,
    .init_memmap = default_init_memmap,
    .alloc_pages = default_alloc_pages,
    .free_pages = default_free_pages,
    .nr_free_pages = default_nr_free_pages,
    .check = default_check,
};

