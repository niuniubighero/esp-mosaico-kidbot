// SPDX-License-Identifier: Apache-2.0
/*
 * app_audio - press-to-talk WAV recording and WAV/PCM playback for ESP-Mosaico.
 *
 * Design notes:
 *  - The BSP owns singleton ES8311 microphone/speaker codec handles and the
 *    shared I2S data interface. This component only opens/closes those handles
 *    per operation with the format it needs; it never deletes them.
 *  - Recording always captures 16 kHz / 16-bit / stereo (same stereo I2S slot
 *    layout as the BSP loopback example) and downmixes to mono in software, so
 *    the WAV is 16 kHz / 16-bit / mono regardless of I2S slot layout.
 *  - Playback opens the speaker at the WAV sample rate with 2 I2S channels.
 *    The ES8311 DAC and the speaker are mono, so every chunk (mono or stereo
 *    WAV) is reduced to mono - stereo is averaged L/R - and written to both
 *    I2S slots. This avoids depending on which slot the DAC selects.
 *  - Recording and playback are mutually exclusive. Control operations are
 *    serialized by ctrl_lock; short state transitions use state_lock; actual
 *    codec calls (open/read/write/set volume/close) are serialized by
 *    codec_lock, which is NOT held while waiting on the stop/abort flags.
 *  - app_audio_stop() and the status queries are lock-free (atomic only).
 */

#include "app_audio.h"

#include <math.h>
#include <stdatomic.h>
#include <string.h>

#include "bsp/audio.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "app_audio";

/* ------------------------------------------------------------------------- */
/* Recording format and limits                                               */
/* ------------------------------------------------------------------------- */

#define REC_SAMPLE_RATE_HZ APP_AUDIO_RECORD_SAMPLE_RATE_HZ
#define REC_I2S_CHANNELS 2
#define REC_I2S_BYTES_PER_FRAME (REC_I2S_CHANNELS * sizeof(int16_t))
#define REC_CHUNK_FRAMES (REC_SAMPLE_RATE_HZ / 50) /* 20 ms */
#define REC_CHUNK_RAW_BYTES (REC_CHUNK_FRAMES * REC_I2S_BYTES_PER_FRAME)
#define REC_MAX_PCM_BYTES APP_AUDIO_RECORD_MAX_PCM_BYTES
#define REC_BUF_BYTES APP_AUDIO_RECORD_MAX_WAV_BYTES
#define REC_TASK_STACK_BYTES 4096
#define REC_TASK_PRIORITY (tskIDLE_PRIORITY + 3)

#define MIC_GAIN_DB 30.0f

/* ------------------------------------------------------------------------- */
/* Playback parameters                                                       */
/* ------------------------------------------------------------------------- */

#define PLAY_I2S_CHANNELS 2
#define PLAY_CHUNK_MS 20
#define PLAY_MAX_RATE_HZ 48000
#define PLAY_SCRATCH_BYTES (PLAY_MAX_RATE_HZ / (1000 / PLAY_CHUNK_MS) * PLAY_I2S_CHANNELS * sizeof(int16_t))
#define PLAY_DRAIN_MS 120
#define PLAY_DRAIN_STEP_MS 10

/* ------------------------------------------------------------------------- */
/* Built-in test tone                                                        */
/* ------------------------------------------------------------------------- */

#define TEST_TONE_RATE_HZ 16000
#define TEST_TONE_MS 1000
#define TEST_TONE_FREQ_HZ 440
#define TEST_TONE_FRAMES (TEST_TONE_RATE_HZ / 1000 * TEST_TONE_MS)
#define TEST_TONE_AMPLITUDE 6000.0f
#define TEST_TONE_FADE_FRAMES 160 /* 10 ms linear fade in/out */
#define TEST_TONE_TWO_PI 6.28318530717958647692f

/* ------------------------------------------------------------------------- */
/* Types                                                                     */
/* ------------------------------------------------------------------------- */

typedef enum {
    REC_IDLE = 0,
    REC_RECORDING,
    REC_DONE,   /* WAV buffer holds a completed recording, waiting for stop/cancel */
    REC_FAILED, /* rec_error holds the cause of the last failed capture */
} rec_state_t;

typedef struct {
    uint32_t sample_rate;
    uint16_t channels;
    const uint8_t *data;
    size_t data_len;
} wav_info_t;

struct app_audio {
    /* Synchronization objects. */
    SemaphoreHandle_t state_lock; /* short critical sections on state fields */
    SemaphoreHandle_t codec_lock; /* serializes codec_dev calls */
    SemaphoreHandle_t ctrl_lock;  /* serializes start/stop/cancel/deinit record paths */
    SemaphoreHandle_t rec_done;   /* given by the capture task just before it deletes itself */
    SemaphoreHandle_t play_done;  /* given by play_wav just before it returns */

    esp_codec_dev_handle_t mic;
    esp_codec_dev_handle_t speaker;

    /* Instance-owned reusable buffers (allocated in app_audio_init). */
    uint8_t *rec_raw;      /* one stereo 20 ms capture chunk */
    uint8_t *play_scratch; /* one stereo 20 ms playback chunk, up to 48 kHz */

    /* Recording state, guarded by state_lock. */
    rec_state_t rec_state;
    uint8_t *rec_buf; /* 44-byte header + mono PCM payload, or NULL */
    size_t rec_data_len;
    esp_err_t rec_error;

    /* Playback state, guarded by state_lock (speaker_open also by codec_lock). */
    bool playing;
    bool speaker_open;
    int volume;

    /* Lock-free request/status flags. */
    atomic_bool recording_flag;
    atomic_bool playing_flag;
    atomic_bool rec_stop_req;
    atomic_bool rec_abort_req;
    atomic_bool play_abort_req;
};

/* The BSP codec devices are singletons, so only one handle may be active. */
static atomic_bool s_instance_active;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static void *alloc_large_buffer(size_t size)
{
    /* Recording WAVs are up to ~448 KB: prefer PSRAM, fall back to internal RAM. */
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}

static void *alloc_small_buffer(size_t size)
{
    /* Small scratch buffers: prefer fast internal RAM, fall back to PSRAM. */
    void *p = heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    return p;
}

static void drain_semaphore(SemaphoreHandle_t sem)
{
    (void)xSemaphoreTake(sem, 0);
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static bool tag_eq(const uint8_t *p, const char *tag)
{
    return memcmp(p, tag, 4) == 0;
}

/* Write the canonical 44-byte PCM RIFF/WAVE header. */
static void wav_write_header(uint8_t *dst, uint32_t data_len, uint32_t sample_rate, uint16_t channels)
{
    uint16_t block_align = (uint16_t)(channels * sizeof(int16_t));

    memcpy(dst + 0, "RIFF", 4);
    wr_u32(dst + 4, 36U + data_len);
    memcpy(dst + 8, "WAVE", 4);
    memcpy(dst + 12, "fmt ", 4);
    wr_u32(dst + 16, 16U);
    wr_u16(dst + 20, 1U); /* WAVE_FORMAT_PCM */
    wr_u16(dst + 22, channels);
    wr_u32(dst + 24, sample_rate);
    wr_u32(dst + 28, sample_rate * block_align);
    wr_u16(dst + 32, block_align);
    wr_u16(dst + 34, 16U);
    memcpy(dst + 36, "data", 4);
    wr_u32(dst + 40, data_len);
}

/*
 * Parse a RIFF/WAVE PCM16 buffer. Chunks are walked instead of assuming a
 * fixed 44-byte header so that extra chunks (LIST, fact, ...) are tolerated.
 * Returns ESP_ERR_INVALID_SIZE for malformed/truncated/empty data and
 * ESP_ERR_NOT_SUPPORTED for valid PCM audio in an unsupported format.
 */
static esp_err_t wav_parse_pcm16(const uint8_t *wav, size_t len, wav_info_t *out)
{
    if (len < APP_AUDIO_WAV_HEADER_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (!tag_eq(wav, "RIFF") || !tag_eq(wav + 8, "WAVE")) {
        return ESP_ERR_INVALID_SIZE;
    }

    static const uint8_t pcm_guid_tail[14] = {
        0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
        0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71,
    };

    bool have_fmt = false;
    bool have_data = false;
    uint16_t format = 0;
    uint16_t channels = 0;
    uint16_t bits = 0;
    uint16_t block_align = 0;
    uint32_t rate = 0;
    const uint8_t *data = NULL;
    size_t data_len = 0;

    size_t pos = 12;
    while (pos + 8 <= len) {
        const uint8_t *ck = wav + pos;
        uint32_t ck_size = rd_u32(ck + 4);
        size_t body = pos + 8;
        if ((size_t)ck_size > len - body) {
            return ESP_ERR_INVALID_SIZE;
        }
        if (tag_eq(ck, "fmt ")) {
            if (ck_size < 16) {
                return ESP_ERR_INVALID_SIZE;
            }
            format = rd_u16(wav + body + 0);
            channels = rd_u16(wav + body + 2);
            rate = rd_u32(wav + body + 4);
            block_align = rd_u16(wav + body + 12);
            bits = rd_u16(wav + body + 14);
            if (format == 0xFFFEU) {
                /* WAVE_FORMAT_EXTENSIBLE: accept only when SubFormat is PCM. */
                if (ck_size < 40 || rd_u16(wav + body + 16) < 22) {
                    return ESP_ERR_INVALID_SIZE;
                }
                format = rd_u16(wav + body + 24);
                if (memcmp(wav + body + 26, pcm_guid_tail, sizeof(pcm_guid_tail)) != 0) {
                    format = 0;
                }
            }
            have_fmt = true;
        } else if (tag_eq(ck, "data")) {
            data = wav + body;
            data_len = ck_size;
            have_data = true;
        }
        pos = body + ck_size + (ck_size & 1U);
    }

    if (!have_fmt || !have_data || data == NULL) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (format != 1U || bits != 16U) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (channels != 1U && channels != 2U) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (rate != 16000U && rate != 24000U && rate != 48000U) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (block_align != (uint16_t)(channels * sizeof(int16_t))) {
        return ESP_ERR_INVALID_SIZE;
    }

    size_t frame_bytes = (size_t)channels * sizeof(int16_t);
    data_len -= data_len % frame_bytes; /* ignore a trailing partial frame */
    if (data_len == 0) {
        return ESP_ERR_INVALID_SIZE;
    }

    out->sample_rate = rate;
    out->channels = channels;
    out->data = data;
    out->data_len = data_len;
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* Recording task                                                            */
/* ------------------------------------------------------------------------- */

static void record_task(void *arg)
{
    app_audio_handle_t h = (app_audio_handle_t)arg;
    uint8_t *raw = h->rec_raw; /* instance-owned 20 ms stereo scratch */
    uint8_t *pcm = h->rec_buf + APP_AUDIO_WAV_HEADER_BYTES;
    size_t pcm_len = 0;
    esp_err_t result = ESP_OK;
    bool aborted = false;

    while (true) {
        if (atomic_load(&h->rec_abort_req)) {
            aborted = true;
            break;
        }
        if (atomic_load(&h->rec_stop_req)) {
            break;
        }
        if (pcm_len >= REC_MAX_PCM_BYTES) {
            break; /* 14 s hard limit reached */
        }

        size_t frames = REC_CHUNK_FRAMES;
        size_t max_frames = (REC_MAX_PCM_BYTES - pcm_len) / sizeof(int16_t);
        if (frames > max_frames) {
            frames = max_frames;
        }

        int ret;
        xSemaphoreTake(h->codec_lock, portMAX_DELAY);
        ret = esp_codec_dev_read(h->mic, raw, (int)(frames * REC_I2S_BYTES_PER_FRAME));
        xSemaphoreGive(h->codec_lock);
        if (ret != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "microphone read failed (codec ret=%d)", ret);
            result = ESP_FAIL;
            break;
        }

        /* Downmix stereo I2S capture (L, R) to mono PCM16. */
        for (size_t i = 0; i < frames; i++) {
            int16_t l;
            int16_t r;
            memcpy(&l, raw + i * 4, sizeof(l));
            memcpy(&r, raw + i * 4 + 2, sizeof(r));
            int16_t mono = (int16_t)(((int32_t)l + (int32_t)r) / 2);
            memcpy(pcm + pcm_len + i * sizeof(int16_t), &mono, sizeof(mono));
        }
        pcm_len += frames * sizeof(int16_t);
    }

    /* Close the microphone before publishing the final state. */
    xSemaphoreTake(h->codec_lock, portMAX_DELAY);
    int cret = esp_codec_dev_close(h->mic);
    xSemaphoreGive(h->codec_lock);
    if (cret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "close microphone failed (codec ret=%d)", cret);
    }

    if (result == ESP_OK && atomic_load(&h->rec_abort_req)) {
        aborted = true;
    }

    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    if (aborted) {
        heap_caps_free(h->rec_buf);
        h->rec_buf = NULL;
        h->rec_data_len = 0;
        h->rec_error = ESP_OK;
        h->rec_state = REC_IDLE; /* a concurrent record_stop() reports INVALID_STATE */
    } else if (result == ESP_OK && pcm_len > 0) {
        wav_write_header(h->rec_buf, (uint32_t)pcm_len, REC_SAMPLE_RATE_HZ, APP_AUDIO_RECORD_CHANNELS);
        h->rec_data_len = pcm_len;
        h->rec_error = ESP_OK;
        h->rec_state = REC_DONE;
    } else {
        if (result == ESP_OK) {
            result = ESP_ERR_NOT_FOUND; /* stopped before a single sample was captured */
        }
        heap_caps_free(h->rec_buf);
        h->rec_buf = NULL;
        h->rec_data_len = 0;
        h->rec_error = result;
        h->rec_state = REC_FAILED;
    }
    atomic_store(&h->recording_flag, false);
    /*
     * Give the completion token while still holding state_lock: any waiter that
     * sees rec_state != REC_RECORDING is then guaranteed that the token has
     * already been given, and that this task will not touch the handle again
     * (it only deletes itself). This makes record_stop/cancel/deinit race-free.
     */
    xSemaphoreGive(h->rec_done);
    xSemaphoreGive(h->state_lock);

    vTaskDelete(NULL);
}

/* ------------------------------------------------------------------------- */
/* Public API: lifecycle                                                     */
/* ------------------------------------------------------------------------- */

esp_err_t app_audio_init(app_audio_handle_t *out_handle)
{
    if (out_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;

    if (atomic_exchange(&s_instance_active, true)) {
        ESP_LOGW(TAG, "an app_audio instance is already active");
        return ESP_ERR_INVALID_STATE;
    }

    struct app_audio *h = heap_caps_calloc(1, sizeof(*h), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (h == NULL) {
        atomic_store(&s_instance_active, false);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_ERR_NO_MEM;

    h->state_lock = xSemaphoreCreateMutex();
    h->codec_lock = xSemaphoreCreateMutex();
    h->ctrl_lock = xSemaphoreCreateMutex();
    h->rec_done = xSemaphoreCreateBinary();
    h->play_done = xSemaphoreCreateBinary();
    h->rec_raw = alloc_small_buffer(REC_CHUNK_RAW_BYTES);
    h->play_scratch = alloc_small_buffer(PLAY_SCRATCH_BYTES);

    if (h->state_lock == NULL || h->codec_lock == NULL || h->ctrl_lock == NULL ||
        h->rec_done == NULL || h->play_done == NULL || h->rec_raw == NULL || h->play_scratch == NULL) {
        ESP_LOGE(TAG, "failed to allocate audio handle resources");
        goto fail;
    }

    atomic_init(&h->recording_flag, false);
    atomic_init(&h->playing_flag, false);
    atomic_init(&h->rec_stop_req, false);
    atomic_init(&h->rec_abort_req, false);
    atomic_init(&h->play_abort_req, false);

    h->rec_state = REC_IDLE;
    h->rec_error = ESP_OK;
    h->volume = APP_AUDIO_VOLUME_DEFAULT;
    h->playing = false;
    h->speaker_open = false;

    /* BSP singletons: only obtain them, never delete them. */
    h->mic = bsp_audio_codec_microphone_init();
    h->speaker = bsp_audio_codec_speaker_init();
    if (h->mic == NULL || h->speaker == NULL) {
        ESP_LOGE(TAG, "BSP ES8311 codec initialization failed");
        err = ESP_FAIL;
        goto fail;
    }

    *out_handle = h;
    return ESP_OK;

fail:
    if (h->state_lock) {
        vSemaphoreDelete(h->state_lock);
    }
    if (h->codec_lock) {
        vSemaphoreDelete(h->codec_lock);
    }
    if (h->ctrl_lock) {
        vSemaphoreDelete(h->ctrl_lock);
    }
    if (h->rec_done) {
        vSemaphoreDelete(h->rec_done);
    }
    if (h->play_done) {
        vSemaphoreDelete(h->play_done);
    }
    if (h->rec_raw) {
        heap_caps_free(h->rec_raw);
    }
    if (h->play_scratch) {
        heap_caps_free(h->play_scratch);
    }
    heap_caps_free(h);
    atomic_store(&s_instance_active, false);
    return err;
}

void app_audio_deinit(app_audio_handle_t h)
{
    if (h == NULL) {
        return;
    }

    atomic_store(&h->play_abort_req, true);
    atomic_store(&h->rec_abort_req, true);

    xSemaphoreTake(h->ctrl_lock, portMAX_DELAY);
    /* Re-assert after ctrl_lock in case a record_start() in progress cleared them. */
    atomic_store(&h->play_abort_req, true);
    atomic_store(&h->rec_abort_req, true);

    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    bool rec_running = (h->rec_state == REC_RECORDING);
    bool play_running = h->playing;
    xSemaphoreGive(h->state_lock);

    if (rec_running) {
        xSemaphoreTake(h->rec_done, portMAX_DELAY);
    } else {
        drain_semaphore(h->rec_done);
    }

    /* Free any captured WAV that was never collected by the caller. */
    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    if (h->rec_buf != NULL) {
        heap_caps_free(h->rec_buf);
        h->rec_buf = NULL;
    }
    h->rec_data_len = 0;
    h->rec_state = REC_IDLE;
    h->rec_error = ESP_OK;
    atomic_store(&h->recording_flag, false);
    xSemaphoreGive(h->state_lock);

    if (play_running) {
        xSemaphoreTake(h->play_done, portMAX_DELAY);
        /* Let the playback task finish its return path before freeing the handle. */
        vTaskDelay(1);
    } else {
        drain_semaphore(h->play_done);
    }

    xSemaphoreGive(h->ctrl_lock);

    /* Defensive cleanup: normally both codec devices are already closed. */
    xSemaphoreTake(h->codec_lock, portMAX_DELAY);
    (void)esp_codec_dev_close(h->mic);
    (void)esp_codec_dev_close(h->speaker);
    xSemaphoreGive(h->codec_lock);

    vSemaphoreDelete(h->state_lock);
    vSemaphoreDelete(h->codec_lock);
    vSemaphoreDelete(h->ctrl_lock);
    vSemaphoreDelete(h->rec_done);
    vSemaphoreDelete(h->play_done);
    heap_caps_free(h->rec_raw);
    heap_caps_free(h->play_scratch);
    heap_caps_free(h);
    atomic_store(&s_instance_active, false);
}

/* ------------------------------------------------------------------------- */
/* Public API: recording                                                     */
/* ------------------------------------------------------------------------- */

esp_err_t app_audio_record_start(app_audio_handle_t h)
{
    if (h == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(h->ctrl_lock, portMAX_DELAY);

    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    if (h->rec_state == REC_RECORDING || h->playing) {
        xSemaphoreGive(h->state_lock);
        xSemaphoreGive(h->ctrl_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (h->rec_buf != NULL) {
        /* Drop a previous auto-stopped result that was never collected. */
        heap_caps_free(h->rec_buf);
        h->rec_buf = NULL;
    }
    h->rec_data_len = 0;
    h->rec_error = ESP_OK;
    h->rec_state = REC_IDLE;
    xSemaphoreGive(h->state_lock);

    /* Drop a stale completion token from a previous auto-stopped/failed task. */
    drain_semaphore(h->rec_done);

    uint8_t *buf = alloc_large_buffer(REC_BUF_BYTES);
    if (buf == NULL) {
        ESP_LOGE(TAG, "failed to allocate %u-byte recording buffer", (unsigned)REC_BUF_BYTES);
        xSemaphoreGive(h->ctrl_lock);
        return ESP_ERR_NO_MEM;
    }

    /* Stereo I2S capture, downmixed to mono in record_task(). */
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = REC_SAMPLE_RATE_HZ,
        .bits_per_sample = 16,
        .channel = REC_I2S_CHANNELS,
        .channel_mask = 0,
    };

    int ret;
    xSemaphoreTake(h->codec_lock, portMAX_DELAY);
    ret = esp_codec_dev_open(h->mic, &fs);
    if (ret == ESP_CODEC_DEV_OK) {
        ret = esp_codec_dev_set_in_gain(h->mic, MIC_GAIN_DB);
    }
    if (ret != ESP_CODEC_DEV_OK) {
        (void)esp_codec_dev_close(h->mic);
    }
    xSemaphoreGive(h->codec_lock);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "failed to open microphone (codec ret=%d)", ret);
        heap_caps_free(buf);
        xSemaphoreGive(h->ctrl_lock);
        return ESP_FAIL;
    }

    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    h->rec_buf = buf;
    h->rec_data_len = 0;
    h->rec_error = ESP_OK;
    atomic_store(&h->rec_stop_req, false);
    atomic_store(&h->rec_abort_req, false);
    atomic_store(&h->recording_flag, true);
    h->rec_state = REC_RECORDING;
    xSemaphoreGive(h->state_lock);

    TaskHandle_t task = NULL;
    if (xTaskCreate(record_task, "app_audio_rec", REC_TASK_STACK_BYTES, h, REC_TASK_PRIORITY, &task) != pdPASS) {
        ESP_LOGE(TAG, "failed to create recording task");
        xSemaphoreTake(h->state_lock, portMAX_DELAY);
        atomic_store(&h->recording_flag, false);
        h->rec_state = REC_IDLE;
        h->rec_error = ESP_OK;
        uint8_t *to_free = h->rec_buf;
        h->rec_buf = NULL;
        xSemaphoreGive(h->state_lock);
        xSemaphoreTake(h->codec_lock, portMAX_DELAY);
        (void)esp_codec_dev_close(h->mic);
        xSemaphoreGive(h->codec_lock);
        heap_caps_free(to_free);
        xSemaphoreGive(h->ctrl_lock);
        return ESP_ERR_NO_MEM;
    }

    xSemaphoreGive(h->ctrl_lock);
    return ESP_OK;
}

esp_err_t app_audio_record_stop(app_audio_handle_t h, uint8_t **out_wav, size_t *out_len)
{
    if (h == NULL || out_wav == NULL || out_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_wav = NULL;
    *out_len = 0;

    xSemaphoreTake(h->ctrl_lock, portMAX_DELAY);

    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    rec_state_t state = h->rec_state;
    xSemaphoreGive(h->state_lock);

    if (state == REC_RECORDING) {
        atomic_store(&h->rec_stop_req, true);
        /* Bounded by the capture task finishing its current read chunk. */
        xSemaphoreTake(h->rec_done, portMAX_DELAY);
    } else {
        drain_semaphore(h->rec_done);
    }

    esp_err_t result;
    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    state = h->rec_state;
    if (state == REC_DONE && h->rec_buf != NULL) {
        uint8_t *buf = h->rec_buf;
        size_t len = APP_AUDIO_WAV_HEADER_BYTES + h->rec_data_len;
        h->rec_buf = NULL;
        h->rec_data_len = 0;
        h->rec_error = ESP_OK;
        h->rec_state = REC_IDLE;
        xSemaphoreGive(h->state_lock);
        *out_wav = buf;
        *out_len = len;
        result = ESP_OK;
    } else if (state == REC_FAILED) {
        result = (h->rec_error != ESP_OK) ? h->rec_error : ESP_FAIL;
        h->rec_error = ESP_OK;
        h->rec_state = REC_IDLE;
        xSemaphoreGive(h->state_lock);
    } else {
        xSemaphoreGive(h->state_lock);
        result = ESP_ERR_INVALID_STATE;
    }

    xSemaphoreGive(h->ctrl_lock);
    return result;
}

void app_audio_record_cancel(app_audio_handle_t h)
{
    if (h == NULL) {
        return;
    }

    xSemaphoreTake(h->ctrl_lock, portMAX_DELAY);
    atomic_store(&h->rec_abort_req, true);

    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    rec_state_t state = h->rec_state;
    xSemaphoreGive(h->state_lock);

    if (state == REC_RECORDING) {
        xSemaphoreTake(h->rec_done, portMAX_DELAY);
    } else {
        drain_semaphore(h->rec_done);
    }

    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    if (h->rec_buf != NULL) {
        heap_caps_free(h->rec_buf);
        h->rec_buf = NULL;
    }
    h->rec_data_len = 0;
    h->rec_error = ESP_OK;
    h->rec_state = REC_IDLE;
    atomic_store(&h->recording_flag, false);
    xSemaphoreGive(h->state_lock);

    xSemaphoreGive(h->ctrl_lock);
}

/* ------------------------------------------------------------------------- */
/* Public API: playback                                                      */
/* ------------------------------------------------------------------------- */

esp_err_t app_audio_play_wav(app_audio_handle_t h, const uint8_t *wav, size_t len)
{
    if (h == NULL || wav == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    wav_info_t info;
    esp_err_t result = wav_parse_pcm16(wav, len, &info);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "unsupported or malformed WAV (err=0x%x, len=%u)", (unsigned)result, (unsigned)len);
        return result;
    }

    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    if (h->playing || h->rec_state == REC_RECORDING) {
        xSemaphoreGive(h->state_lock);
        return ESP_ERR_INVALID_STATE;
    }
    /* Drop any stale completion token from an earlier, normally finished playback. */
    drain_semaphore(h->play_done);
    atomic_store(&h->play_abort_req, false);
    h->playing = true;
    atomic_store(&h->playing_flag, true);
    xSemaphoreGive(h->state_lock);

    const size_t frame_bytes = (size_t)info.channels * sizeof(int16_t);
    size_t chunk_frames = info.sample_rate / (1000 / PLAY_CHUNK_MS); /* 20 ms */
    if (chunk_frames == 0) {
        chunk_frames = 1;
    }
    uint8_t *scratch = h->play_scratch;
    size_t off = 0;
    bool aborted = false;
    bool speaker_opened = false;

    if (atomic_load(&h->play_abort_req)) {
        aborted = true;
    } else {
        esp_codec_dev_sample_info_t fs = {
            .sample_rate = info.sample_rate,
            .bits_per_sample = 16,
            .channel = PLAY_I2S_CHANNELS,
            .channel_mask = 0,
        };
        int ret;
        xSemaphoreTake(h->codec_lock, portMAX_DELAY);
        ret = esp_codec_dev_open(h->speaker, &fs);
        if (ret == ESP_CODEC_DEV_OK) {
            /* Re-read volume under codec_lock so set_volume() racing with open
             * is applied before the first sample is written. */
            xSemaphoreTake(h->state_lock, portMAX_DELAY);
            int volume = h->volume;
            xSemaphoreGive(h->state_lock);
            ret = esp_codec_dev_set_out_vol(h->speaker, volume);
        }
        if (ret == ESP_CODEC_DEV_OK) {
            xSemaphoreTake(h->state_lock, portMAX_DELAY);
            h->speaker_open = true;
            xSemaphoreGive(h->state_lock);
            speaker_opened = true;
        } else {
            (void)esp_codec_dev_close(h->speaker);
        }
        xSemaphoreGive(h->codec_lock);
        if (ret != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "failed to open speaker (codec ret=%d)", ret);
            result = ESP_FAIL;
        }
    }

    while (result == ESP_OK && !aborted && off < info.data_len) {
        if (atomic_load(&h->play_abort_req)) {
            aborted = true;
            break;
        }
        size_t frames = (info.data_len - off) / frame_bytes;
        if (frames > chunk_frames) {
            frames = chunk_frames;
        }
        if (frames == 0) {
            break;
        }

        /* Feed interleaved stereo with identical L/R slots: the ES8311 DAC is
         * mono, so mono WAV is duplicated and stereo WAV is averaged L/R. */
        int16_t *dst = (int16_t *)scratch;
        if (info.channels == 1) {
            for (size_t i = 0; i < frames; i++) {
                int16_t s;
                memcpy(&s, info.data + off + i * sizeof(int16_t), sizeof(s));
                memcpy(&dst[2 * i], &s, sizeof(s));
                memcpy(&dst[2 * i + 1], &s, sizeof(s));
            }
        } else {
            for (size_t i = 0; i < frames; i++) {
                int16_t l;
                int16_t r;
                memcpy(&l, info.data + off + i * 4, sizeof(l));
                memcpy(&r, info.data + off + i * 4 + 2, sizeof(r));
                int16_t mono = (int16_t)(((int32_t)l + (int32_t)r) / 2);
                memcpy(&dst[2 * i], &mono, sizeof(mono));
                memcpy(&dst[2 * i + 1], &mono, sizeof(mono));
            }
        }

        xSemaphoreTake(h->codec_lock, portMAX_DELAY);
        if (atomic_load(&h->play_abort_req)) {
            xSemaphoreGive(h->codec_lock);
            aborted = true;
            break;
        }
        int write_ret =
            esp_codec_dev_write(h->speaker, scratch, (int)(frames * PLAY_I2S_CHANNELS * sizeof(int16_t)));
        xSemaphoreGive(h->codec_lock);
        if (write_ret != ESP_CODEC_DEV_OK) {
            if (atomic_load(&h->play_abort_req)) {
                aborted = true; /* an aborted in-flight write is not a stream failure */
            } else {
                ESP_LOGE(TAG, "speaker write failed (codec ret=%d)", write_ret);
                result = ESP_FAIL;
            }
            break;
        }
        off += frames * frame_bytes;
    }

    /* Let the I2S DMA finish the queued tail; keep checking for stop. */
    if (result == ESP_OK && !aborted && speaker_opened && off >= info.data_len) {
        TickType_t step = pdMS_TO_TICKS(PLAY_DRAIN_STEP_MS);
        if (step == 0) {
            step = 1;
        }
        TickType_t total = pdMS_TO_TICKS(PLAY_DRAIN_MS);
        TickType_t start = xTaskGetTickCount();
        while ((xTaskGetTickCount() - start) < total) {
            if (atomic_load(&h->play_abort_req)) {
                aborted = true;
                break;
            }
            vTaskDelay(step);
        }
    }

    /* Close the speaker (under codec_lock), then publish completion. */
    xSemaphoreTake(h->codec_lock, portMAX_DELAY);
    if (speaker_opened) {
        xSemaphoreTake(h->state_lock, portMAX_DELAY);
        h->speaker_open = false;
        xSemaphoreGive(h->state_lock);
        int cret = esp_codec_dev_close(h->speaker);
        if (cret != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "close speaker failed (codec ret=%d)", cret);
        }
    }
    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    h->playing = false;
    atomic_store(&h->playing_flag, false);
    /*
     * Give the completion token under state_lock: a deinit() that sees
     * playing == false is then guaranteed the token is already pending and
     * that this function will not touch the handle after releasing the lock.
     */
    xSemaphoreGive(h->play_done);
    xSemaphoreGive(h->state_lock);
    xSemaphoreGive(h->codec_lock);

    if (aborted) {
        return ESP_ERR_NOT_FINISHED;
    }
    return result;
}

/* ------------------------------------------------------------------------- */
/* Public API: control, volume, self-test, status                            */
/* ------------------------------------------------------------------------- */

void app_audio_stop(app_audio_handle_t h)
{
    if (h == NULL) {
        return;
    }
    /* Atomics only: callable from a GSP/render callback. */
    atomic_store(&h->play_abort_req, true);
    atomic_store(&h->rec_abort_req, true);
}

esp_err_t app_audio_set_volume(app_audio_handle_t h, int volume)
{
    if (h == NULL || volume < APP_AUDIO_VOLUME_MIN || volume > APP_AUDIO_VOLUME_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t result = ESP_OK;
    xSemaphoreTake(h->codec_lock, portMAX_DELAY);
    xSemaphoreTake(h->state_lock, portMAX_DELAY);
    h->volume = volume;
    bool open = h->speaker_open;
    xSemaphoreGive(h->state_lock);
    if (open) {
        int ret = esp_codec_dev_set_out_vol(h->speaker, volume);
        if (ret != ESP_CODEC_DEV_OK && ret != ESP_CODEC_DEV_WRONG_STATE) {
            ESP_LOGE(TAG, "set speaker volume failed (codec ret=%d)", ret);
            result = ESP_FAIL;
        }
    }
    xSemaphoreGive(h->codec_lock);
    return result;
}

esp_err_t app_audio_play_test_tone(app_audio_handle_t h)
{
    if (h == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const size_t pcm_len = TEST_TONE_FRAMES * sizeof(int16_t);
    const size_t wav_len = APP_AUDIO_WAV_HEADER_BYTES + pcm_len;
    uint8_t *wav = alloc_small_buffer(wav_len);
    if (wav == NULL) {
        return ESP_ERR_NO_MEM;
    }

    wav_write_header(wav, (uint32_t)pcm_len, TEST_TONE_RATE_HZ, 1);
    int16_t *pcm = (int16_t *)(wav + APP_AUDIO_WAV_HEADER_BYTES);
    for (size_t i = 0; i < TEST_TONE_FRAMES; i++) {
        float sample = sinf(TEST_TONE_TWO_PI * (float)TEST_TONE_FREQ_HZ * (float)i / (float)TEST_TONE_RATE_HZ);
        float env = 1.0f;
        if (i < TEST_TONE_FADE_FRAMES) {
            env = (float)i / (float)TEST_TONE_FADE_FRAMES;
        } else if (i + TEST_TONE_FADE_FRAMES >= TEST_TONE_FRAMES) {
            env = (float)(TEST_TONE_FRAMES - 1 - i) / (float)TEST_TONE_FADE_FRAMES;
        }
        pcm[i] = (int16_t)(sample * TEST_TONE_AMPLITUDE * env);
    }

    esp_err_t err = app_audio_play_wav(h, wav, wav_len);
    heap_caps_free(wav);
    return err;
}

bool app_audio_is_recording(app_audio_handle_t h)
{
    return (h != NULL) ? atomic_load(&h->recording_flag) : false;
}

bool app_audio_is_playing(app_audio_handle_t h)
{
    return (h != NULL) ? atomic_load(&h->playing_flag) : false;
}
