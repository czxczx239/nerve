#ifndef NERVE_PAGING_H
#define NERVE_PAGING_H

#include <types.h>

/* 分页：identity map 低 2MB（内核与栈），2MB..4MB 作为按需映射区。
 * 低半内核，虚拟地址 = 物理地址，所以页目录/页表可直接用其静态地址作 CR3。 */

/* 初始化页目录/页表，加载 CR3，置 CR0.PG */
void paging_init(void);

/* 处理一次缺页：给 vaddr 分配物理页并建立映射。
 * err_code 来自 #PF 的 error code，随 EVT_PAGEFAULT 的 arg1 一起投递，
 * 让事件订阅者能分辨"缺页/权限/用户态"等来源。
 * 返回 1=成功（调用方 iret 后 fault 指令重执行即成功），0=非预期缺页。
 * 由 #PF 中断处理器同步调用——这是 x86 fault 语义的硬性要求。 */
int paging_handle_fault(uint32_t vaddr, uint32_t err_code);
/* v0.7.0：重放专用变体。post_event=0 时【不】向事件总线投递 EVT_PAGEFAULT——
 * 重放时若继续投递，会往队列和日志里塞新事件，污染重放所依据的输入。 */
int paging_handle_fault_ex(uint32_t vaddr, uint32_t err_code, int post_event);
/* 重置页表与 CR3（v0.7.0 全量重放用）。等价于重新 paging_init，
 * 但不打印。调用前应先 pmm_init 重置 PMM。 */
void paging_reset(void);

/* 页表数组的地址（诊断用）：重放时若崩在这里，需要确认它们落在
 * identity map 覆盖的 0..2MB 之内——否则 CR3 一换，指令流就断了。 */
extern uint32_t page_dir[1024];
extern uint32_t page_table[1024];

/* 把指定虚拟地址所在的 4KB 页标记为 User 权限（供 Ring3 用户代码/栈使用）。
 * 低半 identity map 下虚拟=物理，直接改页表项的 USER 位。 */
void paging_mark_user_page(uint32_t vaddr);

/* 统计：已按需映射的次数 */
uint32_t paging_demand_faults(void);

#endif
