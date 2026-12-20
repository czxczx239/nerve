#include <pit.h>
#include <io.h>

#define PIT_CMD   0x43
#define PIT_CH0   0x40
#define PIT_HZ    1193180U

static volatile uint32_t pit_ticks = 0;

/* 通道 0，模式 3（方波），每 frequency 秒一次 IRQ0 */
void pit_init(uint32_t frequency)
{
    uint32_t divisor = PIT_HZ / frequency;
    outb(PIT_CMD, 0x36);
    outb(PIT_CH0, (uint8_t)(divisor & 0xFF));
    outb(PIT_CH0, (uint8_t)((divisor >> 8) & 0xFF));
}

void pit_tick(void)
{
    pit_ticks++;
}

uint32_t pit_get_ticks(void)
{
    return pit_ticks;
}
