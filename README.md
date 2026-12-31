<div align="center">

# ⚡ gpu-unlock · UEFI

### Restore GeForce **FP16 / BF16 / TF32** tensor issue rates on **Ampere GA102** — then chainload Windows

![FP16](https://img.shields.io/badge/FP16_GEMM-~1.6×_vs_stock-brightgreen?style=for-the-badge)
![BF16](https://img.shields.io/badge/BF16_GEMM-~1.6×_vs_stock-brightgreen?style=for-the-badge)
![TF32](https://img.shields.io/badge/TF32_GEMM-~1.6×_vs_stock-orange?style=for-the-badge)
![FP32](https://img.shields.io/badge/FP32-unchanged_(control)-lightgrey?style=for-the-badge)
![GPU](https://img.shields.io/badge/GPU-RTX_3090_(GA102_/_sm_86)-76B900?style=for-the-badge&logo=nvidia)
![Boot](https://img.shields.io/badge/boot-UEFI_→_Windows-0078D6?style=for-the-badge&logo=windows)
![License](https://img.shields.io/badge/license-GPL--2.0--only-blue?style=for-the-badge)

**No VBIOS flash. No SM unlock. No power-limit games.**  
A cold-boot `BOOTX64.EFI` that opens the Ampere feature selectors, issues a PCIe FLR, and hands off to Windows Boot Manager.  
The next POST clears everything — boot the stick every cold start.

</div>

---

## 🏁 What to expect (Dell-OEM RTX 3090, GA102)

Dense GEMM with FP32 accumulate, same power limit and driver before/after. Stock GeForce half-rate vs selectors applied:

| Format | Stock (TFLOPS) | Unlocked (TFLOPS) | ≈ gain |
|---|---:|---:|---:|
| **FP16** | ~68–71 | **~109–114** | **~1.6×** |
| **BF16** | ~69–72 | **~109–118** | **~1.6×** |
| **TF32** | ~37–39 | **~60–64** | **~1.6×** |
| FP32 (control) | ~24–25 | ~24–25 | flat |

Measure your own cards with [`windows/bench_gemm.py`](windows/bench_gemm.py) (CUDA PyTorch). Upstream dense-GEMM reports for `10de:2204` land roughly in the +25% to +67% BF16 band depending on power limit — your mileage will vary.

| Also true | Detail |
|---|---|
| Survives PCIe FLR | Yes — selectors stay through the reset this app issues |
| Survives the next POST | **No** — volatile by design |
| Writes VBIOS / ROM | **Never** |
| Unlocks SM count / CUDA cores | **No** — tensor *issue rate* only |
| Helps FP32 / INT8 / typical decode | Negligible / none |

Engineering map (what is and is not tested): [`docs/PORTING.md`](docs/PORTING.md).

---

## 🚀 Quick start

```sh
git clone https://github.com/xglitch77/gpu-unlock-uefi.git
cd gpu-unlock-uefi
make test efi
scripts/make-img.sh          # diagnostic image first — no NVIDIA firmware needed
```

Burn `build/gpu-unlock-diagnostic.img` with **Rufus → DD Image** (byte-for-byte). Boot it from the firmware menu (e.g. F12).

1. **Diagnostic first.** Read `EFI/BOOT/gpu-unlock.log` on the stick. You want `fwsec_ok=1`, `engine=400`, and your expected `10de:2204` cards.
2. Fetch pinned NVIDIA firmware locally: `scripts/fetch-firmware.sh` (not in git — see [`firmware/NOTICE.md`](firmware/NOTICE.md)).
3. Build the unlock image: `scripts/make-unlock-img.sh` → burn the same way.
4. Verify in Windows: `python windows/bench_gemm.py` (stock cold boot vs unlock boot).

Point a coding agent at **[`AGENTS.md`](AGENTS.md)** if you want it to drive the build and stick for someone.

---

## 🧠 What it actually does

On consumer GA102, feature fuses cap FP16 / BF16 (and related TF32) issue rate. This app is the cold-boot UEFI port of the GPL-2.0 Linux path from [0xSojalSec/gpu-unlock](https://github.com/0xSojalSec/gpu-unlock) / [Zagitta/gpu-unlock](https://github.com/Zagitta/gpu-unlock):

1. Publish a pinned **610.43.03 SEC2 HS Booter** plus **V67** signature image  
2. Open `FEAT_OVR_PLM` at BAR0 `0x00823804`  
3. Write `SS0` `0x0082381c = 0x88888888` and `SS1` `0x00823820 = 0x8`  
4. Restore the stock GSP signature  
5. Issue a **PCIe function-level reset**  
6. `LoadImage` / `StartImage` of `\EFI\Microsoft\Boot\bootmgfw.efi` — **no** `ResetSystem`

Selectors survive that FLR. The next POST loads stock again. Nothing is written to VBIOS.

Tested path: Dell-OEM RTX 3090 (GA102, PCI `10de:2204`, subsystem vendor `1028`), VBIOS family `94.02.59.00.D6`.

---

## 🛠️ BIOS / Windows checklist

| Item | Setting |
|---|---|
| Secure Boot | **Off** (app is unsigned) |
| CSM / legacy | **Off** (UEFI only) |
| Above 4G Decoding | **On** if present (two 3090 BAR0 windows) |
| PEG / secondary slot | Enabled so every card is visible to firmware |
| VT-d / IOMMU | **Off** for the first unlock attempt (`DMA map rejected` → leave it off) |
| ReBAR | Leave as-is — this app does not touch it |
| Fast Startup | **Off** |
| BitLocker | Suspend protectors before Secure Boot / USB experiments; re-enable after |

```bat
manage-bde -protectors -disable C: -RebootCount 3
```

Fast Startup or “Shut down” can resume Windows without this app → that boot is stock. Use **Restart** or the F12 USB entry when you want the selectors.

---

## 📦 Build

Ubuntu 24.04 packages: `gcc` or `clang`, `make`, `gnu-efi`, `python3`, plus `qemu-system-x86`, `ovmf`, `mtools`, `dosfstools` for the smoke test.

```sh
make test efi          # host tests + build/BOOTX64.EFI
make qemu              # OVMF smoke: 0 cards, must chainload dummy bootmgfw
docker build -t gpu-unlock-efi .
```

CI (`.github/workflows/ci.yml`) runs `make test efi qemu`.

### Firmware (unlock mode only)

NVIDIA bytes are **not** in this tree. Unlock refuses a GPU until five files match the SHA-256 pins in [`core/pins.h`](core/pins.h) / [`firmware/artifacts-610.43.03.json`](firmware/artifacts-610.43.03.json):

- `booter_load_ga102.bin`
- `v67-ga102-610.43.03.bin`
- `gsp_ga10x.bin`
- `gsp_boot_ga102.bin`
- `gsp_boot_desc_ga102.bin`

```sh
scripts/fetch-firmware.sh
scripts/make-unlock-img.sh   # → build/gpu-unlock-unlock.img (+ .zip)
```

On the stick they live under `\gpu-unlock\610.43.03\`. Folder layout instead of a raw image: `scripts/make-usb.sh /path/to/fat-folder`.

### Startup keys (default 3 s)

| Key | Action |
|---|---|
| `D` | Force diagnostic |
| `U` | Force unlock |
| Esc | Chainload immediately, touch nothing |

---

## 🖥️ Console & the black screen

The GOP framebuffer is often on one of the 3090s. That card is handled **last**. Before its FLR the app disconnects a GOP child — the panel goes black. It does **not** call `ConnectController` to rebind (that hung on the validated machine and Windows never started). Chainload runs with the panel black; Windows brings the display back. `EFI/BOOT/gpu-unlock.log` is flushed every line. USB keyboard still works: `R` retries chainload.

---

## ✅ Verify & rollback

```sh
python windows/bench_gemm.py
```

Boot once **without** the stick (stock) and once chainloaded by an unlock boot. Same power limit, same driver. FP32 should be flat; FP16 / BF16 / TF32 should rise if selectors survived.

**Rollback:** pull the stick or pick Windows Boot Manager from F12. Next POST = stock. No firmware restore step — nothing was flashed.

If a card logs `NOT-STOCK`, recovery FLR did not finish; Windows may show code 43 until a full POST without the stick.

---

## 🔧 Config (`gpu-unlock.conf`)

| Key | Default | Meaning |
|---|---|---|
| `mode` | `diagnostic` | `diagnostic` or `unlock` |
| `pause_seconds` | `5` | Wait after the report (any key skips; failures ≥ 8 s) |
| `prompt_seconds` | `3` | Startup key window (`0` skips) |
| `chainload` | `\EFI\Microsoft\Boot\bootmgfw.efi` | Tried on every FS except the USB volume |
| `devices` | empty | Optional `bus:dev.fn` allow-list |
| `debug_exit` | `0` | QEMU only — leave `0` on real hardware |

---

## 🙏 Credits

- Unlock sequence, parsers, and V67 generator derived from [0xSojalSec/gpu-unlock](https://github.com/0xSojalSec/gpu-unlock) and [Zagitta/gpu-unlock](https://github.com/Zagitta/gpu-unlock)
- V67 constants adapted from [WildFlash1st/cmp90hx-unlock](https://github.com/WildFlash1st/cmp90hx-unlock) commit `76940ae`
- Pre-OS / chainload idea read from [impacifist/Windows-GPU-UNLOCK](https://github.com/impacifist/Windows-GPU-UNLOCK) and [WildFlash1st/cmp90hx-unlock-for-windows](https://github.com/WildFlash1st/cmp90hx-unlock-for-windows)
- **UEFI port & dual-3090 bring-up engineered by Grok Bot for [xglitch77](https://github.com/xglitch77)**

## 📜 License

**GPL-2.0-only.** See [`LICENSE`](LICENSE) and [`licenses/GPL-2.0.txt`](licenses/GPL-2.0.txt).  
NVIDIA firmware binaries are **not** included — [`firmware/NOTICE.md`](firmware/NOTICE.md) covers them. Fetch them yourself; never commit them.
