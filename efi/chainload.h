/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_CHAINLOAD_H
#define GPU_UNLOCK_CHAINLOAD_H
/* 0 if StartImage returned success. Does not call ResetSystem. */
int gu_chainload(const char *configured_path);
#endif
