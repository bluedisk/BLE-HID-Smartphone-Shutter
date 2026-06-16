/*
 * BLE HID device layer for the remote shutter.
 *
 * Owns the HID report map, the HID device handle and all BLE/GAP bring-up.
 * The application layer talks to this module through hid.h only.
 */

#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "esp_hid_common.h"
#include "esp_hidd.h"
#include "esp_hid_gap.h"

#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "store/config/ble_store_config.h"

#include "hid.h"

#define MANUFACTURER_NAME "remote-shutter"
#define SERIAL_NUMBER "0001"

#define HID_REPORT_ID_KEYBOARD 1
#define HID_REPORT_ID_CONSUMER 2
#define HID_KEYBOARD_REPORT_LEN 8
#define HID_CONSUMER_REPORT_LEN 1

/* Delay between a key press and its release, in milliseconds. */
#define HID_KEY_PRESS_MS 35

static const char *TAG = "HID";

static esp_hidd_dev_t *s_hid_dev;
static bool s_connected;

void ble_store_config_init(void);

static const uint8_t hid_report_map[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, HID_REPORT_ID_KEYBOARD,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08,
    0x81, 0x03, 0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01,
    0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x03,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07,
    0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xC0,

    0x05, 0x0C,                     // Usage Page (Consumer)
    0x09, 0x01,                     // Usage (Consumer Control)
    0xA1, 0x01,                     // Collection (Application)
    0x85, HID_REPORT_ID_CONSUMER,   // Report ID
    0x15, 0x00,                     // Logical Minimum (0)
    0x25, 0x01,                     // Logical Maximum (1)
    0x75, 0x01,                     // Report Size (1)
    0x95, 0x02,                     // Report Count (2)
    0x09, 0xE9,                     // Usage (Volume Up)
    0x09, 0xEA,                     // Usage (Volume Down)
    0x81, 0x02,                     // Input (Variable) — 비트 0=Up, 비트 1=Down
    0x75, 0x06,                     // Report Size (6) padding
    0x95, 0x01,                     // Report Count (1)
    0x81, 0x03,                     // Input (Constant)
    0xC0,                           // End Collection
};

static esp_hid_raw_report_map_t hid_report_maps[] = {
    {
        .data = hid_report_map,
        .len = sizeof(hid_report_map),
    },
};

static esp_hid_device_config_t hid_config = {
    .vendor_id = 0x16C0,
    .product_id = 0x05DF,
    .version = 0x0100,
    .device_name = HID_DEVICE_NAME,
    .manufacturer_name = MANUFACTURER_NAME,
    .serial_number = SERIAL_NUMBER,
    .report_maps = hid_report_maps,
    .report_maps_len = 1,
};

/*
 * Report sending
 */

static bool hid_ready(void)
{
    return s_hid_dev != NULL && s_connected && esp_hidd_dev_connected(s_hid_dev);
}

static esp_err_t send_input_report(size_t report_id, uint8_t *data, size_t len)
{
    if (!hid_ready()) {
        ESP_LOGW(TAG, "BLE HID is not connected");
        return ESP_ERR_INVALID_STATE;
    }
    return esp_hidd_dev_input_set(s_hid_dev, 0, report_id, data, len);
}

bool hid_is_connected(void)
{
    return hid_ready();
}

esp_err_t hid_send_key(uint8_t modifier, uint8_t keycode)
{
    uint8_t report[HID_KEYBOARD_REPORT_LEN] = {0};
    report[0] = modifier;
    report[2] = keycode;

    esp_err_t err = send_input_report(HID_REPORT_ID_KEYBOARD, report, sizeof(report));
    if (err != ESP_OK) {
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(HID_KEY_PRESS_MS));
    memset(report, 0, sizeof(report));
    return send_input_report(HID_REPORT_ID_KEYBOARD, report, sizeof(report));
}

esp_err_t hid_send_consumer(uint8_t usage)
{
    uint8_t report[HID_CONSUMER_REPORT_LEN] = { usage };

    esp_err_t err = send_input_report(HID_REPORT_ID_CONSUMER, report, sizeof(report));
    if (err != ESP_OK) {
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(HID_KEY_PRESS_MS));
    memset(report, 0, sizeof(report));
    return send_input_report(HID_REPORT_ID_CONSUMER, report, sizeof(report));
}

esp_err_t hid_set_battery_level(uint8_t level)
{
    if (s_hid_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_hidd_dev_battery_set(s_hid_dev, level);
}

int hid_clear_bonds(void)
{
    return ble_store_clear();
}

/*
 * BLE / HID bring-up
 */

/* Called by esp_hid_gap once the link is encrypted; nothing extra to do here. */
void ble_hid_task_start_up(void)
{
}

static void hidd_event_callback(void *handler_args, esp_event_base_t base, int32_t id, void *event_data)
{
    esp_hidd_event_t event = (esp_hidd_event_t)id;
    esp_hidd_event_data_t *param = (esp_hidd_event_data_t *)event_data;

    switch (event) {
    case ESP_HIDD_START_EVENT:
        ESP_LOGI(TAG, "HID started; advertising as %s", HID_DEVICE_NAME);
        ESP_ERROR_CHECK(esp_hid_ble_gap_adv_start());
        break;
    case ESP_HIDD_CONNECT_EVENT:
        s_connected = true;
        ESP_LOGI(TAG, "BLE HID connected");
        break;
    case ESP_HIDD_DISCONNECT_EVENT:
        s_connected = false;
        ESP_LOGI(TAG, "BLE HID disconnected: %s",
                 esp_hid_disconnect_reason_str(ESP_HID_TRANSPORT_BLE, param->disconnect.reason));
        ESP_ERROR_CHECK(esp_hid_ble_gap_adv_start());
        break;
    case ESP_HIDD_PROTOCOL_MODE_EVENT:
        ESP_LOGI(TAG, "protocol mode: %s",
                 esp_hid_protocol_mode_str(param->protocol_mode.protocol_mode));
        break;
    case ESP_HIDD_OUTPUT_EVENT:
        ESP_LOGI(TAG, "output report id=%u len=%u",
                 param->output.report_id, param->output.length);
        break;
    default:
        break;
    }
}

static void ble_host_task(void *param)
{
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static esp_err_t init_nvs(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    return ret;
}

esp_err_t hid_init(void)
{
    esp_err_t ret = init_nvs();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nvs init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_ERROR_CHECK(esp_hid_gap_init(HIDD_BLE_MODE));
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set(HID_DEVICE_NAME));
    ESP_ERROR_CHECK(esp_hid_ble_gap_adv_init(ESP_HID_APPEARANCE_KEYBOARD, HID_DEVICE_NAME));
    ESP_ERROR_CHECK(esp_hidd_dev_init(&hid_config, ESP_HID_TRANSPORT_BLE, hidd_event_callback, &s_hid_dev));
    ESP_ERROR_CHECK(esp_hidd_dev_battery_set(s_hid_dev, 100));

    ble_store_config_init();
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    ret = esp_nimble_enable(ble_host_task);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_nimble_enable failed: %s", esp_err_to_name(ret));
    }
    return ret;
}
