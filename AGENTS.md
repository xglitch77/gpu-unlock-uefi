# AGENTS.md — build the unlock stick for someone

This file is for coding agents and automation. Humans should start with [README.md](README.md).

## What this repo is

A standalone x86_64 UEFI app (`BOOTX64.EFI`) that restores Ampere GeForce full FP16 / BF16 / TF32 tensor *issue rates* (FP32 accumulate) on GA102 (RTX 3090 and kin), then chainloads Windows Boot Manager. It does **not** unlock SM count, raise power limits, flash VBIOS, or survive a cold POST. Expect roughly ~1.6× on those tensor GEMMs vs stock GeForce half-rate; FP32 and INT8 stay about the same.

Sequence (high level): publish pinned SEC2 HS Booter + V67 signature → open `FEAT_OVR_PLM` → write `SS0` / `SS1` → restore stock GSP signature → PCIe FLR → `LoadImage` / `StartImage` of `bootmgfw.efi`. Selectors survive that FLR; the next POST clears them.

Upstream lineage: [0xSojalSec/gpu-unlock](https://github.com/0xSojalSec/gpu-unlock) / [Zagitta/gpu-unlock](https://github.com/Zagitta/gpu-unlock) (GPL-2.0), V67 constants from WildFlash1st/cmp90hx-unlock.

## Hard rules (do not violate)

1. **Never commit NVIDIA firmware** (`.bin`, booter, GSP, V67 payload, extracted ucode) or built images (`.img`, `.efi` under `build/`). Fetch with scripts; leave artifacts local.
2. **Never flash VBIOS** or rewrite ROM. This path is volatile on purpose.
3. **Diagnostic first.** Do not hand someone an unlock image until a diagnostic boot log looks sane (`fwsec_ok=1`, expected `10de:2204` cards, sensible SS0/SS1/PLM reads).
4. **Do not invent register values, pins, or SHA-256 hashes.** Use `core/pins.h`, `firmware/artifacts-610.43.03.json`, and the shipped scripts only.
5. **Do not enable Secure Boot** for this stick (unsigned). Suspend BitLocker before Secure Boot / USB experiments; re-enable after.
6. **Do not change GPU clocks, power limits, or fans** unless the human explicitly asked. Unlock ≠ overclock.
7. License is **GPL-2.0-only**. Preserve SPDX headers and `firmware/NOTICE.md`.

## Target hardware assumptions

Validated path: Dell-OEM RTX 3090 (GA102, PCI `10de:2204`, subsystem vendor `1028`), VBIOS family `94.02.59.00.D6`. Other Ampere GeForce may work; read [docs/PORTING.md](docs/PORTING.md) before claiming support. Multi-GPU: unlock every supported card the firmware can see; the GOP/display card is unlocked last.

## Agent workflow — build for a human

### 0. Confirm intent with the human

Ask (briefly) before burning media:

- Which USB stick (they pick; you never wipe a disk without an explicit path/device they named).
- Diagnostic-only first pass, then unlock image after they paste / share `EFI/BOOT/gpu-unlock.log`.
- Confirm Secure Boot off + Fast Startup off + BitLocker suspended is OK on their machine.

### 1. Build environment

Ubuntu 24.04-ish packages:

```sh
sudo apt-get update
sudo apt-get install -y build-essential clang make gnu-efi python3 \
  qemu-system-x86 ovmf mtools dosfstools unzip
```

Or use the repo `Dockerfile` (`docker build -t gpu-unlock-efi .`).

### 2. Compile and host tests

```sh
make test efi
# optional smoke (no GPU required):
make qemu
# or:
scripts/make-img.sh --boot
```

CI runs `make test efi qemu` via `.github/workflows/ci.yml`. Fix failures before shipping images.

Outputs you care about:

- `build/BOOTX64.EFI` — the unlock / diagnostic app
- `build/bootmgfw.efi` — dummy chainload target for QEMU only

### 3. Diagnostic USB image (ship this first)

`gpu-unlock.conf` **must** stay `mode=diagnostic` for this step (`make-img.sh` refuses otherwise).

```sh
scripts/make-img.sh
# → build/gpu-unlock-diagnostic.img (+ .img.zip)
```

Give the human:

1. The `.img` (or zip).
2. Rufus instructions: select the USB → SELECT the `.img` → when prompted choose **DD Image** (byte-for-byte). Not ISO mode.
3. BIOS checklist (F2 / setup): Secure Boot **off**, CSM/legacy **off**, Above 4G Decoding **on** if present, PEG slots enabled, VT-d **off** for first unlock attempt.
4. Windows: Fast Startup **off**; BitLocker protectors suspended for a few reboots.
5. Boot the stick from the firmware boot menu (e.g. F12). Panel may go black after GOP disconnect; that is expected. Windows should chainload; log lands at `EFI/BOOT/gpu-unlock.log` on the stick.

Do **not** proceed to unlock until the log shows the expected GPUs and a clean FWSEC parse.

### 4. Fetch NVIDIA firmware (local only)

```sh
scripts/fetch-firmware.sh
# caches under ~/.cache/gpu-unlock/inputs by default
# writes firmware/out/610.43.03/ with the five pinned files
```

Pins are enforced again at image-build and at runtime (`core/pins.h`). If fetch or hash check fails, stop — do not hand-edit hashes.

Remind the human: these bytes are NVIDIA's; see `firmware/NOTICE.md`. They stay on the stick / build machine, never in git.

### 5. Unlock USB image

```sh
scripts/make-unlock-img.sh
# → build/gpu-unlock-unlock.img (+ .img.zip)
# embeds mode=unlock + the five pinned firmware files
```

Same Rufus **DD Image** burn flow. Optional folder layout instead of a raw image:

```sh
make efi
scripts/make-usb.sh /path/to/fat-esp-folder
```

### 6. Verify on their Windows install

After an unlock boot (and again after a stock cold boot for the control):

```bat
python windows\bench_gemm.py
```

Needs CUDA PyTorch. Compare median TFLOPS: FP32 control should be flat; FP16 / BF16 / TF32 should rise ~1.6× if selectors survived. Same power limit both runs.

### 7. Deliverables checklist for the human

- [ ] Diagnostic `.img` burned and log reviewed
- [ ] Unlock `.img` burned only after log OK
- [ ] BIOS / BitLocker / Fast Startup notes given
- [ ] Volatility warning: **boot the stick every cold start**; S3/S4 quirks may need a full power cycle
- [ ] Bench before/after numbers recorded
- [ ] No firmware blobs pushed to any remote

## Config knobs (`gpu-unlock.conf`)

| Key | Default | Notes |
| --- | --- | --- |
| `mode` | `diagnostic` | `unlock` only after a good diagnostic log |
| `pause_seconds` | `5` | wait after report; any key skips |
| `prompt_seconds` | `3` | `D` / `U` / Esc at startup; `0` skips prompt |
| `debug_exit` | `0` | QEMU only; leave `0` on real hardware |
| `chainload` | `\EFI\Microsoft\Boot\bootmgfw.efi` | Windows Boot Manager |
| `devices` | empty | optional PCI BDF allow-list |

At the prompt: `D` force diagnostic, `U` force unlock, Esc chainload untouched.

## Layout on the stick

```
EFI/BOOT/BOOTX64.EFI
EFI/BOOT/gpu-unlock.conf
EFI/BOOT/gpu-unlock.log          # written at runtime
gpu-unlock/610.43.03/*.bin       # unlock image only; five pinned files
```

## Common failures

| Symptom | Likely cause | What to do |
| --- | --- | --- |
| `DMA map rejected` | VT-d / IOMMU | Turn VT-d off; retry |
| Hang on `ConnectController` | known display rebind issue | App skips reconnect on purpose; wait for Windows |
| Hash / pin mismatch | wrong firmware tree | Re-run `scripts/fetch-firmware.sh`; never edit pins |
| No cards / wrong IDs | GPU not visible to firmware | Check PEG enable, Above 4G, riser / bifurcation |
| Unlock “works” then stock again | expected volatility | Boot stick every cold POST |
| Code 43 / driver freakout | unsupported combo / bad state | Diagnostic log; power cycle; do not flash ROM |

## What not to “improve” without a human ask

- New register writes beyond the shipped transaction path
- Bundling NVIDIA blobs into releases or CI artifacts
- Signing / Secure Boot enrollment
- Persistent unlock across POST (out of scope for this design)
- Power / clock / fan changes

## Quick command card

```sh
make test efi
scripts/make-img.sh                 # diagnostic, no NVIDIA blobs
# …human boots, returns gpu-unlock.log…
scripts/fetch-firmware.sh
scripts/make-unlock-img.sh          # unlock image, blobs embedded locally only
```

When in doubt: diagnostic image, collect the log, then unlock.
