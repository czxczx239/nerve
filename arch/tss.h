#ifndef NERVE_TSS_H
#define NERVE_TSS_H

#include <types.h>

/* 32 位 TSS —— 依据 OSDev Wiki Task_State_Segment（2026-12-20 查证）：
 * 共 104 字节；Ring3 经中断门进 Ring0 时，CPU 自动从 TSS 取 SS0:ESP0 切换内核栈。
 * 软件多任务下只有 SS0/ESP0 两个字段是必需的，其余清零即可。
 * 字段偏移：esp0@0x04, ss0@0x08, iopb@0x64。 */
typedef struct {
    uint32_t link;
    uint32_t esp0;
    uint16_t ss0, __ss0_pad;
    uint32_t esp1;
    uint16_t ss1, __ss1_pad;
    uint32_t esp2;
    uint16_t ss2, __ss2_pad;
    uint32_t cr3, eip, eflags, eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint16_t es, __es_pad, cs, __cs_pad, ss, __ss_pad, ds, __ds_pad;
    uint16_t fs, __fs_pad, gs, __gs_pad, ldtr, __ldtr_pad;
    uint16_t iopb, __iopb_pad;
} __attribute__((packed)) tss_t;

/* 填充 TSS 并用 ltr(0x28) 加载。esp0 = Ring0 内核栈顶 */
void tss_init(uint32_t esp0);

#endif
