# What was ported

GPL-2.0-only throughout the unlock code. NVIDIA firmware bytes are not in the tree.

## Copied from 0xSojalSec/gpu-unlock

That tree is a fork of Zagitta/gpu-unlock. `kernel/gpu_unlock/unlock_610.c` matches upstream; the device list in `main.c` is the fork's list (laptop ids `0x2520` and `0x2560` are absent). This port uses the fork's list.

| This tree | Reference |
| --- | --- |
| `core/vbios_610.c`, `core/vbios_610.h` | `kernel/gpu_unlock/vbios_610.c`, `.h` |
| `core/layout_610.c`, `core/layout_610.h` | `kernel/gpu_unlock/layout_610.c`, `.h` |
| `core/prep_610.c`, `core/prep_610.h` | `kernel/gpu_unlock/prep_610.c`, `.h` |
| `core/gfw_eval.c`, `core/gfw_eval.h` | `kernel/gpu_unlock/gfw_eval.c`, `.h` |
| `core/diagnostic.h` | `kernel/gpu_unlock/diagnostic.h`, plus an `GPU_UNLOCK_EFI` branch that calls `gu_efi_note` / `gu_efi_error` |
| `tests/test_vbios_610.c`, `tests/test_layout_610.c`, `tests/test_prep_610.c`, `tests/test_gfw_eval.c`, `tests/vbios_fixture.h` | the same files under `tests/` |
| `firmware/fetch_artifacts.py` | same script; `digest()` is a streaming SHA-256 so it does not need `hashlib.file_digest` |
| `firmware/extract_boot_assets.py`, `firmware/generate_v67.py`, `firmware/artifacts-610.43.03.json`, `firmware/NOTICE.md` | same files |
| `licenses/GPL-2.0.txt` | `licenses/GPL-2.0.txt` |
| `core/ids.c` | the `supported_ids` array in `kernel/gpu_unlock/main.c` |

`firmware/generate_v67.py` fills the V67 image from the constants WildFlash1st/cmp90hx-unlock commit `76940ae583281daa2b883518a2e89b56c11d3a46` put in `_kgspCmp90FillV67Signature` (GPL-2.0). The CMP 90HX GFX speed-select writes from that project and from cmp90hx-unlock-for-windows are not implemented.

impacifist/Windows-GPU-UNLOCK was not copied. It is a separate EDK2 Windows port with its own profiles. The idea reused from it is only "do the work in firmware, then start Windows without a reset."

## Rewritten against `gu_hw`

`core/transaction.c` is the cold-boot body of `gpu_unlock_610_unlock` in `kernel/gpu_unlock/unlock_610.c` (`resume` false). It is not a Linux-compat shim. Register offsets, poll masks, Falcon DMA commands, bootloader geometry checks, FWSEC engine mask `0x400`, selector values, and the PCIe FLR order match that file.

Order for one card: parse assets, claim the function (FLR capability, save config, drop bus master), layout from the card's own BAR0, DMA setup, wait for GFW, read PROM and parse FWSEC (no flash), run FWSEC on the GSP Falcon, publish the V67 signature, run the SEC2 HS booter, publish the stock signature again, write SS0 then SS1 and read them back, FLR, read the selectors back through the restored BAR0. `FEAT_OVR_PLM == ~0` is the open, not a dead register. A nonzero WPR2 high register is written to 0 once; the selectors stay committed either way. There is no second FLR when the selectors read back as the unlock value.

UEFI differences, on purpose:

- No suspend/resume path. Firmware has no NVIDIA driver to re-arm.
- Cards are sequential. The module can run them concurrently.
- After firmware has been started, a failed attempt whose selectors did not read back as the unlock value does one recovery FLR, then writes WPR2 low/high to 0 if the reset left them enabled. The module instead keeps DMA buffers and returns. If that recovery still leaves WPR2 up, the buffers stay `EfiReservedMemoryType` and the verdict is `NOT-STOCK`. A confirmed selector readback does not take this path.
- If SS0 was written and SS1 did not read back, SS0 is restored to the cold value before the recovery FLR.
- Display handoff is `DisconnectController` on a GOP child, not the Linux aperture removal. If that disconnect fails, FLR is not issued. Nothing reconnects that child before `StartImage`. `ConnectController` has no timeout, and on the R12 it never returned.
- DMA is 32-bit, matching the module's `DMA_BIT_MASK(32)`. `PciIo.AllocateBuffer` without `DUAL_ADDRESS_CYCLE`, then `Map` as `BusMasterCommonBuffer`. A `BusMasterRead` map is accepted only when the device address is the host address, so a bounce filled at `Map` time cannot go stale after the transaction fills the buffer.
- Firmware is read from the USB FAT volume and checked against the same SHA-256 pins. A mismatch skips every GPU write.
- Diagnostic mode and chainload are new. The default mode is diagnostic.

PROM reads are BAR0 MMIO at `0x300000` (up to 1 MiB), 32-bit little-endian. `RomImage` is not used; the PCI ROM mapping hides the vendor extension the FWSEC parser needs.

## Verified here

- `make test`: vbios, layout, prep, and GFW parser tests from the reference; format / id list / SHA-256 / config tests; V67 image size, digest, and the `0xF948` / `0xF960` words from `generate_v67.py` with no NVIDIA download.
- `tests/test_transaction.c` mock of BAR0, config space, and DMA: two cards unlock independently (SS0 `0x88888888`, SS1 `0x8`, one FLR each, DMA freed); a bad booter writes nothing; a non-`0x400` FWSEC engine does not FLR; a booter that does not open PLM gets a recovery FLR and stays stock; an SS1 readback miss restores SS0 before recovery FLR; diagnostic mode issues no MMIO or config writes.
- `make efi` produces `build/BOOTX64.EFI`, a PE32+ x86_64 EFI application, linked with gnu-efi. Clang 18 and the flags in the Makefile (`-ffreestanding`, `-mno-red-zone`, `-fshort-wchar`) are what this tree was built with. `CC=gcc` is the same recipe.
- `make qemu`: OVMF, no NVIDIA device, `mode=diagnostic`, `debug_exit=1`. The USB log contains `supported cards: 0` and `chainload: image returned success`. QEMU exits 33 (`outb` of `0x10` to port `0xf4`).

## Not verified

There is no GA102, no Dell VBIOS, and no Dell-OEM RTX 3090 (GA102) host in this environment.

- Real PROM / FWSEC on a Dell `1028` 3090. The parser will refuse a layout it does not recognise; that refusal is untested against the actual ROM.
- Real Falcon DMA, SEC2 V67 execution, selector readback, and FLR on GA102.
- Whether the selectors still read back after the Windows driver binds.
- GOP disconnect and a black screen on the Dell OEM firmware. The log path is what you have if the panel dies.
- VT-d on. The DMA path fails closed when the device address is not a 32-bit common buffer or an identity map. That failure is only exercised as a host-side policy, not against the R12 IOMMU.
- Two cards behind this board's root ports. The mock treats them as independent. A shared switch or a firmware bug that drops the second function during the first FLR would show up as the second card not answering.
- The PyTorch script on Windows. It is not run here.
- BitLocker, Secure Boot, and Fast Startup. Those are operator steps.

## R12 risks

1. Dell OEM VBIOS. FWSEC is read from the card. If `gpu-unlock.log` does not show `fwsec_ok=1` and `engine=400` in diagnostic mode, do not set `mode=unlock`. Subsystem `1028` is printed and never required; it does not select a different sequence.
2. The display 3090's FLR blanks the panel. The other card runs first. Trust the log file, not the monitor.
3. Above 4G Decoding off. The second BAR0 may be absent. The app will not unlock a card whose BAR0 length is unknown or shorter than SEC2 (`0x842000`).
4. A recovery that cannot finish leaves `NOT-STOCK`. Still chainload, as requested, but that GPU may code-43 until a later POST. A boot without the stick is the clear.
5. Chainload failure after a successful readback. Do not reset. POST re-locks. Press `R`.
6. Fast Startup skips the USB app and looks like a failed unlock. It is a stock boot.
7. Unlock mode with a bad or missing blob does not touch the GPUs. Fix the files and boot again; do not force it.

## Dell EEPROM 94.02.59.00.D6

NVFlash dumps of the two R12 3090s start with an `NVGI` directory, not `55 AA`. The PCI expansion ROM, and the FWSEC descriptor inside it, begins at file offset `0x9200`. `gpu_unlock_vbios_fwsec` now searches for that image and translates `image_off` / `sig_off` back to the full PROM buffer. A synthetic NVGI prefix in `tests/test_vbios_610.c` covers the translation. The board dumps themselves are not in the tree (`*.rom` is ignored). `make rom-report` builds `build/rom_report`, which runs the same parse on a path you pass it.

On both dumps the FWSEC that follows the preamble is engine `0x400`, ucode id 9, signature mask `0x7` (fuse indexes 0, 1 and 2), and the audited V3 FRTS mapper. `layout_610` and `gfw_eval` still need the live BAR. The 610.43.03 booter and V67 are not selected by the VBIOS version string.

## R12 unlock log, transaction pending

On the first real unlock boot the pre-FLR selectors read back `88888888` / `8`, FLR and GFW both completed, and the next check was Device Status Transaction Pending. That bit stayed set, the code returned before reading SS0/SS1 again, and the recovery FLR message "selectors are not committed" was a fixed string, not a readback. The second FLR then saw WPR2 still up (`-EBUSY`) and logged one line per radix page, so card 2 and Windows Boot Manager never ran.

Sticky Transaction Pending is now a warning. If the post-FLR selector readback is the unlock value, the card is committed and there is no second FLR. A failed recovery logs a page count and returns. `efi/main.c` logs `chainload next` and calls `StartImage` after every card has returned.

## R12 unlock log, open PLM

The second unlock boot processed both cards. Pre-FLR SS0/SS1 were `88888888` / `8`, FLR returned 0, and post-FLR GFW completed (`plm=0x8b8f`, `cpuctl=0x10`, chip `0xb72000a1`). The next line was the recovery FLR. There was no `post-FLR readback` line. The final report, read through the same BAR0 path after a second FLR, was still `ss0=88888888 ss1=00000008`. BAR0 was not stale: the chip id, GFW registers, and the later selector read all used `PciIo.Mem.Read` on BAR 0 after the saved config header (including BAR0) had been written back.

The abort was `inaccessible()` on `FEAT_OVR_PLM` (`0x00823804`). That helper treats `~0` as a missing register. `~0` is the value the SEC2 booter writes when the override PLM opens, and it survived the FLR. `unlock_610.c` does not use that helper for this register; it rejects only a FECS reset (`bits 31:16 == 0xbadf`). The card line's `plm=ffffff8f` was the cold entry value kept because `~0` was discarded, and `fwsec_ok=0` was the report omitting a parse that the log had already printed (`engine=0x400`, ucode 9).

The selectors did not revert. The volatile-FLR sequence is the same one the reference uses: write SS0/SS1, then FLR, then read them back. There is no separate SEC2 commit of those registers, and writing them after the FLR is not what the reference does. A second FLR is the wrong tool here. It left `WPR2` high at `0xe00`, which is the low 12 bits of the FWSEC value `0x5ffee00`. The reference wants `HI.VAL == 0` and does not issue another FLR to get it. This port now writes both WPR registers to 0 once after the readback. If that write does not stick, the selectors are still committed and Windows is still started. The stock driver may code-43 that GPU until the next POST.

`trying to rebind the display after FLR` was the last line of the log, on the second card as well. `ConnectController` ran inside the card loop, before `chainload next`, and did not return. That call is no longer on the boot path. `StartImage` runs after both cards whether or not the panel is up.

## First test

Diagnostic mode, shipped `gpu-unlock.conf`, no firmware blobs required. F12, USB, then read `EFI/BOOT/gpu-unlock.log` before any `mode=unlock`. A stick built before the NVGI preamble fix will report a FWSEC parse error (`-22`) on these Dells; rebuild `BOOTX64.EFI` after that fix.
