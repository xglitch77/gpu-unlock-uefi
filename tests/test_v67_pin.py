#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The generated V67 image matches the pinned manifest, with no NVIDIA download."""
import hashlib
import importlib.util
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("generate_v67", ROOT / "firmware" / "generate_v67.py")
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
manifest = json.loads((ROOT / "firmware" / "artifacts-610.43.03.json").read_text())
pins = (ROOT / "core" / "pins.h").read_text()
payload = manifest["generated_payload"]


def main() -> None:
    image = mod.build_payload()
    digest = hashlib.sha256(image).hexdigest()
    assert len(image) == payload["size"] == 64000
    assert digest == payload["sha256"]
    # The single privileged write is FEAT_OVR_PLM <- 0xffffffff.
    assert image[0xF948:0xF94C] == (0xFFFFFFFF).to_bytes(4, "little")
    assert image[0xF960:0xF964] == (0x00823804).to_bytes(4, "little")
    assert payload["sha256"] in pins
    for name, digest_pin in manifest["derived_assets"].items():
        assert digest_pin in pins, name
    assert manifest["source_artifacts"][2]["firmware"][0]["sha256"] in pins
    print("v67 pin checks passed")


if __name__ == "__main__":
    main()
