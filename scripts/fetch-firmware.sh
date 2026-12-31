#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Download the pinned NVIDIA inputs and write the five USB firmware files.
# The blobs are NVIDIA's. This script does not commit them.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CACHE=${1:-"$HOME/.cache/gpu-unlock/inputs"}
OUT=${2:-"$ROOT/firmware/out/610.43.03"}

python3 "$ROOT/firmware/fetch_artifacts.py" "$CACHE"
SRC=$(find "$CACHE" -name 'NVIDIA-kernel-module-source-610.43.03.tar.xz' -print -quit)
PKG=$(find "$CACHE" -name 'nvidia-utils-610.43.03-1-x86_64_v3.pkg.tar.zst' -print -quit)
if [[ -z "$SRC" || -z "$PKG" ]]; then
	echo "fetch-firmware: pinned inputs were not cached" >&2
	exit 1
fi
WORKDIR=$(mktemp -d)
trap 'rm -rf "$WORKDIR"' EXIT
tar -C "$WORKDIR" -xf "$SRC"
GENERATED=$(find "$WORKDIR" -type d -path '*/src/nvidia/generated' -print -quit)
if [[ -z "$GENERATED" ]]; then
	echo "fetch-firmware: src/nvidia/generated not in the source archive" >&2
	exit 1
fi
SRCROOT=$(dirname "$(dirname "$(dirname "$GENERATED")")")
python3 "$ROOT/firmware/extract_boot_assets.py" "$SRCROOT" "$OUT"
python3 "$ROOT/firmware/generate_v67.py" "$PKG" "$OUT"
echo "firmware ready in $OUT"
echo "copy that directory to \\gpu-unlock\\610.43.03\\ on the USB stick"
