#ifndef NERVE_TYPES_H
#define NERVE_TYPES_H

/* nerve - 固定宽度整数类型（freestanding，不依赖 libc） */
typedef signed char        int8_t;
typedef unsigned char      uint8_t;
typedef signed short       int16_t;
typedef unsigned short     uint16_t;
typedef signed int         int32_t;
typedef unsigned int       uint32_t;
typedef signed long long   int64_t;
typedef unsigned long long uint64_t;
typedef unsigned int       size_t;
typedef uint32_t           uintptr_t;

#define NULL ((void *)0)

typedef int bool;
#define true  1
#define false 0

#endif
