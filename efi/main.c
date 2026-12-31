/* SPDX-License-Identifier: GPL-2.0-only */
#include "glue.h"

#include "chainload.h"
#include "config.h"
#include "files.h"
#include "format.h"
#include "hw_efi.h"
#include "ids.h"
#include "log.h"
#include "pins.h"
#include "sha256.h"
#include "transaction.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CARDS 16

struct card {
	struct gu_efi_dev dev;
	UINTN seg;
	UINTN bus;
	UINTN device;
	UINTN fn;
	uint16_t devid;
	uint16_t subven;
	uint16_t subid;
	int display;
	int acted;
	struct gu_report report;
};

static const char *verdict_name(int verdict)
{
	if (verdict == GU_VERDICT_DIAG)
		return "diagnostic";
	if (verdict == GU_VERDICT_UNLOCKED)
		return "unlocked";
	if (verdict == GU_VERDICT_FAIL_STOCK)
		return "left-stock";
	if (verdict == GU_VERDICT_FAIL_DIRTY)
		return "NOT-STOCK";
	return "unknown";
}

static void connect_everything(void)
{
	EFI_HANDLE *handles = NULL;
	UINTN count = 0, i;
	EFI_STATUS status;

	status = UCALL(BS->LocateHandleBuffer, AllHandles, NULL, NULL, &count, &handles);
	if (EFI_ERROR(status) || !handles)
		return;
	for (i = 0; i < count; i++)
		UCALL(BS->ConnectController, handles[i], NULL, NULL, TRUE);
	UCALL(BS->FreePool, handles);
}

static int read_text_config(struct gu_config *cfg)
{
	static const CHAR16 *paths[] = {
		L"\\gpu-unlock.conf",
		L"\\EFI\\BOOT\\gpu-unlock.conf",
	};
	unsigned i;
	int bad = 0;

	gu_config_defaults(cfg);
	for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		void *data = NULL;
		char *text;
		UINTN size = 0;

		if (gu_read_file(paths[i], &data, &size))
			continue;
		text = malloc(size + 1);
		if (!text) {
			free(data);
			bad = 1;
			break;
		}
		memcpy(text, data, size);
		text[size] = 0;
		free(data);
		gu_logf(0, "config: read file %u (%u bytes)", i, (unsigned)size);
		if (gu_config_parse(cfg, text))
			bad = 1;
		free(text);
	}
	if (bad) {
		gu_config_defaults(cfg);
		gu_logf(1, "config rejected; forcing diagnostic and default chainload");
		return -1;
	}
	return 0;
}

static int wait_key(int seconds, EFI_INPUT_KEY *key)
{
	EFI_EVENT timer = NULL;
	EFI_EVENT events[2];
	UINTN index = 0;
	EFI_STATUS status;

	if (!ST->ConIn)
		return -1;
	if (seconds <= 0)
		return EFI_ERROR(UCALL(ST->ConIn->ReadKeyStroke, ST->ConIn, key)) ? -1 : 0;
	status = UCALL(BS->CreateEvent, EVT_TIMER, TPL_CALLBACK, NULL, NULL, &timer);
	if (EFI_ERROR(status))
		return -1;
	UCALL(BS->SetTimer, timer, TimerRelative, (UINT64)seconds * 10000000ULL);
	events[0] = ST->ConIn->WaitForKey;
	events[1] = timer;
	status = UCALL(BS->WaitForEvent, 2, events, &index);
	UCALL(BS->SetTimer, timer, TimerCancel, 0);
	UCALL(BS->CloseEvent, timer);
	if (EFI_ERROR(status) || index != 0)
		return -1;
	return EFI_ERROR(UCALL(ST->ConIn->ReadKeyStroke, ST->ConIn, key)) ? -1 : 0;
}

static void apply_startup_key(struct gu_config *cfg, int *skip)
{
	EFI_INPUT_KEY key;

	*skip = 0;
	if (cfg->prompt_seconds <= 0 || !ST->ConIn) {
		gu_logf(0, "startup prompt skipped");
		return;
	}
	UCALL(ST->ConIn->Reset, ST->ConIn, FALSE);
	gu_logf(0, "Press D diagnostic, U unlock, Esc chainload now (%d s)",
		cfg->prompt_seconds);
	if (wait_key(cfg->prompt_seconds, &key)) {
		gu_logf(0, "no key; using config mode");
		return;
	}
	if (key.UnicodeChar == 'u' || key.UnicodeChar == 'U') {
		cfg->mode_unlock = 1;
		gu_logf(0, "key: unlock");
	} else if (key.UnicodeChar == 'd' || key.UnicodeChar == 'D') {
		cfg->mode_unlock = 0;
		gu_logf(0, "key: diagnostic");
	} else if (key.ScanCode == SCAN_ESC || key.UnicodeChar == 0x1b) {
		*skip = 1;
		cfg->mode_unlock = 0;
		gu_logf(0, "key: chainload without touching cards");
	} else {
		gu_logf(0, "key ignored; using config mode");
	}
}

static int load_assets(struct gu_assets *assets, void *blobs[5])
{
	static const struct {
		const char *name;
		const CHAR16 *path;
		const char *pin;
		size_t exact;
	} spec[5] = {
		{ "booter_load_ga102.bin",
		  L"\\gpu-unlock\\610.43.03\\booter_load_ga102.bin",
		  GU_PIN_BOOTER, 0 },
		{ "v67-ga102-610.43.03.bin",
		  L"\\gpu-unlock\\610.43.03\\v67-ga102-610.43.03.bin",
		  GU_PIN_V67, GU_V67_SIZE_PIN },
		{ "gsp_ga10x.bin",
		  L"\\gpu-unlock\\610.43.03\\gsp_ga10x.bin",
		  GU_PIN_GSP, 0 },
		{ "gsp_boot_ga102.bin",
		  L"\\gpu-unlock\\610.43.03\\gsp_boot_ga102.bin",
		  GU_PIN_GSP_BOOT, 0 },
		{ "gsp_boot_desc_ga102.bin",
		  L"\\gpu-unlock\\610.43.03\\gsp_boot_desc_ga102.bin",
		  GU_PIN_GSP_BOOT_DESC, 0 },
	};
	struct gu_blob *dest[5];
	unsigned i;

	memset(assets, 0, sizeof(*assets));
	memset(blobs, 0, sizeof(void *) * 5);
	dest[0] = &assets->booter;
	dest[1] = &assets->v67;
	dest[2] = &assets->gsp;
	dest[3] = &assets->boot;
	dest[4] = &assets->boot_desc;
	for (i = 0; i < 5; i++) {
		void *data = NULL;
		UINTN size = 0;
		char hex[65];

		gu_logf(0, "firmware: reading %s", spec[i].name);
		if (gu_read_file(spec[i].path, &data, &size)) {
			gu_logf(1, "firmware: missing %s", spec[i].name);
			return -1;
		}
		if (spec[i].exact && size != spec[i].exact) {
			gu_logf(1, "firmware: %s size %u, expected %u",
				spec[i].name, (unsigned)size, (unsigned)spec[i].exact);
			free(data);
			return -1;
		}
		gu_logf(0, "firmware: hashing %s (%u bytes)", spec[i].name, (unsigned)size);
		gu_sha256_hex(data, size, hex);
		if (strcmp(hex, spec[i].pin)) {
			gu_logf(1, "firmware: %s SHA-256 %s does not match the pin",
				spec[i].name, hex);
			free(data);
			return -1;
		}
		blobs[i] = data;
		dest[i]->data = data;
		dest[i]->size = size;
		gu_logf(0, "firmware: %s pin ok", spec[i].name);
	}
	return 0;
}

static void free_assets(void *blobs[5])
{
	unsigned i;

	for (i = 0; i < 5; i++)
		free(blobs[i]);
}

static void log_card_line(unsigned index, const struct card *card)
{
	const struct gu_report *r = &card->report;
	int bad = r->verdict == GU_VERDICT_FAIL_DIRTY;

	gu_logf(bad,
		"card %u %04x:%02x:%02x.%x 10de:%04x subsystem %04x:%04x bar0=%#llx display=%d verdict=%s ss0=%08x ss1=%08x plm=%08x wpr_hi=%08x fwsec_ok=%d engine=%x ucode=%u %s",
		index,
		(unsigned)card->seg, (unsigned)card->bus, (unsigned)card->device,
		(unsigned)card->fn, card->devid, card->subven, card->subid,
		(unsigned long long)card->dev.bar_len, card->display,
		verdict_name(r->verdict), r->ss0, r->ss1, r->plm, r->wpr_hi,
		r->fwsec_ok, r->fwsec_engine, r->fwsec_ucode,
		r->detail[0] ? r->detail : "");
}

static int enumerate(struct card *cards, int *nvidia_seen)
{
	EFI_HANDLE *handles = NULL;
	UINTN count = 0, i;
	int n = 0;
	EFI_STATUS status;

	*nvidia_seen = 0;
	status = UCALL(BS->LocateHandleBuffer, ByProtocol, &PciIoProtocol,
		       NULL, &count, &handles);
	if (EFI_ERROR(status) || !handles)
		return 0;
	for (i = 0; i < count; i++) {
		EFI_PCI_IO *pci = NULL;
		uint32_t id = 0, sub = 0;
		UINTN seg = 0, bus = 0, dev = 0, fn = 0;
		uint16_t vendor, device;

		status = UCALL(BS->HandleProtocol, handles[i], &PciIoProtocol, (void **)&pci);
		if (EFI_ERROR(status) || !pci)
			continue;
		status = UCALL(pci->Pci.Read, pci, EfiPciIoWidthUint32, 0, 1, &id);
		if (EFI_ERROR(status))
			continue;
		vendor = (uint16_t)id;
		device = (uint16_t)(id >> 16);
		if (vendor != 0x10de)
			continue;
		UCALL(pci->Pci.Read, pci, EfiPciIoWidthUint32, 0x2c, 1, &sub);
		UCALL(pci->GetLocation, pci, &seg, &bus, &dev, &fn);
		(*nvidia_seen)++;
		gu_logf(0, "nvidia %04x:%02x:%02x.%x 10de:%04x subsystem %04x:%04x supported=%d",
			(unsigned)seg, (unsigned)bus, (unsigned)dev, (unsigned)fn,
			device, (unsigned)(sub & 0xffffu), (unsigned)(sub >> 16),
			gu_id_supported(device));
		if (!gu_id_supported(device))
			continue;
		if (n >= MAX_CARDS) {
			gu_logf(1, "too many supported GPUs; extra card left untouched");
			continue;
		}
		memset(&cards[n], 0, sizeof(cards[n]));
		cards[n].dev.pci = pci;
		cards[n].dev.handle = handles[i];
		cards[n].seg = seg;
		cards[n].bus = bus;
		cards[n].device = dev;
		cards[n].fn = fn;
		cards[n].devid = device;
		cards[n].subven = (uint16_t)sub;
		cards[n].subid = (uint16_t)(sub >> 16);
		cards[n].display = gu_efi_is_display(handles[i]);
		gu_efi_probe_bar(&cards[n].dev);
		n++;
	}
	UCALL(BS->FreePool, handles);
	return n;
}

static void order_display_last(struct card *cards, int n)
{
	int i, j;

	for (i = 0; i < n; i++) {
		for (j = i + 1; j < n; j++) {
			if (cards[j].display < cards[i].display) {
				struct card tmp = cards[i];

				cards[i] = cards[j];
				cards[j] = tmp;
			}
		}
	}
}

static void act_on_cards(struct card *cards, int n, int do_unlock,
			 const struct gu_assets *assets, int *dirty, int *failed)
{
	int i;

	*dirty = 0;
	*failed = 0;
	for (i = 0; i < n; i++) {
		struct gu_hw hw;
		int rc;

		if (do_unlock && !cards[i].dev.bar_len) {
			cards[i].report.verdict = GU_VERDICT_FAIL_STOCK;
			gu_snprintf(cards[i].report.detail, sizeof(cards[i].report.detail),
				    "BAR0 length unknown; unlock not attempted");
			cards[i].acted = 1;
			*failed = 1;
			log_card_line((unsigned)i, &cards[i]);
			continue;
		}
		gu_efi_bind(&hw, &cards[i].dev);
		if (do_unlock)
			rc = gu_unlock_card(&hw, assets, &cards[i].report);
		else
			rc = gu_diagnose_card(&hw, &cards[i].report);
		cards[i].acted = 1;
		if (rc || cards[i].report.verdict == GU_VERDICT_FAIL_STOCK ||
		    cards[i].report.verdict == GU_VERDICT_FAIL_DIRTY)
			*failed = 1;
		if (cards[i].report.verdict == GU_VERDICT_FAIL_DIRTY)
			*dirty = 1;
		log_card_line((unsigned)i, &cards[i]);
		/* Do not ConnectController here. On the R12 both 3090s own the
		 * GOP, and the recursive rebind never returned, so StartImage
		 * was never reached. Windows binds the display after chainload.
		 * The panel stays black until then; the USB log is the record. */
	}
}

static void pause_for(int seconds)
{
	EFI_INPUT_KEY key;

	if (seconds <= 0)
		return;
	gu_logf(0, "pausing %d s (any key continues)", seconds);
	wait_key(seconds, &key);
}

static void firmware_debug_exit(unsigned code)
{
	uint8_t value = (uint8_t)code;

	__asm__ volatile("outb %b0, %w1" : : "a"(value), "Nd"((uint16_t)0xf4));
}

static void chainload_until_done(const struct gu_config *cfg, int dirty)
{
	if (dirty) {
		gu_logf(1, "A card is NOT-STOCK. The Windows driver may reject it until the next POST.");
		gu_logf(1, "Still chainloading. Do not reset from this screen if any card unlocked.");
	}
	if (!gu_chainload(cfg->chainload)) {
		if (cfg->debug_exit) {
			gu_logf(0, "debug_exit success");
			firmware_debug_exit(0x10);
		}
		return;
	}
	gu_logf(1, "chainload failed. This app will not call ResetSystem.");
	gu_logf(1, "POST re-locks the cards. If an unlock already stuck, do not reset or power off.");
	gu_logf(1, "Press R to retry chainload.");
	if (cfg->debug_exit) {
		gu_logf(1, "debug_exit failure");
		firmware_debug_exit(0x11);
		return;
	}
	for (;;) {
		EFI_INPUT_KEY key;

		if (!wait_key(30, &key)) {
			if (key.UnicodeChar == 'r' || key.UnicodeChar == 'R') {
				if (!gu_chainload(cfg->chainload))
					return;
				gu_logf(1, "chainload failed again. Press R to retry.");
			}
		} else {
			UCALL(BS->Stall, 1000000);
		}
	}
}

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *systab)
{
	struct gu_config cfg;
	struct card cards[MAX_CARDS];
	struct gu_assets assets;
	void *blobs[5];
	int nvidia = 0, n = 0, skip = 0, assets_ok = 0;
	int dirty = 0, failed = 0, i, acted = 0;

	InitializeLib(image, systab);
	UCALL(BS->SetWatchdogTimer, 0, 0, 0, NULL);
	if (gu_files_init(image))
		AsciiPrint((CONST CHAR8 *)"gpu-unlock: the USB filesystem did not open; log file disabled\n");
	gu_log_open();
	gu_logf(0, "gpu-unlock UEFI 610.43.03 cold path");
	gu_logf(0, "nothing is flashed; a normal POST puts every card back to stock");
	connect_everything();
	UCALL(BS->SetWatchdogTimer, 0, 0, 0, NULL);
	read_text_config(&cfg);
	apply_startup_key(&cfg, &skip);
	gu_logf(0, "mode: %s chainload: %s",
		cfg.mode_unlock ? "unlock" : "diagnostic", cfg.chainload);
	n = enumerate(cards, &nvidia);
	{
		int kept = 0;

		for (i = 0; i < n; i++) {
			if (!gu_device_allowed(cfg.devices, (unsigned)cards[i].seg,
					       (unsigned)cards[i].bus, (unsigned)cards[i].device,
					       (unsigned)cards[i].fn)) {
				gu_logf(0, "filtered out %02x:%02x.%x",
					(unsigned)cards[i].bus, (unsigned)cards[i].device,
					(unsigned)cards[i].fn);
				continue;
			}
			if (kept != i)
				cards[kept] = cards[i];
			kept++;
		}
		n = kept;
	}
	order_display_last(cards, n);
	gu_logf(0, "nvidia functions: %d", nvidia);
	gu_logf(0, "supported cards: %d", n);
	if (!skip && cfg.mode_unlock) {
		if (!load_assets(&assets, blobs))
			assets_ok = 1;
		else {
			free_assets(blobs);
			gu_logf(1, "firmware pins failed; no GPU will be written");
		}
	}
	if (!skip && cfg.mode_unlock && assets_ok) {
		act_on_cards(cards, n, 1, &assets, &dirty, &failed);
		free_assets(blobs);
		acted = 1;
	} else if (!skip && !cfg.mode_unlock) {
		act_on_cards(cards, n, 0, NULL, &dirty, &failed);
		acted = 1;
	} else if (!skip && cfg.mode_unlock && !assets_ok) {
		failed = 1;
	}
	if (acted) {
		int diag = 0, unlocked = 0, stock = 0, not_stock = 0;

		for (i = 0; i < n; i++) {
			if (cards[i].report.verdict == GU_VERDICT_DIAG)
				diag++;
			else if (cards[i].report.verdict == GU_VERDICT_UNLOCKED)
				unlocked++;
			else if (cards[i].report.verdict == GU_VERDICT_FAIL_DIRTY)
				not_stock++;
			else if (cards[i].report.verdict == GU_VERDICT_FAIL_STOCK)
				stock++;
		}
		gu_logf(not_stock ? 1 : 0,
			"summary diagnostic=%d unlocked=%d left-stock=%d NOT-STOCK=%d",
			diag, unlocked, stock, not_stock);
	}
	if (failed && cfg.pause_seconds < 8)
		pause_for(8);
	else
		pause_for(cfg.pause_seconds);
	UCALL(BS->SetWatchdogTimer, 0, 0, 0, NULL);
	/* Card failures return. Chainload is not optional: a black screen with
	 * no boot manager is what a second FLR plus a huge log produced. */
	gu_logf(0, "display rebind skipped");
	gu_logf(0, "chainload next");
	chainload_until_done(&cfg, dirty);
	return EFI_SUCCESS;
}
