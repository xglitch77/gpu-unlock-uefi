/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_PINS_H
#define GPU_UNLOCK_PINS_H

/* SHA-256 pins from firmware/artifacts-610.43.03.json. The EFI loader
 * refuses a file that does not match. NVIDIA bytes are not in this tree. */

#define GU_PIN_GSP \
	"572373620a37418f24dc16b5031c39338778c3257e48e8408de9a57291b24f3a"
#define GU_PIN_V67 \
	"2a0aa1f86d0b6afff5214d641d87d46dc98ef06ed908ff05d0ddbad5ffb7e197"
#define GU_PIN_BOOTER \
	"056cbc064a888f80717726c54d7f64fcd68044d123870c95a74f37f4975dcaa4"
#define GU_PIN_GSP_BOOT \
	"3df651acb174fd5f5561a1996965b192f50c5d763168446ed0d4ead19d895768"
#define GU_PIN_GSP_BOOT_DESC \
	"cc5a3fc1f4c47f2fe107b1b68f0176d8a448e6dec84b575e5560ccef5262bf15"

#define GU_V67_SIZE_PIN 64000u

#endif
