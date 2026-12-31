/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GPU_UNLOCK_CONFIG_H
#define GPU_UNLOCK_CONFIG_H

/* usb gpu-unlock.conf. mode_unlock is 0 for diagnostic (the safe default). */
struct gu_config {
	int mode_unlock;
	int pause_seconds;
	int prompt_seconds;
	int debug_exit;
	char chainload[160];
	char devices[160];
};

void gu_config_defaults(struct gu_config *cfg);

/* Parse key=value text. Unknown keys are ignored. Returns 0, or -1 if a
 * known key has a value this build will not accept. */
int gu_config_parse(struct gu_config *cfg, const char *text);

/* devices is empty (every supported card) or a comma-separated list of
 * bus:dev.fn / seg:bus:dev.fn. */
int gu_device_allowed(const char *devices, unsigned segment, unsigned bus,
		      unsigned dev, unsigned fn);

#endif
