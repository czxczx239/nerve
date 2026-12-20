#include <vga.h>
#include <io.h>

/* 属性字节：低 4 位前景色，高 4 位背景色（OSDev Wiki Text mode） */
#define vga_entry_color(fg, bg) ((uint8_t)((fg) | ((bg) << 4)))
#define vga_entry(c, color)     ((uint16_t)((uint8_t)(c) | ((uint16_t)(color) << 8)))

static size_t vga_row;
static size_t vga_column;
static uint8_t vga_color;

void vga_init(void)
{
    vga_row = 0;
    vga_column = 0;
    vga_color = vga_entry_color(VGA_LIGHT_GRAY, VGA_BLACK);
    vga_clear();
    vga_enable_cursor(0, 15);
}

void vga_clear(void)
{
    volatile uint16_t *fb = VGA_ADDRESS;
    uint16_t blank = vga_entry(' ', vga_color);
    for (size_t y = 0; y < VGA_HEIGHT; y++) {
        for (size_t x = 0; x < VGA_WIDTH; x++) {
            fb[y * VGA_WIDTH + x] = blank;
        }
    }
    vga_row = 0;
    vga_column = 0;
    vga_move_cursor(vga_column, vga_row);
}

void vga_set_color(uint8_t fg, uint8_t bg)
{
    vga_color = vga_entry_color(fg, bg);
}

void vga_putchar_at(char c, uint8_t color, size_t x, size_t y)
{
    volatile uint16_t *fb = VGA_ADDRESS;
    fb[y * VGA_WIDTH + x] = vga_entry(c, color);
}

void vga_scroll(void)
{
    volatile uint16_t *fb = VGA_ADDRESS;
    for (size_t y = 1; y < VGA_HEIGHT; y++) {
        for (size_t x = 0; x < VGA_WIDTH; x++) {
            fb[(y - 1) * VGA_WIDTH + x] = fb[y * VGA_WIDTH + x];
        }
    }
    uint16_t blank = vga_entry(' ', vga_color);
    for (size_t x = 0; x < VGA_WIDTH; x++) {
        fb[(VGA_HEIGHT - 1) * VGA_WIDTH + x] = blank;
    }
}

void vga_move_cursor(size_t x, size_t y)
{
    uint16_t pos = y * VGA_WIDTH + x;
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)((pos >> 8) & 0xFF));
}

void vga_enable_cursor(uint8_t start, uint8_t end)
{
    outb(0x3D4, 0x0A);
    outb(0x3D5, (uint8_t)((inb(0x3D5) & 0xC0) | start));
    outb(0x3D4, 0x0B);
    outb(0x3D5, (uint8_t)((inb(0x3D5) & 0xE0) | end));
}

void vga_disable_cursor(void)
{
    outb(0x3D4, 0x0A);
    outb(0x3D5, 0x20);
}

void vga_putchar(char c)
{
    if (c == '\n') {
        vga_column = 0;
        vga_row++;
    } else if (c == '\r') {
        vga_column = 0;
    } else if (c == '\b') {
        if (vga_column > 0) vga_column--;
    } else if (c == '\t') {
        vga_column = (vga_column + 4) & ~((size_t)3);
    } else {
        vga_putchar_at(c, vga_color, vga_column, vga_row);
        vga_column++;
    }

    if (vga_column >= VGA_WIDTH) {
        vga_column = 0;
        vga_row++;
    }
    if (vga_row >= VGA_HEIGHT) {
        vga_scroll();
        vga_row = VGA_HEIGHT - 1;
    }
    vga_move_cursor(vga_column, vga_row);
}

void vga_write(const char *str)
{
    while (*str) {
        vga_putchar(*str++);
    }
}
