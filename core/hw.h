/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_HW_H
#define GPU_UNLOCK_HW_H

#include <stddef.h>
#include <stdint.h>

/* Hardware operations behind the cold-boot unlock. The UEFI app and the
 * host mock both supply this. MMIO offsets are BAR0 byte offsets. */
struct gu_hw {
	void *ctx;
	uint64_t bar_len;
	int (*read32)(void *ctx, uint32_t offset, uint32_t *value);
	/* Optional multi-dword read. NULL falls back to read32. */
	int (*read32_n)(void *ctx, uint32_t offset, uint32_t *dst, uint32_t count);
	void (*write32)(void *ctx, uint32_t offset, uint32_t value);
	/* width is 1, 2, or 4. offset is the PCI config byte offset. */
	int (*cfg_read)(void *ctx, unsigned offset, unsigned width, uint32_t *value);
	int (*cfg_write)(void *ctx, unsigned offset, unsigned width, uint32_t value);
	int (*dma_alloc)(void *ctx, size_t size, void **cpu, uint64_t *dma);
	void (*dma_free)(void *ctx, void *cpu);
	void (*stall)(void *ctx, uint32_t microseconds);
	uint64_t (*now_us)(void *ctx);
	void (*wmb)(void *ctx);
	/* Drop a firmware framebuffer on this card. 0 if there is none. */
	int (*disconnect_display)(void *ctx);
	void (*log)(void *ctx, int is_error, const char *line);
};

#endif
