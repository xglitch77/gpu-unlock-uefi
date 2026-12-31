/* SPDX-License-Identifier: GPL-2.0-only */
/* Feed a PROM / NVFlash image through the same FWSEC parse the diagnostic uses.
 * layout_610 and gfw_eval read live BAR0, not the EEPROM, so they are reported
 * as not decidable from a ROM file. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vbios_610.h"

static int load(const char *path, unsigned char **out, size_t *len)
{
	FILE *f = fopen(path, "rb");
	long n;

	if (!f)
		return -1;
	if (fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
		fclose(f);
		return -1;
	}
	*out = malloc((size_t)n);
	if (!*out) {
		fclose(f);
		return -1;
	}
	if (fread(*out, 1, (size_t)n, f) != (size_t)n) {
		free(*out);
		fclose(f);
		return -1;
	}
	fclose(f);
	*len = (size_t)n;
	return 0;
}

static const char *ascii_at(const unsigned char *rom, size_t len, const char *key)
{
	static char buf[96];
	size_t k = strlen(key);
	size_t i;

	for (i = 0; i + k < len; i++) {
		if (memcmp(rom + i, key, k))
			continue;
		size_t n = 0;

		while (i + n < len && n + 1 < sizeof(buf)) {
			unsigned char c = rom[i + n];

			if (c < 32 || c >= 127)
				break;
			buf[n] = (char)c;
			n++;
		}
		buf[n] = 0;
		return buf;
	}
	return "(absent)";
}

/* First PCI/NV expansion image: signature plus a PCIR/NPDS/RGIS data header. */
static size_t find_expansion(const unsigned char *rom, size_t len)
{
	size_t i;

	for (i = 0; i + 0x1a < len; i++) {
		unsigned sig = rom[i] | (rom[i + 1] << 8);
		unsigned pcir, data;

		if (sig != 0xaa55 && sig != 0x4e56 && sig != 0xbb77)
			continue;
		pcir = rom[i + 0x18] | (rom[i + 0x19] << 8);
		if (pcir < 0x1a || i + pcir + 4 > len)
			continue;
		data = rom[i + pcir] | (rom[i + pcir + 1] << 8) |
		       (rom[i + pcir + 2] << 16) | (rom[i + pcir + 3] << 24);
		if (data == 0x52494350 || data == 0x5344504e || data == 0x53494752)
			return i;
	}
	return (size_t)-1;
}

static void report_parse(const char *label, const unsigned char *rom, size_t len)
{
	struct gpu_unlock_fwsec fw;
	unsigned char *image;
	int ret;
	unsigned v;

	printf("  %s: %zu bytes, first halfword %#x\n", label, len,
	       rom[0] | (rom[1] << 8));
	ret = gpu_unlock_vbios_fwsec(rom, len, &fw);
	printf("  gpu_unlock_vbios_fwsec -> %d%s\n", ret, ret ? " (parse failed)" : "");
	if (ret)
		return;
	printf("  fwsec_ok (engine == 0x400): %s\n", fw.engine_mask == 0x400 ? "yes" : "NO");
	printf("  image_off=%#x image_size=%#x\n", fw.image_off, fw.image_size);
	printf("  imem pa=%#x size=%#x va=%#x\n", fw.imem_pa, fw.imem_size, fw.imem_va);
	printf("  dmem pa=%#x size=%#x data_off=%#x\n", fw.dmem_pa, fw.dmem_size, fw.data_off);
	printf("  pkc_off=%#x interface_off=%#x\n", fw.pkc_off, fw.interface_off);
	printf("  engine=%#x ucode=%u sig_count=%u sig_versions=%#x sig_off=%#x sig_bytes=%u\n",
	       fw.engine_mask, fw.ucode_id, fw.sig_count, fw.sig_versions, fw.sig_off, fw.sig_bytes);
	printf("  fuse versions this ROM can sign:");
	for (v = 0; v < 16; v++) {
		u32 off = 0;

		if (!gpu_unlock_fwsec_sig_offset(fw.sig_versions, v, 384, &off))
			printf(" %u(off %#x)", v, off);
	}
	printf("\n");
	image = malloc(fw.image_size);
	if (!image)
		return;
	memcpy(image, rom + fw.image_off, fw.image_size);
	/* Page-aligned stand-in. The real FRTS offset comes from layout_610 on the live BAR. */
	ret = gpu_unlock_fwsec_patch_frts(image, &fw, 0x5ffe00000ull);
	printf("  gpu_unlock_fwsec_patch_frts (V3 mapper check) -> %d%s\n",
	       ret, ret ? " (interface is not the audited V3 mapper)" : " (accepted)");
	free(image);
}

int main(int argc, char **argv)
{
	int i, rc = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: rom_report <card.rom>...\n");
		return 2;
	}
	printf("layout_610 reads live FB size, VGA workspace, and MMU lock registers.\n");
	printf("gfw_eval reads live GFW PLM, boot mailbox, and Falcon CPUCTL.\n");
	printf("prep_610's fuse index is the live SEC2 fuse register, not a VBIOS field.\n");
	printf("None of those three can accept or reject a card from an EEPROM file.\n");
	for (i = 1; i < argc; i++) {
		unsigned char *rom = NULL;
		size_t len = 0;
		size_t at;

		printf("\n== %s ==\n", argv[i]);
		if (load(argv[i], &rom, &len)) {
			perror(argv[i]);
			rc = 1;
			continue;
		}
		printf("  version string: %s\n", ascii_at(rom, len, "Version "));
		printf("  board string: %s\n", ascii_at(rom, len, "VPG"));
		printf("  oem tag: %s\n", ascii_at(rom, len, "110622"));
		report_parse("byte 0, as the UEFI app reads PROM", rom, len > 1024 * 1024 ? 1024 * 1024 : len);
		at = find_expansion(rom, len);
		if (at == (size_t)-1)
			printf("  no PCI/NV expansion image found\n");
		else if (at == 0)
			printf("  expansion image is already at byte 0\n");
		else {
			size_t n = len - at;

			printf("  first expansion image at %#zx (parser rebases offsets onto the full PROM)\n", at);
			if (n > 1024 * 1024)
				n = 1024 * 1024;
			report_parse("slice at that image, offsets relative to the slice", rom + at, n);
		}
		free(rom);
	}
	return rc;
}
