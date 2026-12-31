/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Cold-boot Ampere unlock, ported from
 * kernel/gpu_unlock/unlock_610.c in 0xSojalSec/gpu-unlock (the same
 * transaction as Zagitta/gpu-unlock). Linux pci/dma calls are gu_hw
 * operations so this file builds as a host test and as the UEFI app.
 *
 * UEFI-only differences are marked "UEFI delta". The resume path is not
 * ported: firmware has no nvidia-bound card to re-unlock.
 */
#include "transaction.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "format.h"
#include "gfw_eval.h"
#include "prep_610.h"
#include "vbios_610.h"

#define SEC2_BASE 0x00840000u
#define SEC2_FBIF 0x00840600u
#define SEC2_FALCON2 0x00841000u
#define GU_SS0_UNLOCK 0x88888888u
#define GU_SS1_UNLOCK 0x8u
#define BOOTER_MAGIC 0x314c5442u
#define PROM_OFF 0x00300000u

#define PCI_VENDOR_ID 0x00u
#define PCI_COMMAND 0x04u
#define PCI_STATUS 0x06u
#define PCI_BAR0 0x10u
#define PCI_CAP_PTR 0x34u
#define PCI_STATUS_CAP_LIST 0x10u
#define PCI_CAP_ID_PM 0x01u
#define PCI_CAP_ID_EXP 0x10u
#define PCI_PM_CTRL 4u
#define PCI_PM_CTRL_STATE_MASK 0x3u
#define PCI_EXP_DEVCAP 4u
#define PCI_EXP_DEVCTL 8u
#define PCI_EXP_DEVSTA 0x0au
#define PCI_EXP_DEVCAP_FLR 0x10000000u
#define PCI_EXP_DEVCTL_BCR_FLR 0x8000u
#define PCI_EXP_DEVSTA_TRPND 0x0020u

struct dma_obj {
	void *cpu;
	uint64_t dma;
};

struct page_obj {
	void *cpu;
	uint64_t dma;
};

struct falcon_eng {
	uint32_t base;
	uint32_t fbif;
	uint32_t falcon2;
};

struct work {
	struct gu_hw *hw;
	const struct gu_assets *assets;
	uint16_t original_cmd;
	int cmd_valid;
	int master;
	int state_saved;
	int firmware_started;
	int quiesced;
	int retained;
	int ss0_written;
	int selectors_ok;
	int flr_done;
	uint32_t cold_ss0, cold_ss1, plm_entry;
	uint32_t bars[6];
	uint32_t saved_hdr[16];
	uint16_t saved_devctl;
	int have_devctl;
	uint8_t pm_cap, exp_cap;
	uint32_t identity;
	uint32_t chip;
	struct gpu_unlock_span image_span, sig_span;
	struct gpu_unlock_layout_in layout_in;
	struct gpu_unlock_layout_out layout;
	struct gpu_unlock_boot_desc boot_desc;
	struct gpu_unlock_radix_plan radix;
	struct gpu_unlock_booter_hdr booter_hdr;
	uint32_t booter_image_size;
	struct page_obj *pages;
	uint32_t page_count, pages_allocated;
	struct dma_obj booter, v67, stock, meta, boot, fwsec;
	uint64_t stock_size;
	uint32_t fwsec_size;
	int fwsec_ok;
	uint32_t fwsec_ucode;
	uint32_t fwsec_engine;
	uint32_t fwsec_versions;
	uint32_t fwsec_image_off;
	unsigned signature_calls;
	int published;
	uint32_t last_off, last_val;
	int last_valid;
	char detail[192];
	char stage[32];
};

static void detail(struct work *w, const char *fmt, ...)
{
	va_list ap;

	if (w->detail[0])
		return;
	va_start(ap, fmt);
	gu_vsnprintf(w->detail, sizeof(w->detail), fmt, ap);
	va_end(ap);
}

static void note(struct work *w, int err, const char *fmt, ...)
{
	char buf[480];
	va_list ap;

	va_start(ap, fmt);
	gu_vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (w->hw->log)
		w->hw->log(w->hw->ctx, err, buf);
}

static int cfg_read(struct work *w, unsigned off, unsigned width, uint32_t *v)
{
	*v = 0;
	return w->hw->cfg_read(w->hw->ctx, off, width, v) ? -EIO : 0;
}

static int cfg_write(struct work *w, unsigned off, unsigned width, uint32_t v)
{
	return w->hw->cfg_write(w->hw->ctx, off, width, v) ? -EIO : 0;
}

static int read_bar(struct work *w, uint32_t off, uint32_t *v)
{
	w->last_off = off;
	w->last_valid = 0;
	if (off > w->hw->bar_len || w->hw->bar_len - off < 4)
		return -EINVAL;
	if (w->hw->read32(w->hw->ctx, off, v))
		return -EIO;
	w->last_val = *v;
	w->last_valid = 1;
	return 0;
}

static void write_bar(struct work *w, uint32_t off, uint32_t v)
{
	w->hw->write32(w->hw->ctx, off, v);
}

static int read_bar_n(struct work *w, uint32_t off, uint32_t *dst, uint32_t count)
{
	if (w->hw->read32_n)
		return w->hw->read32_n(w->hw->ctx, off, dst, count) ? -EIO : 0;
	for (uint32_t i = 0; i < count; i++)
		if (read_bar(w, off + i * 4, &dst[i]))
			return -EIO;
	return 0;
}

static int inaccessible(uint32_t v)
{
	return v == ~0u || (v & 0xffff0000u) == 0xbadf0000u;
}

static int poll_us(struct work *w, uint32_t off, uint32_t mask, uint32_t expect,
		   uint32_t budget, int timeout_is_failure)
{
	uint64_t deadline = w->hw->now_us(w->hw->ctx) + budget;
	uint32_t value = 0;

	for (;;) {
		if (read_bar(w, off, &value) || inaccessible(value)) {
			note(w, 1, "poll inaccessible: reg=%#x last=%#x mask=%#x expected=%#x budget_us=%u",
			     off, value, mask, expect, budget);
			return -EIO;
		}
		if ((value & mask) == expect)
			return 0;
		if (w->hw->now_us(w->hw->ctx) >= deadline) {
			note(w, timeout_is_failure ? 1 : 0,
			     "poll timeout%s: reg=%#x last=%#x mask=%#x expected=%#x budget_us=%u",
			     timeout_is_failure ? "" : " tolerated", off, value, mask, expect, budget);
			return -ETIMEDOUT;
		}
		w->hw->stall(w->hw->ctx, 50);
	}
}

static int find_cap(struct work *w, uint8_t want, uint8_t *at)
{
	uint32_t status = 0, ptr = 0;
	unsigned int i;

	if (cfg_read(w, PCI_STATUS, 2, &status))
		return -EIO;
	if (!(status & PCI_STATUS_CAP_LIST))
		return -ENOENT;
	if (cfg_read(w, PCI_CAP_PTR, 1, &ptr))
		return -EIO;
	ptr &= 0xfcu;
	for (i = 0; i < 48 && ptr; i++) {
		uint32_t id = 0, next = 0;

		if (ptr < 0x40 || ptr > 0xf8)
			return -EIO;
		if (cfg_read(w, (unsigned)ptr, 1, &id) ||
		    cfg_read(w, (unsigned)ptr + 1, 1, &next))
			return -EIO;
		if ((uint8_t)id == want) {
			*at = (uint8_t)ptr;
			return 0;
		}
		ptr = next & 0xfcu;
	}
	return -ENOENT;
}

static int falcon_reset(struct work *w, const struct falcon_eng *eng)
{
	uint32_t engine, hwcfg, bcr, chip;
	unsigned int i;
	int ret;

	/* 610 kflcnPreResetWait_GA102 permits this timeout (HW bug 3419321). */
	note(w, 0, "Falcon reset begin: base=%#x", eng->base);
	ret = poll_us(w, eng->base + 0xf4, 1u << 31, 1u << 31, 1000, 0);
	if (ret && ret != -ETIMEDOUT)
		return ret;
	if (read_bar(w, eng->base + 0x3c0, &engine) || inaccessible(engine))
		return -ENODEV;
	write_bar(w, eng->base + 0x3c0, engine | 1);
	/* 610 kflcnReset: ten register cycles. The sampled value is not the
	 * value used for the deassert write. */
	for (i = 0; i < 10; i++) {
		uint32_t sample;

		read_bar(w, eng->base + 0x3c0, &sample);
	}
	write_bar(w, eng->base + 0x3c0, engine & ~1u);
	for (i = 0; i < 10; i++) {
		uint32_t sample;

		read_bar(w, eng->base + 0x3c0, &sample);
	}
	ret = poll_us(w, eng->base + 0xf4, 1u << 12, 0, 1000000, 1);
	if (ret)
		return ret;
	if (read_bar(w, eng->base + 0xf4, &hwcfg) || inaccessible(hwcfg))
		return -EIO;
	if (hwcfg & (1u << 10)) {
		if (read_bar(w, eng->falcon2 + 0x668, &bcr) || inaccessible(bcr))
			return -ENODEV;
		if (bcr & (1u << 4)) {
			write_bar(w, eng->falcon2 + 0x668, 0);
			ret = poll_us(w, eng->falcon2 + 0x668, 0x11, 1, 1000000, 1);
			if (ret)
				return ret;
		}
	}
	if (read_bar(w, 0, &chip) || inaccessible(chip))
		return -ENODEV;
	w->chip = chip;
	write_bar(w, eng->base + 0x84, chip);
	note(w, 0, "Falcon reset done: base=%#x hwcfg=%#x chip=%#x", eng->base, hwcfg, chip);
	return 0;
}

static int falcon_dma_valid(uint32_t dest, uint32_t mem_off, uint64_t src, uint32_t size)
{
	return size && !((size | dest | mem_off | (uint32_t)src) & 255) &&
		(uint64_t)dest + size <= (1ull << 24) &&
		(uint64_t)mem_off + size <= (1ull << 32) &&
		src < (1ull << 49) &&
		(uint64_t)mem_off + size <= (1ull << 49) - src;
}

static int falcon_dma(struct work *w, uint32_t base, uint32_t dest, uint32_t mem_off,
		      uint64_t src, uint32_t size, uint32_t cmd)
{
	uint32_t done = 0;
	int ret;

	note(w, 0, "Falcon DMA: base=%#x dest=%#x offset=%#x src=%#llx size=%#x cmd=%#x",
	     base, dest, mem_off, (unsigned long long)src, size, cmd);
	if (!falcon_dma_valid(dest, mem_off, src, size))
		return -EINVAL;
	ret = poll_us(w, base + 0x118, 1, 0, 1000000, 1);
	if (ret)
		return ret;
	write_bar(w, base + 0x110, (uint32_t)(src >> 8));
	write_bar(w, base + 0x128, (uint32_t)((src >> 8) >> 32) & 0x1ffu);
	while (done < size) {
		ret = poll_us(w, base + 0x118, 1, 0, 1000000, 1);
		if (ret) {
			note(w, 1, "Falcon DMA progress: done=%u total=%u", done, size);
			return ret;
		}
		write_bar(w, base + 0x114, dest);
		write_bar(w, base + 0x11c, mem_off);
		write_bar(w, base + 0x118, cmd);
		done += 256;
		dest += 256;
		mem_off += 256;
	}
	return poll_us(w, base + 0x118, 2, 2, 1000000, 1);
}

static int falcon_hs(struct work *w, const struct falcon_eng *eng,
		     uint32_t code_off, uint32_t code_size, uint32_t code_va, uint32_t code_pa,
		     uint32_t data_off, uint32_t data_size, uint32_t data_pa,
		     uint32_t sig_dmem, uint32_t engine_mask, uint32_t ucode_id,
		     uint64_t image, uint32_t mailbox0, uint32_t mailbox1, int wait_plm)
{
	uint32_t trans, cpuctl;
	uint64_t code_src;
	int ret;

	if (image > ~0ull - code_off || image + code_off < code_va ||
	    image > ~0ull - data_off)
		return -ERANGE;
	code_src = image + code_off - code_va;
	if (!falcon_dma_valid(code_pa, code_va, code_src, code_size) ||
	    (data_size && !falcon_dma_valid(data_pa, 0, image + data_off, data_size)))
		return -EINVAL;
	ret = falcon_reset(w, eng);
	if (ret)
		return ret;
	if (read_bar(w, eng->fbif + 0x24, &trans) || inaccessible(trans))
		return -EIO;
	trans |= 1u << 7;
	write_bar(w, eng->fbif + 0x24, trans);
	write_bar(w, eng->base + 0x10c, 0);
	if (read_bar(w, eng->fbif, &trans) || inaccessible(trans))
		return -ENODEV;
	trans = (trans & ~7u) | 5u;
	write_bar(w, eng->fbif, trans);
	w->hw->wmb(w->hw->ctx);
	ret = falcon_dma(w, eng->base, code_pa, code_va, code_src, code_size,
			 gpu_unlock_dma_cmd(1));
	if (ret)
		return ret;
	if (data_size) {
		ret = falcon_dma(w, eng->base, data_pa, 0, image + data_off, data_size,
				 gpu_unlock_dma_cmd(0));
		if (ret)
			return ret;
	}
	write_bar(w, eng->falcon2 + 0x210, sig_dmem);
	write_bar(w, eng->falcon2 + 0x19c, engine_mask);
	write_bar(w, eng->falcon2 + 0x198, ucode_id & 0xff);
	write_bar(w, eng->falcon2 + 0x180, 1);
	write_bar(w, eng->base + 0x104, code_va);
	write_bar(w, eng->base + 0x40, mailbox0);
	write_bar(w, eng->base + 0x44, mailbox1);
	if (read_bar(w, eng->base + 0x100, &cpuctl) || inaccessible(cpuctl))
		return -EIO;
	note(w, 0, "Falcon start: base=%#x cpuctl=%#x code_va=%#x sig_dmem=%#x engine_mask=%#x ucode=%u mailbox=%#x:%#x",
	     eng->base, cpuctl, code_va, sig_dmem, engine_mask, ucode_id, mailbox1, mailbox0);
	if (cpuctl & (1u << 6))
		write_bar(w, eng->base + 0x130, 1u << 1);
	else
		write_bar(w, eng->base + 0x100, 1u << 1);
	if (wait_plm) {
		uint64_t deadline = w->hw->now_us(w->hw->ctx) + 5000000;

		for (;;) {
			uint32_t plm, engine, identity;

			if (cfg_read(w, PCI_VENDOR_ID, 4, &identity) || identity != w->identity ||
			    read_bar(w, eng->base + 0x100, &engine) || inaccessible(engine) ||
			    read_bar(w, GU_FEAT_PLM_OFFSET, &plm))
				return -ENODEV;
			/* Cold entry was closed: this transition proves payload execution. */
			if (plm == ~0u && w->plm_entry != ~0u)
				return 0;
			if ((engine & (1u << 4)) || w->hw->now_us(w->hw->ctx) >= deadline)
				note(w, 1, "early PLM failed: pci=%#x cpuctl=%#x plm=%#x entry=%#x budget_us=5000000",
				     identity, engine, plm, w->plm_entry);
			if (engine & (1u << 4))
				return -EIO;
			if (w->hw->now_us(w->hw->ctx) >= deadline)
				return -ETIMEDOUT;
			w->hw->stall(w->hw->ctx, 50);
		}
	}
	return poll_us(w, eng->base + 0x100, 1u << 4, 1u << 4, 5000000, 1);
}

static int load_booter(struct work *w)
{
	const uint8_t *data = w->assets->booter.data;
	size_t size = w->assets->booter.size;
	uint32_t magic, version, image_size, sig_bytes;
	struct gpu_unlock_booter_hdr hdr;

	if (size < 72)
		return -EINVAL;
	memcpy(&magic, data, 4);
	memcpy(&version, data + 4, 4);
	if (magic != BOOTER_MAGIC || version != 1)
		return -EINVAL;
	memcpy(&hdr, data + 8, sizeof(hdr));
	memcpy(&image_size, data + 8 + sizeof(hdr), 4);
	memcpy(&sig_bytes, data + 12 + sizeof(hdr), 4);
	if (!hdr.ucode_id || hdr.num_apps != 1 || sig_bytes != hdr.sig_bytes ||
	    image_size != GU_BOOTER_IMAGE_SIZE || size != 72u + image_size + sig_bytes)
		return -EINVAL;
	/* Only this pinned production BOOT_FROM_HS geometry is implemented. */
	if (hdr.ucode_id != 3 || hdr.engine_id != 1 || hdr.num_sigs != 2 ||
	    sig_bytes != GU_BOOTER_SIG_TOTAL || hdr.os_code_off != 0 ||
	    hdr.os_code_size != 256 || hdr.os_data_off != 35328 ||
	    hdr.os_data_size != 25088 || hdr.app_code_off != 256 ||
	    hdr.app_code_size != 35072 || hdr.app_data_off != 256 ||
	    hdr.app_data_size != 0 || hdr.patch_loc != 35344)
		return -EINVAL;
	w->booter_hdr = hdr;
	w->booter_image_size = image_size;
	return 0;
}

static int parse_assets(struct work *w)
{
	const struct gu_assets *a = w->assets;
	int ret;

	if (!a || !a->v67.data || a->v67.size != GU_V67_SIZE)
		return -EBADMSG;
	ret = gpu_unlock_elf_section(a->gsp.data, a->gsp.size, ".fwimage", &w->image_span);
	if (ret)
		return ret;
	ret = gpu_unlock_elf_section(a->gsp.data, a->gsp.size, ".fwsignature_ga10x", &w->sig_span);
	if (ret)
		return ret;
	if (!w->image_span.size || w->image_span.size > 128ull << 20 || w->sig_span.size != 4096)
		return -EINVAL;
	ret = gpu_unlock_radix_plan(w->image_span.size, &w->radix);
	if (ret)
		return ret;
	if (!a->boot.data || a->boot.size != 24576)
		return -EINVAL;
	ret = gpu_unlock_boot_desc_parse(a->boot_desc.data, a->boot_desc.size,
					 (uint32_t)a->boot.size, &w->boot_desc);
	note(w, 0, "asset geometry: image=%llu signature=%llu boot=%u code=%#x data=%#x manifest=%#x parse=%d",
	     (unsigned long long)w->image_span.size, (unsigned long long)w->sig_span.size,
	     w->boot_desc.image_size, w->boot_desc.code_offset, w->boot_desc.data_offset,
	     w->boot_desc.manifest_offset, ret);
	if (ret)
		return ret;
	return load_booter(w);
}

static int dma_get(struct work *w, const char *name, size_t size, struct dma_obj *obj)
{
	int ret = w->hw->dma_alloc(w->hw->ctx, size, &obj->cpu, &obj->dma);

	if (ret || !obj->cpu) {
		note(w, 1, "DMA allocation failed: asset=%s bytes=%zu", name, size);
		obj->cpu = NULL;
		return -ENOMEM;
	}
	if ((obj->dma & 255) || obj->dma > 0xffffffffull) {
		note(w, 1, "DMA address rejected (need 32-bit, 256-byte aligned): asset=%s dma=%#llx",
		     name, (unsigned long long)obj->dma);
		w->hw->dma_free(w->hw->ctx, obj->cpu);
		obj->cpu = NULL;
		return -EINVAL;
	}
	return 0;
}

static void free_dma(struct work *w)
{
	uint32_t i;

	if (w->retained) {
		/* One line. Thousands of per-page lines blocked chainload on the R12. */
		note(w, 1, "firmware did not stop; keeping %u radix pages reserved until power off",
		     w->pages_allocated);
		free(w->pages);
		w->pages = NULL;
		return;
	}
	if (w->pages) {
		for (i = 0; i < w->pages_allocated; i++)
			if (w->pages[i].cpu)
				w->hw->dma_free(w->hw->ctx, w->pages[i].cpu);
		free(w->pages);
		w->pages = NULL;
	}
	if (w->boot.cpu)
		w->hw->dma_free(w->hw->ctx, w->boot.cpu);
	if (w->fwsec.cpu)
		w->hw->dma_free(w->hw->ctx, w->fwsec.cpu);
	if (w->booter.cpu)
		w->hw->dma_free(w->hw->ctx, w->booter.cpu);
	if (w->v67.cpu)
		w->hw->dma_free(w->hw->ctx, w->v67.cpu);
	if (w->stock.cpu)
		w->hw->dma_free(w->hw->ctx, w->stock.cpu);
	if (w->meta.cpu)
		w->hw->dma_free(w->hw->ctx, w->meta.cpu);
	w->boot.cpu = w->fwsec.cpu = w->booter.cpu = NULL;
	w->v67.cpu = w->stock.cpu = w->meta.cpu = NULL;
}

static int claim(struct work *w)
{
	uint32_t command = 0, cap = 0, pmcsr = 0;
	unsigned int i;
	int ret;

	ret = find_cap(w, PCI_CAP_ID_PM, &w->pm_cap);
	if (ret && ret != -ENOENT)
		return ret;
	if (!ret) {
		if (cfg_read(w, w->pm_cap + PCI_PM_CTRL, 2, &pmcsr))
			return -EIO;
		if ((pmcsr & PCI_PM_CTRL_STATE_MASK) != 0) {
			detail(w, "card is not in D0 (PMCSR=%#x); left stock", pmcsr);
			return -EOPNOTSUPP;
		}
	}
	if (find_cap(w, PCI_CAP_ID_EXP, &w->exp_cap)) {
		detail(w, "PCIe capability missing; FLR is required, card left stock");
		return -EOPNOTSUPP;
	}
	if (cfg_read(w, w->exp_cap + PCI_EXP_DEVCAP, 4, &cap))
		return -EIO;
	if (!(cap & PCI_EXP_DEVCAP_FLR)) {
		detail(w, "device does not advertise FLR; card left stock");
		return -EOPNOTSUPP;
	}
	if (cfg_read(w, PCI_COMMAND, 2, &command) || command == 0xffff)
		return -ENODEV;
	w->original_cmd = (uint16_t)command;
	w->cmd_valid = 1;
	if (command & GU_PCI_COMMAND_MASTER) {
		command &= ~GU_PCI_COMMAND_MASTER;
		if (cfg_write(w, PCI_COMMAND, 2, command) ||
		    cfg_read(w, PCI_COMMAND, 2, &command) ||
		    (command & GU_PCI_COMMAND_MASTER)) {
			detail(w, "could not clear bus master; card left stock");
			return -EBUSY;
		}
		note(w, 0, "claim: cleared firmware BME");
		w->original_cmd = (uint16_t)command;
	}
	note(w, 0, "claim: command=%#x flr_cap=%#x bar_len=%#llx",
	     command, cap, (unsigned long long)w->hw->bar_len);
	if (!(command & GU_PCI_COMMAND_MEMORY)) {
		command |= GU_PCI_COMMAND_MEMORY;
		if (cfg_write(w, PCI_COMMAND, 2, command))
			return -EIO;
	}
	if (w->hw->bar_len < SEC2_FALCON2 + 0x1000) {
		detail(w, "BAR0 length %#llx is shorter than SEC2; card left stock",
		       (unsigned long long)w->hw->bar_len);
		return -EINVAL;
	}
	for (i = 0; i < 6; i++)
		if (cfg_read(w, PCI_BAR0 + i * 4, 4, &w->bars[i]))
			return -EIO;
	for (i = 0; i < 16; i++)
		if (cfg_read(w, i * 4, 4, &w->saved_hdr[i]))
			return -EIO;
	if (cfg_read(w, w->exp_cap + PCI_EXP_DEVCTL, 2, &cap))
		return -EIO;
	w->saved_devctl = (uint16_t)cap;
	w->have_devctl = 1;
	w->state_saved = 1;
	if (cfg_read(w, PCI_VENDOR_ID, 4, &w->identity))
		return -EIO;
	return 0;
}

static int do_layout(struct work *w)
{
	struct gpu_unlock_layout_in *in = &w->layout_in;
	uint32_t mb, vga, lo, hi, plm;
	int ret;

	if (read_bar(w, 0x001183a4, &mb) || !mb || mb == ~0u ||
	    read_bar(w, 0x00625f04, &vga) || vga == ~0u ||
	    read_bar(w, 0x001fa7c8, &plm) || plm == ~0u || !(plm & 1) ||
	    read_bar(w, 0x001fa82c, &lo) || lo == ~0u ||
	    read_bar(w, 0x001fa830, &hi) || hi == ~0u)
		return -ENODEV;
	note(w, 0, "layout inputs: fb_mb=%#x vga=%#x mmu_plm=%#x mmu_lo=%#x mmu_hi=%#x image=%llu boot=%u",
	     mb, vga, plm, lo, hi, (unsigned long long)w->image_span.size, w->boot_desc.image_size);
	in->usable_fb = (uint64_t)mb << 20;
	if (in->usable_fb < 256ull << 20) {
		detail(w, "usable framebuffer is below 256 MiB");
		return -ERANGE;
	}
	in->vga_base = in->usable_fb - (1ull << 20);
	if (vga & (1u << 3)) {
		in->vga_base = (uint64_t)(vga >> 8) << 16;
		if (in->vga_base < in->usable_fb - (1ull << 20))
			in->vga_base = in->usable_fb - 0x20000;
	}
	if (in->vga_base >= in->usable_fb) {
		detail(w, "VGA workspace is outside usable framebuffer");
		return -ERANGE;
	}
	in->mmu_lock_low = (uint64_t)(lo >> 4) << 12;
	{
		uint64_t mmu_hi = (uint64_t)(hi >> 4) << 12;
		uint64_t mmu_top = mmu_hi > ~0ull - 0xffffull ? ~0ull :
			(mmu_hi + 0xffffull) & ~0xffffull;
		int top_lock;

		in->mmu_lock_valid = mmu_hi >= in->mmu_lock_low;
		top_lock = in->mmu_lock_valid && (mmu_top >> 20) == (in->usable_fb >> 20);
		note(w, 0, "layout mmu: lo=%#llx hi=%#llx hi_exclusive=%#llx constrain=%u",
		     (unsigned long long)in->mmu_lock_low, (unsigned long long)mmu_hi,
		     (unsigned long long)mmu_top, top_lock);
		if (!top_lock)
			in->mmu_lock_valid = 0;
	}
	in->frts_size = 1ull << 20;
	in->boot_size = w->boot_desc.image_size;
	in->image_size = w->image_span.size;
	in->nonwpr_size = 1ull << 20;
	in->heap_request = 88ull << 20;
	ret = gpu_unlock_layout(in, &w->layout);
	if (ret) {
		detail(w, "WPR layout rejected (%d)", ret);
		return ret;
	}
	note(w, 0, "layout ranges: nonwpr=%#llx wpr=%#llx heap=%#llx gsp=%#llx boot=%#llx frts=%#llx end=%#llx",
	     (unsigned long long)w->layout.nonwpr_start,
	     (unsigned long long)w->layout.wpr_start,
	     (unsigned long long)w->layout.heap_offset,
	     (unsigned long long)w->layout.gsp_offset,
	     (unsigned long long)w->layout.boot_offset,
	     (unsigned long long)w->layout.frts_offset,
	     (unsigned long long)w->layout.wpr_end);
	if (w->layout.nonwpr_start < in->usable_fb - (256ull << 20)) {
		detail(w, "reservations fall below the pre-scrubbed top 256 MiB");
		return -ERANGE;
	}
	return 0;
}

static int do_dma(struct work *w)
{
	const struct gpu_unlock_radix_plan *r = &w->radix;
	uint64_t *addresses = NULL;
	uint32_t i, level, first = 0;
	int ret;

	ret = dma_get(w, "booter", w->booter_image_size, &w->booter);
	if (ret)
		return ret;
	memcpy(w->booter.cpu, w->assets->booter.data + 72, w->booter_image_size);
	ret = dma_get(w, "v67", GU_V67_SIZE, &w->v67);
	if (ret)
		return ret;
	memcpy(w->v67.cpu, w->assets->v67.data, GU_V67_SIZE);
	ret = dma_get(w, "metadata", GU_WPR_META_SIZE, &w->meta);
	if (ret)
		return ret;
	w->stock_size = w->sig_span.size;
	ret = dma_get(w, "stock-signature", (size_t)w->stock_size, &w->stock);
	if (ret)
		return ret;
	memcpy(w->stock.cpu, w->assets->gsp.data + w->sig_span.offset, (size_t)w->stock_size);
	ret = dma_get(w, "boot-image", w->boot_desc.image_size, &w->boot);
	if (ret)
		return ret;
	memcpy(w->boot.cpu, w->assets->boot.data, w->boot_desc.image_size);
	{
		uint32_t fuse_raw = 0, fuse_ver, index;

		index = w->booter_hdr.ucode_id - 1;
		if (read_bar(w, GU_FUSE_SEC2_UCODE1 + index * 4, &fuse_raw))
			return -EIO;
		fuse_ver = gpu_unlock_fuse_version(fuse_raw);
		note(w, 0, "Booter signature: fuse_raw=%#x version=%u signatures=%u size=%u",
		     fuse_raw, fuse_ver, w->booter_hdr.num_sigs, w->booter_hdr.sig_bytes);
		ret = gpu_unlock_booter_patch(w->booter.cpu, w->booter_image_size, &w->booter_hdr,
					      w->assets->booter.data + 72 + w->booter_image_size,
					      w->booter_hdr.sig_bytes, fuse_ver);
		if (ret)
			return ret;
	}
	w->page_count = (uint32_t)(r->table_pages + r->pages[3]);
	w->pages = calloc(w->page_count, sizeof(*w->pages));
	addresses = calloc(w->page_count, sizeof(*addresses));
	if (!w->pages || !addresses) {
		free(addresses);
		return -ENOMEM;
	}
	for (i = 0; i < w->page_count; i++) {
		struct dma_obj obj = { 0 };

		ret = dma_get(w, "radix-page", GU_RADIX_PAGE, &obj);
		if (ret)
			goto out;
		w->pages[i].cpu = obj.cpu;
		w->pages[i].dma = obj.dma;
		w->pages_allocated++;
		addresses[i] = obj.dma;
		memset(obj.cpu, 0, GU_RADIX_PAGE);
		if (i >= r->table_pages) {
			uint64_t offset = (uint64_t)(i - r->table_pages) * GU_RADIX_PAGE;
			size_t n = w->image_span.size - offset;

			if (n > GU_RADIX_PAGE)
				n = GU_RADIX_PAGE;
			memcpy(obj.cpu, w->assets->gsp.data + w->image_span.offset + offset, n);
		}
	}
	for (level = 0; level < 3; level++) {
		uint32_t child = first + (uint32_t)r->pages[level];

		for (i = 0; i < r->pages[level]; i++) {
			uint32_t at = i * (GU_RADIX_PAGE / 8);
			uint32_t n = (uint32_t)r->pages[level + 1] - at;

			if (n > GU_RADIX_PAGE / 8)
				n = GU_RADIX_PAGE / 8;
			ret = gpu_unlock_radix_page(w->pages[first + i].cpu, addresses + child + at, n);
			if (ret)
				goto out;
		}
		first = child;
	}
out:
	free(addresses);
	return ret;
}

static int wait_gfw(struct work *w, int record_entry)
{
	uint64_t deadline = w->hw->now_us(w->hw->ctx) + GU_GFW_TIMEOUT_US;
	int assessed = -EAGAIN;

	for (;;) {
		struct gpu_unlock_gfw_sample sample;
		uint32_t vendor = 0xffff;

		memset(&sample, 0, sizeof(sample));
		if (read_bar(w, GU_GFW_PLM_OFFSET, &sample.plm) ||
		    read_bar(w, GU_GFW_BOOT_OFFSET, &sample.boot) ||
		    read_bar(w, GU_GFW_CPUCTL_OFFSET, &sample.cpuctl))
			return -EIO;
		if (!cfg_read(w, PCI_VENDOR_ID, 2, &vendor) && vendor != 0xffff)
			sample.config_ok = 1;
		assessed = gpu_unlock_gfw_assess(&sample);
		if (!assessed) {
			uint32_t ss0, ss1, wpr_hi;

			if (read_bar(w, GU_FEAT_PLM_OFFSET, &w->plm_entry) ||
			    read_bar(w, GU_FEAT_SS0_OFFSET, &ss0) || ss0 == ~0u ||
			    read_bar(w, GU_FEAT_SS1_OFFSET, &ss1) || ss1 == ~0u ||
			    read_bar(w, 0x001fa828, &wpr_hi) || inaccessible(wpr_hi))
				return -ENODEV;
			w->cold_ss0 = ss0;
			w->cold_ss1 = ss1;
			note(w, 0, "entry: plm=%#x ss0=%#x ss1=%#x wpr2_hi=%#x",
			     w->plm_entry, ss0, ss1, wpr_hi);
			if (!record_entry)
				return 0;
			if (w->plm_entry == ~0u) {
				detail(w, "FEAT_OVR_PLM already open (%#x); card left as found", w->plm_entry);
				return -EALREADY;
			}
			if (wpr_hi >> 4) {
				detail(w, "WPR2 already enabled (hi=%#x); power off before retrying", wpr_hi);
				return -EBUSY;
			}
			return 0;
		}
		if (assessed != -EAGAIN)
			return assessed;
		if (w->hw->now_us(w->hw->ctx) >= deadline) {
			detail(w, "GFW boot did not finish within %u us", GU_GFW_TIMEOUT_US);
			return -ETIMEDOUT;
		}
		w->hw->stall(w->hw->ctx, 1000);
	}
}

static int do_fwsec(struct work *w)
{
	static const struct falcon_eng gsp = {
		.base = 0x00110000, .fbif = 0x00110600, .falcon2 = 0x00111000,
	};
	size_t mapped;
	uint8_t *rom = NULL;
	struct gpu_unlock_fwsec fw;
	uint32_t fuse_raw = 0, version, scratch, wpr_lo, wpr_hi, sig_at = 0;
	uint32_t command = 0;
	uint64_t frts = w->layout.frts_offset;
	int ret;

	note(w, 0, "FWSEC: reading PROM at %#x", PROM_OFF);
	if (w->hw->bar_len < PROM_OFF + 0x1a)
		return -ENODEV;
	mapped = w->hw->bar_len - PROM_OFF;
	if (mapped > 1024 * 1024)
		mapped = 1024 * 1024;
	rom = malloc(mapped);
	if (!rom)
		return -ENOMEM;
	{
		size_t done = 0;

		while (done < mapped) {
			uint32_t chunk[256];
			uint32_t n = (uint32_t)((mapped - done) / 4);

			if (n > 256)
				n = 256;
			if (!n) {
				ret = -EINVAL;
				goto out;
			}
			ret = read_bar_n(w, (uint32_t)(PROM_OFF + done), chunk, n);
			if (ret)
				goto out;
			memcpy(rom + done, chunk, n * 4);
			done += n * 4;
		}
	}
	note(w, 0, "FWSEC: PROM bytes=%zu signature=%#x", mapped,
	     (unsigned)(rom[0] | (rom[1] << 8)));
	ret = gpu_unlock_vbios_fwsec(rom, mapped, &fw);
	if (ret) {
		detail(w, "VBIOS FWSEC not in a layout this 610.43.03 port accepts (%d). Nothing written.", ret);
		note(w, 1, "FWSEC-FRTS not found in board ROM (%d)", ret);
		goto out;
	}
	note(w, 0, "FWSEC parsed: image_off=%#x ucode=%u engine=%#x versions=%#x",
	     fw.image_off, fw.ucode_id, fw.engine_mask, fw.sig_versions);
	w->fwsec_ucode = fw.ucode_id;
	w->fwsec_engine = fw.engine_mask;
	w->fwsec_versions = fw.sig_versions;
	w->fwsec_image_off = fw.image_off;
	w->fwsec_ok = fw.engine_mask == 0x400;
	if (fw.engine_mask != 0x400) {
		detail(w, "FWSEC engine mask %#x is not GSP 0x400; card left stock", fw.engine_mask);
		ret = -EOPNOTSUPP;
		goto out;
	}
	ret = dma_get(w, "fwsec", fw.image_size, &w->fwsec);
	if (ret)
		goto out;
	w->fwsec_size = fw.image_size;
	memcpy(w->fwsec.cpu, rom + fw.image_off, fw.image_size);
	ret = gpu_unlock_fwsec_patch_frts(w->fwsec.cpu, &fw, frts);
	if (ret) {
		detail(w, "FWSEC-FRTS patch rejected (%d); ROM interface is not the audited V3 mapper", ret);
		goto out;
	}
	if (!fw.ucode_id || read_bar(w, 0x008241c0 + (fw.ucode_id - 1) * 4, &fuse_raw)) {
		ret = -EIO;
		goto out;
	}
	version = gpu_unlock_fuse_version(fuse_raw);
	note(w, 0, "FWSEC fuse: raw=%#x version=%u", fuse_raw, version);
	ret = gpu_unlock_fwsec_sig_offset(fw.sig_versions, version, 384, &sig_at);
	if (ret) {
		detail(w, "FWSEC fuse version %u is not in the ROM signature mask %#x",
		       version, fw.sig_versions);
		goto out;
	}
	memcpy((uint8_t *)w->fwsec.cpu + fw.data_off + fw.pkc_off, rom + fw.sig_off + sig_at, 384);
	if (cfg_read(w, PCI_COMMAND, 2, &command)) {
		ret = -EIO;
		goto out;
	}
	command |= GU_PCI_COMMAND_MASTER;
	if (cfg_write(w, PCI_COMMAND, 2, command) ||
	    cfg_read(w, PCI_COMMAND, 2, &command) ||
	    !(command & GU_PCI_COMMAND_MASTER)) {
		ret = -EIO;
		goto out;
	}
	w->master = 1;
	w->firmware_started = 1;
	ret = falcon_hs(w, &gsp, 0, fw.imem_size, fw.imem_va, fw.imem_pa,
			fw.data_off, fw.dmem_size, fw.dmem_pa, fw.pkc_off,
			fw.engine_mask, fw.ucode_id, w->fwsec.dma, 0, 0, 0);
	if (ret)
		goto out;
	if (read_bar(w, 0x00001400 + 0x0e * 4, &scratch)) {
		ret = -EIO;
		goto out;
	}
	note(w, 0, "FWSEC result: scratch=%#x expected_hi16=0", scratch);
	if (scratch >> 16) {
		ret = -EIO;
		goto out;
	}
	if (read_bar(w, 0x001fa824, &wpr_lo) || wpr_lo == ~0u ||
	    read_bar(w, 0x001fa828, &wpr_hi) || wpr_hi == ~0u) {
		ret = -EIO;
		goto out;
	}
	note(w, 0, "FWSEC WPR2: low=%#x high=%#x expected_page=%#llx end=%#llx",
	     wpr_lo, wpr_hi, (unsigned long long)(frts >> 12),
	     (unsigned long long)w->layout.wpr_end);
	if (!(wpr_hi >> 4) || (wpr_hi >> 4) < (wpr_lo >> 4) ||
	    ((uint64_t)(wpr_hi >> 4) << 12) >= w->layout.wpr_end ||
	    (wpr_lo >> 4) != (uint32_t)(frts >> 12))
		ret = -EIO;
out:
	free(rom);
	return ret;
}

static void put_le64(uint8_t *dest, uint64_t value)
{
	unsigned int i;

	for (i = 0; i < 8; i++)
		dest[i] = (uint8_t)(value >> (8 * i));
}

static int do_signature(struct work *w)
{
	uint8_t *meta = w->meta.cpu;

	if (!meta || !w->stock.cpu || !w->pages_allocated || w->signature_calls >= 2)
		return -EINVAL;
	if (w->signature_calls == 0) {
		struct gpu_unlock_wpr_args args;
		int ret;

		memset(&args, 0, sizeof(args));
		args.fb_size = w->layout_in.usable_fb;
		args.vga_offset = w->layout_in.vga_base;
		args.frts_size = w->layout_in.frts_size;
		args.signature_dma = w->v67.dma;
		args.signature_size = GU_V67_SIZE;
		args.radix_dma = w->pages[0].dma;
		args.image_size = w->image_span.size;
		args.boot_dma = w->boot.dma;
		args.boot = w->boot_desc;
		ret = gpu_unlock_wpr_meta_pack(meta, &w->layout, &args);
		if (ret)
			return ret;
		w->hw->wmb(w->hw->ctx);
		w->published = 1;
		note(w, 0, "published V67 signature dma=%#llx", (unsigned long long)w->v67.dma);
	} else {
		put_le64(meta + 72, w->stock.dma);
		put_le64(meta + 80, w->stock_size);
		w->hw->wmb(w->hw->ctx);
		w->published = 0;
		note(w, 0, "restored stock signature dma=%#llx", (unsigned long long)w->stock.dma);
	}
	w->signature_calls++;
	return 0;
}

static int do_boot(struct work *w)
{
	static const struct falcon_eng sec2 = {
		.base = SEC2_BASE, .fbif = SEC2_FBIF, .falcon2 = SEC2_FALCON2,
	};
	const struct gpu_unlock_booter_hdr *h = &w->booter_hdr;

	if (!w->published || !w->master || !w->firmware_started)
		return -EINVAL;
	return falcon_hs(w, &sec2, h->app_code_off, h->app_code_size, h->app_code_off, 0,
			 h->os_data_off, h->os_data_size, 0, h->patch_loc - h->os_data_off,
			 h->engine_id, h->ucode_id, w->booter.dma,
			 (uint32_t)w->meta.dma, (uint32_t)(w->meta.dma >> 32), 1);
}

static int write_selector(struct work *w, const char *name, uint32_t off, uint32_t unlock, int is_ss0)
{
	uint32_t value;

	if (read_bar(w, off, &value) || inaccessible(value))
		return -ENODEV;
	note(w, 0, "selector read: %s=%#x expected_unlock=%#x", name, value, unlock);
	if (value == unlock) {
		if (is_ss0)
			w->ss0_written = 1;
		return 0;
	}
	note(w, 0, "selector write: %s=%#x", name, unlock);
	write_bar(w, off, unlock);
	if (is_ss0)
		w->ss0_written = 1;
	if (read_bar(w, off, &value) || value == ~0u)
		return -ENODEV;
	if (value != unlock) {
		note(w, 1, "selector readback mismatch: %s=%#x expected=%#x", name, value, unlock);
		return -EIO;
	}
	return 0;
}

static int do_selectors(struct work *w)
{
	int ret = write_selector(w, "SS0", GU_FEAT_SS0_OFFSET, GU_SS0_UNLOCK, 1);

	if (ret)
		return ret;
	ret = write_selector(w, "SS1", GU_FEAT_SS1_OFFSET, GU_SS1_UNLOCK, 0);
	if (!ret)
		w->selectors_ok = 1;
	return ret;
}

static int restore_config(struct work *w)
{
	unsigned int i;
	uint32_t devctl;

	if (!w->state_saved)
		return 0;
	for (i = 0; i < 16; i++)
		if (cfg_write(w, i * 4, 4, w->saved_hdr[i]))
			return -EIO;
	if (w->have_devctl) {
		devctl = w->saved_devctl & (uint16_t)~PCI_EXP_DEVCTL_BCR_FLR;
		if (cfg_write(w, w->exp_cap + PCI_EXP_DEVCTL, 2, devctl))
			return -EIO;
	}
	return 0;
}

/* pcie_flr(): wait out pending transactions, set BCR_FLR, wait 100 ms,
 * then wait until config space answers again. */
static int issue_flr(struct work *w)
{
	uint32_t devctl = 0, id = 0;
	uint64_t deadline;
	int ret;

	deadline = w->hw->now_us(w->hw->ctx) + 100000;
	for (;;) {
		uint32_t sta = 0;

		if (cfg_read(w, w->exp_cap + PCI_EXP_DEVSTA, 2, &sta))
			return -EIO;
		if (!(sta & PCI_EXP_DEVSTA_TRPND))
			break;
		if (w->hw->now_us(w->hw->ctx) >= deadline) {
			note(w, 1, "FLR: transactions still pending; resetting anyway");
			break;
		}
		w->hw->stall(w->hw->ctx, 1000);
	}
	if (w->hw->disconnect_display) {
		ret = w->hw->disconnect_display(w->hw->ctx);
		if (ret) {
			detail(w, "display disconnect failed (%d); FLR not issued", ret);
			return ret;
		}
	}
	if (cfg_read(w, w->exp_cap + PCI_EXP_DEVCTL, 2, &devctl))
		return -EIO;
	devctl |= PCI_EXP_DEVCTL_BCR_FLR;
	note(w, 0, "PCIe FLR begin: devctl write %#x", devctl);
	if (cfg_write(w, w->exp_cap + PCI_EXP_DEVCTL, 2, devctl))
		return -EIO;
	w->flr_done = 1;
	w->hw->stall(w->hw->ctx, 100000);
	deadline = w->hw->now_us(w->hw->ctx) + 1000000;
	for (;;) {
		if (!cfg_read(w, PCI_VENDOR_ID, 4, &id) && id == w->identity)
			break;
		if (w->hw->now_us(w->hw->ctx) >= deadline) {
			detail(w, "device did not answer after FLR");
			return -ETIMEDOUT;
		}
		w->hw->stall(w->hw->ctx, 1000);
	}
	return restore_config(w);
}

static int wait_post_flr_bar(struct work *w, uint32_t chip)
{
	uint64_t deadline = w->hw->now_us(w->hw->ctx) + 1000000;
	uint32_t value = 0;

	for (;;) {
		if (read_bar(w, 0, &value))
			return -EIO;
		if (value == chip) {
			note(w, 0, "post-FLR BAR ready: chip=%#x", value);
			return 0;
		}
		if (w->hw->now_us(w->hw->ctx) >= deadline) {
			note(w, 1, "post-FLR BAR timeout: chip=%#x expected=%#x", value, chip);
			return -ETIMEDOUT;
		}
		w->hw->stall(w->hw->ctx, 1000);
	}
}

static int wait_post_flr_gfw(struct work *w)
{
	uint64_t deadline = w->hw->now_us(w->hw->ctx) + GU_GFW_TIMEOUT_US;
	struct gpu_unlock_gfw_sample sample;
	uint32_t identity = 0;
	int ret = -EAGAIN;

	for (;;) {
		memset(&sample, 0, sizeof(sample));
		ret = cfg_read(w, PCI_VENDOR_ID, 4, &identity);
		sample.config_ok = !ret && identity == w->identity;
		if (!sample.config_ok) {
			ret = -ENODEV;
			break;
		}
		if (read_bar(w, GU_GFW_CPUCTL_OFFSET, &sample.cpuctl) ||
		    read_bar(w, GU_GFW_PLM_OFFSET, &sample.plm)) {
			ret = -EIO;
			break;
		}
		if (!inaccessible(sample.plm) && (sample.plm & GU_GFW_PLM_LEVEL0) &&
		    read_bar(w, GU_GFW_BOOT_OFFSET, &sample.boot)) {
			ret = -EIO;
			break;
		}
		ret = inaccessible(sample.plm) || inaccessible(sample.boot) ||
			inaccessible(sample.cpuctl) ? -EAGAIN : gpu_unlock_gfw_assess(&sample);
		if (!ret)
			break;
		if (w->hw->now_us(w->hw->ctx) >= deadline) {
			ret = -ETIMEDOUT;
			break;
		}
		w->hw->stall(w->hw->ctx, 1000);
	}
	note(w, ret ? 1 : 0, "post-FLR GFW result: error=%d pci=%#x plm=%#x boot=%#x cpuctl=%#x",
	     ret, identity, sample.plm, sample.boot, sample.cpuctl);
	return ret;
}

static int hold_sec2_reset(struct work *w, const char *phase)
{
	unsigned int j;
	uint32_t engine, before, first = 0, hwcfg;
	int ret;

	if (read_bar(w, SEC2_BASE + 0x3c0, &engine) || inaccessible(engine))
		return -ENODEV;
	before = engine;
	note(w, 0, "engine reset assert: phase=%s before=%#x", phase, before);
	write_bar(w, SEC2_BASE + 0x3c0, engine | 1);
	for (j = 0; j < 10; j++) {
		if (read_bar(w, SEC2_BASE + 0x3c0, &engine) || inaccessible(engine))
			return -EIO;
		if (!j)
			first = engine;
	}
	note(w, 0, "engine reset propagation: phase=%s first=%#x tenth=%#x", phase, first, engine);
	ret = poll_us(w, SEC2_BASE + 0x3c0, 1, 1, 1000, 1);
	if (ret)
		return ret;
	if (read_bar(w, SEC2_BASE + 0x3c0, &engine) || inaccessible(engine))
		return -EIO;
	write_bar(w, SEC2_BASE + 0x3c0, engine & ~1u);
	for (j = 0; j < 10; j++)
		if (read_bar(w, SEC2_BASE + 0x3c0, &engine) || inaccessible(engine))
			return -EIO;
	ret = poll_us(w, SEC2_BASE + 0x3c0, 1, 0, 1000, 1);
	if (ret)
		return ret;
	ret = poll_us(w, SEC2_BASE + 0xf4, 1u << 12, 0, 1000000, 1);
	if (ret)
		return ret;
	if (read_bar(w, SEC2_BASE + 0xf4, &hwcfg) || inaccessible(hwcfg))
		return -EIO;
	note(w, 0, "engine reset released: phase=%s engine=%#x hwcfg2=%#x", phase, engine, hwcfg);
	return 0;
}

static int clear_master(struct work *w)
{
	uint32_t command = 0;

	if (cfg_read(w, PCI_COMMAND, 2, &command))
		return -EIO;
	command &= ~GU_PCI_COMMAND_MASTER;
	if (cfg_write(w, PCI_COMMAND, 2, command) ||
	    cfg_read(w, PCI_COMMAND, 2, &command) ||
	    (command & GU_PCI_COMMAND_MASTER))
		return -EIO;
	w->master = 0;
	return 0;
}

/* HI.VAL != 0 is what the stock driver calls "WPR2 up". On these Dells an
 * FLR leaves the low 12 bits of the FWSEC value (0x5ffee00 -> 0xe00), and a
 * second FLR does not clear them. A host write is the teardown; it is
 * volatile and a failed write does not change the selector decision. */
static int drop_wpr(struct work *w, uint32_t *lo, uint32_t *hi)
{
	uint32_t nlo = 0, nhi = 0;

	if (!(*hi >> 4))
		return 0;
	note(w, 1, "WPR2 still up after FLR lo=%#x hi=%#x; writing both registers to 0",
	     *lo, *hi);
	write_bar(w, 0x001fa824, 0);
	write_bar(w, 0x001fa828, 0);
	w->hw->wmb(w->hw->ctx);
	if (read_bar(w, 0x001fa824, &nlo) || read_bar(w, 0x001fa828, &nhi))
		return -EIO;
	*lo = nlo;
	*hi = nhi;
	if (nhi >> 4) {
		note(w, 1, "WPR2 write did not stick lo=%#x hi=%#x", nlo, nhi);
		return -EBUSY;
	}
	note(w, 0, "WPR2 down after register write lo=%#x hi=%#x", nlo, nhi);
	return 0;
}

static int do_reset(struct work *w)
{
	uint32_t identity, bar, lo, hi, ss0, ss1, plm, cpuctl, pending;
	uint32_t command = 0;
	unsigned int i;
	int ret;

	if (w->signature_calls != 2)
		return -EPROTO;
	if (read_bar(w, GU_FEAT_SS0_OFFSET, &ss0) || ss0 == ~0u ||
	    read_bar(w, GU_FEAT_SS1_OFFSET, &ss1) || ss1 == ~0u)
		return -ENODEV;
	note(w, 0, "pre-FLR selectors: ss0=%#x expected=%#x ss1=%#x expected=%#x",
	     ss0, GU_SS0_UNLOCK, ss1, GU_SS1_UNLOCK);
	if (ss0 != GU_SS0_UNLOCK || ss1 != GU_SS1_UNLOCK)
		return -EIO;
	if (clear_master(w))
		return -EIO;
	if (read_bar(w, 0, &w->chip) || !w->chip || inaccessible(w->chip))
		return -ENODEV;
	ret = issue_flr(w);
	note(w, ret ? 1 : 0, "PCIe FLR returned: result=%d", ret);
	if (ret)
		return ret;
	if (cfg_read(w, PCI_VENDOR_ID, 4, &identity) || identity != w->identity ||
	    cfg_read(w, PCI_COMMAND, 2, &command) || command == 0xffff ||
	    (command & GU_PCI_COMMAND_MASTER) || !(command & GU_PCI_COMMAND_MEMORY))
		return -ENODEV;
	for (i = 0; i < 6; i++) {
		if (cfg_read(w, PCI_BAR0 + i * 4, 4, &bar) || bar != w->bars[i]) {
			note(w, 1, "post-FLR BAR%u: actual=%#x expected=%#x", i, bar, w->bars[i]);
			return -EIO;
		}
	}
	ret = wait_post_flr_bar(w, w->chip);
	if (ret)
		return ret;
	ret = wait_post_flr_gfw(w);
	if (ret)
		return ret;
	ret = hold_sec2_reset(w, "post-FLR");
	if (ret)
		return ret;
	/* Dell's root port left Transaction Pending set after a completed FLR.
	 * Failing here skipped the selector readback and started a second FLR.
	 * The bit is logged and is not a failed commit. */
	pending = 0xffff;
	if (cfg_read(w, w->exp_cap + PCI_EXP_DEVSTA, 2, &pending) || pending == 0xffff)
		note(w, 1, "post-FLR device status unreadable (%#x)", pending);
	else if (pending & PCI_EXP_DEVSTA_TRPND)
		note(w, 1, "post-FLR transaction pending still set (devsta=%#x); reading selectors anyway",
		     pending);
	/* The saved config header, including BAR0, is written back before any
	 * of these reads. Chip id and GFW already came through the same
	 * PciIo Mem.Read, so this is the live mapping, not a cached BAR. */
	note(w, 0, "post-FLR BAR0 config=%#x; reading selectors through that mapping",
	     w->bars[0]);
	cpuctl = lo = hi = ss0 = ss1 = plm = ~0u;
	{
		int dead = 0;

		if (read_bar(w, GU_GFW_CPUCTL_OFFSET, &cpuctl) || inaccessible(cpuctl))
			dead = 1;
		if (read_bar(w, 0x001fa824, &lo) || inaccessible(lo))
			dead = 1;
		if (read_bar(w, 0x001fa828, &hi) || inaccessible(hi))
			dead = 1;
		if (read_bar(w, GU_FEAT_SS0_OFFSET, &ss0) || inaccessible(ss0))
			dead = 1;
		if (read_bar(w, GU_FEAT_SS1_OFFSET, &ss1) || inaccessible(ss1))
			dead = 1;
		/* FEAT_OVR_PLM == ~0 is the open the booter just performed.
		 * inaccessible() treats ~0 as a dead register, and that aborted
		 * the commit on the Dell cards before SS0/SS1 were logged.
		 * unlock_610.c only rejects a FECS reset pattern here. */
		if (read_bar(w, GU_FEAT_PLM_OFFSET, &plm))
			dead = 1;
		note(w, 0,
		     "post-FLR readback: cpuctl=%#x devsta=%#x WPR2=%08x:%08x SS0=%08x SS1=%08x PLM=%08x",
		     cpuctl, pending, lo, hi, ss0, ss1, plm);
		if (dead)
			return -ENODEV;
	}
	if ((plm & 0xffff0000u) == 0xbadf0000u) {
		detail(w, "post-FLR FEAT_OVR_PLM=%#x is FECS reset", plm);
		return -ENODEV;
	}
	if (ss0 == GU_SS0_UNLOCK && ss1 == GU_SS1_UNLOCK) {
		int wpr = 0;

		/* Selectors survived. A second FLR does not clear the sticky
		 * WPR residue on this hardware and blanks the display again. */
		if (hi >> 4)
			wpr = drop_wpr(w, &lo, &hi);
		w->quiesced = 1;
		if (wpr)
			note(w, 1, "selectors committed; WPR2 hi=%#x remains. No second FLR", hi);
		if (!(cpuctl & GU_GFW_CPUCTL_HALTED))
			note(w, 1, "post-FLR GSP CPUCTL=%#x is not halted; selectors are still committed",
			     cpuctl);
		return 0;
	}
	detail(w, "selectors did not survive FLR ss0=%#x ss1=%#x wpr_hi=%#x plm=%#x",
	       ss0, ss1, hi, plm);
	return -EIO;
}

/* UEFI delta: a failed attempt that already started Falcon firmware must FLR
 * with the selectors still at their cold values, or the Windows driver sees
 * WPR2 up and refuses the card. The kernel module instead retains DMA and
 * returns; it does not have to chainload an OS. */
static int recovery_flr(struct work *w)
{
	uint32_t lo = 0, hi = 0;
	int ret;

	note(w, 1, "recovery FLR: one bounded reset because the unlock was not confirmed");
	if (clear_master(w))
		return -EIO;
	if (!w->chip && (read_bar(w, 0, &w->chip) || inaccessible(w->chip)))
		return -ENODEV;
	ret = issue_flr(w);
	if (ret)
		return ret;
	ret = wait_post_flr_bar(w, w->chip);
	if (ret)
		return ret;
	ret = hold_sec2_reset(w, "recovery");
	if (ret)
		return ret;
	if (read_bar(w, 0x001fa824, &lo) || inaccessible(lo) ||
	    read_bar(w, 0x001fa828, &hi) || inaccessible(hi))
		return -EIO;
	if (hi >> 4 && drop_wpr(w, &lo, &hi)) {
		detail(w, "recovery FLR left WPR2 enabled hi=%#x", hi);
		return -EBUSY;
	}
	w->quiesced = 1;
	note(w, 0, "recovery FLR complete, WPR2 down, selectors left uncommitted");
	return 0;
}

static int restore_ss0(struct work *w)
{
	uint32_t value = 0;

	if (!w->ss0_written || w->selectors_ok)
		return 0;
	if (w->cold_ss0 == GU_SS0_UNLOCK)
		return 0;
	note(w, 1, "restoring SS0 to cold value %#x", w->cold_ss0);
	write_bar(w, GU_FEAT_SS0_OFFSET, w->cold_ss0);
	if (read_bar(w, GU_FEAT_SS0_OFFSET, &value) || value != w->cold_ss0) {
		detail(w, "SS0 restore failed (now %#x, cold %#x)", value, w->cold_ss0);
		return -EIO;
	}
	w->ss0_written = 0;
	return 0;
}

static void unwind_command(struct work *w)
{
	uint32_t now = 0;
	uint16_t want;

	if (!w->cmd_valid)
		return;
	if (cfg_read(w, PCI_COMMAND, 2, &now) || now == 0xffff)
		return;
	want = gpu_unlock_command_restore(w->original_cmd, (uint16_t)now);
	if (want != (uint16_t)now)
		cfg_write(w, PCI_COMMAND, 2, want);
	note(w, 0, "restore PCI command: actual target=%#x original=%#x",
	     want, w->original_cmd);
}

static void fill_report(struct work *w, struct gu_report *report, int ret)
{
	uint32_t ss0 = 0, ss1 = 0, plm = 0, wpr = 0;

	memset(report, 0, sizeof(*report));
	report->error = ret;
	report->flr_done = w->flr_done;
	report->dma_retained = w->retained;
	report->chip = w->chip;
	report->plm = w->plm_entry;
	report->ss0 = w->cold_ss0;
	report->ss1 = w->cold_ss1;
	report->fwsec_ok = w->fwsec_ok;
	report->fwsec_ucode = w->fwsec_ucode;
	report->fwsec_engine = w->fwsec_engine;
	report->fwsec_versions = w->fwsec_versions;
	report->fwsec_image_off = w->fwsec_image_off;
	/* ~0 is a live open PLM, not a missing BAR. Only a FECS reset is dead. */
	if (!read_bar(w, GU_FEAT_PLM_OFFSET, &plm) && (plm & 0xffff0000u) != 0xbadf0000u)
		report->plm = plm;
	if (!read_bar(w, GU_FEAT_SS0_OFFSET, &ss0) && !inaccessible(ss0))
		report->ss0 = ss0;
	if (!read_bar(w, GU_FEAT_SS1_OFFSET, &ss1) && !inaccessible(ss1))
		report->ss1 = ss1;
	if (!read_bar(w, 0x001fa828, &wpr) && !inaccessible(wpr))
		report->wpr_hi = wpr;
	if (!ret && w->selectors_ok &&
	    report->ss0 == GU_SS0_UNLOCK && report->ss1 == GU_SS1_UNLOCK) {
		report->verdict = GU_VERDICT_UNLOCKED;
		if (report->wpr_hi >> 4)
			gu_snprintf(report->detail, sizeof(report->detail),
				    "unlocked ss0=%08x ss1=%08x; WPR2 hi=%#x still set",
				    report->ss0, report->ss1, report->wpr_hi);
		else
			gu_snprintf(report->detail, sizeof(report->detail),
				    "unlocked ss0=%08x ss1=%08x", report->ss0, report->ss1);
	} else if (w->retained || (w->ss0_written && report->ss0 == GU_SS0_UNLOCK && !w->selectors_ok) ||
		   (w->firmware_started && !w->quiesced)) {
		report->verdict = GU_VERDICT_FAIL_DIRTY;
		if (w->detail[0])
			gu_snprintf(report->detail, sizeof(report->detail), "%s", w->detail);
		else
			gu_snprintf(report->detail, sizeof(report->detail),
				    "stage=%s error=%d; card may not be stock", w->stage, ret);
	} else {
		report->verdict = GU_VERDICT_FAIL_STOCK;
		if (w->detail[0])
			gu_snprintf(report->detail, sizeof(report->detail), "%s", w->detail);
		else
			gu_snprintf(report->detail, sizeof(report->detail),
				    "stage=%s error=%d; card left stock", w->stage, ret);
	}
}

int gu_unlock_card(struct gu_hw *hw, const struct gu_assets *assets, struct gu_report *report)
{
	struct work *w;
	int ret;

	if (!hw || !hw->read32 || !hw->write32 || !hw->cfg_read || !hw->cfg_write ||
	    !hw->dma_alloc || !hw->dma_free || !hw->stall || !hw->now_us || !hw->wmb ||
	    !assets || !report)
		return -EINVAL;
	w = calloc(1, sizeof(*w));
	if (!w)
		return -ENOMEM;
	w->hw = hw;
	w->assets = assets;
	memcpy(w->stage, "assets", 7);
	ret = parse_assets(w);
	if (!ret) {
		memcpy(w->stage, "claim", 6);
		ret = claim(w);
	}
	if (!ret) {
		memcpy(w->stage, "layout", 7);
		ret = do_layout(w);
	}
	if (!ret) {
		memcpy(w->stage, "dma", 4);
		ret = do_dma(w);
	}
	if (!ret) {
		memcpy(w->stage, "gfw", 4);
		ret = wait_gfw(w, 1);
	}
	if (!ret) {
		memcpy(w->stage, "fwsec", 6);
		ret = do_fwsec(w);
	}
	if (!ret) {
		memcpy(w->stage, "publish", 8);
		ret = do_signature(w);
	}
	if (!ret) {
		memcpy(w->stage, "booter", 7);
		ret = do_boot(w);
	}
	if (!ret) {
		memcpy(w->stage, "unpublish", 10);
		ret = do_signature(w);
	}
	if (!ret) {
		memcpy(w->stage, "selectors", 10);
		ret = do_selectors(w);
	}
	if (!ret) {
		memcpy(w->stage, "flr", 4);
		ret = do_reset(w);
	}
	/* Never leave the V67 signature published, and never leave only SS0 written. */
	if (ret && w->signature_calls == 1)
		do_signature(w);
	if (ret && w->ss0_written && !w->selectors_ok)
		restore_ss0(w);
	if (ret && w->firmware_started && !w->quiesced) {
		int rec = recovery_flr(w);

		if (rec) {
			w->retained = 1;
			if (!w->detail[0])
				detail(w, "recovery FLR failed (%d) after stage %s", rec, w->stage);
			note(w, 1, "recovery FLR failed: %d", rec);
		}
	}
	fill_report(w, report, ret);
	free_dma(w);
	unwind_command(w);
	note(w, ret ? 1 : 0, "card result: stage=%s error=%d verdict=%d ss0=%08x ss1=%08x flr=%d retained=%d",
	     w->stage, ret, report->verdict, report->ss0, report->ss1, report->flr_done, report->dma_retained);
	free(w);
	return ret;
}

static int enable_memory_for_read(struct work *w, uint32_t *saved, int *changed)
{
	uint32_t command = 0;

	*changed = 0;
	if (cfg_read(w, PCI_COMMAND, 2, &command) || command == 0xffff)
		return -ENODEV;
	*saved = command;
	if (command & GU_PCI_COMMAND_MEMORY)
		return 0;
	if (cfg_write(w, PCI_COMMAND, 2, command | GU_PCI_COMMAND_MEMORY))
		return -EIO;
	*changed = 1;
	return 0;
}

int gu_diagnose_card(struct gu_hw *hw, struct gu_report *report)
{
	struct work *w;
	uint32_t saved = 0;
	int changed = 0;
	int ret = 0;
	size_t mapped;
	uint8_t *rom = NULL;

	if (!hw || !report)
		return -EINVAL;
	memset(report, 0, sizeof(*report));
	w = calloc(1, sizeof(*w));
	if (!w)
		return -ENOMEM;
	w->hw = hw;
	report->verdict = GU_VERDICT_DIAG;
	if (hw->bar_len < SEC2_FALCON2 + 0x1000) {
		gu_snprintf(report->detail, sizeof(report->detail),
			    "BAR0 length %#llx is shorter than SEC2; nothing read",
			    (unsigned long long)hw->bar_len);
		free(w);
		return -EINVAL;
	}
	ret = enable_memory_for_read(w, &saved, &changed);
	if (ret) {
		gu_snprintf(report->detail, sizeof(report->detail), "config read failed");
		goto out;
	}
	if (read_bar(w, 0, &report->chip) || inaccessible(report->chip)) {
		ret = -EIO;
		gu_snprintf(report->detail, sizeof(report->detail), "BAR0 chip id unreadable");
		goto restore;
	}
	if (read_bar(w, GU_FEAT_PLM_OFFSET, &report->plm) ||
	    read_bar(w, GU_FEAT_SS0_OFFSET, &report->ss0) ||
	    read_bar(w, GU_FEAT_SS1_OFFSET, &report->ss1) ||
	    read_bar(w, 0x001fa828, &report->wpr_hi)) {
		ret = -EIO;
		gu_snprintf(report->detail, sizeof(report->detail), "selector registers unreadable");
		goto restore;
	}
	if (hw->bar_len < PROM_OFF + 0x1a) {
		gu_snprintf(report->detail, sizeof(report->detail),
			    "PROM window is outside BAR0; selectors only");
		goto restore;
	}
	mapped = hw->bar_len - PROM_OFF;
	if (mapped > 1024 * 1024)
		mapped = 1024 * 1024;
	rom = malloc(mapped);
	if (!rom) {
		ret = -ENOMEM;
		goto restore;
	}
	{
		size_t done = 0;

		while (done < mapped) {
			uint32_t chunk[256];
			uint32_t n = (uint32_t)((mapped - done) / 4);

			if (n > 256)
				n = 256;
			if (read_bar_n(w, (uint32_t)(PROM_OFF + done), chunk, n)) {
				ret = -EIO;
				gu_snprintf(report->detail, sizeof(report->detail),
					    "PROM read failed at %#zx", PROM_OFF + done);
				goto restore;
			}
			memcpy(rom + done, chunk, n * 4);
			done += n * 4;
		}
	}
	{
		struct gpu_unlock_fwsec fw;
		int parsed = gpu_unlock_vbios_fwsec(rom, mapped, &fw);

		if (parsed) {
			report->fwsec_ok = 0;
			gu_snprintf(report->detail, sizeof(report->detail),
				    "VBIOS FWSEC parse failed (%d). ROM is not the layout this port expects. Nothing written. plm=%08x ss0=%08x ss1=%08x",
				    parsed, report->plm, report->ss0, report->ss1);
		} else {
			report->fwsec_ok = fw.engine_mask == 0x400;
			report->fwsec_ucode = fw.ucode_id;
			report->fwsec_engine = fw.engine_mask;
			report->fwsec_versions = fw.sig_versions;
			report->fwsec_image_off = fw.image_off;
			if (fw.engine_mask != 0x400)
				gu_snprintf(report->detail, sizeof(report->detail),
					    "FWSEC engine %#x is not GSP 0x400 (ucode %u). Nothing written. plm=%08x ss0=%08x ss1=%08x",
					    fw.engine_mask, fw.ucode_id, report->plm, report->ss0, report->ss1);
			else
				gu_snprintf(report->detail, sizeof(report->detail),
					    "diagnostic plm=%08x ss0=%08x ss1=%08x wpr_hi=%08x fwsec ucode=%u engine=%#x versions=%#x image_off=%#x",
					    report->plm, report->ss0, report->ss1, report->wpr_hi,
					    fw.ucode_id, fw.engine_mask, fw.sig_versions, fw.image_off);
		}
	}
restore:
	if (changed)
		cfg_write(w, PCI_COMMAND, 2, saved);
out:
	free(rom);
	report->error = ret;
	if (!report->detail[0])
		gu_snprintf(report->detail, sizeof(report->detail), "diagnostic error %d", ret);
	note(w, ret ? 1 : 0, "diagnostic: %s", report->detail);
	free(w);
	return ret;
}
