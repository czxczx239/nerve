#include <serial.h>
#include <io.h>

/* COM1：波特率 38400，8N1，无 FIFO；分频 = 115200/38400 = 3 */
void serial_init(void)
{
    outb(SERIAL_COM1_BASE + 1, 0x00);
    outb(SERIAL_COM1_BASE + 3, 0x80);
    outb(SERIAL_COM1_BASE + 0, 0x03);
    outb(SERIAL_COM1_BASE + 1, 0x00);
    outb(SERIAL_COM1_BASE + 3, 0x03);
    outb(SERIAL_COM1_BASE + 2, 0xC7);
    outb(SERIAL_COM1_BASE + 4, 0x0B);
}

static int serial_transmit_empty(void)
{
    return inb(SERIAL_COM1_BASE + 5) & 0x20;
}

void serial_putchar(char c)
{
    while (!serial_transmit_empty()) { }
    outb(SERIAL_COM1_BASE, (uint8_t)c);
}

void serial_write(const char *str)
{
    while (*str) {
        serial_putchar(*str++);
    }
}
