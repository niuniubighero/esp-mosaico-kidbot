// SPDX-License-Identifier: Apache-2.0
/* kidbot face/chat controller — full 32-preset C port of tycoding/grok-ball (MIT).
 *
 * Renders ONLY the two 48-point Grok Ball eye rings on a full-screen 480x480
 * ESP-GSP direct-draw Canvas with 16-level anti-aliasing, adapted cleanly for
 * the full-bleed 480x480 R60 display. Exception: 00 Sleeping renders subtle
 * rising italic "z z z" strokes in the upper-right area.
 */
#include "app_kid.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GSP_BUNDLE_ENABLE_RAW_IDS 1
#include "bundle_gsp.h"

#define KID_TICK_MS 33u                    /* ~30 Hz silky motion */
#define KID_DT (KID_TICK_MS / 1000.0f)
#define KID_HOLD_TALK_TICKS 12u            /* ~400 ms hold on face = talk */
#define KID_AI_LONG_TICKS 45u              /* ~1.5 s hold on AI button */
#define KID_AI_DETENT_SHOW_TICKS 9u        /* ~300 ms before detent starts */
#define KID_SETTINGS_IDLE_TICKS 600u       /* ~20 s idle on Control page */
#define KID_SETTINGS_PAIR_IDLE_TICKS 1350u /* ~45 s idle on Pairing page */
#define KID_CLOUD_HARNESS_URL "http://kidbot.example.com:8788"
#define KID_LAN_HARNESS_URL   "http://192.168.1.100:8788"
#define KID_BOOT_TICKS 36u                 /* ~1.2 s booting -> waking */
#define KID_SPACEOUT_TICKS 600u            /* 20 s idle -> brief spacing out */
#define KID_TIRED_TICKS 1350u              /* 45 s idle -> tired */
#define KID_DORMANT_TICKS 2250u            /* 75 s idle -> dormant */
#define KID_SLEEPY_TICKS 3150u             /* 105 s idle -> sleeping (+ zzz) */
#define KID_THINK_TIMEOUT_TICKS 1800u      /* ~60 s waiting for 3-min story + TTS */
#define KID_LISTEN_MAX_TICKS 420u          /* ~14 s recorder limit */
#define KID_TOGGLE_LISTEN_TICKS 300u       /* tap-to-talk auto-stop: ~10 s */
#define KID_REACTION_TICKS 95u             /* ~3.1 s tap showcase reaction */
#define KID_AFTER_SPEECH_TICKS 80u
#define KID_VOLUME_DEFAULT 70u

/* Full-screen 480x480 eye tuning (pure two-eye Grok Ball face):
 * - VIEW_SCALE 2.08x makes eyes bold & charismatic across the full 480x480 face.
 * - OFFSET_DAMP 0.30 keeps each ring's authentic gaze direction & spherical
 *   perspective without stranding the pair off in a screen corner. */
#define GROK_HEAD_C 114.2705f
#define GROK_EYE_HALF 21.0f
#define GROK_VIEW_SCALE 2.08f
#define GROK_OFFSET_DAMP 0.30f
#define GROK_CENTER_X 240.0f
#define GROK_CENTER_Y 222.0f
#define GROK_SAFE_MARGIN 40.0f
#define GROK_PI 3.14159265f
#define GROK_TAU 6.28318530f
#define GROK_DEG2RAD (GROK_PI / 180.0f)

#define KID_CAP_MAX_CHARS 160u
#define KID_CAP_BUF_BYTES 96u
#define KID_CAP_WIN_UNITS 28u

typedef enum { ST_IDLE = 0, ST_LISTEN, ST_THINK, ST_SPEAK } kid_state_t;
typedef enum { SCREEN_HOME = 0, SCREEN_SETTINGS } kid_screen_t;

typedef struct {
    uint32_t surface, ink, sub, card, accent, btn_fg;
} theme_rgb_t;

typedef struct {
    uint8_t target;  /* 0 body, 1 eyes, 2 left, 3 right */
    uint8_t prop;    /* 0 x, 1 y, 2 lookX, 3 lookY, 4 open, 5 scale, 6 rotate */
    uint8_t type;    /* 0 sine, 1 glance, 2 blink, 3 pulse, 4 jitter, 5 scan */
    float amp, period, phase, speed, decay, dur, phase_s;
} grok_anim_t;

typedef struct {
    float at_s;
    uint16_t flags;
    float bx, by, bscale, brot;
    float l_open, r_open, l_sc, r_sc, l_y, r_y;
} grok_seq_frame_t;

typedef struct {
    uint8_t pool[6];
    uint8_t pool_len;
    uint16_t pool_min_ms, pool_max_ms;
    float pool_speed;
    uint16_t blink_min_ms, blink_max_ms;
    float openness;
    uint8_t gaze;
    uint8_t zzz;
    float bx, by, brot, bscale, breathe;
    float lx, ly, lsx, lsy, lrot, llx, lly;
    float rx, ry, rsx, rsy, rrot, rlx, rly;
    uint8_t anim_count;
    grok_anim_t anims[3];
    uint8_t seq_count;
    uint8_t settle_mode; /* 0 base, 1 hold, 2 next */
    uint8_t settle_next;
    grok_seq_frame_t seq[6];
} grok_preset_t;

/* Generated from tools/build_scene.py (26x2x48 rings + all 32 EMOTION_SEED presets). */
#include "kid_face_data.inc"

#define KID_JOIN2_(a, b) a##b
#define KID_JOIN_(a, b) KID_JOIN2_(a, b)
#define KID_FONT_START KID_JOIN_(APP_KID_FONT_SYMBOL, _start)
#define KID_FONT_END KID_JOIN_(APP_KID_FONT_SYMBOL, _end)
extern const uint8_t KID_FONT_START[];
extern const uint8_t KID_FONT_END[];

typedef struct {
    float x, v, t;
} spring_t;

typedef struct {
    const char *zh;
    const char *en;
    uint8_t mood;
} mock_line_t;

static const mock_line_t k_mock[] = {
    {"你好呀，我是你的小伙伴！", "Hello! I am your little friend!", APP_KID_EMOTION_HAPPY},
    {"哇，好有趣呀，再多告诉我一点吧。", "Wow, that sounds fun! Tell me more.", APP_KID_EMOTION_CURIOUS},
    {"我在认真听哦，你真棒！", "I am listening. You are great!", APP_KID_EMOTION_SATISFIED},
    {"抱抱你，我会一直陪着你。", "A big hug. I am right here with you.", APP_KID_EMOTION_SHY},
    {"哎呀，真的吗？好惊讶！", "Oh my, really? What a surprise!", APP_KID_EMOTION_SURPRISED},
};
#define KID_MOCK_COUNT (sizeof(k_mock) / sizeof(k_mock[0]))

struct app_kid {
    esp_gsp_handle_t ui;
    void *timer;
    app_kid_platform_t platform;
    bool has_platform;
    app_kid_prefs_t prefs;
    uint8_t state;
    uint8_t screen;
    uint8_t mood;          /* Current app_kid_emotion_t */
    uint8_t preset;        /* Active preset 0..31 */
    bool boot_phase;
    bool waking_phase;
    bool error_confused;

    /* Grok Ball spring-driven eye state */
    float time_s;
    float preset_time_s;
    uint8_t ring_src;
    uint8_t ring_dst;
    uint8_t pool_cursor;
    float ring_from_x[2][KID_RING_PTS];
    float ring_from_y[2][KID_RING_PTS];
    spring_t ring_s;
    spring_t l_open_s, r_open_s;
    spring_t body_x_s, body_y_s, body_rot_s, body_scale_s;
    spring_t l_x_s, l_y_s, l_sx_s, l_sy_s, l_rot_s, l_lx_s, l_ly_s;
    spring_t r_x_s, r_y_s, r_sx_s, r_sy_s, r_rot_s, r_lx_s, r_ly_s;
    float next_pool_s;
    float next_blink_s;
    float blink_phase_s;
    bool blinking;
    bool double_blink;
    float zzz_alpha;

    /* Transformed 2 x 48 canvas-local eye polygons ready for draw_cb */
    float eye_vx[2][KID_RING_PTS];
    float eye_vy[2][KID_RING_PTS];
    int16_t eye_y0[2], eye_y1[2];
    bool eye_visible[2];
    uint16_t aa_lut[17];

    /* Smooth rolling UTF-8 subtitle ticker state (dual light/dark labels) */
    char cap_full[APP_KID_TEXT_CAP];
    uint16_t cap_offsets[KID_CAP_MAX_CHARS + 1u];
    uint16_t cap_char_count;
    uint16_t cap_win_start;
    uint32_t cap_next_tick;
    char caption_cur[KID_CAP_BUF_BYTES];
    bool caption_visible;

    uint32_t tick;
    uint32_t rng;
    bool pressed;
    bool talking_by_hold;
    uint32_t press_tick;
    bool toggle_listen;
    uint32_t listen_tick;
    bool ai_down;
    bool ai_consumed;
    bool detent_shown;
    uint32_t ai_tick;
    uint32_t last_touch_tick;
    uint32_t settings_tick;
    bool settings_closing;
    uint8_t settings_page;
    spring_t sheet_y_s;
    spring_t tab_x_s;
    spring_t cap_knob_x_s;
    spring_t theme_ring_x_s;
    int32_t last_sheet_y;
    int32_t last_tab_x;
    int32_t last_cap_x;
    int32_t last_ring_x;
    uint8_t srv_preset;        /* 0 cloud, 1 LAN, 2 custom */
    char cloud_url[128];
    char lan_url[128];
    char custom_url[128];
    char pair_code[8];
    uint8_t pair_code_len;
    bool svc_connected;
    bool svc_busy;
    char svc_status[64];
    bool sim_pair_pending;
    uint32_t sim_pair_tick;
    /* Wi-Fi state & scan cache */
    uint8_t wifi_state;        /* 0 off, 1 busy/connecting, 2 connected, 3 failed */
    char wifi_ssid[33];
    char wifi_ip[16];
    char wifi_status[64];
    app_kid_wifi_ap_t wifi_aps[APP_KID_WIFI_AP_MAX];
    uint8_t wifi_ap_count;
    bool wifi_scanning;
    bool sim_scan_pending;
    uint32_t sim_scan_tick;
    bool sim_wifi_pending;
    uint32_t sim_wifi_tick;
    /* Battery telemetry (BQ27220) */
    bool bat_valid;
    uint8_t bat_pct;
    int16_t bat_mv;
    bool bat_charging;
    bool bat_full;
    /* Shared keyboard modal */
    bool kb_open;
    uint8_t kb_mode;           /* 1 cloud URL, 2 LAN URL, 3 Wi-Fi SSID, 4 Wi-Fi pass */
    char kb_wifi_ssid[33];
    uint32_t reaction_until;
    uint32_t think_tick;
    uint32_t speech_end_tick;
    uint32_t caption_hide_tick;
    app_kid_turn_t turn;
    uint8_t seg_idx;
    bool waiting_audio;
    uint32_t audio_seq;
    uint32_t seg_end_tick;
    uint32_t mock_reply_tick;
    bool mock_reply_pending;
    unsigned mock_n;
    unsigned tap_n;
    esp_gsp_err_t last_error;
};

static void note(struct app_kid *s, esp_gsp_err_t err)
{
    if (err != ESP_GSP_OK) {
        s->last_error = err;
    }
}

static const char *tr(const struct app_kid *s, const char *zh, const char *en)
{
    return s->prefs.language == 2 ? en : zh;
}

static uint32_t rnd(struct app_kid *s)
{
    s->rng = s->rng * 1664525u + 1013904223u;
    return s->rng >> 8;
}

static float rnd_range(struct app_kid *s, float lo, float hi)
{
    const float u = (float)(rnd(s) & 0xFFFFu) / 65535.0f;
    return lo + (hi - lo) * u;
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void spring_init(spring_t *sp, float v)
{
    sp->x = v;
    sp->v = 0.0f;
    sp->t = v;
}

static void spring_step(spring_t *sp, float w, float z, float dt)
{
    const float h = dt * 0.25f;
    for (int i = 0; i < 4; ++i) {
        sp->v += (-2.0f * z * w * sp->v - w * w * (sp->x - sp->t)) * h;
        sp->x += sp->v * h;
    }
    if (!isfinite(sp->x) || !isfinite(sp->v)) {
        sp->x = sp->t;
        sp->v = 0.0f;
    }
}

static uint16_t pack_rgb565(uint32_t r, uint32_t g, uint32_t b)
{
    return (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
}

static void build_aa_lut(struct app_kid *s)
{
    const theme_rgb_t *t = &k_themes[s->prefs.theme % APP_KID_THEME_COUNT];
    const uint32_t br = (t->surface >> 16) & 0xFFu;
    const uint32_t bg = (t->surface >> 8) & 0xFFu;
    const uint32_t bb = t->surface & 0xFFu;
    const uint32_t fr = (t->ink >> 16) & 0xFFu;
    const uint32_t fg = (t->ink >> 8) & 0xFFu;
    const uint32_t fb = t->ink & 0xFFu;
    for (uint32_t a = 0; a <= 16u; ++a) {
        const uint32_t r = (br * (16u - a) + fr * a + 8u) / 16u;
        const uint32_t g = (bg * (16u - a) + fg * a + 8u) / 16u;
        const uint32_t b = (bb * (16u - a) + fb * a + 8u) / 16u;
        s->aa_lut[a] = pack_rgb565(r, g, b);
    }
}

uint8_t app_kid_emotion_from_name(const char *name)
{
    static const struct {
        const char *name;
        uint8_t id;
    } k_map[] = {
        /* 32 Grok Ball canonical names */
        {"sleeping", APP_KID_EMOTION_SLEEPING},
        {"waking", APP_KID_EMOTION_WAKING},
        {"idle", APP_KID_EMOTION_IDLE},
        {"curious", APP_KID_EMOTION_CURIOUS},
        {"spacing_out", APP_KID_EMOTION_SPACING_OUT},
        {"booting", APP_KID_EMOTION_BOOTING},
        {"dormant", APP_KID_EMOTION_DORMANT},
        {"shake_awake", APP_KID_EMOTION_SHAKE_AWAKE},
        {"happy", APP_KID_EMOTION_HAPPY},
        {"puzzled", APP_KID_EMOTION_PUZZLED},
        {"down", APP_KID_EMOTION_DOWN},
        {"surprised", APP_KID_EMOTION_SURPRISED},
        {"shy", APP_KID_EMOTION_SHY},
        {"tired", APP_KID_EMOTION_TIRED},
        {"focused", APP_KID_EMOTION_FOCUSED},
        {"panicked", APP_KID_EMOTION_PANICKED},
        {"resigned", APP_KID_EMOTION_RESIGNED},
        {"satisfied", APP_KID_EMOTION_SATISFIED},
        {"confused", APP_KID_EMOTION_CONFUSED},
        {"angry", APP_KID_EMOTION_ANGRY},
        {"thinking", APP_KID_EMOTION_THINKING},
        {"receiving", APP_KID_EMOTION_RECEIVING},
        {"busy", APP_KID_EMOTION_BUSY},
        {"done", APP_KID_EMOTION_DONE},
        {"error", APP_KID_EMOTION_ERROR},
        {"listening", APP_KID_EMOTION_LISTENING},
        {"loading", APP_KID_EMOTION_LOADING},
        {"recalling", APP_KID_EMOTION_RECALLING},
        {"refusing", APP_KID_EMOTION_REFUSING},
        {"replying", APP_KID_EMOTION_REPLYING},
        {"searching", APP_KID_EMOTION_SEARCHING},
        {"powering_off", APP_KID_EMOTION_POWERING_OFF},
        /* Backwards-compatible kidbot 10-mood aliases */
        {"calm", APP_KID_EMOTION_IDLE},
        {"excited", APP_KID_EMOTION_DONE},
        {"gentle", APP_KID_EMOTION_SHY},
        {"empathetic", APP_KID_EMOTION_DOWN},
        {"proud", APP_KID_EMOTION_SATISFIED},
        {"sleepy", APP_KID_EMOTION_SLEEPING},
    };
    if (name == NULL) {
        return APP_KID_EMOTION_IDLE;
    }
    for (unsigned i = 0; i < sizeof(k_map) / sizeof(k_map[0]); ++i) {
        if (strcmp(name, k_map[i].name) == 0) {
            return k_map[i].id;
        }
    }
    return APP_KID_EMOTION_IDLE;
}

/* ------------------------------------------- Grok Ball 32-preset engine */

static uint8_t desired_preset(const struct app_kid *s)
{
    if (s->boot_phase) {
        return APP_KID_EMOTION_BOOTING;
    }
    if (s->waking_phase) {
        return s->mood; /* WAKING or SHAKE_AWAKE */
    }
    if (s->error_confused) {
        return APP_KID_EMOTION_CONFUSED;
    }
    if (s->state == ST_LISTEN) {
        return APP_KID_EMOTION_LISTENING;
    }
    if (s->state == ST_THINK) {
        const uint32_t dt = s->tick - s->think_tick;
        if (dt < 20u) {
            return APP_KID_EMOTION_RECEIVING;
        }
        return APP_KID_EMOTION_THINKING;
    }
    if (s->state == ST_SPEAK && s->mood == APP_KID_EMOTION_IDLE) {
        return APP_KID_EMOTION_REPLYING;
    }
    return s->mood < KID_PRESET_COUNT ? s->mood : APP_KID_EMOTION_IDLE;
}

static void grok_switch_ring(struct app_kid *s, uint8_t next_ring)
{
    if (next_ring >= KID_RING_COUNT || next_ring == s->ring_dst) {
        return;
    }
    const float morph = clampf(s->ring_s.x, 0.0f, 1.0f);
    for (int e = 0; e < 2; ++e) {
        for (int i = 0; i < KID_RING_PTS; ++i) {
            const float ax = s->ring_from_x[e][i];
            const float ay = s->ring_from_y[e][i];
            const float bx_p = k_grok_rings[s->ring_dst][e][i][0] / KID_RING_SCALE;
            const float by_p = k_grok_rings[s->ring_dst][e][i][1] / KID_RING_SCALE;
            s->ring_from_x[e][i] = ax + (bx_p - ax) * morph;
            s->ring_from_y[e][i] = ay + (by_p - ay) * morph;
        }
    }
    s->ring_src = s->ring_dst;
    s->ring_dst = next_ring;
    s->ring_s.x = 0.0f;
    s->ring_s.v = 0.0f;
    s->ring_s.t = 1.0f;
}

static void grok_select_preset(struct app_kid *s, uint8_t preset, bool immediate)
{
    if (preset >= KID_PRESET_COUNT) {
        preset = APP_KID_EMOTION_IDLE;
    }
    if (!immediate && preset == s->preset) {
        return;
    }
    s->preset = preset;
    s->preset_time_s = 0.0f;
    s->pool_cursor = 0;
    const grok_preset_t *p = &k_presets[preset];
    if (immediate) {
        s->ring_src = p->pool[0];
        s->ring_dst = p->pool[0];
        for (int e = 0; e < 2; ++e) {
            for (int i = 0; i < KID_RING_PTS; ++i) {
                s->ring_from_x[e][i] = k_grok_rings[p->pool[0]][e][i][0] / KID_RING_SCALE;
                s->ring_from_y[e][i] = k_grok_rings[p->pool[0]][e][i][1] / KID_RING_SCALE;
            }
        }
        spring_init(&s->ring_s, 1.0f);
        spring_init(&s->l_open_s, p->openness);
        spring_init(&s->r_open_s, p->openness);
        spring_init(&s->body_x_s, p->bx);
        spring_init(&s->body_y_s, p->by);
        spring_init(&s->body_rot_s, p->brot);
        spring_init(&s->body_scale_s, p->bscale);
        spring_init(&s->l_x_s, p->lx);
        spring_init(&s->l_y_s, p->ly);
        spring_init(&s->l_sx_s, p->lsx);
        spring_init(&s->l_sy_s, p->lsy);
        spring_init(&s->l_rot_s, p->lrot);
        spring_init(&s->l_lx_s, p->llx);
        spring_init(&s->l_ly_s, p->lly);
        spring_init(&s->r_x_s, p->rx);
        spring_init(&s->r_y_s, p->ry);
        spring_init(&s->r_sx_s, p->rsx);
        spring_init(&s->r_sy_s, p->rsy);
        spring_init(&s->r_rot_s, p->rrot);
        spring_init(&s->r_lx_s, p->rlx);
        spring_init(&s->r_ly_s, p->rly);
    } else {
        grok_switch_ring(s, p->pool[0]);
    }
    s->next_pool_s = s->time_s + rnd_range(s, p->pool_min_ms * 0.001f, p->pool_max_ms * 0.001f);
    if (p->blink_min_ms > 0) {
        s->next_blink_s = s->time_s + rnd_range(s, p->blink_min_ms * 0.001f, p->blink_max_ms * 0.001f);
    } else {
        s->next_blink_s = 1e9f;
        s->blinking = false;
    }
}

static float eval_anim_wave(const grok_anim_t *a, float t, float pt)
{
    const float period = a->period > 0.05f ? a->period : 1.0f;
    switch (a->type) {
    case 0: /* sine */
        return a->amp * sinf(t * GROK_TAU / period + a->phase);
    case 1: { /* glance */
        const float v = sinf(fmodf(t, period) / period * GROK_TAU + a->phase);
        return a->amp * v * (0.65f + 0.35f * v * v);
    }
    case 2: { /* blink (open multiplier offset around 0 -> returns 0..-0.92) */
        const float ph = fmodf(t + a->phase_s, period);
        const float dur = a->dur > 0.05f ? a->dur : 0.35f;
        if (ph < dur) {
            return -0.90f * sinf(ph / dur * GROK_PI);
        }
        return 0.0f;
    }
    case 3: /* pulse */
        return a->amp * sinf(t * GROK_TAU / period + a->phase);
    case 4: { /* jitter */
        float env = 1.0f;
        if (a->decay > 0.01f) {
            env = clampf(1.0f - pt / a->decay, 0.0f, 1.0f);
        }
        const float w = t * a->speed * GROK_TAU;
        return a->amp * env * (0.6f * sinf(w) + 0.4f * sinf(w * 1.73f + 0.9f));
    }
    case 5: { /* scan (sawtooth/triangle sweep) */
        const float u = fmodf(t, period) / period;
        const float tri = u < 0.5f ? (u * 4.0f - 1.0f) : (3.0f - u * 4.0f);
        return a->amp * tri;
    }
    default:
        return 0.0f;
    }
}

static void grok_step_and_project(struct app_kid *s)
{
    s->time_s += KID_DT;
    s->preset_time_s += KID_DT;

    const uint8_t want_preset = desired_preset(s);
    if (want_preset != s->preset) {
        grok_select_preset(s, want_preset, false);
    }
    const grok_preset_t *p = &k_presets[s->preset];

    /* Smooth zzz fade ONLY in 00 Sleeping */
    const float z_target = p->zzz ? 1.0f : 0.0f;
    s->zzz_alpha += (z_target - s->zzz_alpha) * 0.10f;

    /* Pool ring cycling */
    if (p->pool_len > 1 && s->time_s >= s->next_pool_s) {
        s->pool_cursor = (uint8_t)((s->pool_cursor + 1u) % p->pool_len);
        grok_switch_ring(s, p->pool[s->pool_cursor]);
        s->next_pool_s = s->time_s + rnd_range(s, p->pool_min_ms * 0.001f, p->pool_max_ms * 0.001f);
    }

    /* Base targets from EMOTION_SEED */
    float bx = p->bx, by = p->by, brot = p->brot, bscale = p->bscale;
    float lx = p->lx, ly = p->ly, lsx = p->lsx, lsy = p->lsy, lrot = p->lrot, llx = p->llx, lly = p->lly;
    float rx = p->rx, ry = p->ry, rsx = p->rsx, rsy = p->rsy, rrot = p->rrot, rlx = p->rlx, rly = p->rly;
    float l_open = p->openness, r_open = p->openness;

    /* Keyframe sequence runner (01 Waking, 07 Shake Awake, 13 Surprised, 31 Receiving, 33 Done, 38 Refusing...) */
    if (p->seq_count > 0) {
        const float pt = s->preset_time_s;
        const float end_t = p->seq[p->seq_count - 1].at_s + 0.18f;
        if (pt >= end_t) {
            if (p->settle_mode == 2) {
                /* Transition to settle_next (e.g. Waking / Shake Awake -> Idle) */
                s->waking_phase = false;
                s->mood = p->settle_next;
                grok_select_preset(s, p->settle_next, false);
                p = &k_presets[s->preset];
                bx = p->bx; by = p->by; brot = p->brot; bscale = p->bscale;
                lx = p->lx; ly = p->ly; lsx = p->lsx; lsy = p->lsy; lrot = p->lrot; llx = p->llx; lly = p->lly;
                rx = p->rx; ry = p->ry; rsx = p->rsx; rsy = p->rsy; rrot = p->rrot; rlx = p->rlx; rly = p->rly;
                l_open = p->openness; r_open = p->openness;
            } else if (p->settle_mode == 1) {
                /* Hold final frame overrides */
                const grok_seq_frame_t *f = &p->seq[p->seq_count - 1];
                if (f->flags & (1u << 0)) bx = f->bx;
                if (f->flags & (1u << 1)) by = f->by;
                if (f->flags & (1u << 2)) bscale = f->bscale;
                if (f->flags & (1u << 3)) brot = f->brot;
                if (f->flags & (1u << 4)) l_open = f->l_open;
                if (f->flags & (1u << 5)) r_open = f->r_open;
                if (f->flags & (1u << 6)) { lsx = f->l_sc; lsy = f->l_sc; }
                if (f->flags & (1u << 7)) { rsx = f->r_sc; rsy = f->r_sc; }
                if (f->flags & (1u << 8)) ly = f->l_y;
                if (f->flags & (1u << 9)) ry = f->r_y;
            }
        } else {
            /* Active keyframe */
            int fi = 0;
            for (int i = 0; i < p->seq_count; ++i) {
                if (pt >= p->seq[i].at_s) {
                    fi = i;
                }
            }
            const grok_seq_frame_t *f = &p->seq[fi];
            if (f->flags & (1u << 0)) bx = f->bx;
            if (f->flags & (1u << 1)) by = f->by;
            if (f->flags & (1u << 2)) bscale = f->bscale;
            if (f->flags & (1u << 3)) brot = f->brot;
            if (f->flags & (1u << 4)) l_open = f->l_open;
            if (f->flags & (1u << 5)) r_open = f->r_open;
            if (f->flags & (1u << 6)) { lsx = f->l_sc; lsy = f->l_sc; }
            if (f->flags & (1u << 7)) { rsx = f->r_sc; rsy = f->r_sc; }
            if (f->flags & (1u << 8)) ly = f->l_y;
            if (f->flags & (1u << 9)) ry = f->r_y;
        }
    }

    /* Blink keyframes */
    if (p->blink_min_ms > 0) {
        if (!s->blinking && s->time_s >= s->next_blink_s) {
            s->blinking = true;
            s->blink_phase_s = 0.0f;
            s->double_blink = (rnd(s) % 100u) < 14u;
        }
        if (s->blinking) {
            s->blink_phase_s += KID_DT;
            const float bt = s->blink_phase_s;
            if (bt < 0.08f) {
                l_open = r_open = 0.05f;
            } else if (bt < 0.16f) {
                l_open = r_open = 1.08f;
            } else if (bt < 0.30f) {
                l_open = r_open = p->openness;
            } else if (s->double_blink && bt < 0.38f) {
                l_open = r_open = 0.05f;
            } else if (s->double_blink && bt < 0.48f) {
                l_open = r_open = p->openness;
            } else {
                s->blinking = false;
                s->next_blink_s = s->time_s +
                                  rnd_range(s, p->blink_min_ms * 0.001f, p->blink_max_ms * 0.001f);
            }
        }
    }

    /* Apply all declarative EMOTION_SEED anims */
    for (int i = 0; i < p->anim_count; ++i) {
        const grok_anim_t *a = &p->anims[i];
        const float v = eval_anim_wave(a, s->time_s, s->preset_time_s);
        if (a->target == 0) { /* body */
            if (a->prop == 0) bx += v;
            else if (a->prop == 1) by += v;
            else if (a->prop == 5) bscale += v;
            else if (a->prop == 6) brot += v;
        } else {
            const bool do_l = (a->target == 1 || a->target == 2);
            const bool do_r = (a->target == 1 || a->target == 3);
            if (a->prop == 0) { if (do_l) lx += v; if (do_r) rx += v; }
            else if (a->prop == 1) { if (do_l) ly += v; if (do_r) ry += v; }
            else if (a->prop == 2) { if (do_l) llx += v; if (do_r) rlx += v; }
            else if (a->prop == 3) { if (do_l) lly += v; if (do_r) rly += v; }
            else if (a->prop == 4) { if (do_l) l_open += v; if (do_r) r_open += v; }
            else if (a->prop == 5) {
                if (do_l) { lsx += v; lsy += v; }
                if (do_r) { rsx += v; rsy += v; }
            }
            else if (a->prop == 6) { if (do_l) lrot += v; if (do_r) rrot += v; }
        }
    }

    /* Speaking pulse overlay (from 39 Replying) */
    if (s->state == ST_SPEAK && s->preset != APP_KID_EMOTION_REPLYING) {
        const float pulse = 0.09f * sinf(s->time_s * GROK_TAU / 0.68f);
        lsx += pulse;
        lsy += pulse;
        rsx += pulse;
        rsy += pulse;
        by += 1.2f * sinf(s->time_s * GROK_TAU / 0.68f);
    }

    /* Built-in organic breathing & subtle micro-drift */
    const float bph = s->time_s * GROK_TAU / 3.6f;
    bscale += p->breathe * sinf(bph);
    by += p->breathe * 55.0f * sinf(bph + 0.6f);
    if (p->gaze) {
        llx += 1.4f * sinf(0.42f * s->time_s) + 0.5f * sinf(s->time_s);
        lly += 0.9f * sinf(0.58f * s->time_s);
        rlx += 1.4f * sinf(0.42f * s->time_s + 1.0f) + 0.5f * sinf(s->time_s + 2.0f);
        rly += 0.9f * sinf(0.58f * s->time_s + 1.0f);
    }

    /* Step critically damped springs */
    s->l_open_s.t = clampf(l_open, 0.04f, 2.0f);
    s->r_open_s.t = clampf(r_open, 0.04f, 2.0f);
    s->body_x_s.t = bx;
    s->body_y_s.t = by;
    s->body_rot_s.t = brot;
    s->body_scale_s.t = bscale;
    s->l_x_s.t = lx;  s->l_y_s.t = ly;  s->l_sx_s.t = lsx;  s->l_sy_s.t = lsy;
    s->l_rot_s.t = lrot; s->l_lx_s.t = llx; s->l_ly_s.t = lly;
    s->r_x_s.t = rx;  s->r_y_s.t = ry;  s->r_sx_s.t = rsx;  s->r_sy_s.t = rsy;
    s->r_rot_s.t = rrot; s->r_lx_s.t = rlx; s->r_ly_s.t = rly;

    spring_step(&s->ring_s, p->pool_speed, 1.0f, KID_DT);
    spring_step(&s->l_open_s, 26.0f, 1.0f, KID_DT);
    spring_step(&s->r_open_s, 26.0f, 1.0f, KID_DT);
    spring_step(&s->body_x_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->body_y_s, 8.0f, 1.0f, KID_DT);
    spring_step(&s->body_rot_s, 8.0f, 1.0f, KID_DT);
    spring_step(&s->body_scale_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->l_x_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->l_y_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->l_sx_s, 12.0f, 1.0f, KID_DT);
    spring_step(&s->l_sy_s, 12.0f, 1.0f, KID_DT);
    spring_step(&s->l_rot_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->l_lx_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->l_ly_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->r_x_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->r_y_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->r_sx_s, 12.0f, 1.0f, KID_DT);
    spring_step(&s->r_sy_s, 12.0f, 1.0f, KID_DT);
    spring_step(&s->r_rot_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->r_lx_s, 10.0f, 1.0f, KID_DT);
    spring_step(&s->r_ly_s, 10.0f, 1.0f, KID_DT);

    /* Morph 2 x 48 vertices and compute pair midpoint for balanced full-screen framing */
    const float morph = clampf(s->ring_s.x, 0.0f, 1.0f);
    float rx_pts[2][KID_RING_PTS], ry_pts[2][KID_RING_PTS];
    float base_x[2], base_y[2];
    for (int e = 0; e < 2; ++e) {
        float sx_sum = 0.0f, sy_sum = 0.0f;
        for (int i = 0; i < KID_RING_PTS; ++i) {
            const float ax = s->ring_from_x[e][i];
            const float ay = s->ring_from_y[e][i];
            const float bx_p = k_grok_rings[s->ring_dst][e][i][0] / KID_RING_SCALE;
            const float by_p = k_grok_rings[s->ring_dst][e][i][1] / KID_RING_SCALE;
            rx_pts[e][i] = ax + (bx_p - ax) * morph;
            ry_pts[e][i] = ay + (by_p - ay) * morph;
            sx_sum += rx_pts[e][i];
            sy_sum += ry_pts[e][i];
        }
        base_x[e] = sx_sum / KID_RING_PTS;
        base_y[e] = sy_sum / KID_RING_PTS;
    }

    /* Damp extreme baked spherical edge offsets so eyes feel grand & centered on 480x480 */
    const float pair_dx = (base_x[0] + base_x[1]) * 0.5f - GROK_HEAD_C;
    const float pair_dy = (base_y[0] + base_y[1]) * 0.5f - GROK_HEAD_C;
    const float shift_x = -pair_dx * (1.0f - GROK_OFFSET_DAMP);
    const float shift_y = -pair_dy * (1.0f - GROK_OFFSET_DAMP);

    const float b_rad = s->body_rot_s.x * GROK_DEG2RAD;
    const float b_cos = cosf(b_rad);
    const float b_sin = sinf(b_rad);
    const float b_sc = s->body_scale_s.x;
    const float b_dx = s->body_x_s.x;
    const float b_dy = s->body_y_s.x;

    float g_min_x = 1e9f, g_max_x = -1e9f, g_min_y = 1e9f, g_max_y = -1e9f;

    for (int e = 0; e < 2; ++e) {
        const float ex_pose = (e == 0) ? s->l_x_s.x : s->r_x_s.x;
        const float ey_pose = (e == 0) ? s->l_y_s.x : s->r_y_s.x;
        const float sx_base = (e == 0) ? s->l_sx_s.x : s->r_sx_s.x;
        const float sy_base = (e == 0) ? s->l_sy_s.x : s->r_sy_s.x;
        const float e_rot = ((e == 0) ? s->l_rot_s.x : s->r_rot_s.x) * GROK_DEG2RAD;
        const float lx_pose = (e == 0) ? s->l_lx_s.x : s->r_lx_s.x;
        const float ly_pose = (e == 0) ? s->l_ly_s.x : s->r_ly_s.x;
        const float open = clampf((e == 0) ? s->l_open_s.x : s->r_open_s.x, 0.04f, 2.2f);

        const float sy = clampf(sy_base * open, 0.04f, 2.2f);
        const float half_h = GROK_EYE_HALF * sy + 2.0f;
        const float ey0 = clampf(base_y[e] + shift_y + ey_pose + ly_pose, half_h,
                                 2.0f * GROK_HEAD_C - half_h);
        const float dy_h = ey0 - GROK_HEAD_C;
        const float hw_sq = GROK_HEAD_C * GROK_HEAD_C - dy_h * dy_h;
        const float hw = hw_sq > 144.0f ? sqrtf(hw_sq) : 12.0f;
        const float ox = (base_x[e] + shift_x - GROK_HEAD_C) + ex_pose + lx_pose;
        const float theta = clampf(ox / hw, -1.15f, 1.15f);
        const float cn = cosf(theta);
        if (cn <= 0.02f) {
            s->eye_visible[e] = false;
            continue;
        }
        s->eye_visible[e] = true;
        const float ex = GROK_HEAD_C + hw * sinf(theta) * 0.985f;
        const float dy_n = (ey0 - GROK_HEAD_C) / 130.0f;
        const float fy = sqrtf(clampf(1.0f - dy_n * dy_n * 0.22f, 0.2f, 1.0f));
        const float fx = sx_base * cn;
        const float fsy = sy * fy;
        const float ec = cosf(e_rot), es = sinf(e_rot);

        for (int i = 0; i < KID_RING_PTS; ++i) {
            const float ux = (rx_pts[e][i] - base_x[e]) * fx;
            const float uy = (ry_pts[e][i] - base_y[e]) * fsy;
            const float rx_l = ux * ec - uy * es;
            const float ry_l = ux * es + uy * ec;
            const float hx = ex + rx_l - GROK_HEAD_C;
            const float hy = ey0 + ry_l - GROK_HEAD_C;
            const float tx = (hx * b_cos - hy * b_sin) * b_sc + b_dx;
            const float ty = (hx * b_sin + hy * b_cos) * b_sc + b_dy;
            const float cx = GROK_CENTER_X + tx * GROK_VIEW_SCALE;
            const float cy = GROK_CENTER_Y + ty * GROK_VIEW_SCALE;
            s->eye_vx[e][i] = cx;
            s->eye_vy[e][i] = cy;
            if (cx < g_min_x) g_min_x = cx;
            if (cx > g_max_x) g_max_x = cx;
            if (cy < g_min_y) g_min_y = cy;
            if (cy > g_max_y) g_max_y = cy;
        }
    }

    /* Soft clamp the entire pair inside the R60 display safe margin */
    float nudge_x = 0.0f, nudge_y = 0.0f;
    if (g_min_x < GROK_SAFE_MARGIN) nudge_x = GROK_SAFE_MARGIN - g_min_x;
    else if (g_max_x > KID_CANVAS_W - GROK_SAFE_MARGIN) nudge_x = (KID_CANVAS_W - GROK_SAFE_MARGIN) - g_max_x;
    if (g_min_y < GROK_SAFE_MARGIN) nudge_y = GROK_SAFE_MARGIN - g_min_y;
    else if (g_max_y > KID_CANVAS_H - GROK_SAFE_MARGIN - 36.0f) nudge_y = (KID_CANVAS_H - GROK_SAFE_MARGIN - 36.0f) - g_max_y;

    for (int e = 0; e < 2; ++e) {
        if (!s->eye_visible[e]) continue;
        float min_y = 1e9f, max_y = -1e9f;
        for (int i = 0; i < KID_RING_PTS; ++i) {
            s->eye_vx[e][i] += nudge_x;
            s->eye_vy[e][i] += nudge_y;
            if (s->eye_vy[e][i] < min_y) min_y = s->eye_vy[e][i];
            if (s->eye_vy[e][i] > max_y) max_y = s->eye_vy[e][i];
        }
        s->eye_y0[e] = (int16_t)clampi((int)floorf(min_y), 0, KID_CANVAS_H - 1);
        s->eye_y1[e] = (int16_t)clampi((int)ceilf(max_y), 0, KID_CANVAS_H - 1);
    }
}

/* Rounded-capsule distance helper for the special 00 Sleeping "z z z" particles. */
static float capsule_dist(float px, float py, float x0, float y0, float x1, float y1)
{
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len2 = dx * dx + dy * dy;
    float t = len2 > 1e-4f ? ((px - x0) * dx + (py - y0) * dy) / len2 : 0.0f;
    t = clampf(t, 0.0f, 1.0f);
    const float cx = x0 + dx * t;
    const float cy = y0 + dy * t;
    return sqrtf((px - cx) * (px - cx) + (py - cy) * (py - cy));
}

static void draw_zzz_row(uint16_t *dst, int sx, int sw, int gy,
                         float time_s, float zzz_alpha, const uint16_t aa_lut[17])
{
    /* 3 staggered floating rounded italic "z" glyphs rising in the upper-right safe area.
     * Evaluating min-distance across all 3 segments keeps glyph corners seamless. */
    static const float k_period = 3.2f;
    const float py = (float)gy + 0.5f;
    for (int k = 0; k < 3; ++k) {
        const float u = fmodf(time_s + k * (k_period / 3.0f), k_period) / k_period;
        const float fade = u < 0.16f ? (u / 0.16f) : (u > 0.76f ? (1.0f - u) / 0.24f : 1.0f);
        const float a = clampf(fade, 0.0f, 1.0f) * 0.94f * zzz_alpha;
        if (a <= 0.03f) {
            continue;
        }
        const float cx = 294.0f + u * 68.0f + sinf(u * GROK_TAU) * 5.0f;
        const float cy = 188.0f - u * 92.0f;
        const float sz = 16.0f + u * 16.0f;
        const float hw = sz * 0.44f;
        const float hh = sz * 0.48f;
        const float slant = sz * 0.14f;
        const float r = 2.1f + u * 1.2f;
        const float y_tl = cy - hh, y_bl = cy + hh;
        if (py < y_tl - r - 1.5f || py > y_bl + r + 1.5f) {
            continue;
        }
        const float x_tl = cx - hw + slant;
        const float x_tr = cx + hw + slant;
        const float x_bl = cx - hw - slant;
        const float x_br = cx + hw - slant;
        const float pad = r + 1.5f;
        const int ix0 = clampi((int)floorf(x_bl - pad) - sx, 0, sw - 1);
        const int ix1 = clampi((int)ceilf(x_tr + pad) - sx, 0, sw - 1);
        for (int col = ix0; col <= ix1; ++col) {
            const float px = (float)(sx + col) + 0.5f;
            float d = capsule_dist(px, py, x_tl, y_tl, x_tr, y_tl);
            const float d2 = capsule_dist(px, py, x_tr, y_tl, x_bl, y_bl);
            const float d3 = capsule_dist(px, py, x_bl, y_bl, x_br, y_bl);
            if (d2 < d) d = d2;
            if (d3 < d) d = d3;
            if (d < r + 0.8f) {
                const float cov = clampf(r + 0.5f - d, 0.0f, 1.0f) * a;
                const uint8_t idx = (uint8_t)clampi((int)(cov * 16.0f + 0.5f), 0, 16);
                if (idx > 0u) {
                    dst[col] = aa_lut[idx];
                }
            }
        }
    }
}

/* 16-level anti-aliased scanline rasterizer for the two 48-pt convex eyes. */
static void face_canvas_draw_cb(const esp_gsp_canvas_surface_t *surface, void *user_ctx)
{
    struct app_kid *s = user_ctx;
    if (surface == NULL || surface->pixels == NULL || s == NULL) {
        return;
    }
    const uint16_t bg = s->aa_lut[0];
    const uint16_t fg = s->aa_lut[16];
    const int sx = (int)surface->x;
    const int sy = (int)surface->y;
    const int sw = (int)surface->width;
    const int sh = (int)surface->height;
    uint8_t *base_ptr = (uint8_t *)surface->pixels;
    static const float sub_y[4] = {0.125f, 0.375f, 0.625f, 0.875f};

    for (int row = 0; row < sh; ++row) {
        const int gy = sy + row;
        uint16_t *dst = (uint16_t *)(base_ptr + (size_t)row * surface->stride_bytes);
        for (int col = 0; col < sw; ++col) {
            dst[col] = bg;
        }
        for (int e = 0; e < 2; ++e) {
            if (!s->eye_visible[e] || gy < s->eye_y0[e] || gy > s->eye_y1[e]) {
                continue;
            }
            const float *vx = s->eye_vx[e];
            const float *vy = s->eye_vy[e];
            uint8_t cov[KID_CANVAS_W];
            int dirty_x0 = sw;
            int dirty_x1 = -1;

            for (int sub = 0; sub < 4; ++sub) {
                const float y = (float)gy + sub_y[sub];
                float xs[16];
                int hits = 0;
                for (int i = 0; i < KID_RING_PTS; ++i) {
                    const int j = (i + 1 == KID_RING_PTS) ? 0 : i + 1;
                    const float y0 = vy[i], y1 = vy[j];
                    if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y)) {
                        if (hits < 16) {
                            xs[hits++] = vx[i] + (y - y0) * (vx[j] - vx[i]) / (y1 - y0);
                        }
                    }
                }
                if (hits < 2) {
                    continue;
                }
                /* Insertion-sort intersections for exact even-odd fill (supports concave smile arcs!) */
                for (int i = 1; i < hits; ++i) {
                    const float key = xs[i];
                    int k = i - 1;
                    while (k >= 0 && xs[k] > key) {
                        xs[k + 1] = xs[k];
                        --k;
                    }
                    xs[k + 1] = key;
                }
                const int pairs = hits / 2;
                for (int p = 0; p < pairs; ++p) {
                    const float x_min = xs[p * 2];
                    const float x_max = xs[p * 2 + 1];
                    if (x_max <= x_min) {
                        continue;
                    }
                    const int ix0 = clampi((int)floorf(x_min) - sx, 0, sw - 1);
                    const int ix1 = clampi((int)ceilf(x_max) - sx, 0, sw - 1);
                    if (ix0 < dirty_x0) {
                        for (int k = ix0; k < dirty_x0; ++k) cov[k] = 0;
                        dirty_x0 = ix0;
                    }
                    if (ix1 > dirty_x1) {
                        for (int k = dirty_x1 + 1; k <= ix1; ++k) cov[k] = 0;
                        dirty_x1 = ix1;
                    }
                    for (int col = ix0; col <= ix1; ++col) {
                        const float px0 = (float)(sx + col);
                        const float px1 = px0 + 1.0f;
                        const float ov0 = x_min > px0 ? x_min : px0;
                        const float ov1 = x_max < px1 ? x_max : px1;
                        if (ov1 > ov0) {
                            const uint8_t add = (uint8_t)clampi((int)((ov1 - ov0) * 4.0f + 0.5f), 0, 4);
                            cov[col] = (uint8_t)(cov[col] + add);
                        }
                    }
                }
            }
            for (int col = dirty_x0; col <= dirty_x1; ++col) {
                const uint8_t c = cov[col];
                if (c >= 16u) dst[col] = fg;
                else if (c > 0u) dst[col] = s->aa_lut[c];
            }
        }
        /* Special exception: floating zzz ONLY in 00 Sleeping */
        if (s->zzz_alpha > 0.02f && gy >= 60 && gy <= 220) {
            draw_zzz_row(dst, sx, sw, gy, s->time_s, s->zzz_alpha, s->aa_lut);
        }
    }
}

/* ---------------------------------------------------------------- caption */

static size_t utf8_char_len(unsigned char c)
{
    if ((c & 0x80u) == 0u) return 1u;
    if ((c & 0xE0u) == 0xC0u) return 2u;
    if ((c & 0xF0u) == 0xE0u) return 3u;
    if ((c & 0xF8u) == 0xF0u) return 4u;
    return 1u;
}

static void caption_flow_clear(struct app_kid *s)
{
    s->cap_char_count = 0;
    s->cap_win_start = 0;
    s->cap_next_tick = 0;
}

static void caption_show_raw(struct app_kid *s, const char *text)
{
    if (!s->prefs.captions || text == NULL || text[0] == '\0') {
        return;
    }
    snprintf(s->caption_cur, sizeof(s->caption_cur), "%s", text);
    s->caption_visible = true;
    const bool use_light = (s->prefs.theme == 0u);
    if (use_light) {
        note(s, gsp_kid_caption_text_dark_set_visible(s->ui, false));
        note(s, gsp_kid_caption_text_light_set_text(s->ui, text));
        note(s, gsp_kid_caption_text_light_set_visible(s->ui, true));
    } else {
        note(s, gsp_kid_caption_text_light_set_visible(s->ui, false));
        note(s, gsp_kid_caption_text_dark_set_text(s->ui, text));
        note(s, gsp_kid_caption_text_dark_set_visible(s->ui, true));
    }
}

static void caption_show(struct app_kid *s, const char *text)
{
    caption_flow_clear(s);
    caption_show_raw(s, text);
}

static unsigned utf8_char_units(const char *p, size_t n)
{
    (void)p;
    return n >= 3u ? 2u : 1u;
}

static void caption_emit_window(struct app_kid *s)
{
    if (s->cap_char_count == 0u) {
        return;
    }
    uint16_t end_idx = s->cap_win_start;
    unsigned units = 0;
    while (end_idx < s->cap_char_count) {
        const size_t b0 = s->cap_offsets[end_idx];
        const size_t b1 = s->cap_offsets[end_idx + 1u];
        const size_t step = b1 - b0;
        const unsigned w = utf8_char_units(s->cap_full + b0, step);
        if (end_idx > s->cap_win_start &&
            (units + w > KID_CAP_WIN_UNITS || (b1 - s->cap_offsets[s->cap_win_start]) >= KID_CAP_BUF_BYTES - 1u)) {
            break;
        }
        units += w;
        ++end_idx;
    }
    const size_t start_b = s->cap_offsets[s->cap_win_start];
    size_t len = s->cap_offsets[end_idx] - start_b;
    if (len >= KID_CAP_BUF_BYTES) {
        len = KID_CAP_BUF_BYTES - 1u;
    }
    char slice[KID_CAP_BUF_BYTES];
    memcpy(slice, s->cap_full + start_b, len);
    slice[len] = '\0';
    caption_show_raw(s, slice);
}

/* Smooth rolling UTF-8 subtitle ticker aligned with speech pace (~4 CJK chars/sec) */
static void caption_flow_start(struct app_kid *s, const char *text)
{
    caption_flow_clear(s);
    if (!s->prefs.captions || text == NULL || text[0] == '\0') {
        return;
    }
    snprintf(s->cap_full, sizeof(s->cap_full), "%s", text);
    const size_t total = strlen(s->cap_full);
    size_t pos = 0;
    while (pos < total && s->cap_char_count < KID_CAP_MAX_CHARS) {
        s->cap_offsets[s->cap_char_count++] = (uint16_t)pos;
        const size_t clen = utf8_char_len((unsigned char)s->cap_full[pos]);
        pos += (pos + clen <= total) ? clen : (total - pos);
    }
    s->cap_offsets[s->cap_char_count] = (uint16_t)pos;
    s->cap_win_start = 0;
    caption_emit_window(s);
    /* Hold briefly at start of sentence so first words are effortless to read */
    s->cap_next_tick = s->tick + 22u;
}

static bool caption_window_reaches_end(const struct app_kid *s)
{
    uint16_t idx = s->cap_win_start;
    unsigned units = 0;
    while (idx < s->cap_char_count) {
        const size_t b0 = s->cap_offsets[idx];
        const size_t b1 = s->cap_offsets[idx + 1u];
        const unsigned w = utf8_char_units(s->cap_full + b0, b1 - b0);
        if (idx > s->cap_win_start && units + w > KID_CAP_WIN_UNITS) {
            return false;
        }
        units += w;
        ++idx;
    }
    return true;
}

static void caption_flow_tick(struct app_kid *s)
{
    if (!s->prefs.captions || s->cap_char_count == 0u) {
        return;
    }
    if (caption_window_reaches_end(s) || s->tick < s->cap_next_tick) {
        return;
    }
    /* Advance smoothly by 1 CJK char (or 2 ASCII chars) every ~9 ticks (~0.30s) */
    const size_t b0 = s->cap_offsets[s->cap_win_start];
    const size_t b1 = s->cap_offsets[s->cap_win_start + 1u];
    const bool is_ascii = (b1 - b0) < 3u;
    s->cap_win_start = (uint16_t)(s->cap_win_start + ((is_ascii && s->cap_win_start + 2u <= s->cap_char_count) ? 2u : 1u));
    caption_emit_window(s);
    s->cap_next_tick = s->tick + 9u;
}

static void caption_hide(struct app_kid *s)
{
    caption_flow_clear(s);
    s->caption_visible = false;
    note(s, gsp_kid_caption_text_light_set_visible(s->ui, false));
    note(s, gsp_kid_caption_text_dark_set_visible(s->ui, false));
    s->caption_hide_tick = 0;
}

/* ------------------------------------------------------------------ theme */

static void theme_apply(struct app_kid *s)
{
    const theme_rgb_t *t = &k_themes[s->prefs.theme % APP_KID_THEME_COUNT];
    build_aa_lut(s);
    note(s, gsp_kid_theme_set_surface_rgb888(s->ui, t->surface));
    note(s, gsp_kid_theme_set_ink_rgb888(s->ui, t->ink));
    const int32_t ring_tx =
        KID_THEME_DOT_X0 + (int32_t)s->prefs.theme * KID_THEME_DOT_STRIDE - KID_THEME_RING_PAD;
    s->theme_ring_x_s.t = (float)ring_tx;
    if (s->screen == SCREEN_SETTINGS) {
        note(s, gsp_kid_theme_ring_set_x(s->ui, ring_tx));
        s->last_ring_x = ring_tx;
    }
    if (s->caption_visible) {
        caption_show_raw(s, s->caption_cur);
    }
    if (s->screen == SCREEN_HOME) {
        note(s, esp_gsp_canvas_invalidate(s->ui, GSP_KID_BIND_FACE_CANVAS));
    }
}

static void caption_toggle_apply(struct app_kid *s)
{
    const int32_t knob_tx = s->prefs.captions ? KID_CAP_KNOB_ON_X : KID_CAP_KNOB_OFF_X;
    s->cap_knob_x_s.t = (float)knob_tx;
    if (s->screen != SCREEN_SETTINGS) {
        return;
    }
    note(s, gsp_kid_cap_track_on_set_visible(s->ui, s->prefs.captions));
    note(s, gsp_kid_cap_track_off_set_visible(s->ui, !s->prefs.captions));
}

static void volume_apply(struct app_kid *s)
{
    if (s->screen != SCREEN_SETTINGS) {
        return;
    }
    char text[12];
    snprintf(text, sizeof(text), "%u%%", (unsigned)s->prefs.volume);
    note(s, gsp_kid_set_vol_value_set_text(s->ui, text));
}

static const int32_t k_tab_xs[4] = {KID_TAB_X0, KID_TAB_X1, KID_TAB_X2, KID_TAB_X3};
static const char *k_theme_names[APP_KID_THEME_COUNT] = {
    "Grok 黑", "纯白", "绿色", "黄色", "蓝色", "紫色",
};

static void strip_url_scheme(const char *url, char *out, size_t cap);

static const char *active_pair_url(const struct app_kid *s)
{
    if (s->srv_preset == 1u) {
        return s->lan_url[0] != '\0' ? s->lan_url : KID_LAN_HARNESS_URL;
    }
    if (s->srv_preset == 2u && s->custom_url[0] != '\0') {
        return s->custom_url;
    }
    return s->cloud_url[0] != '\0' ? s->cloud_url : KID_CLOUD_HARNESS_URL;
}

static const char *active_pair_preset_label(const struct app_kid *s)
{
    if (s->srv_preset == 1u) {
        return "局域网";
    }
    if (s->srv_preset == 2u && s->custom_url[0] != '\0') {
        return "自定义";
    }
    return "云端";
}

static void battery_refresh(struct app_kid *s)
{
    bool valid = s->bat_valid;
    uint8_t pct = s->bat_pct;
    int16_t mv = s->bat_mv;
    bool charging = s->bat_charging;
    bool full = s->bat_full;
#ifndef ESP_PLATFORM
    if (!valid && !s->has_platform) {
        valid = true;
        pct = 85u;
        mv = 4080;
        charging = false;
        full = false;
    }
#endif
    if (!valid) {
        note(s, gsp_kid_ov_bat_dot_ok_set_visible(s->ui, false));
        note(s, gsp_kid_ov_bat_dot_chg_set_visible(s->ui, false));
        note(s, gsp_kid_ov_bat_dot_warn_set_visible(s->ui, true));
        note(s, gsp_kid_ov_bat_pct_set_text(s->ui, "--%"));
        note(s, gsp_kid_ov_bat_meta_set_text(s->ui, "暂不可用"));
        note(s, gsp_kid_ov_bat_seg_0_set_visible(s->ui, false));
        note(s, gsp_kid_ov_bat_seg_1_set_visible(s->ui, false));
        note(s, gsp_kid_ov_bat_seg_2_set_visible(s->ui, false));
        note(s, gsp_kid_ov_bat_seg_3_set_visible(s->ui, false));
        note(s, gsp_kid_ov_bat_seg_low_set_visible(s->ui, false));
        return;
    }
    if (pct > 100u) {
        pct = 100u;
    }
    const bool is_low = !charging && !full && (pct <= 20u);
    note(s, gsp_kid_ov_bat_dot_chg_set_visible(s->ui, charging));
    note(s, gsp_kid_ov_bat_dot_warn_set_visible(s->ui, is_low));
    note(s, gsp_kid_ov_bat_dot_ok_set_visible(s->ui, !charging && !is_low));

    char pct_txt[12];
    snprintf(pct_txt, sizeof(pct_txt), "%u%%", (unsigned)pct);
    note(s, gsp_kid_ov_bat_pct_set_text(s->ui, pct_txt));

    const char *state_txt = full ? "已充满" : (charging ? "充电中" : (is_low ? "低电量" : "放电中"));
    char meta[36];
    if (mv > 0) {
        const unsigned v_int = (unsigned)(mv / 1000);
        const unsigned v_dec = (unsigned)((mv % 1000) / 10);
        snprintf(meta, sizeof(meta), "%s · %u.%02uV", state_txt, v_int, v_dec);
    } else {
        snprintf(meta, sizeof(meta), "%s", state_txt);
    }
    note(s, gsp_kid_ov_bat_meta_set_text(s->ui, meta));

    note(s, gsp_kid_ov_bat_seg_low_set_visible(s->ui, is_low && pct > 0u));
    note(s, gsp_kid_ov_bat_seg_0_set_visible(s->ui, !is_low && pct >= 10u));
    note(s, gsp_kid_ov_bat_seg_1_set_visible(s->ui, pct >= 35u));
    note(s, gsp_kid_ov_bat_seg_2_set_visible(s->ui, pct >= 60u));
    note(s, gsp_kid_ov_bat_seg_3_set_visible(s->ui, pct >= 85u));
}

static void overview_refresh(struct app_kid *s)
{
    battery_refresh(s);
    /* Wi-Fi card */
    const bool w_ok = (s->wifi_state == 2u);
    const bool w_busy = (s->wifi_state == 1u) || s->wifi_scanning;
    note(s, gsp_kid_ov_wifi_dot_ok_set_visible(s->ui, !w_busy && w_ok));
    note(s, gsp_kid_ov_wifi_dot_busy_set_visible(s->ui, w_busy));
    note(s, gsp_kid_ov_wifi_dot_warn_set_visible(s->ui, !w_busy && !w_ok));
    if (w_ok && s->wifi_ssid[0] != '\0') {
        char st[72];
        snprintf(st, sizeof(st), "已连接 · %s", s->wifi_ssid);
        note(s, gsp_kid_ov_wifi_status_set_text(s->ui, st));
        note(s, gsp_kid_ov_wifi_ip_set_text(s->ui, s->wifi_ip[0] != '\0' ? s->wifi_ip : "已获取 IP"));
    } else if (w_busy) {
        note(s, gsp_kid_ov_wifi_status_set_text(s->ui, s->wifi_scanning ? "正在扫描…" : "连接中…"));
        note(s, gsp_kid_ov_wifi_ip_set_text(s->ui, s->wifi_ssid[0] != '\0' ? s->wifi_ssid : "点击查看列表"));
    } else {
        note(s, gsp_kid_ov_wifi_status_set_text(s->ui, s->wifi_status[0] != '\0' ? s->wifi_status : "未连接"));
        note(s, gsp_kid_ov_wifi_ip_set_text(s->ui, "点击扫描并连接网络"));
    }

    /* Harness service card */
    const bool s_busy = s->svc_busy;
    const bool s_ok = !s_busy && s->svc_connected;
    note(s, gsp_kid_ov_svc_dot_ok_set_visible(s->ui, s_ok));
    note(s, gsp_kid_ov_svc_dot_busy_set_visible(s->ui, s_busy));
    note(s, gsp_kid_ov_svc_dot_warn_set_visible(s->ui, !s_ok && !s_busy));
    const char *st = s->svc_status[0] != '\0'
                         ? s->svc_status
                         : (s_busy ? "正在配对…" : (s_ok ? "已连接" : "未配对"));
    note(s, gsp_kid_ov_svc_status_set_text(s->ui, st));
    char url_disp[128];
    strip_url_scheme(active_pair_url(s), url_disp, sizeof(url_disp));
    char host_line[160];
    snprintf(host_line, sizeof(host_line), "%s · %s", active_pair_preset_label(s), url_disp);
    note(s, gsp_kid_ov_svc_host_set_text(s->ui, host_line));

    /* Quick control tiles */
    char vol_line[24];
    snprintf(vol_line, sizeof(vol_line), "音量 %u%%", (unsigned)s->prefs.volume);
    note(s, gsp_kid_ov_vol_text_set_text(s->ui, vol_line));
    note(s, gsp_kid_ov_cap_text_set_text(s->ui, s->prefs.captions ? "字幕 已开启" : "字幕 已关闭"));
    note(s, gsp_kid_ov_theme_text_set_text(s->ui, k_theme_names[s->prefs.theme % APP_KID_THEME_COUNT]));
}

static void wifi_refresh(struct app_kid *s)
{
    const bool w_ok = (s->wifi_state == 2u);
    const bool w_busy = (s->wifi_state == 1u) || s->wifi_scanning;
    note(s, gsp_kid_wifi_dot_ok_set_visible(s->ui, !w_busy && w_ok));
    note(s, gsp_kid_wifi_dot_busy_set_visible(s->ui, w_busy));
    note(s, gsp_kid_wifi_dot_warn_set_visible(s->ui, !w_busy && !w_ok));
    if (s->wifi_scanning) {
        note(s, gsp_kid_wifi_status_label_set_text(s->ui, "扫描中…"));
    } else if (w_ok) {
        note(s, gsp_kid_wifi_status_label_set_text(s->ui, "已连接"));
    } else if (s->wifi_state == 1u) {
        note(s, gsp_kid_wifi_status_label_set_text(s->ui, "连接中…"));
    } else if (s->wifi_state == 3u) {
        note(s, gsp_kid_wifi_status_label_set_text(s->ui, "连接失败"));
    } else {
        note(s, gsp_kid_wifi_status_label_set_text(s->ui, "未连接"));
    }
    if (w_ok && s->wifi_ip[0] != '\0') {
        char cur[64];
        snprintf(cur, sizeof(cur), "%s · %s", s->wifi_ssid, s->wifi_ip);
        note(s, gsp_kid_wifi_cur_label_set_text(s->ui, cur));
    } else if (s->wifi_ssid[0] != '\0') {
        note(s, gsp_kid_wifi_cur_label_set_text(s->ui, s->wifi_ssid));
    } else {
        note(s, gsp_kid_wifi_cur_label_set_text(s->ui, "点击扫描附近网络"));
    }

    typedef esp_err_t (*set_text_fn_t)(esp_gsp_handle_t, const char *);
    static const set_text_fn_t ssid_fns[APP_KID_WIFI_AP_MAX] = {
        gsp_kid_wifi_ap_ssid_0_set_text, gsp_kid_wifi_ap_ssid_1_set_text,
        gsp_kid_wifi_ap_ssid_2_set_text, gsp_kid_wifi_ap_ssid_3_set_text,
    };
    static const set_text_fn_t meta_fns[APP_KID_WIFI_AP_MAX] = {
        gsp_kid_wifi_ap_meta_0_set_text, gsp_kid_wifi_ap_meta_1_set_text,
        gsp_kid_wifi_ap_meta_2_set_text, gsp_kid_wifi_ap_meta_3_set_text,
    };
    for (uint8_t i = 0; i < APP_KID_WIFI_AP_MAX; ++i) {
        if (i < s->wifi_ap_count) {
            note(s, ssid_fns[i](s->ui, s->wifi_aps[i].ssid));
            char meta[24];
            if (w_ok && strcmp(s->wifi_aps[i].ssid, s->wifi_ssid) == 0) {
                snprintf(meta, sizeof(meta), "已连接");
            } else {
                snprintf(meta, sizeof(meta), "%d dBm%s", (int)s->wifi_aps[i].rssi,
                         s->wifi_aps[i].open ? "" : " *");
            }
            note(s, meta_fns[i](s->ui, meta));
        } else if (i == 0 && s->wifi_ap_count == 0) {
            note(s, ssid_fns[i](s->ui, s->wifi_scanning ? "正在扫描附近网络…" : "点击右上角扫描 Wi-Fi"));
            note(s, meta_fns[i](s->ui, ""));
        } else {
            note(s, ssid_fns[i](s->ui, ""));
            note(s, meta_fns[i](s->ui, ""));
        }
    }
}

static void strip_url_scheme(const char *url, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return;
    }
    if (url == NULL || url[0] == '\0') {
        out[0] = '\0';
        return;
    }
    const char *p = url;
    if (strncmp(p, "http://", 7) == 0) {
        p += 7;
    } else if (strncmp(p, "https://", 8) == 0) {
        p += 8;
    }
    snprintf(out, cap, "%s", p);
    size_t len = strlen(out);
    while (len > 0 && out[len - 1] == '/') {
        out[--len] = '\0';
    }
}

static void pair_code_refresh(struct app_kid *s)
{
    if (s->pair_code_len == 0) {
        note(s, gsp_kid_pair_code_label_set_text(s->ui, "输入 6 位配对码"));
        return;
    }
    char disp[32];
    size_t pos = 0;
    for (uint8_t i = 0; i < 6u; ++i) {
        if (i > 0 && pos + 1 < sizeof(disp)) {
            disp[pos++] = ' ';
        }
        if (i < s->pair_code_len && pos + 1 < sizeof(disp)) {
            disp[pos++] = s->pair_code[i];
        } else if (pos + 2 < sizeof(disp)) {
            /* UTF-8 middle dot U+00B7 = 0xC2 0xB7 */
            disp[pos++] = (char)0xC2;
            disp[pos++] = (char)0xB7;
        }
    }
    disp[pos] = '\0';
    note(s, gsp_kid_pair_code_label_set_text(s->ui, disp));
}

static void pair_refresh(struct app_kid *s)
{
    const bool show_busy = s->svc_busy;
    const bool show_ok = !s->svc_busy && s->svc_connected;
    const bool show_warn = !s->svc_busy && !s->svc_connected;
    note(s, gsp_kid_pair_dot_busy_set_visible(s->ui, show_busy));
    note(s, gsp_kid_pair_dot_ok_set_visible(s->ui, show_ok));
    note(s, gsp_kid_pair_dot_warn_set_visible(s->ui, show_warn));

    const char *st = s->svc_status[0] != '\0'
                         ? s->svc_status
                         : (s->svc_busy ? "正在配对…" : (s->svc_connected ? "已连接" : "未配对"));
    note(s, gsp_kid_pair_status_label_set_text(s->ui, st));

    char url_disp[128];
    strip_url_scheme(active_pair_url(s), url_disp, sizeof(url_disp));
    note(s, gsp_kid_pair_url_label_set_text(s->ui, url_disp));
    note(s, gsp_kid_pair_srv_label_set_text(s->ui, active_pair_preset_label(s)));
    pair_code_refresh(s);
}

static void page_dots_apply(struct app_kid *s)
{
    const uint8_t pg = s->settings_page & 3u;
    note(s, gsp_kid_set_dot_0_on_set_visible(s->ui, pg == 0u));
    note(s, gsp_kid_set_dot_0_off_set_visible(s->ui, pg != 0u));
    note(s, gsp_kid_set_dot_1_on_set_visible(s->ui, pg == 1u));
    note(s, gsp_kid_set_dot_1_off_set_visible(s->ui, pg != 1u));
    note(s, gsp_kid_set_dot_2_on_set_visible(s->ui, pg == 2u));
    note(s, gsp_kid_set_dot_2_off_set_visible(s->ui, pg != 2u));
    note(s, gsp_kid_set_dot_3_on_set_visible(s->ui, pg == 3u));
    note(s, gsp_kid_set_dot_3_off_set_visible(s->ui, pg != 3u));
    s->tab_x_s.t = (float)k_tab_xs[pg];
}

static void kb_close(struct app_kid *s)
{
    s->kb_open = false;
    s->kb_mode = 0u;
    note(s, esp_gsp_keyboard_attach(s->ui, ESP_GSP_KEYBOARD_NONE, 0u));
    note(s, gsp_kid_kb_overlay_set_visible(s->ui, false));
    s->settings_tick = s->tick;
}

static void kb_open(struct app_kid *s, uint8_t mode, const char *title, const char *hint)
{
    s->settings_tick = s->tick;
    s->kb_open = true;
    s->kb_mode = mode;
    note(s, gsp_kid_kb_title_set_text(s->ui, title));
    note(s, gsp_kid_kb_hint_set_text(s->ui, hint));
    note(s, gsp_kid_kb_input_set_text(s->ui, ""));
    note(s, esp_gsp_keyboard_attach(s->ui, GSP_KID_ACT_ID_KB_WIDGET_KEY, GSP_KID_BIND_KB_INPUT));
    note(s, gsp_kid_kb_overlay_set_visible(s->ui, true));
}

static void normalize_url(const char *raw, char *out, size_t cap)
{
    if (raw == NULL || out == NULL || cap == 0) {
        return;
    }
    while (*raw == ' ' || *raw == '\t') {
        ++raw;
    }
    char trimmed[128];
    snprintf(trimmed, sizeof(trimmed), "%s", raw);
    size_t len = strlen(trimmed);
    while (len > 0 && (trimmed[len - 1] == ' ' || trimmed[len - 1] == '\t' || trimmed[len - 1] == '/')) {
        trimmed[--len] = '\0';
    }
    if (len == 0) {
        out[0] = '\0';
        return;
    }
    if (strncmp(trimmed, "http://", 7) == 0 || strncmp(trimmed, "https://", 8) == 0) {
        snprintf(out, cap, "%s", trimmed);
    } else {
        snprintf(out, cap, "http://%.119s", trimmed);
    }
}

static void kb_commit(struct app_kid *s)
{
    char buf[128] = {0};
#ifdef ESP_PLATFORM
    (void)esp_gsp_keyboard_text(s->ui, buf, sizeof(buf));
#else
    if (s->kb_mode == 1u) {
        snprintf(buf, sizeof(buf), "kidbot.example.com:8788");
    } else if (s->kb_mode == 2u) {
        snprintf(buf, sizeof(buf), "192.168.1.100:8788");
    } else if (s->kb_mode == 3u) {
        snprintf(buf, sizeof(buf), "HomeWiFi_5G");
    }
#endif
    const uint8_t mode = s->kb_mode;
    kb_close(s);

    if (mode == 1u || mode == 2u) {
        char norm[128] = {0};
        normalize_url(buf, norm, sizeof(norm));
        if (norm[0] != '\0') {
            if (mode == 1u) {
                snprintf(s->cloud_url, sizeof(s->cloud_url), "%s", norm);
            } else {
                snprintf(s->lan_url, sizeof(s->lan_url), "%s", norm);
            }
            if (s->has_platform && s->platform.save_server_urls != NULL) {
                s->platform.save_server_urls(s->platform.ctx, s->cloud_url, s->lan_url);
            }
            pair_refresh(s);
        }
    } else if (mode == 3u) {
        if (buf[0] != '\0') {
            snprintf(s->kb_wifi_ssid, sizeof(s->kb_wifi_ssid), "%s", buf);
            char hint[96];
            snprintf(hint, sizeof(hint), "%s · 开放网络可留空直接按 OK", s->kb_wifi_ssid);
            kb_open(s, 4u, "输入 Wi-Fi 密码", hint);
        }
    } else if (mode == 4u) {
        if (s->kb_wifi_ssid[0] != '\0') {
            s->wifi_state = 1u;
            snprintf(s->wifi_ssid, sizeof(s->wifi_ssid), "%s", s->kb_wifi_ssid);
            snprintf(s->wifi_status, sizeof(s->wifi_status), "连接中…");
            wifi_refresh(s);
            if (s->has_platform && s->platform.wifi_connect != NULL) {
                s->platform.wifi_connect(s->platform.ctx, s->kb_wifi_ssid, buf);
            } else {
                s->sim_wifi_pending = true;
                s->sim_wifi_tick = s->tick + 20u;
            }
        }
    }
}

static void prefs_notify(struct app_kid *s)
{
    if (s->has_platform && s->platform.preferences_changed != NULL) {
        s->platform.preferences_changed(s->platform.ctx, &s->prefs);
    }
}

/* ---------------------------------------------------------- state machine */

static void set_mood(struct app_kid *s, uint8_t mood)
{
    if (mood >= KID_PRESET_COUNT) {
        mood = APP_KID_EMOTION_IDLE;
    }
    s->error_confused = false;
    s->boot_phase = false;
    s->waking_phase = false;
    s->mood = mood;
}

static void stop_audio(struct app_kid *s)
{
    if (s->has_platform && s->platform.stop_audio != NULL) {
        s->platform.stop_audio(s->platform.ctx);
    }
    s->waiting_audio = false;
}

static void go_idle(struct app_kid *s)
{
    s->state = ST_IDLE;
    s->waiting_audio = false;
    s->turn.segment_count = 0;
    s->seg_idx = 0;
    s->speech_end_tick = s->tick + KID_AFTER_SPEECH_TICKS;
    s->caption_hide_tick = s->tick + 45u;
}

static void start_segment(struct app_kid *s)
{
    if (s->seg_idx >= s->turn.segment_count) {
        go_idle(s);
        return;
    }
    const app_kid_segment_t *seg = &s->turn.segments[s->seg_idx];
    set_mood(s, seg->mood);
    caption_flow_start(s, seg->text);
    s->waiting_audio = false;
    uint32_t ticks = (uint32_t)s->cap_char_count * 8u + 30u;
    if (ticks < 45u) {
        ticks = 45u;
    }
    s->seg_end_tick = s->tick + ticks;
    if (seg->audio_url[0] != '\0' && s->has_platform && s->platform.play_audio != NULL) {
        ++s->audio_seq;
        s->waiting_audio = s->platform.play_audio(s->platform.ctx, seg->audio_url,
                                                  seg->text, s->audio_seq);
    }
}

static void begin_turn(struct app_kid *s, const app_kid_turn_t *turn)
{
    s->turn = *turn;
    if (s->turn.segment_count > APP_KID_MAX_SEGMENTS) {
        s->turn.segment_count = APP_KID_MAX_SEGMENTS;
    }
    if (s->turn.segment_count == 0) {
        go_idle(s);
        return;
    }
    s->seg_idx = 0;
    s->state = ST_SPEAK;
    start_segment(s);
}

static void mock_reply(struct app_kid *s)
{
    const mock_line_t *line = &k_mock[s->mock_n % KID_MOCK_COUNT];
    ++s->mock_n;
    app_kid_turn_t turn;
    memset(&turn, 0, sizeof(turn));
    turn.segment_count = 1;
    snprintf(turn.segments[0].text, sizeof(turn.segments[0].text), "%s",
             tr(s, line->zh, line->en));
    turn.segments[0].mood = line->mood;
    begin_turn(s, &turn);
}

static void interrupt_all(struct app_kid *s)
{
    stop_audio(s);
    s->mock_reply_pending = false;
    if (s->state == ST_LISTEN && s->has_platform && s->platform.voice_stop != NULL) {
        s->platform.voice_stop(s->platform.ctx, true);
    }
    s->toggle_listen = false;
    go_idle(s);
    caption_hide(s);
}

static void listen_begin(struct app_kid *s)
{
    stop_audio(s);
    s->boot_phase = false;
    s->waking_phase = false;
    s->error_confused = false;
    s->state = ST_LISTEN;
    s->listen_tick = s->tick;
    caption_show(s, tr(s, "我在听…", "I am listening..."));
    if (s->has_platform && s->platform.voice_start != NULL) {
        s->platform.voice_start(s->platform.ctx);
    }
}

static void listen_end(struct app_kid *s)
{
    s->toggle_listen = false;
    s->error_confused = false;
    s->state = ST_THINK;
    s->think_tick = s->tick;
    caption_show(s, tr(s, "让我想一想…", "Let me think..."));
    if (s->has_platform && s->platform.voice_stop != NULL) {
        s->platform.voice_stop(s->platform.ctx, false);
    } else {
        s->mock_reply_pending = true;
        s->mock_reply_tick = s->tick + 30u;
    }
}

static void tap_reaction(struct app_kid *s)
{
    /* Rich showcase cycling across the full Grok Ball emotion & lifecycle repertoire */
    static const uint8_t k_tap_moods[] = {
        APP_KID_EMOTION_HAPPY,
        APP_KID_EMOTION_CURIOUS,
        APP_KID_EMOTION_PUZZLED,
        APP_KID_EMOTION_SURPRISED,
        APP_KID_EMOTION_SHY,
        APP_KID_EMOTION_FOCUSED,
        APP_KID_EMOTION_SATISFIED,
        APP_KID_EMOTION_CONFUSED,
        APP_KID_EMOTION_RESIGNED,
        APP_KID_EMOTION_DOWN,
        APP_KID_EMOTION_THINKING,
        APP_KID_EMOTION_DONE,
        APP_KID_EMOTION_SEARCHING,
        APP_KID_EMOTION_REFUSING,
        APP_KID_EMOTION_SLEEPING,
    };
    stop_audio(s);
    s->boot_phase = false;
    s->waking_phase = false;
    s->state = ST_IDLE;
    set_mood(s, k_tap_moods[s->tap_n % (sizeof(k_tap_moods) / sizeof(k_tap_moods[0]))]);
    ++s->tap_n;
    s->reaction_until = s->tick + KID_REACTION_TICKS;
}

/* ----------------------------------------------------- tactile AI detent */

static void ai_detent_hide(struct app_kid *s)
{
    note(s, gsp_kid_ai_detent_1_wrap_set_visible(s->ui, false));
    note(s, gsp_kid_ai_detent_2_wrap_set_visible(s->ui, false));
    note(s, gsp_kid_ai_detent_3_wrap_set_visible(s->ui, false));
    s->detent_shown = false;
}

static void ai_detent_update(struct app_kid *s, uint32_t pct)
{
    const uint32_t eased = pct * (200u - pct) / 100u;
    const int32_t y1 = (int32_t)(eased * 18u / 100u);
    const int32_t y2 = (int32_t)(2u + eased * 14u / 100u);
    const int32_t y3 = (int32_t)(4u + eased * 10u / 100u);
    if (!s->detent_shown) {
        note(s, gsp_kid_ai_detent_1_wrap_set_visible(s->ui, true));
        s->detent_shown = true;
    }
    note(s, gsp_kid_ai_detent_1_set_y(s->ui, y1));
    note(s, gsp_kid_ai_detent_2_wrap_set_visible(s->ui, pct >= 30u));
    if (pct >= 30u) {
        note(s, gsp_kid_ai_detent_2_set_y(s->ui, y2));
    }
    note(s, gsp_kid_ai_detent_3_wrap_set_visible(s->ui, pct >= 65u));
    if (pct >= 65u) {
        note(s, gsp_kid_ai_detent_3_set_y(s->ui, y3));
    }
}

/* --------------------------------------------------------------- settings */

static void settings_open(struct app_kid *s)
{
    if (s->screen == SCREEN_SETTINGS && !s->settings_closing) {
        return;
    }
    interrupt_all(s);
    s->ai_consumed = true;
    s->screen = SCREEN_SETTINGS;
    s->settings_closing = false;
    s->settings_page = 0u;
    s->settings_tick = s->tick;
    ai_detent_hide(s);

    /* Position sheet above viewport for snappy iOS 26 pull-down spring entrance */
    spring_init(&s->sheet_y_s, -320.0f);
    s->sheet_y_s.t = 0.0f;
    s->last_sheet_y = -320;
    note(s, gsp_kid_settings_sheet_set_y(s->ui, -320));

    spring_init(&s->tab_x_s, (float)KID_TAB_X0);
    s->last_tab_x = KID_TAB_X0;
    note(s, gsp_kid_set_tab_thumb_set_x(s->ui, KID_TAB_X0));

    const int32_t knob_x = s->prefs.captions ? KID_CAP_KNOB_ON_X : KID_CAP_KNOB_OFF_X;
    spring_init(&s->cap_knob_x_s, (float)knob_x);
    s->last_cap_x = knob_x;
    note(s, gsp_kid_cap_knob_set_x(s->ui, knob_x));

    const int32_t ring_x =
        KID_THEME_DOT_X0 + (int32_t)s->prefs.theme * KID_THEME_DOT_STRIDE - KID_THEME_RING_PAD;
    spring_init(&s->theme_ring_x_s, (float)ring_x);
    s->last_ring_x = ring_x;
    note(s, gsp_kid_theme_ring_set_x(s->ui, ring_x));

    note(s, esp_gsp_page_flow_set_page(s->ui, GSP_KID_OBJ_KEY_SETTINGS_PAGES, 0u, false));
    page_dots_apply(s);
    note(s, gsp_kid_vol_slider_set_value(s->ui, s->prefs.volume));
    volume_apply(s);
    caption_toggle_apply(s);
    theme_apply(s);
    pair_refresh(s);
    wifi_refresh(s);
    overview_refresh(s);
    note(s, gsp_kid_kb_overlay_set_visible(s->ui, false));
    s->kb_open = false;
    s->kb_mode = 0u;
    /* Keep home_root visible underneath so live face peeks through frosted scrim */
    note(s, gsp_kid_home_root_set_visible(s->ui, true));
    note(s, gsp_kid_settings_panel_set_visible(s->ui, true));
}

static void settings_finalize_close(struct app_kid *s)
{
    s->settings_closing = false;
    s->screen = SCREEN_HOME;
    set_mood(s, APP_KID_EMOTION_HAPPY);
    grok_select_preset(s, APP_KID_EMOTION_HAPPY, false);
    grok_step_and_project(s);
    note(s, gsp_kid_settings_panel_set_visible(s->ui, false));
    note(s, gsp_kid_home_root_set_visible(s->ui, true));
    note(s, esp_gsp_canvas_invalidate(s->ui, GSP_KID_BIND_FACE_CANVAS));
    s->last_touch_tick = s->tick;
    s->reaction_until = s->tick + KID_REACTION_TICKS;
}

static void settings_close(struct app_kid *s)
{
    if (s->screen != SCREEN_SETTINGS || s->settings_closing) {
        return;
    }
    if (s->kb_open) {
        kb_close(s);
    }
    s->settings_closing = true;
    s->sheet_y_s.t = -320.0f;
    note(s, gsp_kid_home_root_set_visible(s->ui, true));
}

static void trigger_wifi_scan(struct app_kid *s)
{
    s->settings_tick = s->tick;
    if (s->wifi_scanning) {
        return;
    }
    s->wifi_scanning = true;
    wifi_refresh(s);
    if (s->has_platform && s->platform.wifi_scan != NULL) {
        s->platform.wifi_scan(s->platform.ctx);
    } else {
        s->sim_scan_pending = true;
        s->sim_scan_tick = s->tick + 12u;
    }
}

static void settings_switch_page(struct app_kid *s, uint8_t page)
{
    page &= 3u;
    s->settings_tick = s->tick;
    s->settings_page = page;
    page_dots_apply(s);
    note(s, esp_gsp_page_flow_set_page(s->ui, GSP_KID_OBJ_KEY_SETTINGS_PAGES, page, true));
    if (page == 3u && s->wifi_ap_count == 0 && !s->wifi_scanning) {
        trigger_wifi_scan(s);
    }
}

static void pair_edit_url(struct app_kid *s)
{
    s->settings_tick = s->tick;
    if (s->svc_busy) {
        return;
    }
    char cur[128];
    strip_url_scheme(active_pair_url(s), cur, sizeof(cur));
    char hint[160];
    snprintf(hint, sizeof(hint), "%s · 按 OK 保存", cur);
    if (s->srv_preset == 1u) {
        kb_open(s, 2u, "编辑局域网地址", hint);
    } else {
        s->srv_preset = 0u;
        kb_open(s, 1u, "编辑云端地址", hint);
    }
}

static void wifi_pick(struct app_kid *s, uint32_t idx)
{
    s->settings_tick = s->tick;
    if (idx >= s->wifi_ap_count) {
        trigger_wifi_scan(s);
        return;
    }
    const app_kid_wifi_ap_t *ap = &s->wifi_aps[idx];
    snprintf(s->kb_wifi_ssid, sizeof(s->kb_wifi_ssid), "%s", ap->ssid);
    if (ap->open) {
        s->wifi_state = 1u;
        snprintf(s->wifi_ssid, sizeof(s->wifi_ssid), "%s", ap->ssid);
        snprintf(s->wifi_status, sizeof(s->wifi_status), "连接中…");
        wifi_refresh(s);
        if (s->has_platform && s->platform.wifi_connect != NULL) {
            s->platform.wifi_connect(s->platform.ctx, ap->ssid, "");
        } else {
            s->sim_wifi_pending = true;
            s->sim_wifi_tick = s->tick + 18u;
        }
    } else {
        char hint[96];
        snprintf(hint, sizeof(hint), "%s · 开放网络可留空直接按 OK", ap->ssid);
        kb_open(s, 4u, "输入 Wi-Fi 密码", hint);
    }
}

static void pair_srv_toggle(struct app_kid *s)
{
    s->settings_tick = s->tick;
    if (s->svc_busy) {
        return;
    }
    const uint8_t count = s->custom_url[0] != '\0' ? 3u : 2u;
    s->srv_preset = (uint8_t)((s->srv_preset + 1u) % count);
    pair_refresh(s);
}

static void pair_key_press(struct app_kid *s, uint32_t arg)
{
    s->settings_tick = s->tick;
    if (s->svc_busy) {
        return;
    }
    if (arg <= 9u) {
        if (s->pair_code_len < 6u) {
            s->pair_code[s->pair_code_len++] = (char)('0' + arg);
            s->pair_code[s->pair_code_len] = '\0';
            pair_code_refresh(s);
        }
    } else if (arg == 10u) {
        if (s->pair_code_len > 0u) {
            s->pair_code[--s->pair_code_len] = '\0';
            pair_code_refresh(s);
        }
    } else if (arg == 11u) {
        if (s->pair_code_len != 6u) {
            snprintf(s->svc_status, sizeof(s->svc_status), "请输入 6 位配对码");
            pair_refresh(s);
            return;
        }
        s->svc_busy = true;
        snprintf(s->svc_status, sizeof(s->svc_status), "正在配对…");
        pair_refresh(s);
        if (s->has_platform && s->platform.pair_request != NULL) {
            s->platform.pair_request(s->platform.ctx, active_pair_url(s), s->pair_code);
        } else {
            s->sim_pair_pending = true;
            s->sim_pair_tick = s->tick + 18u;
        }
    }
}

static void on_component_event(esp_gsp_handle_t ui, const esp_gsp_component_event_t *event,
                               void *ctx)
{
    (void)ui;
    struct app_kid *s = ctx;
    if (s == NULL || event == NULL || event->key != GSP_KID_OBJ_KEY_SETTINGS_PAGES) {
        return;
    }
    if (event->flags & (ESP_GSP_COMPONENT_EVENT_VALUE_CHANGED |
                        ESP_GSP_COMPONENT_EVENT_MOTION_CHANGED |
                        ESP_GSP_COMPONENT_EVENT_MOTION_FINISHED)) {
        s->settings_tick = s->tick;
    }
    if (event->flags & ESP_GSP_COMPONENT_EVENT_VALUE_CHANGED) {
        const uint8_t pg = (uint8_t)(event->state.value & 3u);
        if (pg != s->settings_page) {
            s->settings_page = pg;
            page_dots_apply(s);
            if (pg == 3u && s->wifi_ap_count == 0 && !s->wifi_scanning) {
                trigger_wifi_scan(s);
            }
        }
    }
}

/* ----------------------------------------------------------------- inputs */

static bool wake_if_resting(struct app_kid *s)
{
    s->last_touch_tick = s->tick;
    if (s->state == ST_IDLE &&
        (s->mood == APP_KID_EMOTION_SLEEPING || s->mood == APP_KID_EMOTION_DORMANT ||
         s->mood == APP_KID_EMOTION_TIRED)) {
        s->boot_phase = false;
        s->waking_phase = true;
        s->mood = (s->mood == APP_KID_EMOTION_SLEEPING) ? APP_KID_EMOTION_SHAKE_AWAKE
                                                        : APP_KID_EMOTION_WAKING;
        s->reaction_until = 0;
        return true;
    }
    return false;
}

static void face_press(struct app_kid *s)
{
    const bool woke = wake_if_resting(s);
    s->pressed = !woke;
    s->press_tick = s->tick;
    s->talking_by_hold = false;
    if (s->state == ST_SPEAK || s->state == ST_THINK) {
        interrupt_all(s);
    }
}

static void face_release(struct app_kid *s)
{
    if (!s->pressed) {
        return;
    }
    s->pressed = false;
    s->last_touch_tick = s->tick;
    if (s->state == ST_LISTEN && s->talking_by_hold) {
        s->talking_by_hold = false;
        listen_end(s);
    } else if (s->tick - s->press_tick < KID_HOLD_TALK_TICKS) {
        tap_reaction(s);
    }
}

static void ai_press(struct app_kid *s)
{
    (void)wake_if_resting(s);
    s->ai_down = true;
    s->ai_consumed = false;
    s->ai_tick = s->tick;
}

static void ai_release(struct app_kid *s)
{
    if (!s->ai_down) {
        return;
    }
    s->ai_down = false;
    if (s->detent_shown) {
        ai_detent_hide(s);
    }
    if (s->ai_consumed) {
        return;
    }
    s->last_touch_tick = s->tick;
    if (s->screen == SCREEN_SETTINGS) {
        settings_close(s);
        return;
    }
    switch (s->state) {
    case ST_IDLE:
        s->toggle_listen = true;
        listen_begin(s);
        break;
    case ST_LISTEN:
        listen_end(s);
        break;
    default:
        interrupt_all(s);
        break;
    }
}

static void on_event(esp_gsp_handle_t ui, const esp_gsp_event_t *event, void *ctx)
{
    (void)ui;
    struct app_kid *s = ctx;
    if (gsp_kid_event_is_face_press(event)) {
        face_press(s);
    } else if (gsp_kid_event_is_face_release(event)) {
        face_release(s);
    } else if (gsp_kid_event_is_vol_change(event)) {
        s->settings_tick = s->tick;
        s->prefs.volume = (uint8_t)clampi((int)event->arg, 0, 100);
        volume_apply(s);
        overview_refresh(s);
    } else if (gsp_kid_event_is_vol_release(event)) {
        s->settings_tick = s->tick;
        s->prefs.volume = (uint8_t)clampi((int)event->arg, 0, 100);
        volume_apply(s);
        overview_refresh(s);
        if (s->has_platform && s->platform.preview_volume != NULL) {
            s->platform.preview_volume(s->platform.ctx, s->prefs.volume);
        }
        prefs_notify(s);
    } else if (gsp_kid_event_is_cap_toggle(event)) {
        s->settings_tick = s->tick;
        s->prefs.captions = !s->prefs.captions;
        caption_toggle_apply(s);
        overview_refresh(s);
        prefs_notify(s);
    } else if (gsp_kid_event_is_theme_pick(event)) {
        s->settings_tick = s->tick;
        s->prefs.theme = (uint8_t)clampi((int)event->arg, 0, APP_KID_THEME_COUNT - 1);
        theme_apply(s);
        overview_refresh(s);
        prefs_notify(s);
    } else if (gsp_kid_event_is_settings_tab(event)) {
        settings_switch_page(s, (uint8_t)(event->arg & 3u));
    } else if (gsp_kid_event_is_pair_srv_toggle(event)) {
        pair_srv_toggle(s);
    } else if (gsp_kid_event_is_pair_edit_url(event)) {
        pair_edit_url(s);
    } else if (gsp_kid_event_is_pair_key(event)) {
        pair_key_press(s, event->arg);
    } else if (gsp_kid_event_is_wifi_scan(event)) {
        trigger_wifi_scan(s);
    } else if (gsp_kid_event_is_wifi_manual(event)) {
        kb_open(s, 3u, "输入 Wi-Fi 名称", "输入网络名称后按 OK 下一步");
    } else if (gsp_kid_event_is_wifi_pick(event)) {
        wifi_pick(s, event->arg);
    } else if (gsp_kid_event_is_kb_widget_key(event)) {
        kb_commit(s);
    } else if (gsp_kid_event_is_kb_cancel(event)) {
        kb_close(s);
    } else if (gsp_kid_event_is_settings_close(event)) {
        settings_close(s);
    }
}

/* ------------------------------------------------------------------- tick */

static void tick_ai_button(struct app_kid *s)
{
    if (!s->ai_down || s->ai_consumed) {
        return;
    }
    const uint32_t held = s->tick - s->ai_tick;
    if (held >= KID_AI_LONG_TICKS) {
        settings_open(s);
        return;
    }
    if (s->screen == SCREEN_HOME && held >= KID_AI_DETENT_SHOW_TICKS) {
        uint32_t pct = (held - KID_AI_DETENT_SHOW_TICKS) * 100u /
                       (KID_AI_LONG_TICKS - KID_AI_DETENT_SHOW_TICKS);
        if (pct > 100u) {
            pct = 100u;
        }
        ai_detent_update(s, pct);
    }
}

static void tick_state(struct app_kid *s)
{
    if (s->boot_phase && s->tick >= KID_BOOT_TICKS) {
        s->boot_phase = false;
        s->waking_phase = true;
        s->mood = APP_KID_EMOTION_WAKING;
    }
    if (s->pressed && s->state != ST_LISTEN && s->state != ST_THINK && s->state != ST_SPEAK &&
        s->tick - s->press_tick >= KID_HOLD_TALK_TICKS) {
        s->talking_by_hold = true;
        listen_begin(s);
    }
    switch (s->state) {
    case ST_LISTEN: {
        const uint32_t limit = s->toggle_listen ? KID_TOGGLE_LISTEN_TICKS : KID_LISTEN_MAX_TICKS;
        if (s->tick - s->listen_tick >= limit) {
            s->talking_by_hold = false;
            listen_end(s);
        }
        break;
    }
    case ST_THINK:
        if (s->mock_reply_pending && s->tick >= s->mock_reply_tick) {
            s->mock_reply_pending = false;
            mock_reply(s);
        } else if (!s->mock_reply_pending && s->tick - s->think_tick >= KID_THINK_TIMEOUT_TICKS) {
            app_kid_deliver_error(s, tr(s, "我没有听到回答，再试一次吧", "I did not hear back. Try again."));
        }
        break;
    case ST_SPEAK:
        caption_flow_tick(s);
        if (!s->waiting_audio && s->tick >= s->seg_end_tick) {
            ++s->seg_idx;
            start_segment(s);
        }
        break;
    default:
        break;
    }
    if (s->state == ST_IDLE && !s->boot_phase && !s->waking_phase) {
        if (s->reaction_until != 0 && s->tick >= s->reaction_until) {
            s->reaction_until = 0;
            set_mood(s, APP_KID_EMOTION_IDLE);
        }
        if (s->speech_end_tick != 0 && s->tick >= s->speech_end_tick) {
            s->speech_end_tick = 0;
            set_mood(s, APP_KID_EMOTION_IDLE);
        }
        if (s->caption_hide_tick != 0 && s->tick >= s->caption_hide_tick) {
            caption_hide(s);
        }
        /* Organic lifecycle progression when left alone:
         * Idle -> Spacing Out -> Tired -> Dormant -> Sleeping (+ zzz) */
        const uint32_t idle = s->tick - s->last_touch_tick;
        if (idle >= KID_SLEEPY_TICKS) {
            if (s->mood != APP_KID_EMOTION_SLEEPING) {
                caption_hide(s);
                set_mood(s, APP_KID_EMOTION_SLEEPING);
            }
        } else if (idle >= KID_DORMANT_TICKS) {
            if (s->mood != APP_KID_EMOTION_DORMANT) {
                set_mood(s, APP_KID_EMOTION_DORMANT);
            }
        } else if (idle >= KID_TIRED_TICKS) {
            if (s->mood != APP_KID_EMOTION_TIRED) {
                set_mood(s, APP_KID_EMOTION_TIRED);
            }
        } else if (idle >= KID_SPACEOUT_TICKS && s->reaction_until == 0 &&
                   s->mood == APP_KID_EMOTION_IDLE) {
            set_mood(s, APP_KID_EMOTION_SPACING_OUT);
        }
    }
}

static bool spring_step_active(spring_t *sp, float w, float z, float dt)
{
    if (fabsf(sp->x - sp->t) < 0.5f && fabsf(sp->v) < 1.5f) {
        sp->x = sp->t;
        sp->v = 0.0f;
        return false;
    }
    spring_step(sp, w, z, dt);
    return true;
}

static void tick_settings_motion(struct app_kid *s)
{
    if (s->sim_pair_pending && s->tick >= s->sim_pair_tick) {
        s->sim_pair_pending = false;
        app_kid_set_service_status(s, true, false, active_pair_url(s), "配对成功 · 已连接");
    }
    if (s->sim_scan_pending && s->tick >= s->sim_scan_tick) {
        s->sim_scan_pending = false;
        static const app_kid_wifi_ap_t k_mock_aps[3] = {
            {"HomeWiFi_5G", -42, false},
            {"Kidbot_Lab", -58, false},
            {"Guest_Open", -71, true},
        };
        app_kid_set_wifi_scan_results(s, k_mock_aps, 3u);
    }
    if (s->sim_wifi_pending && s->tick >= s->sim_wifi_tick) {
        s->sim_wifi_pending = false;
        app_kid_set_wifi_status(s, 2u, s->kb_wifi_ssid, "192.168.1.101", "已连接");
    }

    /* Pull-down / pull-up spring (snappy iOS 26 bounce, zero idle redraws) */
    if (spring_step_active(&s->sheet_y_s, s->settings_closing ? 20.0f : 18.0f,
                           s->settings_closing ? 1.0f : 0.88f, KID_DT)) {
        const int32_t sy = clampi((int)lroundf(s->sheet_y_s.x), -320, 20);
        if (sy != s->last_sheet_y) {
            s->last_sheet_y = sy;
            note(s, gsp_kid_settings_sheet_set_y(s->ui, sy));
        }
        if (!s->settings_closing && s->sheet_y_s.x >= -2.0f) {
            note(s, gsp_kid_home_root_set_visible(s->ui, false));
        }
    } else if (!s->settings_closing && s->last_sheet_y != 0) {
        s->last_sheet_y = 0;
        note(s, gsp_kid_settings_sheet_set_y(s->ui, 0));
        note(s, gsp_kid_home_root_set_visible(s->ui, false));
    }

    if (s->settings_closing && s->sheet_y_s.x <= -305.0f) {
        settings_finalize_close(s);
        return;
    }

    /* Segmented glass pill thumb spring */
    if (spring_step_active(&s->tab_x_s, 22.0f, 0.90f, KID_DT)) {
        const int32_t tx = clampi((int)lroundf(s->tab_x_s.x), KID_TAB_X0, KID_TAB_X3);
        if (tx != s->last_tab_x) {
            s->last_tab_x = tx;
            note(s, gsp_kid_set_tab_thumb_set_x(s->ui, tx));
        }
    }

    /* Captions switch knob spring */
    if (spring_step_active(&s->cap_knob_x_s, 24.0f, 0.90f, KID_DT)) {
        const int32_t cx = clampi((int)lroundf(s->cap_knob_x_s.x), 332, 384);
        if (cx != s->last_cap_x) {
            s->last_cap_x = cx;
            note(s, gsp_kid_cap_knob_set_x(s->ui, cx));
        }
    }

    /* Theme selection ring spring */
    if (spring_step_active(&s->theme_ring_x_s, 22.0f, 0.90f, KID_DT)) {
        const int32_t rx = clampi((int)lroundf(s->theme_ring_x_s.x),
                                  KID_THEME_DOT_X0 - KID_THEME_RING_PAD,
                                  KID_THEME_DOT_X0 + 5 * KID_THEME_DOT_STRIDE - KID_THEME_RING_PAD);
        if (rx != s->last_ring_x) {
            s->last_ring_x = rx;
            note(s, gsp_kid_theme_ring_set_x(s->ui, rx));
        }
    }
}

static void tick(esp_gsp_handle_t ui, void *ctx)
{
    (void)ui;
    struct app_kid *s = ctx;
    ++s->tick;
    if (s->has_platform && s->platform.service_poll != NULL) {
        s->platform.service_poll(s->platform.ctx, s);
    }
    tick_ai_button(s);
    if (s->screen == SCREEN_SETTINGS) {
        tick_settings_motion(s);
        if (s->screen == SCREEN_SETTINGS && !s->settings_closing && !s->kb_open) {
            const uint32_t limit =
                (s->settings_page >= 2u) ? KID_SETTINGS_PAIR_IDLE_TICKS : KID_SETTINGS_IDLE_TICKS;
            if (s->tick - s->settings_tick >= limit) {
                settings_close(s);
            }
        }
        return;
    }
    tick_state(s);
    grok_step_and_project(s);
    note(s, esp_gsp_canvas_invalidate(s->ui, GSP_KID_BIND_FACE_CANVAS));
}

/* -------------------------------------------------------------- public API */

void app_kid_config_font(esp_gsp_config_t *config)
{
    if (config == NULL) {
        return;
    }
    config->ttf = KID_FONT_START;
    config->ttf_size = (size_t)(KID_FONT_END - KID_FONT_START);
}

esp_gsp_err_t app_kid_create(esp_gsp_handle_t ui, app_kid_handle_t *out_handle)
{
    if (ui == NULL || out_handle == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    struct app_kid *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        return ESP_GSP_ERR_NO_MEM;
    }
    s->ui = ui;
    s->rng = 0x1234abcdu;
    s->prefs = (app_kid_prefs_t){.theme = 0, .volume = KID_VOLUME_DEFAULT, .captions = true,
                                 .language = 1};
    snprintf(s->cloud_url, sizeof(s->cloud_url), "%s", KID_CLOUD_HARNESS_URL);
    snprintf(s->lan_url, sizeof(s->lan_url), "%s", KID_LAN_HARNESS_URL);
    snprintf(s->svc_status, sizeof(s->svc_status), "未配对");
    snprintf(s->wifi_status, sizeof(s->wifi_status), "未连接");
    spring_init(&s->sheet_y_s, -320.0f);
    spring_init(&s->tab_x_s, (float)KID_TAB_X0);
    spring_init(&s->cap_knob_x_s, (float)KID_CAP_KNOB_ON_X);
    spring_init(&s->theme_ring_x_s, (float)(KID_THEME_DOT_X0 - KID_THEME_RING_PAD));
    s->last_sheet_y = -320;
    s->last_tab_x = KID_TAB_X0;
    s->last_cap_x = KID_CAP_KNOB_ON_X;
    s->last_ring_x = KID_THEME_DOT_X0 - KID_THEME_RING_PAD;
    /* Start with Grok Ball lifecycle: Booting -> Waking -> Idle */
    s->boot_phase = true;
    s->mood = APP_KID_EMOTION_BOOTING;
    build_aa_lut(s);
    grok_select_preset(s, APP_KID_EMOTION_BOOTING, true);
    grok_step_and_project(s);

    note(s, esp_gsp_set_press_feedback_enabled(ui, false));
    esp_gsp_err_t err = s->last_error;
    bool comp_ev_registered = false;
    bool ev_registered = false;
    if (err == ESP_GSP_OK) {
        err = esp_gsp_on_event(ui, on_event, s);
        ev_registered = (err == ESP_GSP_OK);
    }
    if (err == ESP_GSP_OK) {
        const esp_gsp_err_t ce = esp_gsp_on_component_event(ui, on_component_event, s);
        if (ce == ESP_GSP_OK) {
            comp_ev_registered = true;
        } else if (ce != ESP_GSP_ERR_NOT_SUPPORTED) {
            err = ce;
        }
    }
    if (err == ESP_GSP_OK) {
        note(s, gsp_kid_settings_panel_set_visible(ui, false));
        ai_detent_hide(s);
        note(s, gsp_kid_caption_text_light_set_visible(ui, false));
        note(s, gsp_kid_caption_text_dark_set_visible(ui, false));
        note(s, esp_gsp_canvas_set_draw_cb(ui, GSP_KID_BIND_FACE_CANVAS, face_canvas_draw_cb, s));
        theme_apply(s);
        err = s->last_error;
    }
    if (err == ESP_GSP_OK) {
        s->timer = esp_gsp_timer_create(ui, KID_TICK_MS, tick, s);
        if (s->timer == NULL) {
            err = ESP_GSP_ERR_NO_MEM;
        }
    }
    if (err != ESP_GSP_OK) {
        if (comp_ev_registered) {
            (void)esp_gsp_on_component_event(ui, NULL, NULL);
        }
        if (ev_registered) {
            (void)esp_gsp_on_event(ui, NULL, NULL);
        }
        (void)esp_gsp_canvas_stop(ui, GSP_KID_BIND_FACE_CANVAS);
        free(s);
        return err;
    }
    *out_handle = s;
    return ESP_GSP_OK;
}

esp_gsp_err_t app_kid_destroy(app_kid_handle_t *handle)
{
    if (handle == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_kid *s = *handle;
    if (s == NULL) {
        return ESP_GSP_OK;
    }
    esp_gsp_err_t err = esp_gsp_on_component_event(s->ui, NULL, NULL);
    if (err != ESP_GSP_OK) {
        return err;
    }
    err = esp_gsp_on_event(s->ui, NULL, NULL);
    if (err != ESP_GSP_OK) {
        return err;
    }
    if (s->timer != NULL) {
        err = esp_gsp_timer_delete(s->ui, s->timer);
        if (err != ESP_GSP_OK) {
            return err;
        }
    }
    (void)esp_gsp_canvas_stop(s->ui, GSP_KID_BIND_FACE_CANVAS);
    free(s);
    *handle = NULL;
    return ESP_GSP_OK;
}

esp_gsp_err_t app_kid_read(app_kid_handle_t s, app_kid_snapshot_t *out)
{
    if (s == NULL || out == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out = (app_kid_snapshot_t){.theme = s->prefs.theme, .mood = s->preset, .state = s->state,
                                .screen = s->screen, .volume = s->prefs.volume,
                                .captions = s->prefs.captions, .last_error = s->last_error};
    return ESP_GSP_OK;
}

void app_kid_ai_button_event(app_kid_handle_t s, bool pressed)
{
    if (s == NULL) {
        return;
    }
    if (pressed) {
        ai_press(s);
    } else {
        ai_release(s);
    }
}

void app_kid_programmatic_face(app_kid_handle_t s, bool pressed)
{
    if (s == NULL) {
        return;
    }
    if (pressed) {
        face_press(s);
    } else {
        face_release(s);
    }
}

esp_gsp_err_t app_kid_set_platform(app_kid_handle_t s, const app_kid_platform_t *platform)
{
    if (s == NULL) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    if (platform == NULL) {
        s->has_platform = false;
        memset(&s->platform, 0, sizeof(s->platform));
        return ESP_GSP_OK;
    }
    s->platform = *platform;
    s->has_platform = true;
    return ESP_GSP_OK;
}

void app_kid_deliver_turn(app_kid_handle_t s, const app_kid_turn_t *turn)
{
    if (s == NULL || turn == NULL || s->screen != SCREEN_HOME || s->state != ST_THINK) {
        return;
    }
    begin_turn(s, turn);
}

void app_kid_deliver_error(app_kid_handle_t s, const char *message)
{
    if (s == NULL) {
        return;
    }
    stop_audio(s);
    s->mock_reply_pending = false;
    s->state = ST_IDLE;
    s->error_confused = true;
    s->reaction_until = s->tick + 90u;
    if (s->screen == SCREEN_HOME) {
        caption_show(s, message);
    }
    s->caption_hide_tick = s->tick + 90u;
}

void app_kid_deliver_audio_finished(app_kid_handle_t s, uint32_t sequence, bool ok)
{
    (void)ok;
    if (s == NULL || s->state != ST_SPEAK || !s->waiting_audio || sequence != s->audio_seq) {
        return;
    }
    s->waiting_audio = false;
    ++s->seg_idx;
    start_segment(s);
}

void app_kid_set_preferences(app_kid_handle_t s, const app_kid_prefs_t *prefs)
{
    if (s == NULL || prefs == NULL) {
        return;
    }
    s->prefs = *prefs;
    if (s->prefs.theme >= APP_KID_THEME_COUNT) {
        s->prefs.theme = 0;
    }
    if (s->prefs.volume > 100) {
        s->prefs.volume = 100;
    }
    if (s->prefs.language != 1 && s->prefs.language != 2) {
        s->prefs.language = 1;
    }
    theme_apply(s);
    caption_toggle_apply(s);
    volume_apply(s);
}

void app_kid_set_service_status(app_kid_handle_t s, bool connected, bool busy,
                                const char *base_url, const char *status_text)
{
    if (s == NULL) {
        return;
    }
    s->svc_connected = connected;
    s->svc_busy = busy;
    if (base_url != NULL && base_url[0] != '\0') {
        if (strncmp(base_url, s->cloud_url, strlen(s->cloud_url)) == 0) {
            s->srv_preset = 0u;
        } else if (strncmp(base_url, s->lan_url, strlen(s->lan_url)) == 0) {
            s->srv_preset = 1u;
        } else {
            snprintf(s->custom_url, sizeof(s->custom_url), "%s", base_url);
            s->srv_preset = 2u;
        }
    }
    if (status_text != NULL && status_text[0] != '\0') {
        snprintf(s->svc_status, sizeof(s->svc_status), "%s", status_text);
    } else {
        snprintf(s->svc_status, sizeof(s->svc_status), "%s",
                 busy ? "正在配对…" : (connected ? "已连接" : "未配对"));
    }
    if (connected && !busy) {
        s->pair_code_len = 0u;
        s->pair_code[0] = '\0';
    }
    if (s->screen == SCREEN_SETTINGS) {
        pair_refresh(s);
        overview_refresh(s);
    }
}

void app_kid_set_server_urls(app_kid_handle_t s, const char *cloud_url, const char *lan_url)
{
    if (s == NULL) {
        return;
    }
    if (cloud_url != NULL && cloud_url[0] != '\0') {
        snprintf(s->cloud_url, sizeof(s->cloud_url), "%s", cloud_url);
    }
    if (lan_url != NULL && lan_url[0] != '\0') {
        snprintf(s->lan_url, sizeof(s->lan_url), "%s", lan_url);
    }
    if (s->screen == SCREEN_SETTINGS) {
        pair_refresh(s);
        overview_refresh(s);
    }
}

void app_kid_set_wifi_status(app_kid_handle_t s, uint8_t state, const char *ssid,
                             const char *ip, const char *status_text)
{
    if (s == NULL) {
        return;
    }
    s->wifi_state = state;
    if (ssid != NULL) {
        snprintf(s->wifi_ssid, sizeof(s->wifi_ssid), "%s", ssid);
    }
    if (ip != NULL) {
        snprintf(s->wifi_ip, sizeof(s->wifi_ip), "%s", ip);
    }
    if (status_text != NULL && status_text[0] != '\0') {
        snprintf(s->wifi_status, sizeof(s->wifi_status), "%s", status_text);
    }
    if (s->screen == SCREEN_SETTINGS) {
        wifi_refresh(s);
        overview_refresh(s);
    }
}

void app_kid_set_wifi_scan_results(app_kid_handle_t s,
                                   const app_kid_wifi_ap_t *aps, uint8_t count)
{
    if (s == NULL) {
        return;
    }
    s->wifi_scanning = false;
    if (count > APP_KID_WIFI_AP_MAX) {
        count = APP_KID_WIFI_AP_MAX;
    }
    s->wifi_ap_count = count;
    for (uint8_t i = 0; i < count; ++i) {
        s->wifi_aps[i] = aps[i];
    }
    if (s->screen == SCREEN_SETTINGS) {
        wifi_refresh(s);
        overview_refresh(s);
    }
}

void app_kid_set_battery_status(app_kid_handle_t s, bool valid, uint8_t pct,
                                int16_t voltage_mv, bool charging, bool full)
{
    if (s == NULL) {
        return;
    }
    s->bat_valid = valid;
    s->bat_pct = pct > 100u ? 100u : pct;
    s->bat_mv = voltage_mv;
    s->bat_charging = charging;
    s->bat_full = full;
    if (s->screen == SCREEN_SETTINGS) {
        battery_refresh(s);
    }
}
