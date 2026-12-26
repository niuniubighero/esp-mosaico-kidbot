idf_component_register(
    SRCS "app_device.c"
    INCLUDE_DIRS "include"
    REQUIRES app_kid
    PRIV_REQUIRES app_wifi app_harness app_audio esp_iris esp-mosaico-bsp espressif__button
        nvs_flash freertos esp_timer heap lwip log
)
