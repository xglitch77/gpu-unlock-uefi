# gpu-unlock UEFI

A standalone x86_64 UEFI application that applies the Ampere FP16/BF16 issue-rate unlock to every supported NVIDIA GPU, then chainloads Windows Boot Manager with `LoadImage` / `StartImage`. There is no reset between those two steps. A POST clears the selectors and the cards are stock again. Nothing is written to VBIOS.

This is the cold-boot path from the GPL-2.0 Linux module [0xSojalSec/gpu-unlock](https://github.com/0xSojalSec/gpu-unlock) (the same `unlock_610.c` sequence as [Zagitta/gpu-unlock](https://github.com/Zagitta/gpu-unlock)), built as `BOOTX64.EFI` and tested on Dell-OEM RTX 3090 (GA102, PCI `10de:2204`, subsystem vendor `1028`). The engineering map, including what is not tested on that machine, is in [docs/PORTING.md](docs/PORTING.md).

The first boot is diagnostic. It does not unlock anything.

## First boot (do this before `mode=unlock`)

1. Build the app and a raw USB image. Firmware blobs are not required for this boot. The image is diagnostic.

   ```sh
   make test efi
   scripts/make-img.sh
   ```

   That writes `build/gpu-unlock-diagnostic.img` (64 MiB, MBR, one FAT32 EFI System Partition) and `build/gpu-unlock-diagnostic.img.zip`. The ESP contains `EFI/BOOT/BOOTX64.EFI` and `gpu-unlock.conf` with `mode=diagnostic`. No NVIDIA firmware is on the image.

   In Rufus: select the USB drive, click SELECT, choose the `.img` (or unzip it first), and when Rufus asks, pick **DD Image**. That writes the image byte for byte. Boot that stick from the R12 F12 menu. It comes up in diagnostic mode.

   A folder layout, if you would rather copy files onto a stick you already formatted, is `scripts/make-usb.sh /path/to/usb-folder`.

2. In Windows, turn off Fast Startup (Control Panel, Power Options, "Choose what the power buttons do", uncheck "Turn on fast startup"). Suspend BitLocker before you change Secure Boot and before this USB boot:

   ```bat
   manage-bde -protectors -disable C: -RebootCount 3
   ```

   Or Settings, Privacy & security, Device encryption / BitLocker, Suspend protection. Re-enable it only after Secure Boot is back the way you want it. This app is not signed, so Secure Boot stays off while you use the stick.

3. On the R12, press F2 for setup:

   - Secure Boot: off
   - CSM / legacy: off (UEFI only)
   - Above 4G Decoding: on, if the option exists. Two 3090 BAR0 windows do not fit below 4 GB.
   - Leave the second PEG slot enabled. The second card has to be visible to firmware.
   - ReBAR can stay as you already have it. This app does not change it.
   - VT-d: off for the first unlock attempt. Diagnostic mode does not care. If an unlock log later says `DMA map rejected`, leave VT-d off.

4. Press F12 and boot the USB stick. Do not pick Windows Boot Manager for this first test.

5. Expect a report, then Windows. On screen (until a display-card reset blanks it) and in `EFI/BOOT/gpu-unlock.log` on the stick:

   - `mode: diagnostic`
   - two `nvidia` lines for `10de:2204`, subsystem vendor `1028`
   - `supported cards: 2`
   - one `card` line each, `verdict=diagnostic`, with FWSEC either parsed (`fwsec_ok=1`, `engine=400`) or a sentence that the ROM is not the layout this port accepts
   - `ss0` / `ss1` are not `88888888` / `00000008`
   - `summary diagnostic=2 unlocked=0 left-stock=0 NOT-STOCK=0`
   - Windows starts without a reboot

6. Read the log on the stick before you change anything. Unlock only if both cards show `fwsec_ok=1` and `engine=400`. A FWSEC refusal means that card's Dell VBIOS is not the layout this 610.43.03 port knows. Leave it stock.

## What the unlock changes

On GA102 the consumer feature fuses limit FP16/BF16 (and the related TF32 path) issue rate. The sequence publishes a 610.43.03 SEC2 HS booter plus a V67 signature image, which opens `FEAT_OVR_PLM` at BAR0 `0x00823804`. The host then writes `SS0` `0x0082381c = 0x88888888` and `SS1` `0x00823820 = 0x8`, restores the stock GSP signature, and issues a PCIe function-level reset. The selectors survive that reset. They do not survive the next POST. Upstream dense-GEMM reports for `10de:2204` are about +25% to +67% on BF16 and depend on the power limit. Measure your own cards. FP32 is the control and should barely move.

## Build

Ubuntu 24.04 packages: `gcc` or `clang`, `make`, `gnu-efi`, `python3`, and, for the smoke test, `qemu-system-x86`, `ovmf`, `mtools`, `dosfstools`.

```sh
make test efi
```

`make test` runs the host parser tests, the mock unlock transaction (two independent cards, plus the failure paths), and the V67 pin check. `make efi` writes `build/BOOTX64.EFI`. `make qemu` boots that binary under OVMF with no GPU: it must log `supported cards: 0` and chainload a dummy `\EFI\Microsoft\Boot\bootmgfw.efi`.

```sh
docker build -t gpu-unlock-efi .
```

CI (`.github/workflows/ci.yml`) installs the same packages and runs `make test efi qemu`.

## Firmware blobs

NVIDIA firmware is not in this tree. Diagnostic mode does not need it. Unlock mode refuses to touch a GPU until five files match the SHA-256 pins in `core/pins.h` / `firmware/artifacts-610.43.03.json`:

- `booter_load_ga102.bin`
- `v67-ga102-610.43.03.bin`
- `gsp_ga10x.bin`
- `gsp_boot_ga102.bin`
- `gsp_boot_desc_ga102.bin`

```sh
scripts/fetch-firmware.sh
scripts/make-usb.sh /path/to/usb-folder
```

The fetch script checks the NVIDIA source tarball and the CachyOS `nvidia-utils` 610.43.03-1 package, then runs `firmware/extract_boot_assets.py` and `firmware/generate_v67.py`. See `firmware/NOTICE.md` before you copy those bytes anywhere but your own stick.

On the stick the files live at `\gpu-unlock\610.43.03\`. To actually unlock, edit `gpu-unlock.conf` on the stick:

```
mode=unlock
```

You can also press `U` at the startup prompt (default 3 seconds) or `D` to force diagnostic, or Esc to chainload immediately. `prompt_seconds=0` skips the prompt.

The diagnostic burn image is the one to write first:

```sh
scripts/make-img.sh
```

`scripts/make-img.sh --boot` also starts that image under OVMF (no GPU) and checks the log for `supported cards: 0` and a successful chainload. Rufus writes `build/gpu-unlock-diagnostic.img` in DD Image mode. On Linux, `sudo dd if=build/gpu-unlock-diagnostic.img of=/dev/sdX bs=4M conv=fsync status=progress` does the same. Confirm `/dev/sdX` is the stick.

`scripts/make-usb.sh some.img` is the general layout tool. It will copy firmware blobs onto the image when `firmware/out/610.43.03/` exists. `make-img.sh` never does that.

After a diagnostic log shows `fwsec_ok=1` and `engine=400` on every card:

```sh
scripts/fetch-firmware.sh
scripts/make-unlock-img.sh
```

That writes `build/gpu-unlock-unlock.img` with `mode=unlock` and the five pinned 610.43.03 files under `\gpu-unlock\610.43.03\`. Those blobs are not committed. Rufus writes this image in DD Image mode the same way. Press `D` in the first 3 seconds to force diagnostic instead.

## Console, and the screen going black

The GOP framebuffer is often on one of these 3090s. That card is unlocked last. Before its FLR the app disconnects a GOP child handle. The panel stays black after that. The app does not call `ConnectController` to rebind the display: on the R12 that call never returned and Windows never started. `LoadImage` / `StartImage` of `bootmgfw.efi` runs after every card, with the panel still black. Windows brings the display back. `EFI/BOOT/gpu-unlock.log` is written and flushed on every line. A USB keyboard still works if the console is dead: `R` retries chainload.

If the GOP driver is installed on the PCI handle itself, the app does not disconnect that handle (doing so would drop `EFI_PCI_IO_PROTOCOL`). It still issues FLR and logs that the panel may go blank.

## Chainload

The default target is `\EFI\Microsoft\Boot\bootmgfw.efi`. Set `chainload=` in `gpu-unlock.conf` to override it. The app skips the USB volume it was loaded from and tries every other `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL` handle. If the configured path is not the Windows path, it tries the Windows path too.

`LoadImage` / `StartImage` only. This app never calls `ResetSystem`.

If chainload fails after an unlock has already been verified, the machine is sitting in this app and the selectors are live. Do not press reset and do not power off. Press `R` to retry. A POST from the F12 menu re-locks the cards. If a card's line says `NOT-STOCK`, the recovery FLR did not finish; Windows may show that GPU as code 43 until you later boot without the stick (a full POST clears it).

## Verify in Windows

Boot once without the stick (stock) and once chainloaded by an unlock boot. Same power limit, same driver.

```sh
python windows/bench_gemm.py
```

That needs a CUDA build of PyTorch. It prints median TFLOPS for FP32 (TF32 off), TF32, FP16, and BF16 on every CUDA device. FP32 should be about the same. FP16, BF16, and TF32 should be higher if the selectors survived. `nvidia-smi` should list both 3090s. Code 43 on one card means that card's post-FLR state was not acceptable to the driver; boot once without the stick to POST-clear it, then read the log before trying again.

## Rollback

Pull the USB stick out, or pick Windows Boot Manager from F12. The next POST loads stock selectors. No ROM was flashed, so there is no firmware restore step.

Fast Startup and "Shut down" can resume Windows without running this app. That boot is stock. Use Restart, or the F12 USB entry, every time you want the unlock. The selectors last only until the next POST, so a Windows reboot needs the stick again.

## Config

`gpu-unlock.conf` at the root of the stick and/or `EFI/BOOT/gpu-unlock.conf`. Later file wins, key by key. Unknown keys are ignored. A bad value for a known key forces diagnostic.

| Key | Default | Meaning |
| --- | --- | --- |
| `mode` | `diagnostic` | `diagnostic` or `unlock` |
| `pause_seconds` | `5` | Wait after the report. Any key skips it. Failures wait at least 8 seconds. |
| `prompt_seconds` | `3` | Startup key window. `0` skips it. |
| `chainload` | `\EFI\Microsoft\Boot\bootmgfw.efi` | Path tried on every filesystem that is not the USB stick |
| `devices` | empty | `bus:dev.fn` or `seg:bus:dev.fn`, comma-separated. Empty means every supported GPU. |
| `debug_exit` | `0` | QEMU only. Leave this 0 on the R12. |

## License

GPL-2.0-only. The parsers, the V67 generator, and the unlock sequence are derived from 0xSojalSec/gpu-unlock. The V67 constants inside that generator are adapted from WildFlash1st/cmp90hx-unlock commit `76940ae` (`_kgspCmp90FillV67Signature`), also GPL-2.0. NVIDIA firmware binaries are not included; `firmware/NOTICE.md` covers them. [impacifist/Windows-GPU-UNLOCK](https://github.com/impacifist/Windows-GPU-UNLOCK) and [WildFlash1st/cmp90hx-unlock-for-windows](https://github.com/WildFlash1st/cmp90hx-unlock-for-windows) were read for the pre-OS / chainload idea. Their CMP 90HX graphics-bin path is not in this app.
