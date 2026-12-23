#include <paging.h>
#include <pmm.h>
#include <event.h>
#include <printk.h>

#define PD_ENTRIES      1024u
#define PT_ENTRIES      1024u
#define PAGE_PRESENT    0x1u
#define PAGE_RW         0x2u
#define PAGE_USER       0x4u

/* 一个页目录 + 一个页表，静态页对齐（链接脚本 .bss 4K 对齐）。
 * 页表覆盖 0..4MB，其中前 512 项 identity map 低 2MB，后 512 项按需填。 */
static uint32_t page_dir[PD_ENTRIES] __attribute__((aligned(4096)));
static uint32_t page_table[PT_ENTRIES] __attribute__((aligned(4096)));
static uint32_t demand_count = 0;

static inline uint32_t paddr_of(void *v) { return (uint32_t)v; }

void paging_init(void)
{
    for (uint32_t i = 0; i < PD_ENTRIES; i++) page_dir[i] = 0;
    for (uint32_t i = 0; i < PT_ENTRIES; i++) page_table[i] = 0;

    /* 页表前 512 项：identity map 0..2MB，可读写、present */
    for (uint32_t i = 0; i < 512u; i++) {
        page_table[i] = (i * 0x1000u) | PAGE_PRESENT | PAGE_RW;
    }
    /* 页目录项 0 指向页表；页表物理地址 = 静态地址（低半 identity）。
     * 必须设 USER 位：x86 要求用户态访问时【页目录项和页表项的 U/S 都为 1】，
     * 否则 Ring3 取指即使页表项有 USER 也会被目录层拒绝 -> #PF ERR=0x5。 */
    page_dir[0] = paddr_of(page_table) | PAGE_PRESENT | PAGE_RW | PAGE_USER;

    /* CR3 = 页目录物理地址；置 CR0.PG 开启分页 */
    __asm__ volatile ("mov %0, %%cr3" :: "r"(paddr_of(page_dir)));
    uint32_t cr0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000u;          /* PG bit */
    __asm__ volatile ("mov %0, %%cr0" :: "r"(cr0));

    printk("[OK] Paging: identity 0..2MB + demand area 2..4MB\n");
}

int paging_handle_fault(uint32_t vaddr, uint32_t err_code)
{
    return paging_handle_fault_ex(vaddr, err_code, 1);
}

int paging_handle_fault_ex(uint32_t vaddr, uint32_t err_code, int post_event)
{
    uint32_t pdi = vaddr >> 22;
    uint32_t pti = (vaddr >> 12) & 0x3FFu;

    /* 本内核只映射 0..4MB，页目录项 0 覆盖全部；越界视为非预期 */
    if (pdi != 0u) return 0;

    uint32_t phys = pmm_alloc_page();
    if (!phys) return 0;

    /* 若该 PTE 已有映射，说明是权限错误而非缺页，交给 panic */
    if (page_table[pti] & PAGE_PRESENT) {
        pmm_free_page(phys);
        return 0;
    }

    page_table[pti] = phys | PAGE_PRESENT | PAGE_RW;
    demand_count++;

    /* 刷新 TLB：invlpg 使该线性地址的旧（空白）项失效 */
    __asm__ volatile ("invlpg (%0)" :: "r"(vaddr));

    /* 关键：把"缺页"这件事作为事件投递。事件循环里的 handler 会观测、
     * 统计、打印这次缺页——异常不再靠 IDT 直接 panic，而是汇入统一事件流。
     * v0.4.0：arg1 带 error code，一次投递携带完整上下文。
     * v0.7.0：重放时 post_event=0，避免把新事件塞回正在被重放的输入流。 */
    if (post_event) {
        event_post_ex(EVT_PAGEFAULT, vaddr, err_code, 0);
    }
    return 1;
}

/* 标记用户页：仅对 0..4MB 窗口内的页生效（本内核只覆盖页目录项 0）。
 * 用户代码页(.user)和用户栈页需设 USER 位，否则 Ring3 访问触发 #PF(ERR=0x5)。 */
void paging_mark_user_page(uint32_t vaddr)
{
    uint32_t pdi = vaddr >> 22;
    uint32_t pti = (vaddr >> 12) & 0x3FFu;
    if (pdi != 0u) return;
    if (!(page_table[pti] & PAGE_PRESENT)) {
        /* 未映射的页先分配一页建立映射（低 2MB 通常已 identity map） */
        uint32_t phys = pmm_alloc_page();
        if (!phys) return;
        page_table[pti] = phys | PAGE_PRESENT | PAGE_RW;
    }
    page_table[pti] |= PAGE_USER;
    __asm__ volatile ("invlpg (%0)" :: "r"(vaddr));
}

uint32_t paging_demand_faults(void) { return demand_count; }

/* v0.7.0：重置页表与 CR3（不打印）。全量重放时用它把"按需映射"清回初始态，
 * 之后按事件日志重新触发缺页，映射会被一模一样地重建出来。 */
void paging_reset(void)
{
    for (uint32_t i = 0; i < PD_ENTRIES; i++) page_dir[i] = 0;
    for (uint32_t i = 0; i < PT_ENTRIES; i++) page_table[i] = 0;

    for (uint32_t i = 0; i < 512u; i++) {
        page_table[i] = (i * 0x1000u) | PAGE_PRESENT | PAGE_RW;
    }
    page_dir[0] = paddr_of(page_table) | PAGE_PRESENT | PAGE_RW | PAGE_USER;

    __asm__ volatile ("mov %0, %%cr3" :: "r"(paddr_of(page_dir)));
    uint32_t cr0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000u;
    __asm__ volatile ("mov %%cr0, %0" :: "r"(cr0));

    demand_count = 0;   /* 缺页计数也回到初始态，重放时重新数一遍 */
}
