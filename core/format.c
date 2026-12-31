/* SPDX-License-Identifier: GPL-2.0-only */
#include "format.h"

#include <stddef.h>
#include <stdint.h>

static void emit(char *out, size_t cap, size_t *n, char c)
{
	if (*n + 1 < cap && out)
		out[*n] = c;
	(*n)++;
}

int gu_vsnprintf(char *out, size_t cap, const char *fmt, va_list ap)
{
	size_t n = 0;

	if (!fmt)
		fmt = "";
	while (*fmt) {
		int alt = 0, zpad = 0, width = 0, lng = 0;
		char spec;
		unsigned long long v;
		int sign = 0;
		char tmp[32];
		int ti = 0, base, body, pad, prefix;
		const char *digits;

		if (*fmt != '%') {
			emit(out, cap, &n, *fmt++);
			continue;
		}
		fmt++;
		if (*fmt == '%') {
			emit(out, cap, &n, '%');
			fmt++;
			continue;
		}
		if (*fmt == '#') {
			alt = 1;
			fmt++;
		}
		if (*fmt == '0') {
			zpad = 1;
			fmt++;
		}
		while (*fmt >= '0' && *fmt <= '9') {
			width = width * 10 + (*fmt - '0');
			fmt++;
		}
		if (*fmt == 'z') {
			lng = 3;
			fmt++;
		} else if (*fmt == 'l') {
			lng = 1;
			fmt++;
			if (*fmt == 'l') {
				lng = 2;
				fmt++;
			}
		}
		spec = *fmt ? *fmt++ : '\0';
		if (spec == 's') {
			const char *s = va_arg(ap, const char *);

			if (!s)
				s = "(null)";
			while (*s)
				emit(out, cap, &n, *s++);
			continue;
		}
		if (spec == 'c') {
			emit(out, cap, &n, (char)va_arg(ap, int));
			continue;
		}
		v = 0;
		if (spec == 'd' || spec == 'i') {
			long long s;

			if (lng == 2)
				s = va_arg(ap, long long);
			else if (lng == 1)
				s = va_arg(ap, long);
			else
				s = va_arg(ap, int);
			if (s < 0) {
				sign = 1;
				v = (unsigned long long)0 - (unsigned long long)s;
			} else {
				v = (unsigned long long)s;
			}
			spec = 'u';
		} else if (spec == 'p') {
			v = (unsigned long long)(uintptr_t)va_arg(ap, void *);
			alt = 1;
			spec = 'x';
		} else if (spec == 'u' || spec == 'x' || spec == 'X') {
			if (lng == 2)
				v = va_arg(ap, unsigned long long);
			else if (lng == 1)
				v = va_arg(ap, unsigned long);
			else if (lng == 3)
				v = (unsigned long long)va_arg(ap, size_t);
			else
				v = va_arg(ap, unsigned int);
		} else {
			emit(out, cap, &n, '%');
			if (spec)
				emit(out, cap, &n, spec);
			continue;
		}
		digits = spec == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
		base = spec == 'u' ? 10 : 16;
		if (!v) {
			tmp[ti++] = '0';
		} else {
			while (v && ti < (int)sizeof(tmp)) {
				tmp[ti++] = digits[v % (unsigned)base];
				v /= (unsigned)base;
			}
		}
		prefix = sign;
		if (alt && spec != 'u')
			prefix += 2;
		body = ti;
		pad = width - body - prefix;
		if (pad < 0)
			pad = 0;
		if (!zpad) {
			while (pad--)
				emit(out, cap, &n, ' ');
		}
		if (sign)
			emit(out, cap, &n, '-');
		if (alt && spec != 'u') {
			emit(out, cap, &n, '0');
			emit(out, cap, &n, spec == 'X' ? 'X' : 'x');
		}
		if (zpad) {
			while (pad--)
				emit(out, cap, &n, '0');
		}
		while (ti--)
			emit(out, cap, &n, tmp[ti]);
	}
	if (cap && out)
		out[n < cap ? n : cap - 1] = '\0';
	return (int)n;
}

int gu_snprintf(char *out, size_t cap, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = gu_vsnprintf(out, cap, fmt, ap);
	va_end(ap);
	return n;
}
