/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_SHA256_H
#define GPU_UNLOCK_SHA256_H

#include <stddef.h>
#include <stdint.h>

struct gu_sha256 {
	uint32_t state[8];
	uint64_t bits;
	uint8_t buf[64];
	uint32_t n;
};

void gu_sha256_init(struct gu_sha256 *s);
void gu_sha256_update(struct gu_sha256 *s, const void *data, size_t len);
void gu_sha256_final(struct gu_sha256 *s, uint8_t out[32]);
void gu_sha256(const void *data, size_t len, uint8_t out[32]);
/* Lower-case hex, 64 chars plus NUL. */
void gu_sha256_hex(const void *data, size_t len, char out[65]);

#endif
