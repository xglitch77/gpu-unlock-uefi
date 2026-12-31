/* SPDX-License-Identifier: GPL-2.0-only */
#include "config.h"

#include <string.h>

void gu_config_defaults(struct gu_config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->mode_unlock = 0;
	cfg->pause_seconds = 5;
	cfg->prompt_seconds = 3;
	cfg->debug_exit = 0;
	static const char def[] = "\\EFI\\Microsoft\\Boot\\bootmgfw.efi";

	memcpy(cfg->chainload, def, sizeof(def));
}

static const char *skip(const char *s)
{
	while (*s == ' ' || *s == '\t' || *s == '\r')
		s++;
	return s;
}

static int eq_key(const char *s, const char *key, const char **val)
{
	size_t n = strlen(key);

	if (strncmp(s, key, n))
		return 0;
	s += n;
	s = skip(s);
	if (*s != '=')
		return 0;
	*val = skip(s + 1);
	return 1;
}

static int parse_u(const char *s, int *out)
{
	int v = 0;

	s = skip(s);
	if (*s < '0' || *s > '9')
		return -1;
	while (*s >= '0' && *s <= '9') {
		v = v * 10 + (*s - '0');
		if (v > 600)
			return -1;
		s++;
	}
	s = skip(s);
	if (*s && *s != '#' && *s != '\n')
		return -1;
	*out = v;
	return 0;
}

static void copy_token(char *dst, size_t cap, const char *s)
{
	size_t i = 0;

	s = skip(s);
	while (*s && *s != '\n' && *s != '#' && *s != '\r' && i + 1 < cap)
		dst[i++] = *s++;
	while (i && (dst[i - 1] == ' ' || dst[i - 1] == '\t'))
		i--;
	dst[i] = '\0';
}

int gu_config_parse(struct gu_config *cfg, const char *text)
{
	const char *p = text ? text : "";

	while (*p) {
		const char *line = skip(p);
		const char *nl = strchr(line, '\n');
		const char *val = NULL;
		char scratch[200];

		if (*line == '#' || *line == '\n' || *line == '\0') {
			p = nl ? nl + 1 : line + strlen(line);
			continue;
		}
		copy_token(scratch, sizeof(scratch), line);
		if (eq_key(line, "mode", &val)) {
			if (!strncmp(val, "unlock", 6) &&
			    (val[6] == '\0' || val[6] == ' ' || val[6] == '\t' ||
			     val[6] == '#' || val[6] == '\r' || val[6] == '\n'))
				cfg->mode_unlock = 1;
			else if (!strncmp(val, "diagnostic", 10))
				cfg->mode_unlock = 0;
			else
				return -1;
		} else if (eq_key(line, "pause_seconds", &val)) {
			if (parse_u(val, &cfg->pause_seconds))
				return -1;
		} else if (eq_key(line, "prompt_seconds", &val)) {
			if (parse_u(val, &cfg->prompt_seconds))
				return -1;
		} else if (eq_key(line, "debug_exit", &val)) {
			if (parse_u(val, &cfg->debug_exit))
				return -1;
		} else if (eq_key(line, "chainload", &val)) {
			copy_token(cfg->chainload, sizeof(cfg->chainload), val);
			if (!cfg->chainload[0])
				return -1;
		} else if (eq_key(line, "devices", &val)) {
			copy_token(cfg->devices, sizeof(cfg->devices), val);
		}
		p = nl ? nl + 1 : line + strlen(line);
	}
	return 0;
}

static int hex(const char *s, unsigned *out, const char **end)
{
	unsigned v = 0;
	int n = 0;

	while ((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') ||
	       (*s >= 'A' && *s <= 'F')) {
		unsigned d = *s <= '9' ? (unsigned)(*s - '0') :
			(unsigned)((*s & ~0x20) - 'A' + 10);
		v = (v << 4) | d;
		s++;
		n++;
		if (n > 4)
			return -1;
	}
	if (!n)
		return -1;
	*out = v;
	*end = s;
	return 0;
}

static int entry_match(const char *entry, const char *end, unsigned segment,
		       unsigned bus, unsigned dev, unsigned fn)
{
	unsigned a = 0, b = 0, c = 0, d = 0;
	const char *p = entry;
	int fields = 0;

	if (hex(p, &a, &p))
		return 0;
	fields = 1;
	if (*p == ':') {
		p++;
		if (hex(p, &b, &p))
			return 0;
		fields = 2;
		if (*p == ':') {
			p++;
			if (hex(p, &c, &p))
				return 0;
			fields = 3;
		}
	}
	if (*p != '.')
		return 0;
	p++;
	if (hex(p, &d, &p))
		return 0;
	if (p != end)
		return 0;
	if (fields == 2)
		return a == bus && b == dev && d == fn;
	if (fields != 3)
		return 0;
	return a == segment && b == bus && c == dev && d == fn;
}

int gu_device_allowed(const char *devices, unsigned segment, unsigned bus,
		      unsigned dev, unsigned fn)
{
	const char *p;

	if (!devices || !devices[0])
		return 1;
	p = devices;
	while (*p) {
		const char *end;

		while (*p == ' ' || *p == '\t' || *p == ',')
			p++;
		if (!*p)
			break;
		end = p;
		while (*end && *end != ',')
			end++;
		while (end > p && (end[-1] == ' ' || end[-1] == '\t'))
			end--;
		if (entry_match(p, end, segment, bus, dev, fn))
			return 1;
		p = *end == ',' ? end + 1 : end;
		if (*end && *end != ',')
			while (*p && *p != ',')
				p++;
	}
	return 0;
}
