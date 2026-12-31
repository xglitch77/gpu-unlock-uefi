/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_HW_EFI_H
#define GPU_UNLOCK_HW_EFI_H
#include "glue.h"
#include "hw.h"

struct gu_efi_dev {
	EFI_PCI_IO *pci;
	EFI_HANDLE handle;
	uint64_t bar_len;
	uint64_t clock_us;
	int disconnected;
	struct dma_slot *dma;
};

struct dma_slot {
	void *cpu;
	uint64_t dma;
	UINTN pages;
	void *mapping;
	int from_buffer;
	struct dma_slot *next;
};

/* 0 when BAR0 length is known. bar_len is left 0 when it is not. */
int gu_efi_probe_bar(struct gu_efi_dev *dev);
void gu_efi_bind(struct gu_hw *hw, struct gu_efi_dev *dev);
int gu_efi_is_display(EFI_HANDLE pci_handle);
/* Display rebind is intentionally not provided. ConnectController has no
 * timeout, and calling it after FLR on the R12 never returned, so Windows
 * was never started. The panel stays black until bootmgfw.efi binds it. */
#endif
