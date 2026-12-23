#include <pmm.h>
#include <printk.h>

/* 每个 bit 代表一页：1=占用，0=空闲。静态 128 字节，运行时零分配。 */
static uint8_t pmm_bitmap[PMM_MAX_PAGES / 8];
static uint32_t total_pages = 0;
static uint32_t free_pages  = 0;
static uint32_t alloc_hint  = 0;

extern uint32_t _kernel_end;   /* 链接脚本：内核 + 栈的末尾 */

static inline int bit_get(uint32_t page)
{
    return (pmm_bitmap[page >> 3] >> (page & 7u)) & 1u;
}

static inline void bit_set(uint32_t page)
{
    pmm_bitmap[page >> 3] |= (uint8_t)(1u << (page & 7u));
}

static inline void bit_clear(uint32_t page)
{
    pmm_bitmap[page >> 3] &= (uint8_t)~(1u << (page & 7u));
}

static void pmm_setup(multiboot_info_t *mbi, int verbose);

void pmm_init(multiboot_info_t *mbi)
{
    pmm_setup(mbi, 1);
}

/* v0.7.0：静默重置（重放时用）。与 pmm_init 完全同逻辑，只是不打印。 */
void pmm_reset(multiboot_info_t *mbi)
{
    pmm_setup(mbi, 0);
}

static void pmm_setup(multiboot_info_t *mbi, int verbose)
{
    /* 全部先标记为占用，再逐页释放可用区——避免遗漏 */
    for (uint32_t i = 0; i < sizeof(pmm_bitmap); i++) {
        pmm_bitmap[i] = 0xFF;
    }

    /* 可用页数：受 PMM_MAX_PAGES 与 multiboot 报告的内存上限双重约束。
     * mem_upper 是 1MB 以上的 KB 数。低 4MB 窗口需要约 3MB above 1MB，
     * 不足时按实际裁剪。QEMU -m 128 下窗口完整可用。 */
    uint32_t avail = PMM_MAX_PAGES;
    if (mbi && (mbi->flags & MULTIBOOT_INFO_MEMORY)) {
        uint32_t kb_above_1m = mbi->mem_upper;
        if (kb_above_1m < 3u * 1024u) {
            avail = kb_above_1m / 4u;         /* 不足 4MB 时按实际裁剪 */
        }
    }
    if (avail > PMM_MAX_PAGES) avail = PMM_MAX_PAGES;
    total_pages = avail;

    /* 内核与栈占用的页（0 .. _kernel_end 所在页）保持占用。
     * _kernel_end 在链接脚本里是内核 bss + 16KB 栈之后的地址。 */
    uint32_t kernel_end_page = ((uint32_t)&_kernel_end) / PMM_PAGE_SIZE + 1u;

    free_pages = 0;
    for (uint32_t p = kernel_end_page; p < total_pages; p++) {
        bit_clear(p);
        free_pages++;
    }
    alloc_hint = kernel_end_page;

    if (verbose) {
        printk("[OK] PMM ready: %d pages (%d KB), free=%d\n",
               total_pages, total_pages * 4u, free_pages);
    }
}

uint32_t pmm_alloc_page(void)
{
    for (uint32_t n = 0; n < total_pages; n++) {
        uint32_t p = (alloc_hint + n) % total_pages;
        if (!bit_get(p)) {
            bit_set(p);
            alloc_hint = (p + 1u) % total_pages;
            free_pages--;
            return p * PMM_PAGE_SIZE;
        }
    }
    return 0;   /* 无可用页 */
}

void pmm_free_page(uint32_t paddr)
{
    uint32_t p = paddr / PMM_PAGE_SIZE;
    if (p < total_pages && bit_get(p)) {
        bit_clear(p);
        free_pages++;
    }
}

uint32_t pmm_total_pages(void) { return total_pages; }
uint32_t pmm_free_pages(void)  { return free_pages; }
