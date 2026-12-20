#include <tss.h>
#include <gdt.h>
#include <printk.h>

extern void tss_load(uint16_t sel);

static tss_t tss __attribute__((aligned(16)));

/* 导出给 gdt.c：gdt_init() 时把 TSS 基址填入 GDT 条目 5 */
void *nerve_tss_ptr = (void *)&tss;

void tss_init(uint32_t esp0)
{
    tss.ss0  = GDT_KERNEL_DATA;
    tss.esp0 = esp0;
    tss.iopb = (uint16_t)sizeof(tss_t);   /* 104：不使用 IO 位图 */

    tss_load(GDT_TSS);                    /* ltr 0x28 */
    printk("[OK] TSS loaded (SS0=%x ESP0=%x IOPB=%d)\n",
           tss.ss0, tss.esp0, tss.iopb);
}
