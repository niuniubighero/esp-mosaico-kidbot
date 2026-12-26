// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Device-side HTTP(S)/JSON client for the Kids Harness gateway (/api/v1/...).
 *
 * A handle owns its base URL and device token. Create it with
 * app_harness_init(), serialise calls per handle, and release it with
 * app_harness_deinit(). Detailed contracts (ownership, truncation, limits,
 * error mapping, HTTPS requirements) live in README.md. */

typedef struct app_harness *app_harness_handle_t;

/* Fixed buffer capacities in bytes, including the terminating NUL. */
#define APP_HARNESS_DEVICE_ID_CAP       64
#define APP_HARNESS_DEVICE_TOKEN_CAP    160
#define APP_HARNESS_PROFILE_CAP         48
#define APP_HARNESS_SEGMENT_TEXT_CAP    320
#define APP_HARNESS_SEGMENT_MOOD_CAP    24
#define APP_HARNESS_AUDIO_URL_CAP       320
#define APP_HARNESS_CHOICE_ID_CAP       48
#define APP_HARNESS_CHOICE_LABEL_CAP    64
#define APP_HARNESS_TURN_ID_CAP         64
#define APP_HARNESS_SESSION_ID_CAP      64
#define APP_HARNESS_MODE_CAP            16
#define APP_HARNESS_MAX_SEGMENTS        8
#define APP_HARNESS_MAX_CHOICES         2

/* Hard limits enforced by this client. */
#define APP_HARNESS_ASR_MAX_BYTES       (3u * 1024u * 1024u)   /* raw /api/v1/asr body */
#define APP_HARNESS_AUDIO_MAX_BYTES     (4u * 1024u * 1024u)   /* one downloaded TTS file */
#define APP_HARNESS_TEXT_MAX_BYTES      1200u                   /* 300 UTF-8 code points */
#define APP_HARNESS_JSON_MAX_BYTES      (64u * 1024u)           /* one JSON response body */
#define APP_HARNESS_DEFAULT_TIMEOUT_MS  60000                   /* per socket operation */

/* Component-specific error codes (ESP-IDF reserves 0x9000..0x9FFF for modules).
 * Generic argument/allocation failures use ESP_ERR_INVALID_ARG and
 * ESP_ERR_NO_MEM; missing HTTPS support returns ESP_ERR_NOT_SUPPORTED. */
#define APP_HARNESS_ERR_BASE                  0x9000
#define APP_HARNESS_ERR_NO_TOKEN              (APP_HARNESS_ERR_BASE + 0x01)
#define APP_HARNESS_ERR_TRANSPORT             (APP_HARNESS_ERR_BASE + 0x02)
#define APP_HARNESS_ERR_TIMEOUT               (APP_HARNESS_ERR_BASE + 0x03)
#define APP_HARNESS_ERR_HTTP_STATUS           (APP_HARNESS_ERR_BASE + 0x04)
#define APP_HARNESS_ERR_RESPONSE_TOO_LARGE    (APP_HARNESS_ERR_BASE + 0x05)
#define APP_HARNESS_ERR_RESPONSE_FORMAT       (APP_HARNESS_ERR_BASE + 0x06)
#define APP_HARNESS_ERR_RESPONSE_TOO_LONG     (APP_HARNESS_ERR_BASE + 0x07)
#define APP_HARNESS_ERR_TOO_LARGE             (APP_HARNESS_ERR_BASE + 0x08)

typedef struct {
    char device_id[APP_HARNESS_DEVICE_ID_CAP];
    char device_token[APP_HARNESS_DEVICE_TOKEN_CAP]; /* Returned once by pair; store securely. */
} app_harness_pairing_t;

typedef struct {
    int age_code;        /* 24 (2-4 years, default), 35 (3-5), 46 (4-6). */
    int session_limit;   /* minutes; optional, 0 when absent. */
    int theme;           /* 0..5. */
    int language;        /* 1 zh, 2 en, 0 when absent. */
    int volume;          /* 0..100, -1 when absent. */
    int captions;        /* 1 on, 0 off, -1 when absent. */
    char profile[APP_HARNESS_PROFILE_CAP];
} app_harness_bootstrap_t;

typedef struct {
    char text[APP_HARNESS_SEGMENT_TEXT_CAP];
    char mood[APP_HARNESS_SEGMENT_MOOD_CAP];
    char audio_url[APP_HARNESS_AUDIO_URL_CAP]; /* "" when the gateway sent null. */
} app_harness_segment_t;

typedef struct {
    char id[APP_HARNESS_CHOICE_ID_CAP];
    char label[APP_HARNESS_CHOICE_LABEL_CAP];
} app_harness_choice_t;

typedef struct {
    char turn_id[APP_HARNESS_TURN_ID_CAP];
    char session_id[APP_HARNESS_SESSION_ID_CAP];
    app_harness_segment_t segments[APP_HARNESS_MAX_SEGMENTS];
    int segment_count;
    app_harness_choice_t choices[APP_HARNESS_MAX_CHOICES];
    int choice_count;
    bool ending;
} app_harness_turn_t;

typedef struct {
    bool ok;
    char mode[APP_HARNESS_MODE_CAP]; /* "mock" or "live". */
} app_harness_health_t;

typedef enum {
    APP_HARNESS_INPUT_SEED = 0, /* seed: -1 (let gateway choose) or 0..2. */
    APP_HARNESS_INPUT_FREE,     /* no extra fields. */
    APP_HARNESS_INPUT_TEXT,     /* text: UTF-8, 1..300 characters, <= 1200 bytes. */
    APP_HARNESS_INPUT_CHOICE,   /* choice_id: required; session_id: optional. */
} app_harness_input_kind_t;

/* Create a client bound to base_url ("http://host[:port][/prefix]" or
 * "https://...", no query/fragment/userinfo). device_token_or_null may be NULL
 * or "" for an unpaired client. On failure *out is NULL. */
esp_err_t app_harness_init(app_harness_handle_t *out, const char *base_url,
                           const char *device_token_or_null);

/* Zeroise and free a handle. NULL is ignored. */
void app_harness_deinit(app_harness_handle_t handle);

/* Replace the handle's device token; NULL or "" clears it. Invalid tokens are
 * rejected without modifying the current token. */
esp_err_t app_harness_set_token(app_harness_handle_t handle,
                                const char *device_token_or_null);
bool app_harness_has_token(app_harness_handle_t handle);

/* Per-socket-operation timeout in milliseconds; 1000..120000. */
esp_err_t app_harness_set_timeout_ms(app_harness_handle_t handle, int timeout_ms);

/* GET /api/v1/health (public; no token is sent). */
esp_err_t app_harness_health(app_harness_handle_t handle, app_harness_health_t *out);

/* POST /api/v1/pair (public). Validates that code is exactly six ASCII digits.
 * On success the handle adopts the new device_token for later calls. */
esp_err_t app_harness_pair(app_harness_handle_t handle, const char *code,
                           app_harness_pairing_t *out);

/* GET /api/v1/bootstrap (Bearer). */
esp_err_t app_harness_bootstrap(app_harness_handle_t handle,
                                app_harness_bootstrap_t *out);

/* PUT /api/v1/preferences (Bearer). Sends all three fields; values must be
 * age_code in {23,45,68}, limit_minutes in {10,15,20}, theme in {0..3}. */
esp_err_t app_harness_put_preferences(app_harness_handle_t handle, int age_code,
                                      int language, int theme, int volume, bool captions);

/* POST /api/v1/turns (Bearer). Fields not used by the chosen kind are ignored.
 * For SEED, seed < 0 omits the optional seed. For CHOICE, choice_id is required
 * and session_id may be NULL or "". Output buffers are zeroed on failure. */
esp_err_t app_harness_turn(app_harness_handle_t handle, app_harness_input_kind_t kind,
                           int seed, const char *text, const char *choice_id,
                           const char *session_id, app_harness_turn_t *out);

/* POST /api/v1/asr (Bearer) with a raw audio body (1..3 MiB). content_type NULL
 * selects "audio/wav"; otherwise it is sent verbatim (e.g. "audio/wav" or
 * "application/octet-stream"). The transcript is copied into text with NUL
 * termination; if it does not fit, APP_HARNESS_ERR_RESPONSE_TOO_LONG is returned
 * and text is "". */
esp_err_t app_harness_asr(app_harness_handle_t handle, const void *audio, size_t audio_len,
                          const char *content_type, char *text, size_t text_cap);

/* GET an audio resource (Bearer) whose url is either an absolute URL on the
 * configured origin, a path beginning with '/', or a path relative to base_url.
 * On success *out points to a malloc'd buffer (free() it) and *out_len is its
 * size (1..APP_HARNESS_AUDIO_MAX_BYTES). On failure *out is NULL and *out_len 0. */
esp_err_t app_harness_download_audio(app_harness_handle_t handle, const char *url,
                                     uint8_t **out, size_t *out_len);

/* Diagnostics for the most recent call on this handle (no secret/text content).
 * last_http_status is 0 when no HTTP status was received for that call.
 * last_error_code is the gateway's machine "error" field, e.g. "invalid_token",
 * or "" when absent. Both strings are NUL-terminated and owned by the handle. */
int app_harness_last_http_status(app_harness_handle_t handle);
const char *app_harness_last_error_code(app_harness_handle_t handle);

/* Static English description of an app_harness or common ESP-IDF error code. */
const char *app_harness_strerror(esp_err_t err);

#ifdef __cplusplus
}
#endif

