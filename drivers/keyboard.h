#ifndef NERVE_KEYBOARD_H
#define NERVE_KEYBOARD_H

#include <types.h>

#define KEYBOARD_DATA_PORT 0x60

void keyboard_init(void);

/* 扫描码 -> ASCII（供事件 handler 在事件循环里翻译，非 ISR 用）。返回 0 表示无对应字符。 */
char keyboard_scancode_to_ascii(uint8_t scancode);

#endif
