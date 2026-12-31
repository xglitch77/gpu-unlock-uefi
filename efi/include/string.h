/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_EFI_STRING_H
#define GPU_UNLOCK_EFI_STRING_H
#include <stddef.h>
/* memcpy and memset are provided by libefi. The rest are efi/minilib.c. */
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
void *memchr(const void *s, int c, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strchr(const char *s, int c);
#endif
