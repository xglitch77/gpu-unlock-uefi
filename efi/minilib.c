/* SPDX-License-Identifier: GPL-2.0-only */
#include "glue.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void *malloc(size_t n)
{
	void *p = NULL;
	EFI_STATUS status;

	if (!n)
		n = 1;
	status = UCALL(BS->AllocatePool, PoolAllocationType, (UINTN)n, &p);
	if (EFI_ERROR(status))
		return NULL;
	return p;
}

void *calloc(size_t n, size_t size)
{
	size_t bytes;
	void *p;

	if (n && size > (size_t)-1 / n)
		return NULL;
	bytes = n * size;
	p = malloc(bytes);
	if (p)
		memset(p, 0, bytes);
	return p;
}

void free(void *p)
{
	if (p)
		UCALL(BS->FreePool, p);
}

int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *x = a;
	const uint8_t *y = b;

	while (n--) {
		if (*x != *y)
			return *x < *y ? -1 : 1;
		x++;
		y++;
	}
	return 0;
}

void *memchr(const void *s, int c, size_t n)
{
	const uint8_t *p = s;
	uint8_t want = (uint8_t)c;

	while (n--) {
		if (*p == want)
			return (void *)p;
		p++;
	}
	return NULL;
}

size_t strlen(const char *s)
{
	size_t n = 0;

	while (s[n])
		n++;
	return n;
}

int strcmp(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
	while (n && *a && *a == *b) {
		a++;
		b++;
		n--;
	}
	if (!n)
		return 0;
	return (unsigned char)*a - (unsigned char)*b;
}

char *strchr(const char *s, int c)
{
	char want = (char)c;

	while (*s) {
		if (*s == want)
			return (char *)s;
		s++;
	}
	return want == 0 ? (char *)s : NULL;
}
