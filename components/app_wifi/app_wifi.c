// SPDX-License-Identifier: Apache-2.0
#include "app_wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_config.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "nvs_flash.h"

#define APP_WIFI_NAMESPACE "xiaotuanzi_net"
#define APP_WIFI_KEY_SSID "ssid"
#define APP_WIFI_KEY_PASSWORD "password"
#define APP_WIFI_MAX_RETRIES 8
#define APP_WIFI_RETRY_DELAY_US (1500ULL * 1000ULL)

static const char *TAG = "app_wifi";

static bool s_started;
static bool s_has_credentials;
static char s_ssid[APP_WIFI_SSID_MAX];
static char s_password[APP_WIFI_PASSWORD_MAX];
static app_wifi_state_t s_state = APP_WIFI_STATE_STOPPED;
static char s_ip[16];
static int s_retry_count;
static esp_netif_t *s_netif;
static esp_timer_handle_t s_retry_timer;
static SemaphoreHandle_t s_lock;

static void lock(void)
{
    if (s_lock != NULL) {
        (void)xSemaphoreTake(s_lock, portMAX_DELAY);
    }
}

static void unlock(void)
{
    if (s_lock != NULL) {
        (void)xSemaphoreGive(s_lock);
    }
}

static bool credentials_are_set(void)
{
    lock();
    const bool result = s_has_credentials;
    unlock();
    return result;
}

static void set_state(app_wifi_state_t state, const char *ip)
{
    lock();
    s_state = state;
    if (ip != NULL) {
        snprintf(s_ip, sizeof(s_ip), "%s", ip);
    } else if (state != APP_WIFI_STATE_CONNECTED) {
        s_ip[0] = '\0';
    }
    unlock();
}

static void retry_callback(void *arg)
{
    (void)arg;
    if (credentials_are_set()) {
        (void)esp_wifi_connect();
    }
}

static void schedule_retry(void)
{
    lock();
    const int attempts = s_retry_count;
    const bool has_creds = s_has_credentials;
    if (has_creds && attempts < APP_WIFI_MAX_RETRIES) {
        s_retry_count++;
        const int next = s_retry_count;
        unlock();
        if (s_retry_timer != NULL) {
            esp_err_t err = esp_timer_start_once(s_retry_timer, APP_WIFI_RETRY_DELAY_US);
            if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "Wi-Fi retry timer failed (%s)", esp_err_to_name(err));
            }
        }
        ESP_LOGI(TAG, "Wi-Fi retry %d/%d scheduled", next, APP_WIFI_MAX_RETRIES);
        return;
    }
    unlock();
    set_state(has_creds ? APP_WIFI_STATE_FAILED : APP_WIFI_STATE_DISCONNECTED, NULL);
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (credentials_are_set()) {
            set_state(APP_WIFI_STATE_CONNECTING, NULL);
            (void)esp_wifi_connect();
        } else {
            set_state(APP_WIFI_STATE_DISCONNECTED, NULL);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        set_state(credentials_are_set() ? APP_WIFI_STATE_CONNECTING : APP_WIFI_STATE_DISCONNECTED, NULL);
        schedule_retry();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&event->ip_info.ip));
        lock();
        s_retry_count = 0;
        unlock();
        if (s_retry_timer != NULL) {
            (void)esp_timer_stop(s_retry_timer);
        }
        set_state(APP_WIFI_STATE_CONNECTED, ip);
        ESP_LOGI(TAG, "Wi-Fi connected, IP %s", ip);
    }
}

static bool read_own_credentials(char *ssid, size_t ssid_cap, char *password, size_t password_cap)
{
    nvs_handle_t handle;
    if (nvs_open(APP_WIFI_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    size_t ssid_len = ssid_cap;
    size_t password_len = password_cap;
    esp_err_t err = nvs_get_str(handle, APP_WIFI_KEY_SSID, ssid, &ssid_len);
    if (err == ESP_OK) {
        err = nvs_get_str(handle, APP_WIFI_KEY_PASSWORD, password, &password_len);
    }
    nvs_close(handle);
    if (err != ESP_OK || ssid_len == 0 || ssid_len > 32) {
        memset(ssid, 0, ssid_cap);
        memset(password, 0, password_cap);
        return false;
    }
    return true;
}

static bool load_bootstrap_credentials(char *ssid, size_t ssid_cap, char *password, size_t password_cap)
{
    app_config_wifi_t shared;
    const esp_err_t err = app_config_load_wifi(&shared);
    if (err != ESP_OK) {
        memset(&shared, 0, sizeof(shared));
        return false;
    }
    snprintf(ssid, ssid_cap, "%s", shared.ssid);
    snprintf(password, password_cap, "%s", shared.password);
    mbedtls_platform_zeroize(&shared, sizeof(shared));
    return ssid[0] != '\0';
}

static esp_err_t save_own_credentials(const char *ssid, const char *password)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(APP_WIFI_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(handle, APP_WIFI_KEY_SSID, ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(handle, APP_WIFI_KEY_PASSWORD, password);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t app_wifi_start(void)
{
    if (s_started) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    s_netif = esp_netif_create_default_wifi_sta();
    if (s_netif == NULL) {
        return ESP_ERR_NO_MEM;
    }

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_config);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL);
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL);
    }
    if (err != ESP_OK) {
        return err;
    }

    const esp_timer_create_args_t timer_args = {
        .callback = retry_callback,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "app_wifi_retry",
        .skip_unhandled_events = true,
    };
    err = esp_timer_create(&timer_args, &s_retry_timer);
    if (err != ESP_OK) {
        return err;
    }

    char ssid[APP_WIFI_SSID_MAX] = {0};
    char password[APP_WIFI_PASSWORD_MAX] = {0};
    bool loaded = read_own_credentials(ssid, sizeof(ssid), password, sizeof(password));
    const bool source_is_app_owned = loaded;
    if (!loaded) {
        loaded = load_bootstrap_credentials(ssid, sizeof(ssid), password, sizeof(password));
    }
    if (loaded) {
        lock();
        snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
        snprintf(s_password, sizeof(s_password), "%s", password);
        s_has_credentials = true;
        unlock();

        wifi_config_t wifi_config = {0};
        snprintf((char *)wifi_config.sta.ssid, sizeof(wifi_config.sta.ssid), "%s", ssid);
        snprintf((char *)wifi_config.sta.password, sizeof(wifi_config.sta.password), "%s", password);
        wifi_config.sta.threshold.authmode = password[0] != '\0' ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
        wifi_config.sta.pmf_cfg.capable = true;
        wifi_config.sta.pmf_cfg.required = false;
        err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    } else {
        err = ESP_OK;
    }
    mbedtls_platform_zeroize(password, sizeof(password));
    memset(ssid, 0, sizeof(ssid));
    if (err != ESP_OK) {
        return err;
    }

    set_state(loaded ? APP_WIFI_STATE_CONNECTING : APP_WIFI_STATE_DISCONNECTED, NULL);
    err = esp_wifi_start();
    if (err != ESP_OK) {
        return err;
    }
    s_started = true;
    ESP_LOGI(TAG, "Station started (%s credentials)",
             loaded ? (source_is_app_owned ? "app-owned" : "Vibe bootstrap") : "no");
    return ESP_OK;
}

esp_err_t app_wifi_connect(const char *ssid, const char *password, bool save)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (ssid == NULL || password == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t ssid_len = strlen(ssid);
    const size_t password_len = strlen(password);
    if (ssid_len == 0 || ssid_len > 32 || password_len > 64) {
        return ESP_ERR_INVALID_ARG;
    }
    if (save) {
        const esp_err_t save_err = save_own_credentials(ssid, password);
        if (save_err != ESP_OK) {
            return save_err;
        }
    }

    lock();
    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
    snprintf(s_password, sizeof(s_password), "%s", password);
    s_has_credentials = true;
    s_retry_count = 0;
    unlock();

    if (s_retry_timer != NULL) {
        (void)esp_timer_stop(s_retry_timer);
    }
    set_state(APP_WIFI_STATE_CONNECTING, NULL);
    wifi_config_t wifi_config = {0};
    snprintf((char *)wifi_config.sta.ssid, sizeof(wifi_config.sta.ssid), "%s", ssid);
    snprintf((char *)wifi_config.sta.password, sizeof(wifi_config.sta.password), "%s", password);
    wifi_config.sta.threshold.authmode = password[0] != '\0' ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;
    (void)esp_wifi_disconnect();
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    mbedtls_platform_zeroize(&wifi_config.sta.password, sizeof(wifi_config.sta.password));
    if (err != ESP_OK) {
        return err;
    }
    err = esp_wifi_connect();
    if (err != ESP_OK) {
        set_state(APP_WIFI_STATE_FAILED, NULL);
    }
    return err;
}

void app_wifi_disconnect(void)
{
    if (!s_started) {
        return;
    }
    if (s_retry_timer != NULL) {
        (void)esp_timer_stop(s_retry_timer);
    }
    lock();
    s_has_credentials = false;
    s_retry_count = 0;
    unlock();
    (void)esp_wifi_disconnect();
    set_state(APP_WIFI_STATE_DISCONNECTED, NULL);
}

esp_err_t app_wifi_forget(void)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_retry_timer != NULL) {
        (void)esp_timer_stop(s_retry_timer);
    }
    (void)esp_wifi_disconnect();
    nvs_handle_t handle;
    esp_err_t err = nvs_open(APP_WIFI_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_erase_all(handle);
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    lock();
    s_has_credentials = false;
    s_retry_count = 0;
    memset(s_ssid, 0, sizeof(s_ssid));
    mbedtls_platform_zeroize(s_password, sizeof(s_password));
    unlock();
    set_state(APP_WIFI_STATE_DISCONNECTED, NULL);
    return err;
}

esp_err_t app_wifi_get_state(app_wifi_state_t *out_state, char *out_ip, size_t ip_cap)
{
    if (out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (out_ip != NULL && ip_cap == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_started) {
        *out_state = APP_WIFI_STATE_STOPPED;
        if (out_ip != NULL) {
            out_ip[0] = '\0';
        }
        return ESP_OK;
    }
    lock();
    *out_state = s_state;
    if (out_ip != NULL) {
        snprintf(out_ip, ip_cap, "%s", s_ip);
    }
    unlock();
    return ESP_OK;
}

esp_err_t app_wifi_get_ssid(char *out_ssid, size_t ssid_cap)
{
    if (out_ssid == NULL || ssid_cap == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_started) {
        out_ssid[0] = '\0';
        return ESP_OK;
    }
    lock();
    if (s_has_credentials) {
        snprintf(out_ssid, ssid_cap, "%s", s_ssid);
    } else {
        out_ssid[0] = '\0';
    }
    unlock();
    return ESP_OK;
}

esp_err_t app_wifi_wait_connected(uint32_t timeout_ms, char *out_ip, size_t ip_cap)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint32_t start = (uint32_t)(esp_timer_get_time() / 1000LL);
    for (;;) {
        app_wifi_state_t state;
        char ip[16] = {0};
        (void)app_wifi_get_state(&state, ip, sizeof(ip));
        if (state == APP_WIFI_STATE_CONNECTED) {
            if (out_ip != NULL) {
                if (ip_cap == 0) {
                    return ESP_ERR_INVALID_ARG;
                }
                snprintf(out_ip, ip_cap, "%s", ip);
            }
            return ESP_OK;
        }
        if (state == APP_WIFI_STATE_FAILED || state == APP_WIFI_STATE_DISCONNECTED) {
            return ESP_FAIL;
        }
        const uint32_t elapsed = (uint32_t)(esp_timer_get_time() / 1000LL) - start;
        if (elapsed >= timeout_ms) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

esp_err_t app_wifi_scan(app_wifi_ap_t *out, size_t capacity, size_t *out_count)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (out == NULL || out_count == NULL || capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = 0;
    if (s_retry_timer != NULL) {
        (void)esp_timer_stop(s_retry_timer);
    }
    esp_err_t err = esp_wifi_scan_start(NULL, true);
    if (err != ESP_OK) {
        return err;
    }
    uint16_t ap_count = 0;
    err = esp_wifi_scan_get_ap_num(&ap_count);
    if (err != ESP_OK) {
        return err;
    }
    if (ap_count == 0) {
        return ESP_OK;
    }
    if (ap_count > 64) {
        ap_count = 64;
    }
    wifi_ap_record_t *records = calloc(ap_count, sizeof(*records));
    if (records == NULL) {
        return ESP_ERR_NO_MEM;
    }
    uint16_t returned = ap_count;
    err = esp_wifi_scan_get_ap_records(&returned, records);
    if (err == ESP_OK) {
        size_t count = 0;
        for (uint16_t i = 0; i < returned; ++i) {
            if (records[i].ssid[0] == '\0') {
                continue;
            }
            bool merged = false;
            for (size_t j = 0; j < count; ++j) {
                if (strncmp(out[j].ssid, (const char *)records[i].ssid, APP_WIFI_SSID_MAX) == 0) {
                    merged = true;
                    if (records[i].rssi > out[j].rssi) {
                        out[j].rssi = records[i].rssi;
                    }
                    break;
                }
            }
            if (!merged && count < capacity) {
                size_t length = 0;
                while (length < sizeof(records[i].ssid) && records[i].ssid[length] != '\0') {
                    length++;
                }
                if (length >= sizeof(out[count].ssid)) {
                    length = sizeof(out[count].ssid) - 1;
                }
                memcpy(out[count].ssid, records[i].ssid, length);
                out[count].ssid[length] = '\0';
                out[count].rssi = records[i].rssi;
                out[count].open = records[i].authmode == WIFI_AUTH_OPEN;
                count++;
            }
        }
        /* Simple insertion sort by RSSI descending for the UI. */
        for (size_t i = 1; i < count; ++i) {
            app_wifi_ap_t current = out[i];
            size_t j = i;
            while (j > 0 && out[j - 1].rssi < current.rssi) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = current;
        }
        *out_count = count;
    }
    free(records);
    return err;
}
