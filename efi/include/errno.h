/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_EFI_ERRNO_H
#define GPU_UNLOCK_EFI_ERRNO_H
/* Linux errno numbers. The parsers and the transaction return -E*. */
#define ENOENT 2
#define EIO 5
#define EAGAIN 11
#define ENOMEM 12
#define EBUSY 16
#define ENODEV 19
#define EINVAL 22
#define ERANGE 34
#define EPROTO 71
#define EBADMSG 74
#define EOVERFLOW 75
#define EOPNOTSUPP 95
#define ETIMEDOUT 110
#define EALREADY 114
#endif
