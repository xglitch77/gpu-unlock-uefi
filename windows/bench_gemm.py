#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Dense GEMM rates for the Ampere FP16/BF16 issue-rate unlock.

Run this twice on the same Windows install and the same power limit:

  1. Boot Windows from the internal disk, with the USB stick removed, so POST
     leaves the cards stock.
  2. Boot the USB stick in diagnostic mode, read the log, then boot it again
     with mode=unlock and let it chainload this same Windows install.

FP32 (IEEE, TF32 off) is the control and should stay about the same.
FP16, BF16, and TF32 dense GEMMs should rise if SS0/SS1 survived into Windows.
Upstream reports on 10de:2204 are roughly +25% to +67% on BF16, and they move
a lot with the power limit. Compare your own before and after. Do not expect
one magic number, and do not expect Dell OEM silicon to match a Founders run
until you have measured it.

Requires a CUDA build of PyTorch that matches the installed NVIDIA driver.
"""

import argparse
import statistics
import sys


def tflops(n, seconds):
    return (2.0 * n * n * n) / seconds / 1e12


def bench(n, dtype, tf32, repeats, warmup):
    import torch

    torch.backends.cuda.matmul.allow_tf32 = tf32
    torch.backends.cudnn.allow_tf32 = tf32
    if hasattr(torch, "set_float32_matmul_precision"):
        torch.set_float32_matmul_precision("high" if tf32 else "highest")
    device = torch.device("cuda")
    a = torch.randn(n, n, device=device, dtype=dtype)
    b = torch.randn(n, n, device=device, dtype=dtype)
    for _ in range(warmup):
        torch.mm(a, b)
    torch.cuda.synchronize()
    samples = []
    for _ in range(repeats):
        start = torch.cuda.Event(enable_timing=True)
        end = torch.cuda.Event(enable_timing=True)
        start.record()
        torch.mm(a, b)
        end.record()
        torch.cuda.synchronize()
        samples.append(tflops(n, end.elapsed_time() / 1000.0))
    return statistics.median(samples), min(samples), max(samples)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--n", type=int, default=8192)
    parser.add_argument("--repeats", type=int, default=5)
    parser.add_argument("--warmup", type=int, default=3)
    args = parser.parse_args()
    try:
        import torch
    except ImportError:
        print("PyTorch is not installed. Use a CUDA wheel, for example:")
        print("  pip install torch --index-url https://download.pytorch.org/whl/cu124")
        return 1
    if not torch.cuda.is_available():
        print("torch.cuda.is_available() is false. Install a CUDA PyTorch build")
        print("and an NVIDIA driver that sees the 3090s.")
        return 1
    print(f"torch {torch.__version__} cuda {torch.version.cuda}")
    for index in range(torch.cuda.device_count()):
        props = torch.cuda.get_device_properties(index)
        print(f"cuda:{index} {props.name} {props.total_memory / (1024 ** 3):.1f} GiB")
        torch.cuda.set_device(index)
        rows = [
            ("fp32", torch.float32, False),
            ("tf32", torch.float32, True),
            ("fp16", torch.float16, False),
            ("bf16", torch.bfloat16, False),
        ]
        for name, dtype, tf32 in rows:
            median, low, high = bench(args.n, dtype, tf32, args.repeats, args.warmup)
            print(f"  {name:5} n={args.n} median {median:7.2f} TFLOPS  range {low:.2f}..{high:.2f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
