#ifndef NERVE_IDT_H
#define NERVE_IDT_H

#include <types.h>

#define IDT_ENTRIES 256
#define IRQ0        0x20

/* 中断栈帧：由 isr.S 压栈，与 C 层严格对应 */
typedef struct {
    uint32_t ds;
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t int_no, err_code;
    uint32_t eip, cs, eflags, useresp, ss;
} __attribute__((packed)) registers_t;

typedef void (*isr_t)(registers_t *);

void idt_init(void);
void idt_set_gate(uint8_t num, uint32_t base, uint16_t sel, uint8_t flags);
void irq_register_handler(uint8_t irq, isr_t handler);

#endif
