/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_IDS_H
#define GPU_UNLOCK_IDS_H

#include <stdint.h>

/* GeForce GA102/GA103/GA104/GA106 function IDs from
 * 0xSojalSec/gpu-unlock kernel/gpu_unlock/main.c (the named reference).
 * Professional GL parts are intentionally absent: they already issue BF16
 * at full rate. Audio functions are absent. */
int gu_id_supported(uint16_t device);

/* Dell subsystem vendor. Reported, never required. */
#define GU_SUBSYS_DELL 0x1028u

#endif
