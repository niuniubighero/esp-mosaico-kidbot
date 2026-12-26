// SPDX-License-Identifier: Apache-2.0
#include "app_display.h"
#include "app_device.h"
#include "app_kid.h"
#include "app_wifi.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "iris_ota_support.h"
#include "iris_screen_mirror.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "ui_bundle.h"

static const char *TAG = "kidbot";

/* The composition root retains owned handles, never controller internals. */
static struct {
    esp_gsp_handle_t ui;
    app_kid_handle_t controller;
    app_device_handle_t device;
} application;

void app_main(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    ESP_ERROR_CHECK(nvs_flash_init());
    /* Recovery must remain reachable even when the UI bundle cannot be loaded. */
    iris_ota_support_start();
    /* Probe BQ27220 before display/touch/audio start sharing the I2C bus. */
    (void)app_device_init_battery();

    const esp_err_t wifi_err = app_wifi_start();
    if (wifi_err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi service unavailable (%s)", esp_err_to_name(wifi_err));
    }

    esp_gsp_config_t config;
    const esp_err_t err = ui_bundle_open(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GSP UI unavailable (0x%x); Recovery RPC remains active", err);
        return;
    }
    app_kid_config_font(&config);
    esp_gsp_esp_lcd_config_t display;
    const esp_err_t display_err = app_display_init(&display);
    if (display_err != ESP_OK) {
        ESP_LOGE(TAG, "Display unavailable (0x%x); Recovery RPC remains active", display_err);
        return;
    }
    ESP_ERROR_CHECK(iris_screen_mirror_init());
    ESP_ERROR_CHECK(esp_gsp_esp_lcd_start(&config, &display, &application.ui));
    ESP_ERROR_CHECK(iris_screen_mirror_attach(application.ui));
    ESP_ERROR_CHECK(app_kid_create(application.ui, &application.controller));
    const esp_err_t device_err = app_device_start(application.controller, &application.device);
    if (device_err != ESP_OK) {
        ESP_LOGW(TAG, "device services unavailable (%s); offline mock mode",
                 esp_err_to_name(device_err));
    }
    ESP_LOGI(TAG, "Kidbot GSP UI ready");
}
