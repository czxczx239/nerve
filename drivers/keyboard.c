#include <keyboard.h>
#include <event.h>
#include <idt.h>
#include <pic.h>
#include <io.h>

/* 键盘扫描码集 1 的 ASCII 映射表，放在 handler 侧（事件循环里用），
 * 中断里只认扫描码，不做翻译——ISR 职责最小化。 */
static const char scancode_ascii[128] = {
    0,   0,  '1', '2', '3', '4', '5', '6',
   '7', '8', '9', '0', '-', '=', '\b','\t',
   'q', 'w', 'e', 'r', 't', 'y', 'u', 'i',
   'o', 'p', '[', ']', '\n', 0,  'a', 's',
   'd', 'f', 'g', 'h', 'j', 'k', 'l', ';',
   '\'', 0,  '`', 0,  '\\','z', 'x', 'c',
   'v', 'b', 'n', 'm', ',', '.', '/', 0,
   '*', 0,  ' ', 0,  0,  0,  0,  0,
   0,   0,  0,  0,  0,  0,  0,  0,
   0,   0,  0,  0,  0,  0,  0,  0,
   0,   0,  0,  0,  0,  0,  0,  0,
   0,   0,  0,  0,  0,  0,  0,  0,
   0,   0,  0,  0,  0,  0,  0,  0,
   0,   0,  0,  0,  0,  0,  0,  0
};

char keyboard_scancode_to_ascii(uint8_t scancode)
{
    if (scancode >= 128) return 0;
    return scancode_ascii[scancode];
}

/* IRQ1 handler：只把扫描码转成事件入队，绝不在这里打印或做业务处理。
 * 这与 Unix 的"信号直接打断当前进程"以及"ISR 里回显"都不同。 */
static void keyboard_handler(registers_t *regs)
{
    (void)regs;
    uint8_t scancode = inb(KEYBOARD_DATA_PORT);

    if (scancode & 0x80) {
        /* param = 归一化扫描码, arg1 = 原始扫描码（含 break 位） */
        event_post_ex(EVT_KEYUP, scancode & 0x7F, scancode, 0);     /* 松开 */
    } else {
        event_post_ex(EVT_KEYDOWN, scancode & 0x7F, scancode, 0);   /* 按下 */
    }
}

void keyboard_init(void)
{
    irq_register_handler(1, keyboard_handler);
    pic_unmask_irq(1);
}
