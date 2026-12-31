/* SPDX-License-Identifier: GPL-2.0-only */
/* Stand-in for \EFI\Microsoft\Boot\bootmgfw.efi in the QEMU smoke test. */
#include "glue.h"

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *systab)
{
	(void)image;
	(void)systab;
	return EFI_SUCCESS;
}
