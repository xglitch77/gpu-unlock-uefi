/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_GLUE_H
#define GPU_UNLOCK_GLUE_H
#include <efi.h>
#include <efilib.h>
/* va_num is ignored. The wrapper moves SysV arguments into the UEFI ABI. */
#define UCALL(func, ...) ((EFI_STATUS)uefi_call_wrapper((func), 0, ##__VA_ARGS__))
#endif
