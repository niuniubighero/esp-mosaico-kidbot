// SPDX-License-Identifier: Apache-2.0
#include "app_device.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_audio.h"
#include "app_harness.h"
#include "app_wifi.h"
#include "bsp/battery.h"
#include "bsp/button.h"
#include "esp_heap_caps.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

#define APP_DEVICE_NVS_NAMESPACE "kidbot_svc"
#define APP_DEVICE_KEY_URL "harness_url"
#define APP_DEVICE_KEY_CLOUD_URL "cloud_url"
#define APP_DEVICE_KEY_LAN_URL "lan_url"
#define APP_DEVICE_KEY_TOKEN "harness_token"
#define APP_DEVICE_KEY_ID "harness_id"
#define APP_DEVICE_KEY_AGE "age_code"
#define APP_DEVICE_KEY_LANG "language"
#define APP_DEVICE_KEY_THEME "theme"
#define APP_DEVICE_KEY_VOLUME "volume"
#define APP_DEVICE_KEY_CAPTIONS "captions"

#define APP_DEVICE_TASK_STACK 20480u
#define APP_DEVICE_TASK_PRIO 5u
#define APP_DEVICE_CMD_QUEUE_DEPTH 12u
#define APP_DEVICE_EVENT_QUEUE_DEPTH 16u
#define APP_DEVICE_TURN_RESPONSE_CAP 512u
#define APP_DEVICE_PROVISION_PAYLOAD_CAP 520u

static const char *TAG = "app_device";

typedef enum {
    CMD_VOICE_START = 1,
    CMD_VOICE_STOP,
    CMD_PLAY_AUDIO,
    CMD_PREVIEW_VOLUME,
    CMD_PREFS_CHANGED,
    CMD_SAY_TEXT,
    CMD_PAIR_HARNESS,
    CMD_SAVE_URLS,
    CMD_WIFI_SCAN,
    CMD_WIFI_CONNECT,
} app_device_cmd_type_t;

typedef struct {
    uint8_t type;
    uint32_t sequence;
    bool cancelled;
    uint8_t volume;
    app_kid_prefs_t prefs;
    char audio_url[APP_KID_AUDIO_URL_CAP];
    char text[APP_KID_TEXT_CAP];
    char base_url[256];
    char cloud_url[128];
    char lan_url[128];
    char pair_code[8];
    char wifi_ssid[APP_WIFI_SSID_MAX];
    char wifi_password[APP_WIFI_PASSWORD_MAX];
} app_device_cmd_t;

typedef enum {
    EV_TURN_READY = 1,
    EV_ERROR,
    EV_AUDIO_FINISHED,
    EV_PREFS,
    EV_ACTION,
    EV_AI_BUTTON,
    EV_SERVICE_STATUS,
    EV_SERVER_URLS,
    EV_WIFI_STATUS,
    EV_WIFI_SCAN_RESULT,
    EV_BATTERY_STATUS,
} app_device_event_type_t;

typedef struct {
    uint8_t type;
    bool ok;
    bool connected;
    bool busy;
    bool bat_valid;
    bool bat_charging;
    bool bat_full;
    uint8_t bat_pct;
    int16_t bat_mv;
    uint8_t wifi_state;
    uint8_t wifi_ap_count;
    uint32_t sequence;
    int action;
    app_kid_prefs_t prefs;
    char base_url[256];
    char cloud_url[128];
    char lan_url[128];
    char wifi_ssid[APP_WIFI_SSID_MAX];
    char wifi_ip[16];
    app_kid_wifi_ap_t wifi_aps[APP_KID_WIFI_AP_MAX];
    char message[128];
    app_kid_turn_t turn;
} app_device_event_t;

struct app_device {
    app_kid_handle_t kid;
    app_harness_handle_t harness;
    app_audio_handle_t audio;
    QueueHandle_t command_queue;
    QueueHandle_t event_queue;
    TaskHandle_t worker;
    bool running;
    bool recording_failed;
    uint8_t age_code;
    app_kid_prefs_t prefs;
    char session_id[APP_KID_SESSION_ID_CAP];
    char base_url[256];
    char cloud_url[128];
    char lan_url[128];
    uint8_t last_wifi_state;
    char last_wifi_ssid[APP_WIFI_SSID_MAX];
    char last_wifi_ip[16];
    bool battery_ready;
    uint8_t battery_retries;
    uint32_t last_bat_poll_ms;
    bool last_bat_valid;
    uint8_t last_bat_pct;
    int16_t last_bat_mv;
    bool last_bat_charging;
    bool last_bat_full;
    uint8_t *thinking_wav;
    size_t thinking_wav_len;
    uint8_t thinking_wav_lang;
};

static app_device_handle_t s_provision_device;
static esp_timer_handle_t s_restart_timer;
static button_handle_t s_ai_button;

static bool read_nvs_string(nvs_handle_t handle, const char *key, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    size_t length = cap;
    const esp_err_t err = nvs_get_str(handle, key, out, &length);
    if (err != ESP_OK) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static esp_err_t store_harness_config(const char *base_url, const char *device_id,
                                      const char *device_token)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(APP_DEVICE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(handle, APP_DEVICE_KEY_URL, base_url);
    if (err == ESP_OK) {
        err = nvs_set_str(handle, APP_DEVICE_KEY_ID, device_id);
    }
    if (err == ESP_OK) {
        err = nvs_set_str(handle, APP_DEVICE_KEY_TOKEN, device_token);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static esp_err_t store_server_urls(const char *cloud_url, const char *lan_url)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(APP_DEVICE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    if (cloud_url != NULL && cloud_url[0] != '\0') {
        err = nvs_set_str(handle, APP_DEVICE_KEY_CLOUD_URL, cloud_url);
    }
    if (err == ESP_OK && lan_url != NULL && lan_url[0] != '\0') {
        err = nvs_set_str(handle, APP_DEVICE_KEY_LAN_URL, lan_url);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static esp_err_t store_preferences(uint8_t age_code, const app_kid_prefs_t *prefs)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(APP_DEVICE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(handle, APP_DEVICE_KEY_AGE, age_code);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, APP_DEVICE_KEY_LANG, prefs->language);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, APP_DEVICE_KEY_THEME, prefs->theme);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, APP_DEVICE_KEY_VOLUME, prefs->volume);
    }
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, APP_DEVICE_KEY_CAPTIONS, prefs->captions ? 1u : 0u);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static app_device_event_t *new_event(uint8_t type)
{
    app_device_event_t *event = calloc(1, sizeof(*event));
    if (event != NULL) {
        event->type = type;
    }
    return event;
}

static void post_event(app_device_handle_t device, app_device_event_t *event)
{
    if (event == NULL) {
        return;
    }
    if (device == NULL || device->event_queue == NULL ||
        xQueueSend(device->event_queue, &event, 0) != pdTRUE) {
        free(event);
    }
}

static void post_error(app_device_handle_t device, const char *message)
{
    app_device_event_t *event = new_event(EV_ERROR);
    if (event == NULL) {
        return;
    }
    snprintf(event->message, sizeof(event->message), "%s", message);
    post_event(device, event);
}

static void post_service_status(app_device_handle_t device, bool connected, bool busy,
                                const char *base_url, const char *message)
{
    app_device_event_t *event = new_event(EV_SERVICE_STATUS);
    if (event == NULL) {
        return;
    }
    event->connected = connected;
    event->busy = busy;
    if (base_url != NULL) {
        snprintf(event->base_url, sizeof(event->base_url), "%s", base_url);
    }
    if (message != NULL) {
        snprintf(event->message, sizeof(event->message), "%s", message);
    }
    post_event(device, event);
}

static void post_server_urls(app_device_handle_t device)
{
    app_device_event_t *event = new_event(EV_SERVER_URLS);
    if (event == NULL) {
        return;
    }
    snprintf(event->cloud_url, sizeof(event->cloud_url), "%s", device->cloud_url);
    snprintf(event->lan_url, sizeof(event->lan_url), "%s", device->lan_url);
    post_event(device, event);
}

static uint8_t map_wifi_state(app_wifi_state_t st)
{
    switch (st) {
    case APP_WIFI_STATE_CONNECTING: return 1u;
    case APP_WIFI_STATE_CONNECTED:  return 2u;
    case APP_WIFI_STATE_FAILED:     return 3u;
    default:                        return 0u;
    }
}

static void post_wifi_status(app_device_handle_t device, uint8_t state,
                             const char *ssid, const char *ip, const char *message)
{
    app_device_event_t *event = new_event(EV_WIFI_STATUS);
    if (event == NULL) {
        return;
    }
    event->wifi_state = state;
    if (ssid != NULL) {
        snprintf(event->wifi_ssid, sizeof(event->wifi_ssid), "%s", ssid);
    }
    if (ip != NULL) {
        snprintf(event->wifi_ip, sizeof(event->wifi_ip), "%s", ip);
    }
    if (message != NULL) {
        snprintf(event->message, sizeof(event->message), "%s", message);
    }
    post_event(device, event);
}

static bool s_battery_ready;

esp_err_t app_device_init_battery(void)
{
    if (s_battery_ready) {
        return ESP_OK;
    }
    esp_err_t err = ESP_FAIL;
    for (int attempt = 0; attempt < 3; ++attempt) {
        err = bsp_battery_init();
        if (err == ESP_OK) {
            s_battery_ready = true;
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(60));
    }
    ESP_LOGW(TAG, "battery early init failed: %s", esp_err_to_name(err));
    return err;
}

static void poll_battery_snapshot(app_device_handle_t device, bool force)
{
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000LL);
    if (!force && (now_ms - device->last_bat_poll_ms) < (device->battery_ready ? 10000u : 5000u)) {
        return;
    }
    device->last_bat_poll_ms = now_ms;
    if (s_battery_ready) {
        device->battery_ready = true;
    } else if (!device->battery_ready && device->battery_retries < 6u) {
        ++device->battery_retries;
        const esp_err_t init_err = bsp_battery_init();
        if (init_err == ESP_OK) {
            s_battery_ready = true;
            device->battery_ready = true;
        } else {
            ESP_LOGW(TAG, "battery gauge retry %u failed: %s",
                     (unsigned)device->battery_retries, esp_err_to_name(init_err));
            device->battery_ready = false;
        }
    }
    if (!device->battery_ready) {
        if (force || device->last_bat_valid) {
            device->last_bat_valid = false;
            app_device_event_t *ev = new_event(EV_BATTERY_STATUS);
            if (ev != NULL) {
                ev->bat_valid = false;
                post_event(device, ev);
            }
        }
        return;
    }
    bsp_battery_status_t st;
    memset(&st, 0, sizeof(st));
    const esp_err_t err = bsp_battery_read(&st);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "battery read failed: %s", esp_err_to_name(err));
        return;
    }
    const uint8_t pct = st.state_of_charge > 100u ? 100u : st.state_of_charge;
    const bool fc = (st.status_flags & (1u << 9)) != 0u;
    const bool dsg = (st.status_flags & (1u << 0)) != 0u;
    const bool charging = !fc && (!dsg || st.current_ma > 5 || st.average_current_ma > 5);
    const int16_t mv = st.voltage_mv;
    if (!force && device->last_bat_valid && pct == device->last_bat_pct &&
        charging == device->last_bat_charging && fc == device->last_bat_full &&
        abs((int)mv - (int)device->last_bat_mv) < 20) {
        return;
    }
    device->last_bat_valid = true;
    device->last_bat_pct = pct;
    device->last_bat_mv = mv;
    device->last_bat_charging = charging;
    device->last_bat_full = fc;
    app_device_event_t *ev = new_event(EV_BATTERY_STATUS);
    if (ev != NULL) {
        ev->bat_valid = true;
        ev->bat_pct = pct;
        ev->bat_mv = mv;
        ev->bat_charging = charging;
        ev->bat_full = fc;
        post_event(device, ev);
    }
}

static void poll_wifi_snapshot(app_device_handle_t device, bool force)
{
    app_wifi_state_t raw_st = APP_WIFI_STATE_STOPPED;
    char ip[16] = {0};
    char ssid[APP_WIFI_SSID_MAX] = {0};
    (void)app_wifi_get_state(&raw_st, ip, sizeof(ip));
    (void)app_wifi_get_ssid(ssid, sizeof(ssid));
    const uint8_t st = map_wifi_state(raw_st);
    if (!force && st == device->last_wifi_state &&
        strcmp(ssid, device->last_wifi_ssid) == 0 &&
        strcmp(ip, device->last_wifi_ip) == 0) {
        return;
    }
    device->last_wifi_state = st;
    snprintf(device->last_wifi_ssid, sizeof(device->last_wifi_ssid), "%s", ssid);
    snprintf(device->last_wifi_ip, sizeof(device->last_wifi_ip), "%s", ip);
    const char *msg = st == 2u ? "已连接" : (st == 1u ? "连接中…" : (st == 3u ? "连接失败" : "未连接"));
    post_wifi_status(device, st, ssid, ip, msg);
}

static void post_audio_finished(app_device_handle_t device, uint32_t sequence, bool ok)
{
    app_device_event_t *event = new_event(EV_AUDIO_FINISHED);
    if (event == NULL) {
        return;
    }
    event->sequence = sequence;
    event->ok = ok;
    post_event(device, event);
}

static void ai_button_callback(void *button_handle, void *user_ctx)
{
    app_device_handle_t device = user_ctx;
    if (device == NULL || device->event_queue == NULL || button_handle == NULL) {
        return;
    }
    const button_event_t btn_event = iot_button_get_event((button_handle_t)button_handle);
    if (btn_event != BUTTON_PRESS_DOWN && btn_event != BUTTON_PRESS_UP &&
        btn_event != BUTTON_PRESS_END) {
        return;
    }
    app_device_event_t *event = new_event(EV_AI_BUTTON);
    if (event == NULL) {
        return;
    }
    event->ok = (btn_event == BUTTON_PRESS_DOWN);
    post_event(device, event);
}

static uint8_t mood_index(const char *name)
{
    return app_kid_emotion_from_name(name);
}

static void fill_event_turn(app_kid_turn_t *out, const app_harness_turn_t *in)
{
    memset(out, 0, sizeof(*out));
    snprintf(out->session_id, sizeof(out->session_id), "%s", in->session_id);
    out->segment_count = (uint8_t)(in->segment_count < 0 ? 0 : in->segment_count);
    if (out->segment_count > APP_KID_MAX_SEGMENTS) {
        out->segment_count = APP_KID_MAX_SEGMENTS;
    }
    for (unsigned i = 0; i < out->segment_count; ++i) {
        snprintf(out->segments[i].text, sizeof(out->segments[i].text), "%s", in->segments[i].text);
        snprintf(out->segments[i].audio_url, sizeof(out->segments[i].audio_url), "%s",
                 in->segments[i].audio_url);
        out->segments[i].mood = mood_index(in->segments[i].mood);
    }
}

static void post_turn(app_device_handle_t device, const app_harness_turn_t *turn)
{
    if (turn->session_id[0] != '\0') {
        snprintf(device->session_id, sizeof(device->session_id), "%s", turn->session_id);
    }
    app_device_event_t *event = new_event(EV_TURN_READY);
    if (event == NULL) {
        post_error(device, "我有点累啦，再试一次吧");
        return;
    }
    fill_event_turn(&event->turn, turn);
    post_event(device, event);
}

static bool wifi_ready(uint32_t timeout_ms)
{
    char ip[16];
    return app_wifi_wait_connected(timeout_ms, ip, sizeof(ip)) == ESP_OK;
}

static void handle_text_turn(app_device_handle_t device, const char *text)
{
    if (device->harness == NULL) {
        post_error(device, "还没配对服务，请先在管理台配对");
        return;
    }
    if (!wifi_ready(25000)) {
        post_error(device, "网络还没准备好，等一会儿再试吧");
        return;
    }
    app_harness_turn_t turn;
    const esp_err_t err = app_harness_turn(device->harness, APP_HARNESS_INPUT_TEXT, 0,
                                           text, NULL,
                                           device->session_id[0] ? device->session_id : NULL,
                                           &turn);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "turn request failed: %s (http=%d)", app_harness_strerror(err),
                 app_harness_last_http_status(device->harness));
        post_error(device, "服务没有回应，再试一次吧");
        return;
    }
    post_turn(device, &turn);
}

static void handle_voice_start(app_device_handle_t device)
{
    device->recording_failed = false;
    if (device->audio == NULL) {
        device->recording_failed = true;
        return;
    }
    const esp_err_t err = app_audio_record_start(device->audio);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "record start failed: %s", esp_err_to_name(err));
        device->recording_failed = true;
    }
}

static void ensure_thinking_filler(app_device_handle_t device)
{
    if (device == NULL || device->harness == NULL || !wifi_ready(4000)) {
        return;
    }
    const uint8_t lang = device->prefs.language == 2 ? 2 : 1;
    if (device->thinking_wav != NULL && device->thinking_wav_len > 44 &&
        device->thinking_wav_lang == lang) {
        return;
    }
    free(device->thinking_wav);
    device->thinking_wav = NULL;
    device->thinking_wav_len = 0;
    device->thinking_wav_lang = 0;
    uint8_t *buf = NULL;
    size_t len = 0;
    const char *path = lang == 2 ? "/api/v1/audio/thinking_en" : "/api/v1/audio/thinking_zh";
    const esp_err_t err = app_harness_download_audio(device->harness, path, &buf, &len);
    if (err == ESP_OK && buf != NULL && len > 44) {
        device->thinking_wav = buf;
        device->thinking_wav_len = len;
        device->thinking_wav_lang = lang;
        ESP_LOGI(TAG, "cached thinking filler (%s, %u bytes)", lang == 2 ? "en" : "zh",
                 (unsigned)len);
    } else {
        if (buf != NULL) {
            free(buf);
        }
        ESP_LOGW(TAG, "thinking filler unavailable: %s (http=%d)",
                 app_harness_strerror(err), app_harness_last_http_status(device->harness));
    }
}

static void handle_voice_stop(app_device_handle_t device, bool cancelled)
{
    if (cancelled) {
        if (device->audio != NULL) {
            app_audio_record_cancel(device->audio);
        }
        device->recording_failed = false;
        return;
    }
    if (device->audio == NULL || device->recording_failed) {
        device->recording_failed = false;
        post_error(device, "小话筒没准备好，再按住我说一次吧");
        return;
    }
    uint8_t *wav = NULL;
    size_t wav_len = 0;
    esp_err_t err = app_audio_record_stop(device->audio, &wav, &wav_len);
    if (err != ESP_OK || wav == NULL || wav_len == 0) {
        if (wav != NULL) {
            heap_caps_free(wav);
        }
        post_error(device, "我没听清，再按住我说一次好吗？");
        return;
    }
    if (!wifi_ready(25000)) {
        heap_caps_free(wav);
        post_error(device, "网络还没准备好，等一会儿再试吧");
        return;
    }
    /* Speak "嗯，让我想一想哦…" immediately while ASR + LLM run */
    if (device->thinking_wav != NULL && device->thinking_wav_len > 44 && device->audio != NULL) {
        (void)app_audio_play_wav(device->audio, device->thinking_wav, device->thinking_wav_len);
    }
    char *transcript = calloc(1, APP_DEVICE_TURN_RESPONSE_CAP);
    if (transcript == NULL) {
        heap_caps_free(wav);
        post_error(device, "我有点累啦，再试一次吧");
        return;
    }
    err = app_harness_asr(device->harness, wav, wav_len, "audio/wav",
                          transcript, APP_DEVICE_TURN_RESPONSE_CAP);
    heap_caps_free(wav);
    if (err != ESP_OK || transcript[0] == '\0') {
        ESP_LOGW(TAG, "ASR failed: %s (http=%d)", app_harness_strerror(err),
                 app_harness_last_http_status(device->harness));
        free(transcript);
        post_error(device, "我没听清，再按住我说一次好吗？");
        return;
    }
    handle_text_turn(device, transcript);
    free(transcript);
}

static void handle_play_audio(app_device_handle_t device, const app_device_cmd_t *cmd)
{
    if (device->audio == NULL || device->harness == NULL ||
        cmd->audio_url[0] == '\0' || !wifi_ready(8000)) {
        post_audio_finished(device, cmd->sequence, false);
        return;
    }
    uint8_t *audio_bytes = NULL;
    size_t audio_len = 0;
    esp_err_t err = app_harness_download_audio(device->harness, cmd->audio_url,
                                               &audio_bytes, &audio_len);
    if (err != ESP_OK || audio_bytes == NULL || audio_len == 0) {
        ESP_LOGW(TAG, "audio download failed: %s (http=%d)", app_harness_strerror(err),
                 app_harness_last_http_status(device->harness));
        if (audio_bytes != NULL) {
            free(audio_bytes);
        }
        post_audio_finished(device, cmd->sequence, false);
        return;
    }
    err = app_audio_play_wav(device->audio, audio_bytes, audio_len);
    free(audio_bytes);
    ESP_LOGI(TAG, "audio playback %s (sequence=%u)", err == ESP_OK ? "ok" : "failed",
             (unsigned)cmd->sequence);
    post_audio_finished(device, cmd->sequence, err == ESP_OK);
}

static void handle_preview_volume(app_device_handle_t device, uint8_t volume)
{
    if (device->audio == NULL) {
        return;
    }
    (void)app_audio_set_volume(device->audio, volume);
    (void)app_audio_play_test_tone(device->audio);
}

static void handle_preferences(app_device_handle_t device, const app_kid_prefs_t *prefs)
{
    device->prefs = *prefs;
    if (device->audio != NULL) {
        (void)app_audio_set_volume(device->audio, prefs->volume);
    }
    const esp_err_t store_err = store_preferences(device->age_code, prefs);
    if (store_err != ESP_OK) {
        ESP_LOGW(TAG, "preference save failed: %s", esp_err_to_name(store_err));
    }
    if (device->harness != NULL && wifi_ready(10000)) {
        const esp_err_t err = app_harness_put_preferences(
            device->harness, device->age_code, prefs->language, prefs->theme,
            prefs->volume, prefs->captions);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "preference sync failed: %s (http=%d)", app_harness_strerror(err),
                     app_harness_last_http_status(device->harness));
        }
        ensure_thinking_filler(device);
    }
}

static void handle_pair_harness(app_device_handle_t device, const char *base_url,
                                const char *code)
{
    if (base_url == NULL || base_url[0] == '\0' || code == NULL || strlen(code) != 6) {
        post_service_status(device, device->harness != NULL, false, base_url,
                            "请输入 6 位配对码");
        return;
    }
    post_service_status(device, false, true, base_url, "正在配对…");
    if (!wifi_ready(15000)) {
        post_service_status(device, device->harness != NULL, false, base_url, "网络未连接");
        return;
    }
    app_harness_handle_t temp = NULL;
    esp_err_t err = app_harness_init(&temp, base_url, NULL);
    if (err != ESP_OK) {
        post_service_status(device, device->harness != NULL, false, base_url,
                            "配对失败，请检查网络");
        return;
    }
    app_harness_pairing_t pairing;
    memset(&pairing, 0, sizeof(pairing));
    err = app_harness_pair(temp, code, &pairing);
    const int http_status = app_harness_last_http_status(temp);
    app_harness_deinit(temp);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "UI pairing failed: %s (http=%d)", app_harness_strerror(err), http_status);
        memset(&pairing, 0, sizeof(pairing));
        post_service_status(device, device->harness != NULL, false, base_url,
                            "配对失败，请检查配对码");
        return;
    }
    err = store_harness_config(base_url, pairing.device_id, pairing.device_token);
    if (err != ESP_OK) {
        memset(&pairing, 0, sizeof(pairing));
        post_service_status(device, device->harness != NULL, false, base_url, "配对失败");
        return;
    }
    app_harness_handle_t next_harness = NULL;
    err = app_harness_init(&next_harness, base_url, pairing.device_token);
    memset(&pairing, 0, sizeof(pairing));
    if (err != ESP_OK || next_harness == NULL) {
        post_service_status(device, device->harness != NULL, false, base_url, "配对失败");
        return;
    }
    if (device->harness != NULL) {
        app_harness_deinit(device->harness);
    }
    device->harness = next_harness;
    snprintf(device->base_url, sizeof(device->base_url), "%s", base_url);
    device->session_id[0] = '\0';
    free(device->thinking_wav);
    device->thinking_wav = NULL;
    device->thinking_wav_len = 0;
    device->thinking_wav_lang = 0;
    ESP_LOGI(TAG, "Harness paired and hot-swapped to %s", device->base_url);
    post_service_status(device, true, false, device->base_url, "配对成功 · 已连接");
    ensure_thinking_filler(device);
}

static void handle_wifi_scan(app_device_handle_t device)
{
    app_wifi_ap_t raw[APP_KID_WIFI_AP_MAX];
    size_t count = 0;
    const esp_err_t err = app_wifi_scan(raw, APP_KID_WIFI_AP_MAX, &count);
    app_device_event_t *event = new_event(EV_WIFI_SCAN_RESULT);
    if (event == NULL) {
        return;
    }
    if (err == ESP_OK) {
        if (count > APP_KID_WIFI_AP_MAX) {
            count = APP_KID_WIFI_AP_MAX;
        }
        event->wifi_ap_count = (uint8_t)count;
        for (size_t i = 0; i < count; ++i) {
            memcpy(event->wifi_aps[i].ssid, raw[i].ssid, sizeof(event->wifi_aps[i].ssid));
            event->wifi_aps[i].ssid[sizeof(event->wifi_aps[i].ssid) - 1] = '\0';
            event->wifi_aps[i].rssi = raw[i].rssi;
            event->wifi_aps[i].open = raw[i].open;
        }
    } else {
        ESP_LOGW(TAG, "Wi-Fi scan failed: %s", esp_err_to_name(err));
        event->wifi_ap_count = 0u;
    }
    post_event(device, event);
}

static void handle_wifi_connect(app_device_handle_t device, const char *ssid,
                                const char *password)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return;
    }
    post_wifi_status(device, 1u, ssid, "", "连接中…");
    const esp_err_t err = app_wifi_connect(ssid, password != NULL ? password : "", true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi connect request failed: %s", esp_err_to_name(err));
        post_wifi_status(device, 3u, ssid, "", "连接失败");
        return;
    }
    char ip[16] = {0};
    const esp_err_t wait_err = app_wifi_wait_connected(15000, ip, sizeof(ip));
    if (wait_err == ESP_OK) {
        device->last_wifi_state = 2u;
        snprintf(device->last_wifi_ssid, sizeof(device->last_wifi_ssid), "%s", ssid);
        snprintf(device->last_wifi_ip, sizeof(device->last_wifi_ip), "%s", ip);
        post_wifi_status(device, 2u, ssid, ip, "已连接");
        ensure_thinking_filler(device);
    } else {
        poll_wifi_snapshot(device, true);
    }
}

static void worker_task(void *arg)
{
    app_device_handle_t device = arg;
    app_device_event_t *prefs_ev = new_event(EV_PREFS);
    if (prefs_ev != NULL) {
        prefs_ev->prefs = device->prefs;
        post_event(device, prefs_ev);
    }
    post_server_urls(device);
    poll_wifi_snapshot(device, true);
    poll_battery_snapshot(device, true);
    ensure_thinking_filler(device);
    for (;;) {
        app_device_cmd_t *cmd = NULL;
        if (xQueueReceive(device->command_queue, &cmd, pdMS_TO_TICKS(1500)) != pdTRUE) {
            poll_wifi_snapshot(device, false);
            poll_battery_snapshot(device, false);
            continue;
        }
        if (cmd == NULL) {
            break;
        }
        switch (cmd->type) {
        case CMD_VOICE_START:
            handle_voice_start(device);
            break;
        case CMD_VOICE_STOP:
            handle_voice_stop(device, cmd->cancelled);
            break;
        case CMD_SAY_TEXT:
            handle_text_turn(device, cmd->text);
            break;
        case CMD_PLAY_AUDIO:
            handle_play_audio(device, cmd);
            break;
        case CMD_PREVIEW_VOLUME:
            handle_preview_volume(device, cmd->volume);
            break;
        case CMD_PREFS_CHANGED:
            handle_preferences(device, &cmd->prefs);
            break;
        case CMD_PAIR_HARNESS:
            handle_pair_harness(device, cmd->base_url, cmd->pair_code);
            break;
        case CMD_SAVE_URLS:
            snprintf(device->cloud_url, sizeof(device->cloud_url), "%s", cmd->cloud_url);
            snprintf(device->lan_url, sizeof(device->lan_url), "%s", cmd->lan_url);
            (void)store_server_urls(device->cloud_url, device->lan_url);
            ESP_LOGI(TAG, "Saved server URLs (cloud=%s lan=%s)",
                     device->cloud_url, device->lan_url);
            break;
        case CMD_WIFI_SCAN:
            handle_wifi_scan(device);
            break;
        case CMD_WIFI_CONNECT:
            handle_wifi_connect(device, cmd->wifi_ssid, cmd->wifi_password);
            break;
        default:
            break;
        }
        free(cmd);
    }
    device->running = false;
    vTaskDelete(NULL);
}

static bool send_command(app_device_handle_t device, app_device_cmd_t *cmd)
{
    if (device == NULL || device->command_queue == NULL || cmd == NULL) {
        free(cmd);
        return false;
    }
    if (xQueueSend(device->command_queue, &cmd, 0) != pdTRUE) {
        free(cmd);
        return false;
    }
    return true;
}

/* ---- app_kid_platform callbacks (render-task context) ---- */

static bool platform_play_audio(void *ctx, const char *audio_url, const char *text,
                                uint32_t sequence)
{
    (void)text;
    app_device_handle_t device = ctx;
    if (audio_url == NULL || audio_url[0] == '\0' || device->audio == NULL) {
        return false;
    }
    app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
    if (cmd == NULL) {
        return false;
    }
    cmd->type = CMD_PLAY_AUDIO;
    cmd->sequence = sequence;
    snprintf(cmd->audio_url, sizeof(cmd->audio_url), "%s", audio_url);
    return send_command(device, cmd);
}

static void platform_stop_audio(void *ctx)
{
    app_device_handle_t device = ctx;
    if (device != NULL && device->audio != NULL) {
        app_audio_stop(device->audio);
    }
}

static void platform_voice_start(void *ctx)
{
    app_device_handle_t device = ctx;
    app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
    if (cmd == NULL) {
        return;
    }
    cmd->type = CMD_VOICE_START;
    (void)send_command(device, cmd);
}

static void platform_voice_stop(void *ctx, bool cancelled)
{
    app_device_handle_t device = ctx;
    app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
    if (cmd == NULL) {
        return;
    }
    cmd->type = CMD_VOICE_STOP;
    cmd->cancelled = cancelled;
    (void)send_command(device, cmd);
}

static void platform_preview_volume(void *ctx, uint8_t volume)
{
    app_device_handle_t device = ctx;
    app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
    if (cmd == NULL) {
        return;
    }
    cmd->type = CMD_PREVIEW_VOLUME;
    cmd->volume = volume;
    (void)send_command(device, cmd);
}

static void platform_preferences_changed(void *ctx, const app_kid_prefs_t *prefs)
{
    app_device_handle_t device = ctx;
    app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
    if (cmd == NULL || prefs == NULL) {
        free(cmd);
        return;
    }
    cmd->type = CMD_PREFS_CHANGED;
    cmd->prefs = *prefs;
    (void)send_command(device, cmd);
}

static void platform_pair_request(void *ctx, const char *base_url, const char *code)
{
    app_device_handle_t device = ctx;
    app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
    if (cmd == NULL || base_url == NULL || code == NULL) {
        free(cmd);
        return;
    }
    cmd->type = CMD_PAIR_HARNESS;
    snprintf(cmd->base_url, sizeof(cmd->base_url), "%s", base_url);
    snprintf(cmd->pair_code, sizeof(cmd->pair_code), "%s", code);
    (void)send_command(device, cmd);
}

static void platform_save_server_urls(void *ctx, const char *cloud_url, const char *lan_url)
{
    app_device_handle_t device = ctx;
    app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
    if (cmd == NULL) {
        return;
    }
    cmd->type = CMD_SAVE_URLS;
    if (cloud_url != NULL) {
        snprintf(cmd->cloud_url, sizeof(cmd->cloud_url), "%s", cloud_url);
    }
    if (lan_url != NULL) {
        snprintf(cmd->lan_url, sizeof(cmd->lan_url), "%s", lan_url);
    }
    (void)send_command(device, cmd);
}

static void platform_wifi_scan(void *ctx)
{
    app_device_handle_t device = ctx;
    app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
    if (cmd == NULL) {
        return;
    }
    cmd->type = CMD_WIFI_SCAN;
    (void)send_command(device, cmd);
}

static void platform_wifi_connect(void *ctx, const char *ssid, const char *password)
{
    app_device_handle_t device = ctx;
    app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
    if (cmd == NULL || ssid == NULL) {
        free(cmd);
        return;
    }
    cmd->type = CMD_WIFI_CONNECT;
    snprintf(cmd->wifi_ssid, sizeof(cmd->wifi_ssid), "%s", ssid);
    if (password != NULL) {
        snprintf(cmd->wifi_password, sizeof(cmd->wifi_password), "%s", password);
    }
    (void)send_command(device, cmd);
}

static void platform_service_poll(void *ctx, app_kid_handle_t kid)
{
    app_device_handle_t device = ctx;
    (void)kid;
    app_device_event_t *event = NULL;
    for (unsigned i = 0; i < 8; ++i) {
        if (xQueueReceive(device->event_queue, &event, 0) != pdTRUE || event == NULL) {
            break;
        }
        switch (event->type) {
        case EV_TURN_READY:
            app_kid_deliver_turn(device->kid, &event->turn);
            break;
        case EV_ERROR:
            app_kid_deliver_error(device->kid, event->message);
            break;
        case EV_AUDIO_FINISHED:
            app_kid_deliver_audio_finished(device->kid, event->sequence, event->ok);
            break;
        case EV_PREFS:
            app_kid_set_preferences(device->kid, &event->prefs);
            break;
        case EV_ACTION:
            if (event->action == 0) {
                app_kid_programmatic_face(device->kid, true);
            } else if (event->action == 1) {
                app_kid_programmatic_face(device->kid, false);
            }
            break;
        case EV_AI_BUTTON:
            ESP_LOGI(TAG, "AI Button %s", event->ok ? "pressed" : "released");
            app_kid_ai_button_event(device->kid, event->ok);
            break;
        case EV_SERVICE_STATUS:
            app_kid_set_service_status(device->kid, event->connected, event->busy,
                                       event->base_url, event->message);
            break;
        case EV_SERVER_URLS:
            app_kid_set_server_urls(device->kid, event->cloud_url, event->lan_url);
            break;
        case EV_WIFI_STATUS:
            app_kid_set_wifi_status(device->kid, event->wifi_state, event->wifi_ssid,
                                    event->wifi_ip, event->message);
            break;
        case EV_WIFI_SCAN_RESULT:
            app_kid_set_wifi_scan_results(device->kid, event->wifi_aps, event->wifi_ap_count);
            break;
        case EV_BATTERY_STATUS:
            app_kid_set_battery_status(device->kid, event->bat_valid, event->bat_pct,
                                       event->bat_mv, event->bat_charging, event->bat_full);
            break;
        default:
            break;
        }
        free(event);
        event = NULL;
    }
}

/* ---- trusted provisioning & acceptance RPC ---- */

static void reply_text(uint8_t *response, size_t capacity, size_t *size, const char *text)
{
    if (response == NULL || capacity == 0 || size == NULL) {
        return;
    }
    const int written = snprintf((char *)response, capacity, "%s", text);
    *size = written < 0 ? 0 : ((size_t)written >= capacity ? capacity - 1 : (size_t)written);
}

static esp_err_t provision_rpc(const esp_iris_rpc_request_t *request, uint8_t *response,
                               size_t response_capacity, size_t *response_size,
                               void *user_ctx)
{
    (void)user_ctx;
    if (response_size != NULL) {
        *response_size = 0;
    }
    if (request == NULL || request->payload == NULL || request->payload_size == 0 ||
        request->payload_size >= APP_DEVICE_PROVISION_PAYLOAD_CAP) {
        reply_text(response, response_capacity, response_size, "error bad_payload");
        return ESP_OK;
    }
    char payload[APP_DEVICE_PROVISION_PAYLOAD_CAP];
    memcpy(payload, request->payload, request->payload_size);
    payload[request->payload_size] = '\0';
    char *newline = strchr(payload, '\n');
    if (newline == NULL) {
        reply_text(response, response_capacity, response_size, "error bad_payload");
        return ESP_OK;
    }
    *newline = '\0';
    char *base_url = payload;
    char *code = newline + 1;
    char *url_end = base_url + strlen(base_url);
    while (url_end > base_url && (url_end[-1] == '\r' || url_end[-1] == ' ' || url_end[-1] == '\t')) {
        *--url_end = '\0';
    }
    while (*code == ' ' || *code == '\t' || *code == '\r') {
        code++;
    }
    char *code_end = code + strlen(code);
    while (code_end > code && (code_end[-1] == '\r' || code_end[-1] == ' ' || code_end[-1] == '\t')) {
        *--code_end = '\0';
    }
    if (strlen(code) != 6) {
        reply_text(response, response_capacity, response_size, "error code_format");
        return ESP_OK;
    }
    for (unsigned i = 0; i < 6; ++i) {
        if (code[i] < '0' || code[i] > '9') {
            reply_text(response, response_capacity, response_size, "error code_format");
            return ESP_OK;
        }
    }
    if (!wifi_ready(20000)) {
        reply_text(response, response_capacity, response_size, "error wifi");
        return ESP_OK;
    }
    app_harness_handle_t harness = NULL;
    esp_err_t err = app_harness_init(&harness, base_url, NULL);
    if (err != ESP_OK) {
        reply_text(response, response_capacity, response_size, "error url");
        return ESP_OK;
    }
    app_harness_pairing_t pairing;
    memset(&pairing, 0, sizeof(pairing));
    err = app_harness_pair(harness, code, &pairing);
    const int http_status = app_harness_last_http_status(harness);
    app_harness_deinit(harness);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "pairing failed: %s (http=%d)", app_harness_strerror(err), http_status);
        memset(&pairing, 0, sizeof(pairing));
        reply_text(response, response_capacity, response_size, "error pair");
        return ESP_OK;
    }
    err = store_harness_config(base_url, pairing.device_id, pairing.device_token);
    if (err != ESP_OK) {
        memset(&pairing, 0, sizeof(pairing));
        reply_text(response, response_capacity, response_size, "error store");
        return ESP_OK;
    }
    char reply[128];
    snprintf(reply, sizeof(reply), "ok %s", pairing.device_id);
    memset(&pairing, 0, sizeof(pairing));
    memset(payload, 0, sizeof(payload));
    reply_text(response, response_capacity, response_size, reply);
    if (s_restart_timer != NULL) {
        esp_timer_stop(s_restart_timer);
        esp_timer_start_once(s_restart_timer, 800000ULL);
    }
    return ESP_OK;
}

static void restart_timer_callback(void *arg)
{
    (void)arg;
    esp_restart();
}

static esp_err_t init_ai_button(app_device_handle_t device)
{
    if (s_ai_button != NULL) {
        return ESP_OK;
    }
    button_handle_t buttons[BSP_BUTTON_NUM] = {NULL};
    int count = 0;
    esp_err_t err = bsp_iot_button_create(buttons, &count, BSP_BUTTON_NUM);
    if (err != ESP_OK || count < 1 || buttons[BSP_BUTTON_AI] == NULL) {
        ESP_LOGW(TAG, "AI Button unavailable: %s", esp_err_to_name(err));
        return err != ESP_OK ? err : ESP_FAIL;
    }
    button_handle_t button = buttons[BSP_BUTTON_AI];
    err = iot_button_register_cb(button, BUTTON_PRESS_DOWN, NULL, ai_button_callback, device);
    if (err == ESP_OK) {
        err = iot_button_register_cb(button, BUTTON_PRESS_UP, NULL, ai_button_callback, device);
    }
    if (err == ESP_OK) {
        err = iot_button_register_cb(button, BUTTON_PRESS_END, NULL, ai_button_callback, device);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "AI Button callback registration failed: %s", esp_err_to_name(err));
        return err;
    }
    s_ai_button = button;
    ESP_LOGI(TAG, "AI Button registered (physical top button)");
    return ESP_OK;
}

static esp_err_t action_rpc(const esp_iris_rpc_request_t *request, uint8_t *response,
                            size_t response_capacity, size_t *response_size,
                            void *user_ctx)
{
    (void)user_ctx;
    if (response_size != NULL) {
        *response_size = 0;
    }
    if (request == NULL || request->payload == NULL || request->payload_size == 0 ||
        request->payload_size >= 160 || s_provision_device == NULL) {
        reply_text(response, response_capacity, response_size, "error bad_payload");
        return ESP_OK;
    }
    char text[160];
    memcpy(text, request->payload, request->payload_size);
    text[request->payload_size] = '\0';
    if (strncmp(text, "say ", 4) == 0 && text[4] != '\0') {
        app_device_cmd_t *cmd = calloc(1, sizeof(*cmd));
        if (cmd == NULL) {
            reply_text(response, response_capacity, response_size, "error no_mem");
            return ESP_OK;
        }
        cmd->type = CMD_SAY_TEXT;
        snprintf(cmd->text, sizeof(cmd->text), "%s", text + 4);
        reply_text(response, response_capacity, response_size,
                   send_command(s_provision_device, cmd) ? "ok" : "error queue");
        return ESP_OK;
    }
    int action = -1;
    if (strncmp(text, "press", 5) == 0) {
        action = 0;
    } else if (strncmp(text, "release", 7) == 0) {
        action = 1;
    }
    if (action < 0) {
        reply_text(response, response_capacity, response_size, "error bad_action");
        return ESP_OK;
    }
    app_device_event_t *event = new_event(EV_ACTION);
    if (event == NULL) {
        reply_text(response, response_capacity, response_size, "error no_mem");
        return ESP_OK;
    }
    event->action = action;
    post_event(s_provision_device, event);
    reply_text(response, response_capacity, response_size, "ok");
    return ESP_OK;
}

static bool load_boot_config(app_device_handle_t device)
{
    device->age_code = 24;
    snprintf(device->cloud_url, sizeof(device->cloud_url), "http://kidbot.example.com:8788");
    snprintf(device->lan_url, sizeof(device->lan_url), "http://192.168.1.100:8788");
    device->prefs = (app_kid_prefs_t){
        .theme = 0,
        .volume = APP_AUDIO_VOLUME_DEFAULT,
        .captions = true,
        .language = 1,
    };
    nvs_handle_t handle;
    if (nvs_open(APP_DEVICE_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    char base_url[256] = {0};
    char token[160] = {0};
    char device_id[64] = {0};
    char saved_url[128] = {0};
    const bool has_url = read_nvs_string(handle, APP_DEVICE_KEY_URL, base_url, sizeof(base_url));
    const bool has_token = read_nvs_string(handle, APP_DEVICE_KEY_TOKEN, token, sizeof(token));
    (void)read_nvs_string(handle, APP_DEVICE_KEY_ID, device_id, sizeof(device_id));
    if (read_nvs_string(handle, APP_DEVICE_KEY_CLOUD_URL, saved_url, sizeof(saved_url)) &&
        saved_url[0] != '\0') {
        snprintf(device->cloud_url, sizeof(device->cloud_url), "%s", saved_url);
    }
    if (read_nvs_string(handle, APP_DEVICE_KEY_LAN_URL, saved_url, sizeof(saved_url)) &&
        saved_url[0] != '\0') {
        snprintf(device->lan_url, sizeof(device->lan_url), "%s", saved_url);
    }
    uint8_t stored = 0;
    if (nvs_get_u8(handle, APP_DEVICE_KEY_AGE, &stored) == ESP_OK &&
        (stored == 24 || stored == 35 || stored == 46)) {
        device->age_code = stored;
    }
    if (nvs_get_u8(handle, APP_DEVICE_KEY_LANG, &stored) == ESP_OK &&
        (stored == 1 || stored == 2)) {
        device->prefs.language = stored;
    }
    if (nvs_get_u8(handle, APP_DEVICE_KEY_THEME, &stored) == ESP_OK &&
        stored < APP_KID_THEME_COUNT) {
        device->prefs.theme = stored;
    }
    if (nvs_get_u8(handle, APP_DEVICE_KEY_VOLUME, &stored) == ESP_OK && stored <= 100) {
        device->prefs.volume = stored;
    }
    if (nvs_get_u8(handle, APP_DEVICE_KEY_CAPTIONS, &stored) == ESP_OK) {
        device->prefs.captions = stored != 0;
    }
    nvs_close(handle);
    if (!has_url || !has_token) {
        return false;
    }
    snprintf(device->base_url, sizeof(device->base_url), "%s", base_url);
    const esp_err_t err = app_harness_init(&device->harness, base_url, token);
    memset(token, 0, sizeof(token));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Harness config rejected: %s", esp_err_to_name(err));
        device->harness = NULL;
        return false;
    }
    ESP_LOGI(TAG, "Harness client configured for %s (id=%s)", base_url, device_id);
    memset(base_url, 0, sizeof(base_url));
    memset(device_id, 0, sizeof(device_id));
    return true;
}

esp_err_t app_device_start(app_kid_handle_t kid, app_device_handle_t *out_handle)
{
    if (kid == NULL || out_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    app_device_handle_t device = calloc(1, sizeof(*device));
    if (device == NULL) {
        return ESP_ERR_NO_MEM;
    }
    device->kid = kid;
    device->command_queue = xQueueCreate(APP_DEVICE_CMD_QUEUE_DEPTH, sizeof(app_device_cmd_t *));
    device->event_queue = xQueueCreate(APP_DEVICE_EVENT_QUEUE_DEPTH, sizeof(app_device_event_t *));
    if (device->command_queue == NULL || device->event_queue == NULL) {
        free(device);
        return ESP_ERR_NO_MEM;
    }
    const bool configured = load_boot_config(device);
    (void)init_ai_button(device);
    if (app_audio_init(&device->audio) != ESP_OK) {
        ESP_LOGW(TAG, "audio unavailable; text-only fallback");
        device->audio = NULL;
    } else {
        (void)app_audio_set_volume(device->audio, device->prefs.volume);
    }
    if (xTaskCreate(worker_task, "app_device", APP_DEVICE_TASK_STACK, device,
                    APP_DEVICE_TASK_PRIO, &device->worker) != pdPASS) {
        free(device);
        return ESP_ERR_NO_MEM;
    }
    device->running = true;
    s_provision_device = device;
    if (s_restart_timer == NULL) {
        const esp_timer_create_args_t args = {
            .callback = restart_timer_callback,
            .name = "app_device_restart",
        };
        (void)esp_timer_create(&args, &s_restart_timer);
    }
    const esp_err_t rpc_err = esp_iris_rpc_register(APP_DEVICE_PROVISION_SERVICE_ID,
                                                    APP_DEVICE_PROVISION_METHOD_ID,
                                                    provision_rpc, NULL);
    if (rpc_err != ESP_OK) {
        ESP_LOGW(TAG, "provision RPC unavailable: %s", esp_err_to_name(rpc_err));
    }
    (void)esp_iris_rpc_register(APP_DEVICE_PROVISION_SERVICE_ID,
                                APP_DEVICE_ACTION_METHOD_ID, action_rpc, NULL);
    const app_kid_platform_t platform = {
        .ctx = device,
        .play_audio = platform_play_audio,
        .stop_audio = platform_stop_audio,
        .voice_start = platform_voice_start,
        .voice_stop = platform_voice_stop,
        .preview_volume = platform_preview_volume,
        .preferences_changed = platform_preferences_changed,
        .service_poll = platform_service_poll,
        .pair_request = platform_pair_request,
        .save_server_urls = platform_save_server_urls,
        .wifi_scan = platform_wifi_scan,
        .wifi_connect = platform_wifi_connect,
    };
    const esp_err_t err = app_kid_set_platform(kid, &platform);
    if (err != ESP_GSP_OK) {
        ESP_LOGW(TAG, "platform install failed (%d)", err);
    }
    post_service_status(device, configured, false, device->base_url,
                        configured ? "已连接" : "未配对");
    if (!configured) {
        ESP_LOGI(TAG, "Harness not provisioned; offline mode active until paired");
    }
    *out_handle = device;
    return ESP_OK;
}

void app_device_stop(app_device_handle_t *handle)
{
    if (handle == NULL || *handle == NULL) {
        return;
    }
    app_device_handle_t device = *handle;
    if (device->kid != NULL) {
        (void)app_kid_set_platform(device->kid, NULL);
    }
    if (device->command_queue != NULL) {
        app_device_cmd_t *sentinel = NULL;
        (void)xQueueSend(device->command_queue, &sentinel, 0);
    }
    for (unsigned i = 0; i < 100 && device->running; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (device->audio != NULL) {
        app_audio_stop(device->audio);
        app_audio_deinit(device->audio);
    }
    if (device->harness != NULL) {
        app_harness_deinit(device->harness);
    }
    free(device->thinking_wav);
    device->thinking_wav = NULL;
    device->thinking_wav_len = 0;
    if (device->command_queue != NULL) {
        vQueueDelete(device->command_queue);
    }
    if (device->event_queue != NULL) {
        vQueueDelete(device->event_queue);
    }
    if (s_provision_device == device) {
        s_provision_device = NULL;
    }
    free(device);
    *handle = NULL;
}

bool app_device_has_harness(app_device_handle_t handle)
{
    return handle != NULL && handle->harness != NULL;
}
