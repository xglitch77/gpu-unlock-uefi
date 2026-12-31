#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# No GPU. The app must report zero supported cards and chainload a dummy
# bootmgfw.efi. isa-debug-exit turns a successful chainload into process status 33.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$ROOT/build"
CODE=/usr/share/OVMF/OVMF_CODE_4M.fd
VARS_SRC=/usr/share/OVMF/OVMF_VARS_4M.fd
if [[ ! -f "$BUILD/BOOTX64.EFI" || ! -f "$BUILD/bootmgfw.efi" ]]; then
	echo "qemu-smoke: EFI binaries missing; run make efi" >&2
	exit 1
fi
if [[ ! -f "$CODE" || ! -f "$VARS_SRC" ]]; then
	echo "qemu-smoke: OVMF images not found under /usr/share/OVMF" >&2
	exit 1
fi

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE/usb/EFI/BOOT" "$STAGE/ssd/EFI/Microsoft/Boot"
cp "$BUILD/BOOTX64.EFI" "$STAGE/usb/EFI/BOOT/BOOTX64.EFI"
cat > "$STAGE/usb/EFI/BOOT/gpu-unlock.conf" <<'EOF'
mode=diagnostic
prompt_seconds=0
pause_seconds=0
debug_exit=1
chainload=\EFI\Microsoft\Boot\bootmgfw.efi
EOF
cp "$STAGE/usb/EFI/BOOT/gpu-unlock.conf" "$STAGE/usb/gpu-unlock.conf"
cp "$BUILD/bootmgfw.efi" "$STAGE/ssd/EFI/Microsoft/Boot/bootmgfw.efi"

make_disk() {
	local img=$1
	local src=$2
	local label=$3
	truncate -s 64M "$img"
	python3 - "$img" <<'PY'
import os, sys
path = sys.argv[1]
total = os.path.getsize(path) // 512
start = 2048
size = total - start
mbr = bytearray(512)
entry = 446
mbr[entry + 4] = 0xEF
mbr[entry + 8:entry + 12] = start.to_bytes(4, "little")
mbr[entry + 12:entry + 16] = size.to_bytes(4, "little")
mbr[510] = 0x55
mbr[511] = 0xAA
with open(path, "r+b") as img:
    img.write(mbr)
PY
	mkfs.vfat -F 32 -n "$label" --offset 2048 "$img"
	export MTOOLS_SKIP_CHECK=1
	local off="$img@@1048576"
	# Mirror the staged tree, including empty parents.
	(
		cd "$src"
		find . -type d ! -path . | while read -r dir; do
			mmd -i "$off" "::/${dir#./}" || true
		done
		find . -type f | while read -r file; do
			mcopy -i "$off" "$file" "::/${file#./}"
		done
	)
}

make_disk "$BUILD/usb-smoke.img" "$STAGE/usb" GPUUNLOCK
make_disk "$BUILD/ssd-smoke.img" "$STAGE/ssd" WINESP
cp "$VARS_SRC" "$BUILD/OVMF_VARS.fd"

ACCEL=tcg
if [[ -w /dev/kvm ]]; then
	ACCEL=kvm
fi

set +e
timeout 120 qemu-system-x86_64 \
	-machine q35,accel="$ACCEL" \
	-m 512 \
	-nographic -display none \
	-serial mon:stdio \
	-drive if=pflash,format=raw,readonly=on,unit=0,file="$CODE" \
	-drive if=pflash,format=raw,unit=1,file="$BUILD/OVMF_VARS.fd" \
	-device qemu-xhci,id=xhci \
	-drive if=none,id=usb,format=raw,file="$BUILD/usb-smoke.img" \
	-device usb-storage,bus=xhci.0,drive=usb,bootindex=0 \
	-device ich9-ahci,id=ahci \
	-drive if=none,id=ssd,format=raw,file="$BUILD/ssd-smoke.img" \
	-device ide-hd,bus=ahci.0,drive=ssd \
	-device isa-debug-exit,iobase=0xf4,iosize=1 \
	> "$BUILD/qemu.log" 2>&1
rc=$?
set -e

export MTOOLS_SKIP_CHECK=1
mcopy -i "$BUILD/usb-smoke.img@@1048576" ::/EFI/BOOT/gpu-unlock.log "$BUILD/gpu-unlock-smoke.log" || true

echo "qemu exit $rc"
if [[ -f "$BUILD/gpu-unlock-smoke.log" ]]; then
	echo "----- usb log -----"
	cat "$BUILD/gpu-unlock-smoke.log"
fi
if [[ "$rc" -ne 33 ]]; then
	echo "qemu-smoke: expected exit 33 (debug port 0x10), got $rc" >&2
	echo "----- qemu log tail -----" >&2
	tail -n 80 "$BUILD/qemu.log" >&2
	exit 1
fi
if ! grep -q "supported cards: 0" "$BUILD/gpu-unlock-smoke.log"; then
	echo "qemu-smoke: log did not report zero supported cards" >&2
	exit 1
fi
if ! grep -q "chainload: image returned success" "$BUILD/gpu-unlock-smoke.log"; then
	echo "qemu-smoke: log did not record a successful chainload" >&2
	exit 1
fi
echo "qemu smoke passed"
