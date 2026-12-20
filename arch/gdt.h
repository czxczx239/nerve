#ifndef NERVE_GDT_H
#define NERVE_GDT_H

#include <types.h>

/* GDT 段选择子（索引<<3 | TI | RPL） */
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_CODE   0x1B   /* 索引3, RPL=3 */
#define GDT_USER_DATA   0x23   /* 索引4, RPL=3 */
#define GDT_TSS         0x28   /* 索引5 */

void gdt_init(void);
void gdt_flush(uint32_t gdt_ptr);

#endif
