#ifndef NERVE_SERIAL_H
#define NERVE_SERIAL_H

#include <types.h>

#define SERIAL_COM1_BASE 0x3F8

void serial_init(void);
void serial_putchar(char c);
void serial_write(const char *str);

#endif
