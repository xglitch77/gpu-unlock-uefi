/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_FILES_H
#define GPU_UNLOCK_FILES_H
#include "glue.h"
#include <stddef.h>

int gu_files_init(EFI_HANDLE image);
EFI_HANDLE gu_image_handle(void);
EFI_HANDLE gu_self_device(void);
EFI_FILE_HANDLE gu_self_root(void);
/* Whole file from the USB volume. Caller frees *data. */
int gu_read_file(const CHAR16 *path, void **data, UINTN *size);
void gu_ascii_to_ucs2(CHAR16 *dst, size_t dst_chars, const char *src);
#endif
