/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_FORMAT_H
#define GPU_UNLOCK_FORMAT_H

#include <stdarg.h>
#include <stddef.h>

/* Small formatter for the USB log and the console. Supports %%, %c, %s,
 * %d/%i/%u/%x/%X, length l/ll/z, flag #, and zero-padded width. */
int gu_vsnprintf(char *out, size_t cap, const char *fmt, va_list ap);
int gu_snprintf(char *out, size_t cap, const char *fmt, ...);

#endif
