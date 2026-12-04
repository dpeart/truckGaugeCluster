# Standard shared sources
set(srcs
    "main.cpp"
    "ota_handler.c"

    # Shared application logic
    # "src/GaugePacket.c"
    "src/espnow_receiver.cpp"
    "src/lvgl_lock.c"
    "src/gauge_select.c"
    "src/wifi_ota.c"
    "src/common_ui.cpp"

    # Shared drivers
    "EXIO/TCA9554PWR.c"
    "Audio_Driver/PCM5101.c"
    "LCD_Driver/esp_lcd_st77916/esp_lcd_st77916.c"
    "LCD_Driver/ST77916.c"
    "Touch_Driver/esp_lcd_touch/esp_lcd_touch.c"
    "Touch_Driver/CST816.c"
    "LVGL_Driver/LVGL_Driver.c"
    # "LVGL_UI/LVGL_Example.c"  # Waveshare demo UI; unused, and needs Wireless.h
    # "LVGL_UI/LVGL_Music.c"
    # "SD_Card/SD_MMC.c"
    "I2C_Driver/I2C_Driver.c"
    "PCF85063/PCF85063.c"
    "QMI8658/QMI8658.c"
    "BAT_Driver/BAT_Driver.c"
    "PWR_Key/PWR_Key.c"
    # "Wireless/Wireless.c"  # BLE/Wi-Fi scan demo; Bluetooth is disabled
)

# Base include directories
set(include_dirs
    "Audio_Driver"
    # "MIC_Driver"
    "LCD_Driver/esp_lcd_st77916"
    "LCD_Driver"
    "Touch_Driver/esp_lcd_touch"
    "Touch_Driver"
    "LVGL_Driver"
    "LVGL_UI"
    "EXIO"
    "SD_Card"
    "I2C_Driver"
    "PCF85063"
    "QMI8658"
    "BAT_Driver"
    "PWR_Key"
    "src"
    "."
)

# Register component target
idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS ${include_dirs}
    REQUIRES
        gauge_core gauge_variant1 gauge_variant2 gauge_variant3 gauge_variant4 gauge_variant5
        vehicle_protocol mdns esp_http_server wifi_provisioning app_update nvs_flash esp_wifi esp_event esp_netif driver esp_adc fatfs spi_flash
)
