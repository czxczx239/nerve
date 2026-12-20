#include <gdt.h>

/* GDT 条目（8 字节）：limit 20 位 | base 32 位 | access | granularity
 * access 位布局依据 OSDev Wiki GDT（2026-12-20 查证）：
 *   0x9A = P(1) DPL(00) S(1) E(1 代码) RW(1)      内核代码
 *   0x92 = P(1) DPL(00) S(1) E(0 数据) RW(1)      内核数据
 *   0xFA = P(1) DPL(11) S(1) E(1 代码) RW(1)      用户代码 (Ring3)
 *   0xF2 = P(1) DPL(11) S(1) E(0 数据) RW(1)      用户数据 (Ring3)
 *   0x89 = P(1) DPL(00) S(0 系统) TYPE(1001 32bit TSS, available)
 * granularity 0xCF = 4K 粒度 + 32bit + limit 高 4 位 -> 4GiB
 * granularity 0x40 = 32bit，无 4K 粒度（TSS 用字节粒度，limit=0x68） */
typedef struct {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t  base_middle;
    uint8_t  access;
    uint8_t  granularity;
    uint8_t  base_high;
} __attribute__((packed)) gdt_entry_t;

typedef struct {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed)) gdt_ptr_t;

/* 16 字节对齐，避免编译器用 movaps 优化结构体拷贝时未对齐触发 #GP */
static gdt_entry_t gdt[6] __attribute__((aligned(16)));   /* 含用户段 + TSS */
static gdt_ptr_t   gdtp __attribute__((aligned(16)));

/* TSS 结构在 tss.c 定义；这里只取其地址填入 GDT 条目 5 */
extern void *nerve_tss_ptr;

static void gdt_set_gate(int num, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran)
{
    gdt[num].limit_low   = (uint16_t)(limit & 0xFFFF);
    gdt[num].base_low    = (uint16_t)(base & 0xFFFF);
    gdt[num].base_middle = (uint8_t)((base >> 16) & 0xFF);
    gdt[num].access      = access;
    gdt[num].granularity = (uint8_t)((gran | ((limit >> 16) & 0x0F)) & 0xFF);
    gdt[num].base_high   = (uint8_t)((base >> 24) & 0xFF);
}

void gdt_init(void)
{
    gdtp.limit = (uint16_t)(sizeof(gdt) - 1);
    gdtp.base  = (uint32_t)&gdt;

    gdt_set_gate(0, 0, 0, 0, 0);                        /* null */
    gdt_set_gate(1, 0, 0xFFFFFFFF, 0x9A, 0xCF);         /* 内核代码 0x08 */
    gdt_set_gate(2, 0, 0xFFFFFFFF, 0x92, 0xCF);         /* 内核数据 0x10 */
    gdt_set_gate(3, 0, 0xFFFFFFFF, 0xFA, 0xCF);         /* 用户代码 0x1B (DPL=3) */
    gdt_set_gate(4, 0, 0xFFFFFFFF, 0xF2, 0xCF);         /* 用户数据 0x23 (DPL=3) */
    gdt_set_gate(5, (uint32_t)(uintptr_t)nerve_tss_ptr, 0x68, 0x89, 0x40); /* TSS 0x28 */

    gdt_flush((uint32_t)&gdtp);
}
