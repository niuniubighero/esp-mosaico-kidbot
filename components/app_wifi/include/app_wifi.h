// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_WIFI_SSID_MAX 33
#define APP_WIFI_PASSWORD_MAX 65

typedef enum {
    APP_WIFI_STATE_STOPPED = 0,
    APP_WIFI_STATE_CONNECTING,
    APP_WIFI_STATE_CONNECTED,
    APP_WIFI_STATE_DISCONNECTED,
    APP_WIFI_STATE_FAILED,
} app_wifi_state_t;

typedef struct {
    char ssid[APP_WIFI_SSID_MAX];
    int8_t rssi;
    bool open;
} app_wifi_ap_t;

/* Initialize the station once. NVS and the default event loop may already be
 * initialized by the caller. Loads app-owned credentials first, then the
 * read-only Vibe shared snapshot as a bootstrap fallback. Non-blocking:
 * connection progress is reported asynchronously through app_wifi_get_state(). */
esp_err_t app_wifi_start(void);

/* Save app-owned credentials when save is true and reconnect. Passwords must
 * be 0..64 bytes; an empty password is only meaningful for an open network.
 * NVS is the application's own namespace, never Vibe's shared configuration. */
esp_err_t app_wifi_connect(const char *ssid, const char *password, bool save);

/* Disconnect and keep the selected network for a later reconnect. */
void app_wifi_disconnect(void);

/* Disconnect and erase only the app-owned Wi-Fi credentials. */
esp_err_t app_wifi_forget(void);

/* Copy a thread-safe snapshot; ip may be NULL. out_ip receives an empty string
 * unless the station currently has an IPv4 address. */
esp_err_t app_wifi_get_state(app_wifi_state_t *out_state, char *out_ip, size_t ip_cap);

/* Copy the currently configured SSID (empty string if none). Thread-safe. */
esp_err_t app_wifi_get_ssid(char *out_ssid, size_t ssid_cap);

/* Blocking convenience for worker tasks (not GSP/render callbacks): wait up to
 * timeout_ms for a connected station. Returns ESP_ERR_TIMEOUT on expiry. */
esp_err_t app_wifi_wait_connected(uint32_t timeout_ms, char *out_ip, size_t ip_cap);

/* Blocking scan (not for GSP/render callbacks). Results are deduplicated by
 * SSID, strongest first, hidden SSIDs omitted. */
esp_err_t app_wifi_scan(app_wifi_ap_t *out, size_t capacity, size_t *out_count);

#ifdef __cplusplus
}
#endif
