// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Explicit extraction-only session. It mounts a private staging subtree as usbout:.
int usb_output_begin(const char* title_id, uint64_t nonce);
const char* usb_output_stage(void);
int usb_output_is_exfat(void);
int usb_output_publish(void);
int usb_output_end(void);
#ifdef __cplusplus
}
#endif
