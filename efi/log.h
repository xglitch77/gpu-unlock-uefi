/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_LOG_H
#define GPU_UNLOCK_LOG_H
void gu_log_open(void);
void gu_logf(int is_error, const char *fmt, ...);
void gu_console_enable(int on);
int gu_console_enabled(void);
/* Parser notes (core/diagnostic.h). */
void gu_efi_note(const char *fmt, ...);
void gu_efi_error(const char *fmt, ...);
#endif
