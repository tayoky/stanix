#ifndef KERNEL_PRINT_H
#define KERNEL_PRINT_H

#include <sys/types.h>
#include <stdarg.h>

struct vfs_fd;

void init_kout(void);

int sprintf(char *str, const char *fmt, ...);
int vsprintf(char *buf, const char *fmt, va_list args);
int snprintf(char *str, size_t maxlen, const char *fmt, ...);
int vsnprintf(char *buf, size_t maxlen, const char *fmt, va_list args);


void kout_buf(const char *buf, size_t size);
void kout_vformat(const char *fmt, va_list args);
void kout_format(const char *fmt, ...);
void kok(void);
void kfail(void);

void __kprintf(const char *filename, long line, int level, const char *fmt, ...);

#define kprintf(level, ...) __kprintf(__FILE__, __LINE__, level, __VA_ARGS__)

#define KOUT_DEBUG   1
#define KOUT_INFO    2
#define KOUT_STATUS  3
#define KOUT_WARNING 4
#define KOUT_ERROR   5
#define KOUT_FATAL   6

// some heplers
#define kdebugf(...)   kprintf(KOUT_DEBUG  , __VA_ARGS__)
#define kinfof(...)    kprintf(KOUT_INFO   , __VA_ARGS__)
#define kstatusf(...)  kprintf(KOUT_STATUS , __VA_ARGS__)
#define kwarningf(...) kprintf(KOUT_WARNING, __VA_ARGS__)
#define kerrorf(...)   kprintf(KOUT_ERROR  , __VA_ARGS__)
#define kfatalf(...)   kprintf(KOUT_FATAL  , __VA_ARGS__)

// colors

#define COLOR_RESET  "\e[0m"
#define COLOR_RED    "\e[0;31m"
#define COLOR_GREEN  "\e[0;32m"
#define COLOR_YELLOW "\e[0;33m"
#define COLOR_BLUE   "\e[0;34m"
#endif
