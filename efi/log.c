/* SPDX-License-Identifier: GPL-2.0-only */
#include "log.h"

#include "files.h"
#include "format.h"

#include <stdarg.h>
#include <string.h>

static EFI_FILE_HANDLE g_log;
static int g_console = 1;

void gu_console_enable(int on)
{
	g_console = on ? 1 : 0;
}

int gu_console_enabled(void)
{
	return g_console;
}

static void chomp(char *s)
{
	size_t n = strlen(s);

	while (n && (s[n - 1] == '\n' || s[n - 1] == '\r'))
		s[--n] = 0;
}

static void emit(int is_error, char *line)
{
	CHAR8 crlf[2] = { '\r', '\n' };
	UINTN n;

	chomp(line);
	if (g_log) {
		n = strlen(line);
		UCALL(g_log->Write, g_log, &n, line);
		n = 2;
		UCALL(g_log->Write, g_log, &n, crlf);
		UCALL(g_log->Flush, g_log);
	}
	if (g_console && ST && ST->ConOut) {
		if (is_error)
			AsciiPrint((CONST CHAR8 *)"! %a\n", (CONST CHAR8 *)line);
		else
			AsciiPrint((CONST CHAR8 *)"%a\n", (CONST CHAR8 *)line);
	}
}

void gu_logf(int is_error, const char *fmt, ...)
{
	char buf[480];
	va_list ap;

	va_start(ap, fmt);
	gu_vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	emit(is_error, buf);
}

void gu_efi_note(const char *fmt, ...)
{
	char buf[480];
	va_list ap;

	va_start(ap, fmt);
	gu_vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	emit(0, buf);
}

void gu_efi_error(const char *fmt, ...)
{
	char buf[480];
	va_list ap;

	va_start(ap, fmt);
	gu_vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	emit(1, buf);
}

void gu_log_open(void)
{
	EFI_FILE_HANDLE root = gu_self_root();
	EFI_FILE_HANDLE existing = NULL;
	EFI_STATUS status;
	static CHAR16 path[] = L"\\EFI\\BOOT\\gpu-unlock.log";

	if (!root)
		return;
	status = UCALL(root->Open, root, &existing, path,
		       EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
	if (!EFI_ERROR(status) && existing)
		UCALL(existing->Delete, existing);
	status = UCALL(root->Open, root, &g_log, path,
		       EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
	if (EFI_ERROR(status))
		g_log = NULL;
}
