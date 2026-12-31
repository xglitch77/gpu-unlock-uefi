/* SPDX-License-Identifier: GPL-2.0-only */
/* Host mock of the cold-boot register protocol. This is not a GPU. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "layout_610.h"
#include "transaction.h"
#include "vbios_610.h"

#define CHIP_ID 0x170000a1u
#define FB_MB 24576u
#define PROM_OFF 0x00300000u
#define SHADOW_MAX 4096

struct mock {
	uint8_t cfg[256];
	uint8_t *prom;
	uint32_t shadow_off[SHADOW_MAX];
	uint32_t shadow_val[SHADOW_MAX];
	int shadow_n;
	int open_plm;
	int ss1_sticks;
	int flr_count;
	int mmio_writes;
	int cfg_writes;
	uint32_t ss0_writes[8];
	int ss0_n;
	uint32_t ss1_writes[8];
	int ss1_n;
	uint64_t clock;
	int dma_live;
	uint64_t next_dma;
	void *cpus[128];
	int disconnects;
	uint32_t cold_ss0;
	uint32_t cold_ss1;
	int ss_survive;
	int plm_survives;
	uint32_t wpr_residue;
	int wpr_ignore_write;
	int retained_page_logs;
};

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static int shadow_find(struct mock *m, uint32_t off)
{
	int i;

	for (i = 0; i < m->shadow_n; i++)
		if (m->shadow_off[i] == off)
			return i;
	return -1;
}

static void shadow_set(struct mock *m, uint32_t off, uint32_t val)
{
	int i = shadow_find(m, off);

	if (i < 0) {
		assert(m->shadow_n < SHADOW_MAX);
		i = m->shadow_n++;
		m->shadow_off[i] = off;
	}
	m->shadow_val[i] = val;
}

static int default_reg(struct mock *m, uint32_t off, uint32_t *val)
{
	if (off >= PROM_OFF && off + 4 <= PROM_OFF + 1024 * 1024) {
		memcpy(val, m->prom + (off - PROM_OFF), 4);
		return 0;
	}
	switch (off) {
	case 0x00000000: *val = CHIP_ID; return 0;
	case 0x00118128: *val = 1; return 0;
	case 0x00118234: *val = 0xff; return 0;
	case 0x00110100: *val = 0x10; return 0;
	case 0x001100f4: *val = 1u << 31; return 0;
	case 0x008400f4: *val = 1u << 31; return 0;
	case 0x001183a4: *val = FB_MB; return 0;
	case 0x00625f04: *val = 0; return 0;
	case 0x001fa7c8: *val = 1; return 0;
	case 0x001fa824: *val = 0; return 0;
	case 0x001fa828: *val = 0; return 0;
	case 0x001fa82c: *val = 0; return 0;
	case 0x001fa830: *val = 0; return 0;
	case 0x00823804: *val = 0xffffff8f; return 0;
	case 0x0082381c: *val = m->cold_ss0; return 0;
	case 0x00823820: *val = m->cold_ss1; return 0;
	default: *val = 0; return 0;
	}
}

static void publish_wpr(struct mock *m)
{
	struct gpu_unlock_layout_in in;
	struct gpu_unlock_layout_out out;

	memset(&in, 0, sizeof(in));
	in.usable_fb = (uint64_t)FB_MB << 20;
	in.vga_base = in.usable_fb - (1ull << 20);
	in.frts_size = 1ull << 20;
	in.boot_size = 24576;
	in.image_size = 4096;
	in.nonwpr_size = 1ull << 20;
	in.heap_request = 88ull << 20;
	assert(!gpu_unlock_layout(&in, &out));
	shadow_set(m, 0x001fa824, (uint32_t)(out.frts_offset >> 12) << 4);
	shadow_set(m, 0x001fa828, (uint32_t)((out.frts_offset >> 12) + 1) << 4);
	shadow_set(m, 0x00001438, 0);
}

static void on_flr(struct mock *m)
{
	int i, kept = 0;
	uint32_t kept_plm = 0;
	int have_plm = 0;

	m->flr_count++;
	for (i = 0; i < m->shadow_n; i++) {
		if (m->ss_survive &&
		    (m->shadow_off[i] == 0x0082381c || m->shadow_off[i] == 0x00823820)) {
			m->shadow_off[kept] = m->shadow_off[i];
			m->shadow_val[kept] = m->shadow_val[i];
			kept++;
		}
		if (m->plm_survives && m->shadow_off[i] == 0x00823804) {
			kept_plm = m->shadow_val[i];
			have_plm = 1;
		}
	}
	m->shadow_n = kept;
	if (have_plm)
		shadow_set(m, 0x00823804, kept_plm);
	if (m->wpr_residue)
		shadow_set(m, 0x001fa828, m->wpr_residue);
	m->cfg[0x04] = 0;
	m->cfg[0x05] = 0;
	memset(m->cfg + 0x10, 0, 24);
	m->cfg[0x58] = (uint8_t)(m->cfg[0x58] & (uint8_t)~0x80);
	m->cfg[0x59] = (uint8_t)(m->cfg[0x59] & (uint8_t)~0x80);
}

static int mock_read32(void *ctx, uint32_t off, uint32_t *val)
{
	struct mock *m = ctx;
	int i;

	if (off == 0x00823820 && !m->ss1_sticks) {
		*val = m->cold_ss1;
		return 0;
	}
	/* PROM is a 1 MiB window at 0x300000. SEC2 (0x840000) sits above it and
	 * must still observe writes. */
	if (off < PROM_OFF || off >= PROM_OFF + 1024u * 1024u) {
		i = shadow_find(m, off);
		if (i >= 0) {
			*val = m->shadow_val[i];
			return 0;
		}
	}
	return default_reg(m, off, val);
}

static int mock_read32_n(void *ctx, uint32_t off, uint32_t *dst, uint32_t count)
{
	uint32_t i;

	for (i = 0; i < count; i++)
		if (mock_read32(ctx, off + i * 4, &dst[i]))
			return -1;
	return 0;
}

static void mock_write32(void *ctx, uint32_t off, uint32_t val)
{
	struct mock *m = ctx;

	m->mmio_writes++;
	if (off == 0x0082381c && m->ss0_n < 8)
		m->ss0_writes[m->ss0_n++] = val;
	if (off == 0x00823820 && m->ss1_n < 8)
		m->ss1_writes[m->ss1_n++] = val;
	if (off == 0x00823820 && !m->ss1_sticks)
		return;
	if (m->wpr_ignore_write && (off == 0x001fa824 || off == 0x001fa828))
		return;
	shadow_set(m, off, val);
	/* Falcon DMA command (base+0x118) retires in the same write on real
	 * silicon: bit0 clear means idle, bit1 set means the transfer completed.
	 * Leaving the command word (0x614) shadowed keeps bit1 clear and the
	 * done poll burns its whole budget. */
	if (off == 0x00110118 || off == 0x00840118)
		shadow_set(m, off, 2);
	if ((off == 0x00110100 || off == 0x00840100) && (val & 2)) {
		shadow_set(m, off, 0x10);
		if (off == 0x00110100)
			publish_wpr(m);
		if (off == 0x00840100 && m->open_plm)
			shadow_set(m, 0x00823804, ~0u);
	}
}

static int mock_cfg_read(void *ctx, unsigned off, unsigned width, uint32_t *val)
{
	struct mock *m = ctx;

	if (off + width > sizeof(m->cfg))
		return -1;
	*val = 0;
	memcpy(val, m->cfg + off, width);
	return 0;
}

static int mock_cfg_write(void *ctx, unsigned off, unsigned width, uint32_t val)
{
	struct mock *m = ctx;

	if (off + width > sizeof(m->cfg))
		return -1;
	m->cfg_writes++;
	memcpy(m->cfg + off, &val, width);
	if (off == 0x58 && width == 2 && (val & 0x8000))
		on_flr(m);
	return 0;
}

static int mock_dma_alloc(void *ctx, size_t size, void **cpu, uint64_t *dma)
{
	struct mock *m = ctx;
	void *p = NULL;
	size_t bytes;
	int i;

	if (!size)
		return -1;
	bytes = (size + 4095) & ~(size_t)4095;
	p = aligned_alloc(4096, bytes);
	if (!p)
		return -1;
	memset(p, 0, bytes);
	for (i = 0; i < 128; i++)
		if (!m->cpus[i]) {
			m->cpus[i] = p;
			break;
		}
	assert(i < 128);
	*cpu = p;
	*dma = m->next_dma;
	m->next_dma += bytes;
	m->dma_live++;
	return 0;
}

static void mock_dma_free(void *ctx, void *cpu)
{
	struct mock *m = ctx;
	int i;

	for (i = 0; i < 128; i++)
		if (m->cpus[i] == cpu) {
			free(cpu);
			m->cpus[i] = NULL;
			m->dma_live--;
			return;
		}
	assert(!"dma_free of unknown buffer");
}

static void mock_stall(void *ctx, uint32_t us)
{
	((struct mock *)ctx)->clock += us;
}

static uint64_t mock_now(void *ctx)
{
	return ((struct mock *)ctx)->clock;
}

static void mock_wmb(void *ctx)
{
	(void)ctx;
}

static int mock_disconnect(void *ctx)
{
	((struct mock *)ctx)->disconnects++;
	return 0;
}

static void mock_log(void *ctx, int err, const char *line)
{
	struct mock *m = ctx;

	if (strstr(line, "retained radix dma="))
		m->retained_page_logs++;
	if (err)
		fprintf(stderr, "gpu_unlock: %s\n", line);
}

static void mock_init(struct mock *m)
{
	memset(m, 0, sizeof(*m));
	m->prom = calloc(1, 1024 * 1024);
	assert(m->prom);
	m->open_plm = 1;
	m->ss1_sticks = 1;
	m->cold_ss0 = 1;
	m->cold_ss1 = 1;
	m->ss_survive = 1;
	m->next_dma = 0x20000000;
	put32(m->cfg + 0x00, 0x220410de);
	put32(m->cfg + 0x04, 0x00100006);
	put32(m->cfg + 0x10, 0xd000000c);
	put32(m->cfg + 0x2c, 0x38811028);
	m->cfg[0x34] = 0x40;
	m->cfg[0x40] = 0x01;
	m->cfg[0x41] = 0x50;
	m->cfg[0x44] = 0x08;
	m->cfg[0x50] = 0x10;
	put32(m->cfg + 0x54, 0x10000000);
}

static void mock_release(struct mock *m)
{
	int i;

	for (i = 0; i < 128; i++)
		if (m->cpus[i]) {
			free(m->cpus[i]);
			m->cpus[i] = NULL;
		}
	free(m->prom);
	m->prom = NULL;
}

static void hw_bind(struct gu_hw *hw, struct mock *m)
{
	memset(hw, 0, sizeof(*hw));
	hw->ctx = m;
	hw->bar_len = 16ull << 20;
	hw->read32 = mock_read32;
	hw->read32_n = mock_read32_n;
	hw->write32 = mock_write32;
	hw->cfg_read = mock_cfg_read;
	hw->cfg_write = mock_cfg_write;
	hw->dma_alloc = mock_dma_alloc;
	hw->dma_free = mock_dma_free;
	hw->stall = mock_stall;
	hw->now_us = mock_now;
	hw->wmb = mock_wmb;
	hw->disconnect_display = mock_disconnect;
	hw->log = mock_log;
}

#include "vbios_fixture.h"

static void build_prom(uint8_t *rom, int good_engine)
{
	uint8_t *image;

	vbios_fixture(rom, 6);
	rom[292] = good_engine ? 0x00 : 0x01;
	rom[293] = good_engine ? 0x04 : 0x00;
	image = rom + 684;
	image[256] = 1;
	image[257] = 4;
	image[258] = 8;
	image[259] = 2;
	put32(image + 260, 4);
	put32(image + 264, 32);
	image[292] = 3;
	image[294] = 64;
	put32(image + 296, 128);
	put32(image + 300, 44);
}

static void build_elf(uint8_t *elf)
{
	static const char shstr[] = "\0.shstrtab\0.fwimage\0.fwsignature_ga10x";

	memset(elf, 0, 9000);
	elf[0] = 0x7f;
	elf[1] = 'E';
	elf[2] = 'L';
	elf[3] = 'F';
	elf[4] = 2;
	elf[5] = 1;
	elf[6] = 1;
	put32(elf + 20, 1);
	put32(elf + 40, 64); /* e_shoff, little endian in the low bytes via put32 + zeros */
	elf[52] = 64;
	elf[58] = 64;
	elf[60] = 4;
	elf[62] = 1;
	/* section 1: shstrtab at 320 size 38, name at 1 */
	elf[128] = 1;
	put32(elf + 128 + 24, 320);
	put32(elf + 128 + 32, sizeof(shstr) );
	/* section 2: .fwimage name at 11, off 400, size 4096 */
	elf[192] = 11;
	put32(elf + 192 + 24, 400);
	put32(elf + 192 + 32, 4096);
	/* section 3: .fwsignature_ga10x name at 20, off 4496, size 4096 */
	elf[256] = 20;
	put32(elf + 256 + 24, 4496);
	put32(elf + 256 + 32, 4096);
	memcpy(elf + 320, shstr, sizeof(shstr));
	memset(elf + 400, 0x11, 4096);
	memset(elf + 4496, 0x22, 4096);
}

static void build_booter(uint8_t *booter, int good)
{
	static const uint32_t hdr[] = {
		0, 256, 35328, 25088, 1, 256, 35072, 256, 0, 35344, 3, 1, 2, 768
	};
	unsigned int i;

	memset(booter, 0, 72 + 60416 + 768);
	put32(booter, good ? 0x314c5442u : 0);
	put32(booter + 4, 1);
	for (i = 0; i < 14; i++)
		put32(booter + 8 + i * 4, hdr[i]);
	put32(booter + 64, 60416);
	put32(booter + 68, 768);
	for (i = 0; i < 768; i++)
		booter[72 + 60416 + i] = (uint8_t)i;
}

static void build_desc(uint8_t *desc)
{
	static const uint32_t words[] = {
		5, 20480, 2176, 22656, 16, 0, 0, 0, 0, 2048, 2048, 4096, 6144,
		10496, 1, 0, 0, 0, 0, 24576, 0
	};
	unsigned int i;

	for (i = 0; i < 21; i++)
		put32(desc + i * 4, words[i]);
}

struct built {
	uint8_t *elf;
	uint8_t *booter;
	uint8_t *v67;
	uint8_t *boot;
	uint8_t desc[84];
	struct gu_assets assets;
};

static void build_assets(struct built *b, int good_booter)
{
	memset(b, 0, sizeof(*b));
	b->elf = calloc(1, 9000);
	b->booter = calloc(1, 72 + 60416 + 768);
	b->v67 = calloc(1, 64000);
	b->boot = calloc(1, 24576);
	assert(b->elf && b->booter && b->v67 && b->boot);
	build_elf(b->elf);
	build_booter(b->booter, good_booter);
	build_desc(b->desc);
	memset(b->v67, 0x9c, 64000);
	b->assets.gsp.data = b->elf;
	b->assets.gsp.size = 9000;
	b->assets.booter.data = b->booter;
	b->assets.booter.size = 72 + 60416 + 768;
	b->assets.v67.data = b->v67;
	b->assets.v67.size = 64000;
	b->assets.boot.data = b->boot;
	b->assets.boot.size = 24576;
	b->assets.boot_desc.data = b->desc;
	b->assets.boot_desc.size = 84;
}

static void free_assets(struct built *b)
{
	free(b->elf);
	free(b->booter);
	free(b->v67);
	free(b->boot);
}

static void expect_stock_fail(int rc, struct gu_report *rep, const char *what)
{
	if (rc == 0 || rep->verdict != GU_VERDICT_FAIL_STOCK) {
		fprintf(stderr, "%s: rc=%d verdict=%d detail=%s\n", what, rc, rep->verdict, rep->detail);
		assert(0);
	}
}

static void test_prom_fixture(struct mock *m)
{
	struct gpu_unlock_fwsec fw;

	build_prom(m->prom, 1);
	assert(!gpu_unlock_vbios_fwsec(m->prom, 1024 * 1024, &fw));
	assert(fw.engine_mask == 0x400);
	assert(fw.ucode_id == 1);
}

static void test_happy(void)
{
	struct mock a, b;
	struct gu_hw ha, hb;
	struct built assets;
	struct gu_report ra, rb;
	int rc;

	mock_init(&a);
	mock_init(&b);
	test_prom_fixture(&a);
	build_prom(b.prom, 1);
	build_assets(&assets, 1);
	hw_bind(&ha, &a);
	hw_bind(&hb, &b);
	b.next_dma = 0x30000000;
	rc = gu_unlock_card(&ha, &assets.assets, &ra);
	if (rc) {
		fprintf(stderr, "happy A rc=%d verdict=%d flr=%d writes=%d detail=%s\n",
			rc, ra.verdict, a.flr_count, a.mmio_writes, ra.detail);
		assert(0);
	}
	assert(ra.verdict == GU_VERDICT_UNLOCKED);
	assert(ra.ss0 == 0x88888888u && ra.ss1 == 0x8u);
	assert(a.flr_count == 1);
	assert(a.disconnects == 1);
	assert(a.ss0_n >= 1 && a.ss0_writes[0] == 0x88888888u);
	assert(a.ss1_n >= 1 && a.ss1_writes[0] == 0x8u);
	assert(a.dma_live == 0);
	rc = gu_unlock_card(&hb, &assets.assets, &rb);
	assert(!rc && rb.verdict == GU_VERDICT_UNLOCKED);
	assert(b.ss0_writes[0] == 0x88888888u);
	assert(a.ss0_n == 1);
	mock_release(&a);
	mock_release(&b);
	free_assets(&assets);
	puts("transaction happy path passed");
}

static void test_bad_booter(void)
{
	struct mock m;
	struct gu_hw hw;
	struct built assets;
	struct gu_report rep;
	int rc;

	mock_init(&m);
	build_prom(m.prom, 1);
	build_assets(&assets, 0);
	hw_bind(&hw, &m);
	rc = gu_unlock_card(&hw, &assets.assets, &rep);
	expect_stock_fail(rc, &rep, "bad booter");
	assert(m.mmio_writes == 0);
	assert(m.cfg_writes == 0);
	assert(m.flr_count == 0);
	assert(m.dma_live == 0);
	mock_release(&m);
	free_assets(&assets);
	puts("transaction bad booter passed");
}

static void test_bad_engine(void)
{
	struct mock m;
	struct gu_hw hw;
	struct built assets;
	struct gu_report rep;
	int rc;

	mock_init(&m);
	build_prom(m.prom, 0);
	build_assets(&assets, 1);
	hw_bind(&hw, &m);
	rc = gu_unlock_card(&hw, &assets.assets, &rep);
	expect_stock_fail(rc, &rep, "bad engine");
	assert(m.flr_count == 0);
	assert(m.ss0_n == 0 && m.ss1_n == 0);
	assert(m.dma_live == 0);
	assert(strstr(rep.detail, "engine"));
	mock_release(&m);
	free_assets(&assets);
	puts("transaction bad engine passed");
}

static void test_plm_closed(void)
{
	struct mock m;
	struct gu_hw hw;
	struct built assets;
	struct gu_report rep;
	int rc;

	mock_init(&m);
	m.open_plm = 0;
	build_prom(m.prom, 1);
	build_assets(&assets, 1);
	hw_bind(&hw, &m);
	rc = gu_unlock_card(&hw, &assets.assets, &rep);
	expect_stock_fail(rc, &rep, "plm closed");
	assert(m.flr_count == 1);
	assert(m.ss0_n == 0 && m.ss1_n == 0);
	assert(m.dma_live == 0);
	assert(!rep.dma_retained);
	mock_release(&m);
	free_assets(&assets);
	puts("transaction closed PLM passed");
}

static void test_ss1_miss(void)
{
	struct mock m;
	struct gu_hw hw;
	struct built assets;
	struct gu_report rep;
	int rc;

	mock_init(&m);
	m.ss1_sticks = 0;
	build_prom(m.prom, 1);
	build_assets(&assets, 1);
	hw_bind(&hw, &m);
	rc = gu_unlock_card(&hw, &assets.assets, &rep);
	expect_stock_fail(rc, &rep, "ss1 miss");
	assert(m.ss0_n >= 2);
	assert(m.ss0_writes[0] == 0x88888888u);
	assert(m.ss0_writes[m.ss0_n - 1] == 1u);
	assert(m.flr_count == 1);
	assert(rep.ss0 == 1u);
	assert(m.dma_live == 0);
	mock_release(&m);
	free_assets(&assets);
	puts("transaction SS1 restore passed");
}

/* The R12 log died here: Transaction Pending stayed set after a good FLR,
 * so the old code never read SS0/SS1 back and issued a second FLR. */
static void test_sticky_pending_still_commits(void)
{
	struct mock m;
	struct gu_hw hw;
	struct built assets;
	struct gu_report rep;
	int rc;

	mock_init(&m);
	m.cfg[0x5a] = 0x20;
	m.wpr_residue = 0x50;
	build_prom(m.prom, 1);
	build_assets(&assets, 1);
	hw_bind(&hw, &m);
	rc = gu_unlock_card(&hw, &assets.assets, &rep);
	if (rc || rep.verdict != GU_VERDICT_UNLOCKED || m.flr_count != 1) {
		fprintf(stderr, "sticky pending: rc=%d verdict=%d flr=%d detail=%s\n",
			rc, rep.verdict, m.flr_count, rep.detail);
		assert(0);
	}
	assert(rep.ss0 == 0x88888888u && rep.ss1 == 0x8u);
	assert(m.retained_page_logs == 0);
	assert(m.disconnects == 1);
	mock_release(&m);
	free_assets(&assets);
	puts("transaction sticky pending still commits");
}

/* Selectors lost and WPR2 stays up: recovery FLR fails, the call still
 * returns, the next card runs, and the caller can chainload. */
static void test_recovery_fail_still_chainloads(void)
{
	struct mock bad, good;
	struct gu_hw hb, hg;
	struct built assets;
	struct gu_report rb, rg;
	int chainload = 0;

	mock_init(&bad);
	mock_init(&good);
	bad.ss_survive = 0;
	bad.wpr_residue = 0x50;
	bad.wpr_ignore_write = 1;
	build_prom(bad.prom, 1);
	build_prom(good.prom, 1);
	build_assets(&assets, 1);
	hw_bind(&hb, &bad);
	hw_bind(&hg, &good);
	good.next_dma = 0x30000000;
	assert(gu_unlock_card(&hb, &assets.assets, &rb));
	assert(bad.flr_count == 2);
	assert(bad.retained_page_logs == 0);
	assert(rb.verdict == GU_VERDICT_FAIL_DIRTY || rb.verdict == GU_VERDICT_FAIL_STOCK);
	assert(!gu_unlock_card(&hg, &assets.assets, &rg));
	assert(rg.verdict == GU_VERDICT_UNLOCKED);
	assert(good.flr_count == 1);
	chainload = 1;
	assert(chainload);
	mock_release(&bad);
	mock_release(&good);
	free_assets(&assets);
	puts("transaction recovery failure still reaches the next card");
}

/* The second R12 log aborted here. The booter opens FEAT_OVR_PLM to ~0 and
 * that value survived FLR. The old check treated ~0 as a dead register, so
 * it never logged SS0/SS1 and issued a recovery FLR. Selectors had stuck. */
static void test_open_plm_survives_flr(void)
{
	struct mock m;
	struct gu_hw hw;
	struct built assets;
	struct gu_report rep;
	int rc;

	mock_init(&m);
	m.plm_survives = 1;
	m.wpr_residue = 0xe00;
	build_prom(m.prom, 1);
	build_assets(&assets, 1);
	hw_bind(&hw, &m);
	rc = gu_unlock_card(&hw, &assets.assets, &rep);
	if (rc || rep.verdict != GU_VERDICT_UNLOCKED || m.flr_count != 1) {
		fprintf(stderr, "open PLM: rc=%d verdict=%d flr=%d wpr=%#x detail=%s\n",
			rc, rep.verdict, m.flr_count, rep.wpr_hi, rep.detail);
		assert(0);
	}
	assert(rep.ss0 == 0x88888888u && rep.ss1 == 0x8u);
	assert(rep.plm == ~0u);
	assert(rep.fwsec_ok == 1);
	assert(rep.fwsec_engine == 0x400);
	assert(rep.wpr_hi == 0);
	assert(!rep.dma_retained);
	assert(m.retained_page_logs == 0);
	mock_release(&m);
	free_assets(&assets);
	puts("transaction open PLM survives FLR");
}

/* Same open PLM, but the WPR residue ignores writes. Still one FLR, still
 * unlocked, and the caller is free to chainload. */
static void test_open_plm_wpr_sticky(void)
{
	struct mock m;
	struct gu_hw hw;
	struct built assets;
	struct gu_report rep;
	int chainload = 0;
	int rc;

	mock_init(&m);
	m.plm_survives = 1;
	m.wpr_residue = 0xe00;
	m.wpr_ignore_write = 1;
	build_prom(m.prom, 1);
	build_assets(&assets, 1);
	hw_bind(&hw, &m);
	rc = gu_unlock_card(&hw, &assets.assets, &rep);
	if (rc || rep.verdict != GU_VERDICT_UNLOCKED || m.flr_count != 1) {
		fprintf(stderr, "sticky WPR: rc=%d verdict=%d flr=%d wpr=%#x detail=%s\n",
			rc, rep.verdict, m.flr_count, rep.wpr_hi, rep.detail);
		assert(0);
	}
	assert(rep.ss0 == 0x88888888u && rep.ss1 == 0x8u);
	assert(rep.wpr_hi == 0xe00u);
	assert(rep.fwsec_ok == 1);
	assert(strstr(rep.detail, "WPR2"));
	chainload = 1;
	assert(chainload);
	mock_release(&m);
	free_assets(&assets);
	puts("transaction sticky WPR still commits and returns");
}

static void test_diag(void)
{
	struct mock m;
	struct gu_hw hw;
	struct gu_report rep;
	int writes, cfgs;

	mock_init(&m);
	build_prom(m.prom, 1);
	hw_bind(&hw, &m);
	assert(!gu_diagnose_card(&hw, &rep));
	assert(rep.verdict == GU_VERDICT_DIAG);
	assert(rep.fwsec_ok);
	assert(rep.fwsec_engine == 0x400);
	assert(rep.plm == 0xffffff8fu);
	assert(rep.ss0 == 1 && rep.ss1 == 1);
	writes = m.mmio_writes;
	cfgs = m.cfg_writes;
	assert(writes == 0 && cfgs == 0);
	build_prom(m.prom, 0);
	assert(!gu_diagnose_card(&hw, &rep));
	assert(!rep.fwsec_ok);
	assert(m.mmio_writes == 0 && m.cfg_writes == 0);
	assert(strstr(rep.detail, "Nothing written"));
	mock_release(&m);
	puts("transaction diagnostic passed");
}

int main(void)
{
	test_happy();
	test_bad_booter();
	test_bad_engine();
	test_plm_closed();
	test_ss1_miss();
	test_sticky_pending_still_commits();
	test_recovery_fail_still_chainloads();
	test_open_plm_survives_flr();
	test_open_plm_wpr_sticky();
	test_diag();
	return 0;
}
