/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_TRANSACTION_H
#define GPU_UNLOCK_TRANSACTION_H

#include <stddef.h>
#include <stdint.h>

#include "hw.h"

#define GU_VERDICT_DIAG 0
#define GU_VERDICT_UNLOCKED 1
#define GU_VERDICT_FAIL_STOCK 2
#define GU_VERDICT_FAIL_DIRTY 3

struct gu_blob {
	const uint8_t *data;
	size_t size;
};

struct gu_assets {
	struct gu_blob booter;
	struct gu_blob v67;
	struct gu_blob gsp;
	struct gu_blob boot;
	struct gu_blob boot_desc;
};

struct gu_report {
	int error;
	int verdict;
	int fwsec_ok;
	int flr_done;
	int dma_retained;
	uint32_t chip;
	uint32_t plm;
	uint32_t ss0;
	uint32_t ss1;
	uint32_t wpr_hi;
	uint32_t fwsec_ucode;
	uint32_t fwsec_engine;
	uint32_t fwsec_versions;
	uint32_t fwsec_image_off;
	char detail[192];
};

/* Read-only. Does not set bus master and does not write MMIO. May set the
 * PCI memory-enable bit if firmware left it clear, and puts that bit back. */
int gu_diagnose_card(struct gu_hw *hw, struct gu_report *report);

/* Cold-boot unlock of one card. On failure the card is left stock when
 * that can be done without a half-written selector pair. */
int gu_unlock_card(struct gu_hw *hw, const struct gu_assets *assets,
		   struct gu_report *report);

#endif
