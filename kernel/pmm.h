#ifndef NERVE_PMM_H
#define NERVE_PMM_H

#include <types.h>
#include <multiboot.h>

/* 物理页帧分配器（PMM）
 * 管理低 4MB 物理内存，每页 4KB，共 1024 页（与分页 identity map 窗口一致）。
 * bitmap 静态预分配、运行时零分配——与事件队列同一设计哲学。
 * 这是"第二层地基"的第一块：分页和按需映射都要向它要页。
 *
 * 注意：nerve 的 PMM 只为缺页处理提供服务，不暴露给用户态 malloc，
 *       因为 nerve 还没有用户态——这是有意的边界（见 docs/DESIGN.md）。 */

#define PMM_PAGE_SIZE   0x1000u
#define PMM_MAX_PAGES   1024u          /* 4MB / 4KB */

/* 用 multiboot 提供的内存信息初始化，标记内核/栈占用区 */
void pmm_init(multiboot_info_t *mbi);

/* v0.7.0：静默重置 PMM（等价 pmm_init 但不打印）。
 * 确定性：同样的 multiboot 信息 → 同样的 bitmap → 同样的基线，
 * 所以全量重放时"重置后的已用页数"必然等于原实例的基线。 */
void pmm_reset(multiboot_info_t *mbi);

/* 分配一页，返回物理地址；0 = 无可用页 */
uint32_t pmm_alloc_page(void);

/* 释放一页 */
void pmm_free_page(uint32_t paddr);

/* 统计（供验证脚本读取） */
uint32_t pmm_total_pages(void);
uint32_t pmm_free_pages(void);

#endif
