// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "app_kid.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Device runtime bridge: worker task, Harness client, audio, and NVS. */
typedef struct app_device *app_device_handle_t;

/* Initialize the onboard BQ27220 battery gauge before touch/audio start sharing
 * the I2C bus (best-effort with short retries). */
esp_err_t app_device_init_battery(void);

/* Start the worker and install the external platform on kid. WiFi must already
 * be started with app_wifi_start(). Returns ESP_OK even when unpaired; in that
 * case the controller keeps its offline mock replies and waits for provisioning. */
esp_err_t app_device_start(app_kid_handle_t kid, app_device_handle_t *out_handle);

/* Stop the worker and release audio/Harness resources. */
void app_device_stop(app_device_handle_t *handle);

/* True when the boot-time NVS config produced a live Harness client. */
bool app_device_has_harness(app_device_handle_t handle);

/* Trusted provisioning RPC (Iris service 0x5854 method 1). Payload is two
 * UTF-8 lines: "http(s)://harness[:port]" and a 6-digit one-time pairing code.
 * Reply is "ok <device_id>" or "error <reason>". */
#define APP_DEVICE_PROVISION_SERVICE_ID 0x5854u
#define APP_DEVICE_PROVISION_METHOD_ID 1u
/* Development/acceptance action RPC: "press", "release", "say <text>". */
#define APP_DEVICE_ACTION_METHOD_ID 2u

#ifdef __cplusplus
}
#endif
