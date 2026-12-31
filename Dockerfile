# SPDX-License-Identifier: GPL-2.0-only
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        gcc make gnu-efi python3 qemu-system-x86 ovmf mtools dosfstools zstd ca-certificates \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
RUN make test efi
