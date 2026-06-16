/*
 * BLE HID device layer for the remote shutter.
 *
 * Wraps HID report-map setup, device bring-up and input-report sending so the
 * application layer only deals with high-level actions (send a key, set the
 * battery level, ...).
 */

#ifndef _HID_H_
#define _HID_H_

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HID_DEVICE_NAME "Shutter"

/* Keyboard modifier bits (HID usage table). */
#define HID_MOD_LEFT_SHIFT 0x02

/* Consumer-control usage bits as laid out in the report map. */
#define HID_CONSUMER_VOLUME_UP   0x01   // bit 0
#define HID_CONSUMER_VOLUME_DOWN 0x02   // bit 1

/* Initialise NVS, the BLE/GAP stack and the HID device, then start advertising. */
esp_err_t hid_init(void);

/* True once a host is connected and the HID device is ready to receive reports. */
bool hid_is_connected(void);

/* Send a single keyboard key press followed by a release. */
esp_err_t hid_send_key(uint8_t modifier, uint8_t keycode);

/* Send a single consumer-control press followed by a release. */
esp_err_t hid_send_consumer(uint8_t usage);

/* Report the battery level (0-100) to the connected host. */
esp_err_t hid_set_battery_level(uint8_t level);

/* Clear all stored BLE bonds. Caller is responsible for rebooting afterwards. */
int hid_clear_bonds(void);

#ifdef __cplusplus
}
#endif

#endif /* _HID_H_ */
