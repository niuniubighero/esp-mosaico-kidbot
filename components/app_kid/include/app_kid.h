// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque face/chat controller. Owned by the caller; lives until reboot on device. */
typedef struct app_kid *app_kid_handle_t;

#define APP_KID_MAX_SEGMENTS 8
#define APP_KID_TEXT_CAP 320
#define APP_KID_AUDIO_URL_CAP 320
#define APP_KID_SESSION_ID_CAP 64
#define APP_KID_THEME_COUNT 6
#define APP_KID_WIFI_AP_MAX 4

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool open;
} app_kid_wifi_ap_t;

/** All 32 Grok Ball lifecycle, emotion and agent presets (exact EMOTION_SEED order). */
typedef enum {
    /* Lifecycle (00..07) */
    APP_KID_EMOTION_SLEEPING = 0,     /**< 00 睡眠 (+ floating zzz) */
    APP_KID_EMOTION_WAKING,           /**< 01 唤醒 */
    APP_KID_EMOTION_IDLE,             /**< 02 待机放空 */
    APP_KID_EMOTION_CURIOUS,          /**< 03 好奇 */
    APP_KID_EMOTION_SPACING_OUT,      /**< 04 发呆 */
    APP_KID_EMOTION_BOOTING,          /**< 05 加载苏醒 */
    APP_KID_EMOTION_DORMANT,          /**< 06 休眠 */
    APP_KID_EMOTION_SHAKE_AWAKE,      /**< 07 抖动唤醒 */
    /* Emotions (10..21) */
    APP_KID_EMOTION_HAPPY,            /**< 10 开心 */
    APP_KID_EMOTION_PUZZLED,          /**< 11 疑惑 */
    APP_KID_EMOTION_DOWN,             /**< 12 失落 */
    APP_KID_EMOTION_SURPRISED,        /**< 13 惊讶 */
    APP_KID_EMOTION_SHY,              /**< 14 害羞 */
    APP_KID_EMOTION_TIRED,            /**< 15 疲惫 */
    APP_KID_EMOTION_FOCUSED,          /**< 16 专注 */
    APP_KID_EMOTION_PANICKED,         /**< 17 慌张 */
    APP_KID_EMOTION_RESIGNED,         /**< 18 无奈 */
    APP_KID_EMOTION_SATISFIED,        /**< 19 满意 */
    APP_KID_EMOTION_CONFUSED,         /**< 20 困惑 */
    APP_KID_EMOTION_ANGRY,            /**< 21 生气 */
    /* Agent states (30..41) */
    APP_KID_EMOTION_THINKING,         /**< 30 思考中 */
    APP_KID_EMOTION_RECEIVING,        /**< 31 接收任务 */
    APP_KID_EMOTION_BUSY,             /**< 32 处理中忙碌 */
    APP_KID_EMOTION_DONE,             /**< 33 任务完成 */
    APP_KID_EMOTION_ERROR,            /**< 34 出错 */
    APP_KID_EMOTION_LISTENING,        /**< 35 等待输入 */
    APP_KID_EMOTION_LOADING,          /**< 36 联网加载 */
    APP_KID_EMOTION_RECALLING,        /**< 37 复述回忆 */
    APP_KID_EMOTION_REFUSING,         /**< 38 拒绝/受限 */
    APP_KID_EMOTION_REPLYING,         /**< 39 输出回复 */
    APP_KID_EMOTION_SEARCHING,        /**< 40 检索资料 */
    APP_KID_EMOTION_POWERING_OFF,     /**< 41 停止终止 */
    APP_KID_EMOTION_COUNT
} app_kid_emotion_t;

/* Backwards-compatible aliases for original 10 mood constants. */
#define APP_KID_MOOD_CALM       APP_KID_EMOTION_IDLE
#define APP_KID_MOOD_CURIOUS    APP_KID_EMOTION_CURIOUS
#define APP_KID_MOOD_THINKING   APP_KID_EMOTION_THINKING
#define APP_KID_MOOD_HAPPY      APP_KID_EMOTION_HAPPY
#define APP_KID_MOOD_SURPRISED  APP_KID_EMOTION_SURPRISED
#define APP_KID_MOOD_EXCITED    APP_KID_EMOTION_DONE
#define APP_KID_MOOD_GENTLE     APP_KID_EMOTION_SHY
#define APP_KID_MOOD_EMPATHETIC APP_KID_EMOTION_DOWN
#define APP_KID_MOOD_PROUD      APP_KID_EMOTION_SATISFIED
#define APP_KID_MOOD_SLEEPY     APP_KID_EMOTION_SLEEPING
#define APP_KID_MOOD_COUNT      APP_KID_EMOTION_COUNT

typedef struct {
    char text[APP_KID_TEXT_CAP];
    uint8_t mood;                             /**< app_kid_emotion_t value. */
    char audio_url[APP_KID_AUDIO_URL_CAP];    /**< "" when there is no audio. */
} app_kid_segment_t;

typedef struct {
    char session_id[APP_KID_SESSION_ID_CAP];
    app_kid_segment_t segments[APP_KID_MAX_SEGMENTS];
    uint8_t segment_count;
} app_kid_turn_t;

typedef struct {
    uint8_t theme;      /**< 0 black, 1 white, 2 green, 3 yellow, 4 blue, 5 purple. */
    uint8_t volume;     /**< 0..100. */
    bool captions;      /**< Show the spoken text. */
    uint8_t language;   /**< 1 Chinese, 2 English (parent-controlled, UI strings only). */
} app_kid_prefs_t;

typedef struct {
    void *ctx;
    bool (*play_audio)(void *ctx, const char *audio_url, const char *text,
                       uint32_t sequence);
    void (*stop_audio)(void *ctx);
    void (*voice_start)(void *ctx);
    void (*voice_stop)(void *ctx, bool cancelled);
    void (*preview_volume)(void *ctx, uint8_t volume);
    void (*preferences_changed)(void *ctx, const app_kid_prefs_t *prefs);
    void (*service_poll)(void *ctx, app_kid_handle_t handle);
    void (*pair_request)(void *ctx, const char *base_url, const char *code);
    void (*save_server_urls)(void *ctx, const char *cloud_url, const char *lan_url);
    void (*wifi_scan)(void *ctx);
    void (*wifi_connect)(void *ctx, const char *ssid, const char *password);
} app_kid_platform_t;

typedef struct {
    uint8_t theme;
    uint8_t mood;
    uint8_t state;      /**< 0 idle, 1 listening, 2 thinking, 3 speaking. */
    uint8_t screen;     /**< 0 home, 1 settings. */
    uint8_t volume;
    bool captions;
    esp_gsp_err_t last_error;
} app_kid_snapshot_t;

/** Map any Grok Ball or legacy mood name (e.g. "happy", "puzzled", "calm") to index. */
uint8_t app_kid_emotion_from_name(const char *name);

esp_gsp_err_t app_kid_create(esp_gsp_handle_t ui, app_kid_handle_t *out_handle);
esp_gsp_err_t app_kid_destroy(app_kid_handle_t *handle);
esp_gsp_err_t app_kid_read(app_kid_handle_t handle, app_kid_snapshot_t *out_snapshot);
void app_kid_config_font(esp_gsp_config_t *config);
void app_kid_ai_button_event(app_kid_handle_t handle, bool pressed);
esp_gsp_err_t app_kid_set_platform(app_kid_handle_t handle, const app_kid_platform_t *platform);
void app_kid_deliver_turn(app_kid_handle_t handle, const app_kid_turn_t *turn);
void app_kid_deliver_error(app_kid_handle_t handle, const char *message);
void app_kid_deliver_audio_finished(app_kid_handle_t handle, uint32_t sequence, bool ok);
void app_kid_set_preferences(app_kid_handle_t handle, const app_kid_prefs_t *prefs);
void app_kid_set_service_status(app_kid_handle_t handle, bool connected, bool busy,
                                const char *base_url, const char *status_text);
void app_kid_set_server_urls(app_kid_handle_t handle, const char *cloud_url,
                             const char *lan_url);
void app_kid_set_wifi_status(app_kid_handle_t handle, uint8_t state, const char *ssid,
                             const char *ip, const char *status_text);
void app_kid_set_wifi_scan_results(app_kid_handle_t handle,
                                   const app_kid_wifi_ap_t *aps, uint8_t count);
void app_kid_set_battery_status(app_kid_handle_t handle, bool valid, uint8_t pct,
                                int16_t voltage_mv, bool charging, bool full);
void app_kid_programmatic_face(app_kid_handle_t handle, bool pressed);

#ifdef __cplusplus
}
#endif
