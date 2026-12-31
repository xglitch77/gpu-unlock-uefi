#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Build a 64 MiB raw USB image: MBR, one FAT32 EFI System Partition,
# EFI/BOOT/BOOTX64.EFI, and the shipped diagnostic gpu-unlock.conf.
# No NVIDIA firmware. Rootless (mtools + mkfs.vfat). Pass --boot to also
# start the image under OVMF and require "supported cards: 0" plus a chainload.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BOOT=0
if [[ "${1:-}" == "--boot" ]]; then
	BOOT=1
elif [[ -n "${1:-}" ]]; then
	echo "usage: scripts/make-img.sh [--boot]" >&2
	exit 1
fi

make -C "$ROOT" efi
if ! grep -Eq '^[[:space:]]*mode=diagnostic([[:space:]]|$)' "$ROOT/gpu-unlock.conf"; then
	echo "make-img: gpu-unlock.conf is not mode=diagnostic; refusing to build the burn image" >&2
	exit 1
fi

BUILD="$ROOT/build"
IMG="$BUILD/gpu-unlock-diagnostic.img"
ZIP="$BUILD/gpu-unlock-diagnostic.img.zip"
rm -f "$IMG" "$ZIP"
# Sparse file. Holes read back as zeros, so unused FAT clusters stay zero and zip well.
truncate -s 64M "$IMG"
python3 - "$IMG" <<'PY'
import os, sys
path = sys.argv[1]
total = os.path.getsize(path) // 512
start = 2048
size = total - start
if size < 2048:
    raise SystemExit("image is too small for a FAT32 ESP")
mbr = bytearray(512)
entry = 446
mbr[entry + 4] = 0xEF  # EFI System Partition
mbr[entry + 8:entry + 12] = start.to_bytes(4, "little")
mbr[entry + 12:entry + 16] = size.to_bytes(4, "little")
mbr[510] = 0x55
mbr[511] = 0xAA
with open(path, "r+b") as img:
    img.write(mbr)
PY
# Fixed volume id so the filesystem header does not depend on the clock.
mkfs.vfat -F 32 -n GPUUNLOCK -i CAFE6100 --offset 2048 "$IMG"

export MTOOLS_SKIP_CHECK=1
OFF="$IMG@@1048576"
mmd -i "$OFF" ::/EFI
mmd -i "$OFF" ::/EFI/BOOT
mcopy -i "$OFF" "$BUILD/BOOTX64.EFI" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$OFF" "$ROOT/gpu-unlock.conf" ::/EFI/BOOT/gpu-unlock.conf
mcopy -i "$OFF" "$ROOT/gpu-unlock.conf" ::/gpu-unlock.conf

python3 - "$IMG" <<'PY'
import sys
path = sys.argv[1]
with open(path, "rb") as img:
    mbr = img.read(512)
if mbr[510:512] != b"\x55\xaa":
    raise SystemExit("missing MBR signature")
if mbr[446 + 4] != 0xEF:
    raise SystemExit("partition 1 is not type 0xEF")
start = int.from_bytes(mbr[446 + 8:446 + 12], "little")
size = int.from_bytes(mbr[446 + 12:446 + 16], "little")
if start != 2048 or size <= 0:
    raise SystemExit(f"unexpected partition geometry start={start} size={size}")
# No other partitions.
for n in range(1, 4):
    if mbr[446 + 16 * n:446 + 16 * n + 16] != bytes(16):
        raise SystemExit(f"partition {n + 1} is not empty")
print(f"MBR ok: type 0xEF, start LBA {start}, {size} sectors")
PY
echo "----- ESP -----"
mdir -i "$OFF" -/
CONF=$(mktemp)
mcopy -i "$OFF" ::/EFI/BOOT/gpu-unlock.conf "$CONF"
if ! grep -Eq '^[[:space:]]*mode=diagnostic([[:space:]]|$)' "$CONF"; then
	echo "make-img: ESP config is not diagnostic" >&2
	rm -f "$CONF"
	exit 1
fi
rm -f "$CONF"
# Firmware directory must not be present.
if mdir -i "$OFF" ::/gpu-unlock >/dev/null 2>&1; then
	echo "make-img: unexpected gpu-unlock firmware directory on the ESP" >&2
	exit 1
fi

(
	cd "$BUILD"
	zip -9 -X gpu-unlock-diagnostic.img.zip gpu-unlock-diagnostic.img
)
sha256sum "$IMG" "$ZIP"
echo "image: $IMG"
echo "zip:   $ZIP"

if [[ "$BOOT" -eq 0 ]]; then
	exit 0
fi

CODE=/usr/share/OVMF/OVMF_CODE_4M.fd
VARS_SRC=/usr/share/OVMF/OVMF_VARS_4M.fd
if [[ ! -f "$CODE" || ! -f "$VARS_SRC" || ! -f "$BUILD/bootmgfw.efi" ]]; then
	echo "make-img: --boot needs OVMF and build/bootmgfw.efi" >&2
	exit 1
fi
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
cp "$IMG" "$STAGE/usb.img"
cp "$VARS_SRC" "$STAGE/OVMF_VARS.fd"
mkdir -p "$STAGE/ssd/EFI/Microsoft/Boot"
cp "$BUILD/bootmgfw.efi" "$STAGE/ssd/EFI/Microsoft/Boot/bootmgfw.efi"
truncate -s 32M "$STAGE/ssd.img"
python3 - "$STAGE/ssd.img" <<'PY'
import os, sys
path = sys.argv[1]
total = os.path.getsize(path) // 512
start = 2048
size = total - start
mbr = bytearray(512)
mbr[446 + 4] = 0xEF
mbr[446 + 8:446 + 12] = start.to_bytes(4, "little")
mbr[446 + 12:446 + 16] = size.to_bytes(4, "little")
mbr[510] = 0x55
mbr[511] = 0xAA
with open(path, "r+b") as img:
    img.write(mbr)
PY
mkfs.vfat -F 16 -n WINESP -i CAFE6101 --offset 2048 "$STAGE/ssd.img"
mmd -i "$STAGE/ssd.img@@1048576" ::/EFI
mmd -i "$STAGE/ssd.img@@1048576" ::/EFI/Microsoft
mmd -i "$STAGE/ssd.img@@1048576" ::/EFI/Microsoft/Boot
mcopy -i "$STAGE/ssd.img@@1048576" "$BUILD/bootmgfw.efi" ::/EFI/Microsoft/Boot/bootmgfw.efi

ACCEL=tcg
if [[ -w /dev/kvm ]]; then
	ACCEL=kvm
fi
# The burn image waits out its prompt and pause, then chainloads. It does not
# write the QEMU debug port, so a timeout after the log is flushed is success.
set +e
timeout 60 qemu-system-x86_64 \
	-machine q35,accel="$ACCEL" \
	-m 512 \
	-nographic -display none \
	-serial mon:stdio \
	-drive if=pflash,format=raw,readonly=on,unit=0,file="$CODE" \
	-drive if=pflash,format=raw,unit=1,file="$STAGE/OVMF_VARS.fd" \
	-device qemu-xhci,id=xhci \
	-drive if=none,id=usb,format=raw,file="$STAGE/usb.img" \
	-device usb-storage,bus=xhci.0,drive=usb,bootindex=0 \
	-device ich9-ahci,id=ahci \
	-drive if=none,id=ssd,format=raw,file="$STAGE/ssd.img" \
	-device ide-hd,bus=ahci.0,drive=ssd \
	> "$BUILD/qemu-img.log" 2>&1
set -e
mcopy -i "$STAGE/usb.img@@1048576" ::/EFI/BOOT/gpu-unlock.log "$STAGE/gpu-unlock.log"
echo "----- boot log -----"
cat "$STAGE/gpu-unlock.log"
grep -q "mode: diagnostic" "$STAGE/gpu-unlock.log"
grep -q "supported cards: 0" "$STAGE/gpu-unlock.log"
grep -q "chainload: image returned success" "$STAGE/gpu-unlock.log"
echo "burn image booted: diagnostic, zero cards, chainload ok"
