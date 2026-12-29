#ifndef KERNEL_MACRO_H
#define KERNEL_MACRO_H

// a bunch of macro utils

#include <stddef.h>
#include <stdint.h>

#define STRINGIFY(a) _STRINGIFY(a)
#define _STRINGIFY(a) #a

#define container_of(ptr, type, member) ((type*)((char*)(ptr) - offsetof(type, member)))
#define arraylen(array) (sizeof(array)/sizeof(*(array)))
#define loop_var(type, var) for (type var, _1 = (type)1; _1; _1 = (type)0)
#define loop_var_value(type, var, value) for (type var = value, _1 = (type)1; _1; _1 = (type)0)

#define div_down(a, b) ((a) / (b))
#define div_up(a, b) (((a) + (b) - 1) / (b))
#define round_down(a, b) (div_down((uintptr_t)(a), b) * (b))
#define round_up(a, b) (div_up((uintptr_t)(a), b) * (b))

#define IS_ERR(ptr) (((uintptr_t)(ptr)) > (~0xfffUL))
#define ERR2PTR(err) ((void *)(intptr_t)(err))
#define PTR2ERR(ptr) ((int)(intptr_t)(ptr))

#endif
