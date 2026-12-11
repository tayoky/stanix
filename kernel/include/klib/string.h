#ifndef KERNEL_STRING_H
#define KERNEL_STRING_H

#include <kernel/attributes.h>
#include <kernel/kheap.h>
#include <stddef.h>
#include <stdint.h>

char *strcpy(char *dest, const char *src);

size_t strlen(const char *str);

void *memset(void *pointer, int value, size_t count);
void *memchr(const void *buf, int c, size_t count);

int strcmp(const char *s1, const char *s2);
char *strchr(const char *str, int c);
char *strrchr(const char *str, int c);
char *strstr(const char *s1, const char *s2);

char *kstrdup(const char *str) ATTR_MALLOC(kfree, 1);

char *strcat(char *dest, const char *src);
char *strtok_r(char *str, const char *delim, char **saveptr);

void *memcpy(void *dest, const void *src, size_t n);

int memcmp(const void *buf1, const void *buf2, size_t count);
void *memmove(void *dest, const void *src, size_t n);
#endif
