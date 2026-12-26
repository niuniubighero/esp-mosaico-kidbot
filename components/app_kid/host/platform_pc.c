// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <stdlib.h>

#include "app_kid.h"
#include "gsp_sim_bridge.h"

/* The bridge ABI has no caller context; keep only its owned opaque handle. */
static struct {
    app_kid_handle_t controller;
} backend;

esp_gsp_err_t gsp_bridge_app_init(esp_gsp_handle_t ui)
{
    esp_gsp_err_t err = app_kid_create(ui, &backend.controller);
    if (err == ESP_GSP_OK) {
        const char *th = getenv("KIDBOT_SIM_THEME");
        if (th != NULL && th[0] >= '0' && th[0] <= '5') {
            app_kid_prefs_t p = {
                .theme = (uint8_t)(th[0] - '0'),
                .volume = 70,
                .captions = true,
                .language = 1,
            };
            app_kid_set_preferences(backend.controller, &p);
        }
        if (getenv("KIDBOT_SIM_SETTINGS") != NULL) {
            app_kid_ai_button_event(backend.controller, true);
        }
    }
    return err;
}

void gsp_bridge_app_deinit(esp_gsp_handle_t ui)
{
    (void)ui;
    app_kid_snapshot_t snapshot;
    if (app_kid_read(backend.controller, &snapshot) == ESP_GSP_OK) {
        fprintf(stderr,
                "kid_backend: theme=%u mood=%u state=%u screen=%u volume=%u captions=%d last_error=%d\n",
                (unsigned)snapshot.theme, (unsigned)snapshot.mood,
                (unsigned)snapshot.state, (unsigned)snapshot.screen,
                (unsigned)snapshot.volume, snapshot.captions ? 1 : 0,
                (int)snapshot.last_error);
    }
    const esp_gsp_err_t err = app_kid_destroy(&backend.controller);
    if (err != ESP_GSP_OK) {
        fprintf(stderr, "kid_backend: cleanup failed (%d)\n", err);
    }
}
