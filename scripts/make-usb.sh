#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Lay out EFI/BOOT/BOOTX64.EFI, gpu-unlock.conf, and firmware (if fetched).
# A path ending in .img becomes a FAT USB image. Anything else is a folder.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DEST=${1:-}
if [[ -z "$DEST" ]]; then
	echo "usage: scripts/make-usb.sh <folder-or-image.img>" >&2
	exit 1
fi
if [[ ! -f "$ROOT/build/BOOTX64.EFI" ]]; then
	echo "make-usb: build/BOOTX64.EFI is missing; run make efi" >&2
	exit 1
fi

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/EFI/BOOT" "$STAGE/gpu-unlock/610.43.03"
cp "$ROOT/build/BOOTX64.EFI" "$STAGE/EFI/BOOT/BOOTX64.EFI"
cp "$ROOT/gpu-unlock.conf" "$STAGE/gpu-unlock.conf"
cp "$ROOT/gpu-unlock.conf" "$STAGE/EFI/BOOT/gpu-unlock.conf"

FW="$ROOT/firmware/out/610.43.03"
BLOBS=(booter_load_ga102.bin v67-ga102-610.43.03.bin gsp_ga10x.bin gsp_boot_ga102.bin gsp_boot_desc_ga102.bin)
missing=0
for name in "${BLOBS[@]}"; do
	if [[ -f "$FW/$name" ]]; then
		cp "$FW/$name" "$STAGE/gpu-unlock/610.43.03/$name"
	else
		missing=1
	fi
done
if [[ "$missing" -ne 0 ]]; then
	echo "make-usb: firmware blobs are not in firmware/out/610.43.03" >&2
	echo "make-usb: diagnostic mode still boots. Unlock mode will refuse to write." >&2
	echo "make-usb: run scripts/fetch-firmware.sh when you are ready to unlock." >&2
fi
if [[ -f "$FW/NVIDIA-LICENSE" ]]; then
	cp "$FW/NVIDIA-LICENSE" "$STAGE/gpu-unlock/610.43.03/NVIDIA-LICENSE"
fi

if [[ "$DEST" != *.img ]]; then
	mkdir -p "$DEST"
	rm -rf "$DEST/EFI" "$DEST/gpu-unlock" "$DEST/gpu-unlock.conf"
	cp -a "$STAGE/." "$DEST/"
	echo "USB folder ready at $DEST"
	exit 0
fi

BYTES=$(du -sb "$STAGE" | awk '{print $1}')
MB=$(( (BYTES / 1048576) + 64 ))
if [[ "$MB" -lt 64 ]]; then
	MB=64
fi
truncate -s "${MB}M" "$DEST"
python3 - "$DEST" <<'PY'
import os, sys
path = sys.argv[1]
total = os.path.getsize(path) // 512
start = 2048
size = total - start
if size <= 0:
    raise SystemExit("image is too small")
mbr = bytearray(512)
entry = 446
mbr[entry] = 0x00
mbr[entry + 4] = 0xEF
mbr[entry + 8:entry + 12] = start.to_bytes(4, "little")
mbr[entry + 12:entry + 16] = size.to_bytes(4, "little")
mbr[510] = 0x55
mbr[511] = 0xAA
with open(path, "r+b") as img:
    img.seek(0)
    img.write(mbr)
PY
mkfs.vfat -F 32 -n GPUUNLOCK --offset 2048 "$DEST"
export MTOOLS_SKIP_CHECK=1
OFF="$DEST@@1048576"
mmd -i "$OFF" ::/EFI
mmd -i "$OFF" ::/EFI/BOOT
mmd -i "$OFF" ::/gpu-unlock
mmd -i "$OFF" ::/gpu-unlock/610.43.03
mcopy -i "$OFF" "$STAGE/EFI/BOOT/BOOTX64.EFI" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$OFF" "$STAGE/EFI/BOOT/gpu-unlock.conf" ::/EFI/BOOT/gpu-unlock.conf
mcopy -i "$OFF" "$STAGE/gpu-unlock.conf" ::/gpu-unlock.conf
if compgen -G "$STAGE/gpu-unlock/610.43.03/*" >/dev/null; then
	mcopy -i "$OFF" "$STAGE/gpu-unlock/610.43.03/"* ::/gpu-unlock/610.43.03/
fi
echo "USB image ready at $DEST"
echo "Write it with: sudo dd if=$DEST of=/dev/sdX bs=4M conv=fsync status=progress"
echo "Replace sdX with the USB stick. Confirm the device before you run dd."
