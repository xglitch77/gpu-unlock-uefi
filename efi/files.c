/* SPDX-License-Identifier: GPL-2.0-only */
#include "files.h"

#include <stdint.h>
#include <stdlib.h>

static EFI_HANDLE g_image;
static EFI_HANDLE g_device;
static EFI_FILE_HANDLE g_root;

int gu_files_init(EFI_HANDLE image)
{
	EFI_LOADED_IMAGE *loaded = NULL;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
	EFI_STATUS status;

	g_image = image;
	status = UCALL(BS->HandleProtocol, image, &LoadedImageProtocol, (void **)&loaded);
	if (EFI_ERROR(status) || !loaded)
		return -1;
	g_device = loaded->DeviceHandle;
	status = UCALL(BS->HandleProtocol, g_device, &FileSystemProtocol, (void **)&fs);
	if (EFI_ERROR(status) || !fs)
		return -1;
	status = UCALL(fs->OpenVolume, fs, &g_root);
	if (EFI_ERROR(status) || !g_root)
		return -1;
	return 0;
}

EFI_HANDLE gu_image_handle(void)
{
	return g_image;
}

EFI_HANDLE gu_self_device(void)
{
	return g_device;
}

EFI_FILE_HANDLE gu_self_root(void)
{
	return g_root;
}

void gu_ascii_to_ucs2(CHAR16 *dst, size_t dst_chars, const char *src)
{
	size_t i = 0;

	if (!dst_chars)
		return;
	if (!src)
		src = "";
	while (src[i] && i + 1 < dst_chars) {
		dst[i] = (CHAR16)(uint8_t)src[i];
		i++;
	}
	dst[i] = 0;
}

int gu_read_file(const CHAR16 *path, void **data, UINTN *size)
{
	EFI_FILE_HANDLE file = NULL;
	EFI_FILE_INFO *info = NULL;
	UINTN info_size = 0;
	UINTN file_size, got;
	void *buf = NULL;
	EFI_STATUS status;

	*data = NULL;
	*size = 0;
	if (!g_root)
		return -1;
	status = UCALL(g_root->Open, g_root, &file, (CHAR16 *)path, EFI_FILE_MODE_READ, 0);
	if (EFI_ERROR(status))
		return -1;
	status = UCALL(file->GetInfo, file, &GenericFileInfo, &info_size, NULL);
	if (status != EFI_BUFFER_TOO_SMALL || info_size < sizeof(EFI_FILE_INFO) ||
	    info_size > 1024 * 1024) {
		UCALL(file->Close, file);
		return -1;
	}
	info = malloc(info_size);
	if (!info) {
		UCALL(file->Close, file);
		return -1;
	}
	status = UCALL(file->GetInfo, file, &GenericFileInfo, &info_size, info);
	if (EFI_ERROR(status)) {
		free(info);
		UCALL(file->Close, file);
		return -1;
	}
	file_size = (UINTN)info->FileSize;
	free(info);
	if (!file_size || file_size > 128u * 1024u * 1024u) {
		UCALL(file->Close, file);
		return -1;
	}
	buf = malloc(file_size);
	if (!buf) {
		UCALL(file->Close, file);
		return -1;
	}
	got = 0;
	while (got < file_size) {
		UINTN chunk = file_size - got;

		status = UCALL(file->Read, file, &chunk, (UINT8 *)buf + got);
		if (EFI_ERROR(status) || !chunk) {
			free(buf);
			UCALL(file->Close, file);
			return -1;
		}
		got += chunk;
	}
	UCALL(file->Close, file);
	*data = buf;
	*size = file_size;
	return 0;
}
