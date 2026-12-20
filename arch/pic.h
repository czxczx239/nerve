#ifndef NERVE_PIC_H
#define NERVE_PIC_H

#include <types.h>

void pic_remap(void);
void pic_send_eoi(uint8_t irq);
void pic_mask_irq(uint8_t irq);
void pic_unmask_irq(uint8_t irq);

#endif
