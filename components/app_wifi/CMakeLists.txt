idf_component_register(
    SRCS "app_wifi.c"
    INCLUDE_DIRS "include"
    REQUIRES app_config esp_wifi esp_netif esp_event nvs_flash esp_timer freertos lwip mbedtls
)
