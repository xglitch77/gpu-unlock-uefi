/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "format.h"
#include "ids.h"
#include "sha256.h"

static void test_format(void)
{
	char buf[80];

	gu_snprintf(buf, sizeof(buf), "ss0=%#x plm=%08x n=%zu",
		    0x88888888u, 0xffffff8fu, (size_t)12);
	assert(!strcmp(buf, "ss0=0x88888888 plm=ffffff8f n=12"));
	gu_snprintf(buf, sizeof(buf), "dma=%#llx", 0x20000000ull);
	assert(!strcmp(buf, "dma=0x20000000"));
	gu_snprintf(buf, sizeof(buf), "err=%d", -5);
	assert(!strcmp(buf, "err=-5"));
	gu_snprintf(buf, 4, "abcdef");
	assert(!strcmp(buf, "abc"));
	puts("format checks passed");
}

static void test_ids(void)
{
	assert(gu_id_supported(0x2204));
	assert(gu_id_supported(0x2203));
	assert(gu_id_supported(0x2504));
	assert(!gu_id_supported(0x1aef));
	assert(!gu_id_supported(0x2684));
	puts("id checks passed");
}

static void test_config(void)
{
	struct gu_config cfg;
	const char *text =
		"# first boot\n"
		"mode=diagnostic\n"
		"pause_seconds=8\n"
		"prompt_seconds=0\n"
		"chainload=\\EFI\\Microsoft\\Boot\\bootmgfw.efi\n"
		"devices=01:00.0, 0000:02:00.0\n"
		"debug_exit=1\n";

	gu_config_defaults(&cfg);
	assert(!cfg.mode_unlock);
	assert(!gu_config_parse(&cfg, text));
	assert(!cfg.mode_unlock);
	assert(cfg.pause_seconds == 8);
	assert(cfg.prompt_seconds == 0);
	assert(cfg.debug_exit == 1);
	assert(gu_device_allowed(cfg.devices, 0, 1, 0, 0));
	assert(gu_device_allowed(cfg.devices, 0, 2, 0, 0));
	assert(!gu_device_allowed(cfg.devices, 0, 3, 0, 0));
	assert(gu_device_allowed("", 0, 9, 0, 0));
	assert(!gu_config_parse(&cfg, "mode=unlock\n"));
	assert(cfg.mode_unlock);
	assert(gu_config_parse(&cfg, "mode=flash\n"));
	puts("config checks passed");
}

static void test_sha(void)
{
	char hex[65];

	/* FIPS 180-2 "abc" */
	gu_sha256_hex("abc", 3, hex);
	assert(!strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
	puts("sha256 checks passed");
}

int main(void)
{
	test_format();
	test_ids();
	test_sha();
	test_config();
	return 0;
}
