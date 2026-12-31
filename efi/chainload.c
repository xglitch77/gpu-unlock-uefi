/* SPDX-License-Identifier: GPL-2.0-only */
#include "chainload.h"

#include "files.h"
#include "log.h"

#include <string.h>

static int same_path(const char *a, const char *b)
{
	if (!a || !b)
		return 0;
	return strcmp(a, b) == 0;
}

static int start_on(EFI_HANDLE fs, const char *ascii)
{
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *volume = NULL;
	EFI_FILE_HANDLE root = NULL;
	EFI_FILE_HANDLE file = NULL;
	EFI_DEVICE_PATH *path = NULL;
	EFI_HANDLE child = NULL;
	CHAR16 wide[200];
	UINTN exit_size = 0;
	CHAR16 *exit_data = NULL;
	EFI_STATUS status;

	gu_ascii_to_ucs2(wide, sizeof(wide) / sizeof(wide[0]), ascii);
	status = UCALL(BS->HandleProtocol, fs, &FileSystemProtocol, (void **)&volume);
	if (EFI_ERROR(status) || !volume)
		return -1;
	status = UCALL(volume->OpenVolume, volume, &root);
	if (EFI_ERROR(status) || !root)
		return -1;
	status = UCALL(root->Open, root, &file, wide, EFI_FILE_MODE_READ, 0);
	UCALL(root->Close, root);
	if (EFI_ERROR(status))
		return -1;
	UCALL(file->Close, file);
	path = FileDevicePath(fs, wide);
	if (!path) {
		gu_logf(1, "chainload: device path failed for %s", ascii);
		return -1;
	}
	status = UCALL(BS->LoadImage, FALSE, gu_image_handle(), path, NULL, 0, &child);
	if (EFI_ERROR(status)) {
		gu_logf(1, "chainload: LoadImage %s failed %lx", ascii, (unsigned long)status);
		return -1;
	}
	gu_logf(0, "chainload: StartImage %s", ascii);
	status = UCALL(BS->StartImage, child, &exit_size, &exit_data);
	if (exit_data)
		UCALL(BS->FreePool, exit_data);
	if (EFI_ERROR(status)) {
		gu_logf(1, "chainload: StartImage returned %lx", (unsigned long)status);
		UCALL(BS->UnloadImage, child);
		return -1;
	}
	gu_logf(0, "chainload: image returned success");
	return 0;
}

int gu_chainload(const char *configured_path)
{
	EFI_HANDLE *handles = NULL;
	UINTN count = 0, i;
	EFI_STATUS status;
	const char *paths[2];
	int npaths = 0;
	int p;
	static const char fallback[] = "\\EFI\\Microsoft\\Boot\\bootmgfw.efi";

	paths[npaths++] = (configured_path && configured_path[0]) ? configured_path : fallback;
	if (!same_path(paths[0], fallback))
		paths[npaths++] = fallback;
	status = UCALL(BS->LocateHandleBuffer, ByProtocol, &FileSystemProtocol,
		       NULL, &count, &handles);
	if (EFI_ERROR(status)) {
		gu_logf(1, "chainload: no filesystems (%lx)", (unsigned long)status);
		return -1;
	}
	for (p = 0; p < npaths; p++) {
		for (i = 0; i < count; i++) {
			if (handles[i] == gu_self_device())
				continue;
			gu_logf(0, "chainload: candidate %u path %s", (unsigned)i, paths[p]);
			if (!start_on(handles[i], paths[p])) {
				UCALL(BS->FreePool, handles);
				return 0;
			}
		}
	}
	UCALL(BS->FreePool, handles);
	gu_logf(1, "chainload: bootmgfw.efi was not started on any non-USB volume");
	return -1;
}
