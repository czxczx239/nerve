#ifndef NERVE_IO_H
#define NERVE_IO_H

#include <types.h>

/* x86 端口 I/O 内联函数 */
static inline uint8_t inb(uint16_t port)
{
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outb(uint16_t port, uint8_t val)
{
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint16_t inw(uint16_t port)
{
    uint16_t ret;
    __asm__ volatile ("inw %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outw(uint16_t port, uint16_t val)
{
    __asm__ volatile ("outw %0, %1" : : "a"(val), "Nd"(port));
}

/* 让 8259 PIC 等慢速设备有时间响应命令 */
static inline void io_wait(void)
{
    outb(0x80, 0);
}

/* 关中断 / 开中断：事件队列临界区用 */
static inline uint32_t irq_disable(void)
{
    uint32_t flags;
    __asm__ volatile ("pushfl; popl %0; cli" : "=r"(flags));
    return flags;
}

static inline void irq_restore(uint32_t flags)
{
    __asm__ volatile ("pushl %0; popfl" : : "r"(flags));
}

#endif
