/* SPDX-License-Identifier: GPL-2.0-only */
#include "hw_efi.h"

#include "log.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int path_covers(EFI_HANDLE parent, EFI_HANDLE child)
{
	EFI_DEVICE_PATH *pp = NULL;
	EFI_DEVICE_PATH *cp = NULL;
	UINTN ps, cs;
	EFI_STATUS status;

	status = UCALL(BS->HandleProtocol, parent, &DevicePathProtocol, (void **)&pp);
	if (EFI_ERROR(status) || !pp)
		return 0;
	status = UCALL(BS->HandleProtocol, child, &DevicePathProtocol, (void **)&cp);
	if (EFI_ERROR(status) || !cp)
		return 0;
	ps = DevicePathSize(pp);
	cs = DevicePathSize(cp);
	if (ps < END_DEVICE_PATH_LENGTH || cs < ps)
		return 0;
	return CompareMem(pp, cp, ps - END_DEVICE_PATH_LENGTH) == 0;
}

int gu_efi_is_display(EFI_HANDLE pci_handle)
{
	EFI_HANDLE *handles = NULL;
	UINTN count = 0, i;
	int found = 0;
	EFI_STATUS status;

	status = UCALL(BS->LocateHandleBuffer, ByProtocol, &GraphicsOutputProtocol,
		       NULL, &count, &handles);
	if (EFI_ERROR(status))
		return 0;
	for (i = 0; i < count; i++) {
		if (handles[i] == pci_handle || path_covers(pci_handle, handles[i])) {
			found = 1;
			break;
		}
	}
	UCALL(BS->FreePool, handles);
	return found;
}

static uint64_t descriptor_length(const uint8_t *p)
{
	uint64_t len = 0;

	if (p[0] == 0x8A) {
		unsigned hdr = (unsigned)p[1] | ((unsigned)p[2] << 8);

		if (hdr >= 43)
			memcpy(&len, p + 38, 8);
	} else if (p[0] == 0x87) {
		unsigned hdr = (unsigned)p[1] | ((unsigned)p[2] << 8);
		uint32_t dword = 0;

		if (hdr >= 23) {
			memcpy(&dword, p + 22, 4);
			len = dword;
		}
	}
	return len;
}

int gu_efi_probe_bar(struct gu_efi_dev *dev)
{
	UINT64 *supports = NULL;
	void *resources = NULL;
	const uint8_t *p;
	uint64_t best = 0;
	unsigned walked = 0;
	EFI_STATUS status;

	dev->bar_len = 0;
	status = UCALL(dev->pci->GetBarAttributes, dev->pci, 0, &supports, &resources);
	if (EFI_ERROR(status) || !resources) {
		gu_logf(1, "BAR0 length unknown (GetBarAttributes %lx); card will not be touched",
			(unsigned long)status);
		if (supports)
			UCALL(BS->FreePool, supports);
		if (resources)
			UCALL(BS->FreePool, resources);
		return -1;
	}
	p = resources;
	while (p[0] != 0x79 && walked < 512) {
		unsigned step;
		uint64_t len;

		if (p[0] & 0x80) {
			unsigned hdr = (unsigned)p[1] | ((unsigned)p[2] << 8);

			step = 3u + hdr;
			len = descriptor_length(p);
			if (len > best)
				best = len;
		} else {
			step = (unsigned)(p[0] & 7u) + 1u;
		}
		if (step < 2 || walked + step > 512)
			break;
		p += step;
		walked += step;
	}
	UCALL(BS->FreePool, resources);
	if (supports)
		UCALL(BS->FreePool, supports);
	if (!best) {
		gu_logf(1, "BAR0 descriptor had no length; card will not be touched");
		return -1;
	}
	dev->bar_len = best;
	gu_logf(0, "BAR0 length %#llx", (unsigned long long)best);
	return 0;
}

static int efi_read32(void *ctx, uint32_t off, uint32_t *value)
{
	struct gu_efi_dev *dev = ctx;
	EFI_STATUS status;

	status = UCALL(dev->pci->Mem.Read, dev->pci, EfiPciIoWidthUint32, 0,
		       (UINT64)off, 1, value);
	return EFI_ERROR(status) ? -1 : 0;
}

static int efi_read32_n(void *ctx, uint32_t off, uint32_t *dst, uint32_t count)
{
	struct gu_efi_dev *dev = ctx;
	EFI_STATUS status;

	status = UCALL(dev->pci->Mem.Read, dev->pci, EfiPciIoWidthUint32, 0,
		       (UINT64)off, (UINTN)count, dst);
	return EFI_ERROR(status) ? -1 : 0;
}

static void efi_write32(void *ctx, uint32_t off, uint32_t value)
{
	struct gu_efi_dev *dev = ctx;

	UCALL(dev->pci->Mem.Write, dev->pci, EfiPciIoWidthUint32, 0,
	      (UINT64)off, 1, &value);
}

static int efi_cfg_read(void *ctx, unsigned off, unsigned width, uint32_t *value)
{
	struct gu_efi_dev *dev = ctx;
	EFI_PCI_IO_PROTOCOL_WIDTH kind;
	uint32_t tmp = 0;
	EFI_STATUS status;

	if (width == 1)
		kind = EfiPciIoWidthUint8;
	else if (width == 2)
		kind = EfiPciIoWidthUint16;
	else if (width == 4)
		kind = EfiPciIoWidthUint32;
	else
		return -1;
	status = UCALL(dev->pci->Pci.Read, dev->pci, kind, (UINT32)off, 1, &tmp);
	if (EFI_ERROR(status))
		return -1;
	if (width == 1)
		*value = tmp & 0xffu;
	else if (width == 2)
		*value = tmp & 0xffffu;
	else
		*value = tmp;
	return 0;
}

static int sync_command_attributes(struct gu_efi_dev *dev, uint16_t command)
{
	UINT64 enable = 0;
	UINT64 disable = 0;
	EFI_STATUS status;

	if (command & 0x2)
		enable |= EFI_PCI_IO_ATTRIBUTE_MEMORY;
	else
		disable |= EFI_PCI_IO_ATTRIBUTE_MEMORY;
	if (command & 0x4)
		enable |= EFI_PCI_IO_ATTRIBUTE_BUS_MASTER;
	else
		disable |= EFI_PCI_IO_ATTRIBUTE_BUS_MASTER;
	if (disable) {
		status = UCALL(dev->pci->Attributes, dev->pci,
			       EfiPciIoAttributeOperationDisable, disable, NULL);
		if (EFI_ERROR(status))
			gu_logf(0, "PciIo attribute disable %#llx status %lx",
				(unsigned long long)disable, (unsigned long)status);
	}
	if (enable) {
		status = UCALL(dev->pci->Attributes, dev->pci,
			       EfiPciIoAttributeOperationEnable, enable, NULL);
		if (EFI_ERROR(status)) {
			gu_logf(1, "PciIo attribute enable %#llx failed %lx",
				(unsigned long long)enable, (unsigned long)status);
			return -1;
		}
	}
	return 0;
}

static int efi_cfg_write(void *ctx, unsigned off, unsigned width, uint32_t value)
{
	struct gu_efi_dev *dev = ctx;
	EFI_PCI_IO_PROTOCOL_WIDTH kind;
	EFI_STATUS status;

	if (width == 1)
		kind = EfiPciIoWidthUint8;
	else if (width == 2)
		kind = EfiPciIoWidthUint16;
	else if (width == 4)
		kind = EfiPciIoWidthUint32;
	else
		return -1;
	status = UCALL(dev->pci->Pci.Write, dev->pci, kind, (UINT32)off, 1, &value);
	if (EFI_ERROR(status))
		return -1;
	if (off == 4 && (width == 2 || width == 4)) {
		if (sync_command_attributes(dev, (uint16_t)value))
			return -1;
	}
	return 0;
}

static int dma_reject(struct gu_efi_dev *dev, struct dma_slot *slot)
{
	if (slot->mapping)
		UCALL(dev->pci->Unmap, dev->pci, slot->mapping);
	if (slot->cpu) {
		if (slot->from_buffer)
			UCALL(dev->pci->FreeBuffer, dev->pci, slot->pages, slot->cpu);
		else
			UCALL(BS->FreePages, (EFI_PHYSICAL_ADDRESS)(UINTN)slot->cpu, slot->pages);
	}
	free(slot);
	return -1;
}

static int efi_dma_alloc(void *ctx, size_t size, void **cpu, uint64_t *dma)
{
	struct gu_efi_dev *dev = ctx;
	struct dma_slot *slot;
	EFI_STATUS status;
	UINTN pages, bytes;
	EFI_PHYSICAL_ADDRESS phys = 0xFFFFFFFFULL;
	VOID *host = NULL;
	EFI_PHYSICAL_ADDRESS device = 0;
	void *mapping = NULL;

	if (!size || size > 16u * 1024u * 1024u)
		return -1;
	pages = (UINTN)((size + 4095u) / 4096u);
	bytes = pages * 4096u;
	slot = calloc(1, sizeof(*slot));
	if (!slot)
		return -1;
	slot->pages = pages;
	status = UCALL(dev->pci->AllocateBuffer, dev->pci, AllocateAnyPages,
		       EfiReservedMemoryType, pages, &host, 0);
	if (!EFI_ERROR(status) && host) {
		slot->from_buffer = 1;
		slot->cpu = host;
	} else {
		phys = 0xFFFFFFFFULL;
		status = UCALL(BS->AllocatePages, AllocateMaxAddress, EfiReservedMemoryType,
			       pages, &phys);
		if (EFI_ERROR(status) || phys > 0xFFFFFFFFULL) {
			gu_logf(1, "DMA AllocatePages failed %lx", (unsigned long)status);
			free(slot);
			return -1;
		}
		slot->cpu = (void *)(UINTN)phys;
	}
	memset(slot->cpu, 0, bytes);
	status = UCALL(dev->pci->Map, dev->pci, EfiPciIoOperationBusMasterCommonBuffer,
		       slot->cpu, &bytes, &device, &mapping);
	if (EFI_ERROR(status) || bytes < pages * 4096u || device > 0xFFFFFFFFULL ||
	    (device & 255u)) {
		if (!EFI_ERROR(status) && mapping)
			UCALL(dev->pci->Unmap, dev->pci, mapping);
		bytes = pages * 4096u;
		mapping = NULL;
		device = 0;
		status = UCALL(dev->pci->Map, dev->pci, EfiPciIoOperationBusMasterRead,
			       slot->cpu, &bytes, &device, &mapping);
		/* A different device address is a bounce buffer filled at Map
		 * time. The transaction fills the buffer after dma_alloc, so
		 * a bounce would be stale. Identity (or a same-page IOVA that
		 * the firmware reports as the host address) is required. */
		if (EFI_ERROR(status) || bytes < pages * 4096u ||
		    device != (EFI_PHYSICAL_ADDRESS)(UINTN)slot->cpu ||
		    device > 0xFFFFFFFFULL || (device & 255u)) {
			gu_logf(1, "DMA map rejected: status %lx device %#llx host %#llx",
				(unsigned long)status, (unsigned long long)device,
				(unsigned long long)(UINTN)slot->cpu);
			if (!EFI_ERROR(status))
				slot->mapping = mapping;
			return dma_reject(dev, slot);
		}
	}
	slot->mapping = mapping;
	slot->dma = device;
	slot->next = dev->dma;
	dev->dma = slot;
	*cpu = slot->cpu;
	*dma = slot->dma;
	return 0;
}

static void efi_dma_free(void *ctx, void *cpu)
{
	struct gu_efi_dev *dev = ctx;
	struct dma_slot **link = &dev->dma;

	while (*link) {
		if ((*link)->cpu == cpu) {
			struct dma_slot *slot = *link;

			*link = slot->next;
			dma_reject(dev, slot);
			return;
		}
		link = &(*link)->next;
	}
	gu_logf(1, "dma_free of unknown buffer %p", cpu);
}

static void efi_stall(void *ctx, uint32_t microseconds)
{
	struct gu_efi_dev *dev = ctx;

	dev->clock_us += microseconds;
	UCALL(BS->Stall, microseconds);
}

static uint64_t efi_now(void *ctx)
{
	return ((struct gu_efi_dev *)ctx)->clock_us;
}

static void efi_wmb(void *ctx)
{
	(void)ctx;
	/* x86 bus masters snoop write-back memory. Serialize the stores. */
	__asm__ volatile("mfence" ::: "memory");
}

static int efi_disconnect(void *ctx)
{
	struct gu_efi_dev *dev = ctx;
	EFI_HANDLE *handles = NULL;
	UINTN count = 0, i;
	int failed = 0;
	int saw = 0;
	uint32_t id = 0;
	EFI_STATUS status;

	status = UCALL(BS->LocateHandleBuffer, ByProtocol, &GraphicsOutputProtocol,
		       NULL, &count, &handles);
	if (status == EFI_NOT_FOUND)
		return 0;
	if (EFI_ERROR(status)) {
		gu_logf(1, "GOP locate failed %lx; FLR not issued", (unsigned long)status);
		return -1;
	}
	for (i = 0; i < count; i++) {
		if (handles[i] != dev->handle && !path_covers(dev->handle, handles[i]))
			continue;
		saw = 1;
		if (handles[i] == ST->ConsoleOutHandle)
			gu_console_enable(0);
		if (handles[i] == dev->handle) {
			gu_logf(0, "GOP shares the PCI handle; PCI driver stays bound across FLR");
			continue;
		}
		gu_logf(0, "disconnecting GOP child before FLR");
		status = UCALL(BS->DisconnectController, handles[i], NULL, NULL);
		if (EFI_ERROR(status)) {
			gu_logf(1, "GOP disconnect failed %lx; FLR not issued",
				(unsigned long)status);
			failed = 1;
		} else {
			dev->disconnected = 1;
		}
	}
	UCALL(BS->FreePool, handles);
	if (failed)
		return -1;
	status = UCALL(dev->pci->Pci.Read, dev->pci, EfiPciIoWidthUint32, 0, 1, &id);
	if (EFI_ERROR(status) || (id & 0xffffu) == 0xffffu) {
		gu_logf(1, "PciIo config read failed after GOP disconnect; FLR not issued");
		return -1;
	}
	if (saw)
		gu_logf(0, "display path checked before FLR; the panel may go black");
	return 0;
}

static void efi_log(void *ctx, int is_error, const char *line)
{
	(void)ctx;
	gu_logf(is_error, "%s", line);
}

void gu_efi_bind(struct gu_hw *hw, struct gu_efi_dev *dev)
{
	memset(hw, 0, sizeof(*hw));
	hw->ctx = dev;
	hw->bar_len = dev->bar_len;
	hw->read32 = efi_read32;
	hw->read32_n = efi_read32_n;
	hw->write32 = efi_write32;
	hw->cfg_read = efi_cfg_read;
	hw->cfg_write = efi_cfg_write;
	hw->dma_alloc = efi_dma_alloc;
	hw->dma_free = efi_dma_free;
	hw->stall = efi_stall;
	hw->now_us = efi_now;
	hw->wmb = efi_wmb;
	hw->disconnect_display = efi_disconnect;
	hw->log = efi_log;
}

