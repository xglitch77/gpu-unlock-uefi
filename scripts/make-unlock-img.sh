#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Raw MBR USB image for mode=unlock. Requires firmware/out/610.43.03 from
# scripts/fetch-firmware.sh. Does not commit those NVIDIA blobs.
# Pass --boot to chainload under OVMF with no GPU. The app must hash every
# pinned file, report zero cards, and start bootmgfw.efi.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BOOT=0
if [[ "${1:-}" == "--boot" ]]; then
	BOOT=1
elif [[ -n "${1:-}" ]]; then
	echo "usage: scripts/make-unlock-img.sh [--boot]" >&2
	exit 1
fi

FW="$ROOT/firmware/out/610.43.03"
declare -A PIN=(
	[booter_load_ga102.bin]=056cbc064a888f80717726c54d7f64fcd68044d123870c95a74f37f4975dcaa4
	[v67-ga102-610.43.03.bin]=2a0aa1f86d0b6afff5214d641d87d46dc98ef06ed908ff05d0ddbad5ffb7e197
	[gsp_ga10x.bin]=572373620a37418f24dc16b5031c39338778c3257e48e8408de9a57291b24f3a
	[gsp_boot_ga102.bin]=3df651acb174fd5f5561a1996965b192f50c5d763168446ed0d4ead19d895768
	[gsp_boot_desc_ga102.bin]=cc5a3fc1f4c47f2fe107b1b68f0176d8a448e6dec84b575e5560ccef5262bf15
)
for name in "${!PIN[@]}"; do
	if [[ ! -f "$FW/$name" ]]; then
		echo "make-unlock-img: missing $FW/$name; run scripts/fetch-firmware.sh" >&2
		exit 1
	fi
	got=$(sha256sum "$FW/$name" | awk '{print $1}')
	if [[ "$got" != "${PIN[$name]}" ]]; then
		echo "make-unlock-img: $name SHA-256 $got does not match the pin" >&2
		exit 1
	fi
	echo "pin ok $name"
done

make -C "$ROOT" efi
BUILD="$ROOT/build"
IMG="$BUILD/gpu-unlock-unlock.img"
ZIP="$BUILD/gpu-unlock-unlock.img.zip"
rm -f "$IMG" "$ZIP"

# Firmware is about 85 MiB. 100 MiB is enough for one FAT32 ESP and stays
# inside the artifact size that can be handed back as a raw image.
truncate -s 100M "$IMG"
python3 - "$IMG" <<'PY'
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
mkfs.vfat -F 32 -n GPUUNLOCK -i CAFE6102 --offset 2048 "$IMG"

CONF=$(mktemp)
cat > "$CONF" <<'EOF'
# Unlock stick for the Dell 3090s. Press D in the first 3 seconds to force
# diagnostic. Esc chainloads Windows without touching the cards.
mode=unlock
pause_seconds=5
prompt_seconds=3
debug_exit=0
chainload=\EFI\Microsoft\Boot\bootmgfw.efi
EOF

export MTOOLS_SKIP_CHECK=1
OFF="$IMG@@1048576"
mmd -i "$OFF" ::/EFI
mmd -i "$OFF" ::/EFI/BOOT
mmd -i "$OFF" ::/gpu-unlock
mmd -i "$OFF" ::/gpu-unlock/610.43.03
mcopy -i "$OFF" "$BUILD/BOOTX64.EFI" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$OFF" "$CONF" ::/EFI/BOOT/gpu-unlock.conf
mcopy -i "$OFF" "$CONF" ::/gpu-unlock.conf
for name in "${!PIN[@]}"; do
	mcopy -i "$OFF" "$FW/$name" "::/gpu-unlock/610.43.03/$name"
done
if [[ -f "$FW/NVIDIA-LICENSE" ]]; then
	mcopy -i "$OFF" "$FW/NVIDIA-LICENSE" ::/gpu-unlock/610.43.03/NVIDIA-LICENSE
fi
rm -f "$CONF"

python3 - "$IMG" <<'PY'
import sys
path = sys.argv[1]
with open(path, "rb") as img:
    mbr = img.read(512)
if mbr[510:512] != b"\x55\xaa" or mbr[446 + 4] != 0xEF:
    raise SystemExit("MBR is not a single type-0xEF partition")
start = int.from_bytes(mbr[446 + 8:446 + 12], "little")
if start != 2048:
    raise SystemExit(f"ESP does not start at LBA 2048 ({start})")
for n in range(1, 4):
    if mbr[446 + 16 * n:446 + 16 * n + 16] != bytes(16):
        raise SystemExit(f"partition {n + 1} is not empty")
print("MBR ok: type 0xEF, start LBA 2048")
PY

CHECK=$(mktemp -d)
mcopy -i "$OFF" ::/EFI/BOOT/gpu-unlock.conf "$CHECK/gpu-unlock.conf"
mcopy -i "$OFF" ::/EFI/BOOT/BOOTX64.EFI "$CHECK/BOOTX64.EFI"
if ! cmp -s "$CHECK/BOOTX64.EFI" "$BUILD/BOOTX64.EFI"; then
	echo "make-unlock-img: ESP BOOTX64.EFI does not match the build" >&2
	exit 1
fi
if ! grep -Eq '^mode=unlock([[:space:]]|$)' "$CHECK/gpu-unlock.conf"; then
	echo "make-unlock-img: ESP config is not mode=unlock" >&2
	exit 1
fi
for name in "${!PIN[@]}"; do
	mcopy -i "$OFF" "::/gpu-unlock/610.43.03/$name" "$CHECK/$name"
	got=$(sha256sum "$CHECK/$name" | awk '{print $1}')
	if [[ "$got" != "${PIN[$name]}" ]]; then
		echo "make-unlock-img: ESP copy of $name failed the pin" >&2
		exit 1
	fi
done
rm -rf "$CHECK"
echo "----- ESP -----"
mdir -i "$OFF" -/

(
	cd "$BUILD"
	zip -9 -X gpu-unlock-unlock.img.zip gpu-unlock-unlock.img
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
	echo "make-unlock-img: --boot needs OVMF and build/bootmgfw.efi" >&2
	exit 1
fi
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
cp "$IMG" "$STAGE/usb.img"
cp "$VARS_SRC" "$STAGE/OVMF_VARS.fd"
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
# Hashing gsp_ga10x.bin inside the firmware takes a while. debug_exit stays 0
# on this image, so QEMU is stopped after the log has had time to flush.
set +e
timeout 240 qemu-system-x86_64 \
	-machine q35,accel="$ACCEL" \
	-m 1024 \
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
	> "$BUILD/qemu-unlock.log" 2>&1
set -e
mcopy -i "$STAGE/usb.img@@1048576" ::/EFI/BOOT/gpu-unlock.log "$STAGE/gpu-unlock.log"
echo "----- boot log -----"
cat "$STAGE/gpu-unlock.log"
grep -q "mode: unlock" "$STAGE/gpu-unlock.log"
for name in booter_load_ga102.bin v67-ga102-610.43.03.bin gsp_ga10x.bin gsp_boot_ga102.bin gsp_boot_desc_ga102.bin; do
	grep -q "firmware: $name pin ok" "$STAGE/gpu-unlock.log"
done
grep -q "supported cards: 0" "$STAGE/gpu-unlock.log"
grep -q "chainload: image returned success" "$STAGE/gpu-unlock.log"
echo "unlock image booted: firmware pins ok, zero cards, chainload ok"
