idf_component_register(
    SRCS "app_harness.c" "app_harness_json.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES esp_http_client mbedtls log)
