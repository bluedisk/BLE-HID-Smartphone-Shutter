idf_component_register(
    SRCS
        "main.c"        # application: serial console
        "hid.c"         # BLE HID device layer
        "esp_hid_gap.c" # BLE GAP / controller bring-up (vendor)
    INCLUDE_DIRS "."
    REQUIRES bt esp_hid nvs_flash
)
