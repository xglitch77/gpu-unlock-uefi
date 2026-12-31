# SPDX-License-Identifier: GPL-2.0-only
ARCH := x86_64
BUILD := build
CC ?= gcc

HOST_CFLAGS := -std=c11 -Wall -Wextra -Werror -Icore -Itests -g -O2
EFI_INCLUDES := -Iefi/include -Icore -I/usr/include/efi -I/usr/include/efi/$(ARCH) -I/usr/include/efi/protocol
EFI_CFLAGS := -std=c11 -Wall -Wextra -Werror -ffreestanding -fno-stack-protector -fpic \
	-fshort-wchar -mno-red-zone -mno-sse -mno-mmx \
	-fno-builtin -O2 -DGPU_UNLOCK_EFI $(EFI_INCLUDES)

GNUEFI_LIBDIR := $(shell if [ -f /usr/lib/libefi.a ]; then echo /usr/lib; \
	elif [ -f /usr/lib/$(ARCH)-linux-gnu/libefi.a ]; then echo /usr/lib/$(ARCH)-linux-gnu; \
	else echo /usr/lib; fi)
GNUEFI_LDS := $(GNUEFI_LIBDIR)/elf_$(ARCH)_efi.lds
GNUEFI_CRT := $(GNUEFI_LIBDIR)/crt0-efi-$(ARCH).o
LIBGCC := $(shell $(CC) -print-libgcc-file-name)

CORE_PARSE := core/vbios_610.c core/layout_610.c core/prep_610.c core/gfw_eval.c
CORE_HOST := $(CORE_PARSE) core/format.c core/sha256.c core/ids.c core/config.c core/transaction.c

.PHONY: all test efi qemu rom-report clean

all: test efi

test: $(BUILD)/test_vbios $(BUILD)/test_layout $(BUILD)/test_prep $(BUILD)/test_gfw \
	$(BUILD)/test_support $(BUILD)/test_transaction
	$(BUILD)/test_vbios
	$(BUILD)/test_layout
	$(BUILD)/test_prep
	$(BUILD)/test_gfw
	$(BUILD)/test_support
	$(BUILD)/test_transaction
	python3 tests/test_v67_pin.py

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/test_vbios: tests/test_vbios_610.c core/vbios_610.c | $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ tests/test_vbios_610.c core/vbios_610.c

$(BUILD)/rom_report: tests/rom_report.c core/vbios_610.c | $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ tests/rom_report.c core/vbios_610.c

rom-report: $(BUILD)/rom_report

$(BUILD)/test_layout: tests/test_layout_610.c core/layout_610.c | $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ tests/test_layout_610.c core/layout_610.c

$(BUILD)/test_prep: tests/test_prep_610.c core/prep_610.c core/layout_610.c | $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ tests/test_prep_610.c core/prep_610.c core/layout_610.c

$(BUILD)/test_gfw: tests/test_gfw_eval.c core/gfw_eval.c | $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ tests/test_gfw_eval.c core/gfw_eval.c

$(BUILD)/test_support: tests/test_support.c core/format.c core/sha256.c core/ids.c core/config.c | $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ tests/test_support.c core/format.c core/sha256.c core/ids.c core/config.c

$(BUILD)/test_transaction: tests/test_transaction.c $(CORE_HOST) | $(BUILD)
	$(CC) $(HOST_CFLAGS) -o $@ tests/test_transaction.c $(CORE_HOST)

efi: $(BUILD)/BOOTX64.EFI $(BUILD)/bootmgfw.efi

EFI_SRCS := efi/main.c efi/log.c efi/hw_efi.c efi/chainload.c efi/files.c efi/minilib.c \
	core/vbios_610.c core/layout_610.c core/prep_610.c core/gfw_eval.c \
	core/format.c core/sha256.c core/ids.c core/config.c core/transaction.c

$(BUILD)/BOOTX64.EFI: $(EFI_SRCS) | $(BUILD)
	$(CC) $(EFI_CFLAGS) -c efi/main.c -o $(BUILD)/main.o
	$(CC) $(EFI_CFLAGS) -c efi/log.c -o $(BUILD)/log.o
	$(CC) $(EFI_CFLAGS) -c efi/hw_efi.c -o $(BUILD)/hw_efi.o
	$(CC) $(EFI_CFLAGS) -c efi/chainload.c -o $(BUILD)/chainload.o
	$(CC) $(EFI_CFLAGS) -c efi/files.c -o $(BUILD)/files.o
	$(CC) $(EFI_CFLAGS) -c efi/minilib.c -o $(BUILD)/minilib.o
	$(CC) $(EFI_CFLAGS) -c core/vbios_610.c -o $(BUILD)/vbios_610.o
	$(CC) $(EFI_CFLAGS) -c core/layout_610.c -o $(BUILD)/layout_610.o
	$(CC) $(EFI_CFLAGS) -c core/prep_610.c -o $(BUILD)/prep_610.o
	$(CC) $(EFI_CFLAGS) -c core/gfw_eval.c -o $(BUILD)/gfw_eval.o
	$(CC) $(EFI_CFLAGS) -c core/format.c -o $(BUILD)/format.o
	$(CC) $(EFI_CFLAGS) -c core/sha256.c -o $(BUILD)/sha256.o
	$(CC) $(EFI_CFLAGS) -c core/ids.c -o $(BUILD)/ids.o
	$(CC) $(EFI_CFLAGS) -c core/config.c -o $(BUILD)/config.o
	$(CC) $(EFI_CFLAGS) -c core/transaction.c -o $(BUILD)/transaction.o
	ld -nostdlib --no-undefined -znocombreloc -T $(GNUEFI_LDS) -shared -Bsymbolic \
		-L$(GNUEFI_LIBDIR) $(GNUEFI_CRT) \
		$(BUILD)/main.o $(BUILD)/log.o $(BUILD)/hw_efi.o $(BUILD)/chainload.o $(BUILD)/files.o $(BUILD)/minilib.o \
		$(BUILD)/vbios_610.o $(BUILD)/layout_610.o $(BUILD)/prep_610.o $(BUILD)/gfw_eval.o \
		$(BUILD)/format.o $(BUILD)/sha256.o $(BUILD)/ids.o $(BUILD)/config.o $(BUILD)/transaction.o \
		-o $(BUILD)/boot.so -lefi -lgnuefi $(LIBGCC)
	objcopy -j .text -j .sdata -j .data -j .dynamic -j .dynsym -j .rel -j .rela \
		-j .rel.* -j .rela.* -j .reloc --target=efi-app-$(ARCH) $(BUILD)/boot.so $@

$(BUILD)/bootmgfw.efi: efi/dummy_boot.c | $(BUILD)
	$(CC) $(EFI_CFLAGS) -c efi/dummy_boot.c -o $(BUILD)/dummy_boot.o
	ld -nostdlib --no-undefined -znocombreloc -T $(GNUEFI_LDS) -shared -Bsymbolic \
		-L$(GNUEFI_LIBDIR) $(GNUEFI_CRT) $(BUILD)/dummy_boot.o \
		-o $(BUILD)/dummy.so -lefi -lgnuefi $(LIBGCC)
	objcopy -j .text -j .sdata -j .data -j .dynamic -j .dynsym -j .rel -j .rela \
		-j .rel.* -j .rela.* -j .reloc --target=efi-app-$(ARCH) $(BUILD)/dummy.so $@

qemu: efi
	bash scripts/qemu-smoke.sh

clean:
	rm -rf $(BUILD)
