// SPDX-License-Identifier: Apache-2.0
#pragma once

/*
 * app_audio - press-to-talk WAV recording and WAV/PCM playback for ESP-Mosaico.
 *
 * The component drives the BSP ES8311 microphone/speaker interfaces through
 * esp_codec_dev. It does NOT touch I2S, I2C, GPIO or BSP configuration itself.
 *
 * Threading model (see README.md for the full contract):
 *  - All blocking APIs must be called from a normal worker task, never from a
 *    GSP/render callback and never from an ISR.
 *  - Only app_audio_stop(), app_audio_is_recording() and app_audio_is_playing()
 *    are lock-free, non-blocking and safe to call from a GSP/render callback.
 *  - app_audio_play_wav() blocks the calling task for the whole playback. It
 *    must run on a dedicated worker task so that app_audio_stop() can be called
 *    from another task to interrupt it.
 *  - Recording runs in an internal task owned by the handle; record_start()
 *    returns immediately after the capture is armed.
 *  - Recording and playback are mutually exclusive. A new recording or
 *    playback started while the other direction is active returns
 *    ESP_ERR_INVALID_STATE; the caller must stop/wait first.
 *  - Only one live handle may exist at a time (the BSP codec devices are
 *    singletons): a second app_audio_init() returns ESP_ERR_INVALID_STATE.
 *  - app_audio_deinit() must not race with other API calls on the same handle.
 *    It aborts and reaps in-flight playback/recording before freeing memory.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Opaque handle returned by app_audio_init(). */
typedef struct app_audio *app_audio_handle_t;

/** Format produced by app_audio_record_stop(): 16 kHz, 16-bit, mono PCM WAV. */
#define APP_AUDIO_RECORD_SAMPLE_RATE_HZ 16000
#define APP_AUDIO_RECORD_BITS_PER_SAMPLE 16
#define APP_AUDIO_RECORD_CHANNELS 1

/** Hard recording limit; recording stops automatically once it is reached. */
#define APP_AUDIO_RECORD_MAX_SECONDS 14

/** Size of the canonical PCM RIFF/WAVE header written by the recorder. */
#define APP_AUDIO_WAV_HEADER_BYTES 44

/** PCM payload bytes captured at the hard limit (16000 * 2 * 1 * 14). */
#define APP_AUDIO_RECORD_MAX_PCM_BYTES \
    (APP_AUDIO_RECORD_SAMPLE_RATE_HZ * (APP_AUDIO_RECORD_BITS_PER_SAMPLE / 8) * \
     APP_AUDIO_RECORD_CHANNELS * APP_AUDIO_RECORD_MAX_SECONDS)

/** Maximum WAV size returned by app_audio_record_stop() (44 + 448000 bytes). */
#define APP_AUDIO_RECORD_MAX_WAV_BYTES \
    (APP_AUDIO_WAV_HEADER_BYTES + APP_AUDIO_RECORD_MAX_PCM_BYTES)

/** Volume range and default for the speaker (passed to esp_codec_dev). */
#define APP_AUDIO_VOLUME_MIN 0
#define APP_AUDIO_VOLUME_MAX 100
#define APP_AUDIO_VOLUME_DEFAULT 70

/**
 * @brief Create the audio handle and initialize the BSP ES8311 devices.
 *
 * Calls bsp_audio_codec_microphone_init() and bsp_audio_codec_speaker_init().
 * The codec devices are not opened here; each operation opens/closes its own
 * direction with the format it needs. Must be called from a normal task.
 *
 * @param[out] out_handle Receives the handle on success; set to NULL on error.
 * @return ESP_OK on success.
 *         ESP_ERR_INVALID_ARG if out_handle is NULL.
 *         ESP_ERR_INVALID_STATE if another handle is already active.
 *         ESP_ERR_NO_MEM if handle/synchronization objects cannot be allocated.
 *         ESP_FAIL if the BSP codec initialization fails.
 */
esp_err_t app_audio_init(app_audio_handle_t *out_handle);

/**
 * @brief Destroy the handle and release all application-owned resources.
 *
 * Requests abort of in-flight playback/recording and waits for them to finish
 * before freeing memory. The BSP codec handles are singletons owned by the BSP
 * and are only closed here, never deleted. Must not race with other API calls
 * on the same handle. Safe to call with NULL.
 *
 * @param handle Handle from app_audio_init().
 */
void app_audio_deinit(app_audio_handle_t handle);

/**
 * @brief Start capturing microphone audio (non-blocking with respect to the
 *        duration of the recording; capture runs in an internal task).
 *
 * The capture format is 16 kHz / 16-bit / stereo on the I2S bus, downmixed to
 * 16 kHz / 16-bit / mono PCM in software. Recording stops automatically after
 * APP_AUDIO_RECORD_MAX_SECONDS (14 s) and the result can then be collected
 * with app_audio_record_stop().
 *
 * Any previously auto-stopped, still uncollected recording is freed first.
 *
 * @param handle Handle from app_audio_init().
 * @return ESP_OK if recording was armed.
 *         ESP_ERR_INVALID_ARG if handle is NULL.
 *         ESP_ERR_INVALID_STATE if already recording, or if playback is active.
 *         ESP_ERR_NO_MEM if the WAV buffer cannot be allocated.
 *         ESP_FAIL if the microphone cannot be opened/configured.
 *
 * Call from a worker task only. Does not block on audio I/O for longer than
 * the codec open (I2C) and allocation take.
 */
esp_err_t app_audio_record_start(app_audio_handle_t handle);

/**
 * @brief Finish recording and return the captured WAV.
 *
 * Signals the capture task, waits for it to exit, writes the final RIFF header
 * and transfers buffer ownership to the caller. If recording already stopped
 * automatically at the 14 s limit, simply collects that result.
 *
 * The returned buffer is allocated with heap_caps_malloc() (PSRAM preferred,
 * internal RAM fallback) and must be released by the caller with
 * heap_caps_free(). It is a complete RIFF/WAVE file: PCM, mono, 16-bit,
 * 16 kHz. The buffer may be slightly larger than *out_len because it was
 * allocated for the maximum duration.
 *
 * Waiting is bounded by one internal microphone read: typically about one
 * 20 ms chunk, worst case the codec driver's 1000 ms I2S read timeout.
 *
 * @param handle  Handle from app_audio_init().
 * @param out_wav Receives the WAV buffer; set to NULL unless ESP_OK is returned.
 * @param out_len Receives the WAV length in bytes; set to 0 unless ESP_OK.
 * @return ESP_OK on success.
 *         ESP_ERR_INVALID_ARG if handle/out_wav/out_len is NULL.
 *         ESP_ERR_INVALID_STATE if no recording is active and no result is
 *         pending (for example after cancel, an app_audio_stop() abort, or a
 *         second stop call).
 *         ESP_ERR_NOT_FOUND if the recording was stopped before any audio
 *         sample was captured.
 *         ESP_FAIL if capturing failed.
 *
 * Call from a worker task only, never from a callback/ISR.
 */
esp_err_t app_audio_record_stop(app_audio_handle_t handle, uint8_t **out_wav, size_t *out_len);

/**
 * @brief Abort recording (if any) and discard its buffered PCM/WAV data.
 *
 * Waits for the internal capture task to exit (same bound as record_stop).
 * If recording already auto-stopped, its pending result is freed as well.
 * Idempotent. Safe to call with NULL.
 *
 * @param handle Handle from app_audio_init().
 */
void app_audio_record_cancel(app_audio_handle_t handle);

/**
 * @brief Play a complete RIFF/WAVE PCM16 file through the BSP speaker.
 *
 * Supported input: RIFF/WAVE with fmt tag PCM (1) or WAVE_FORMAT_EXTENSIBLE
 * with PCM subformat, 16 bits per sample, 1 or 2 channels, and sample rate
 * 16000, 24000 or 48000 Hz. The speaker is opened at the WAV sample rate with
 * 2 I2S channels. The ES8311 DAC and the speaker are mono: mono WAV data is
 * duplicated to both I2S slots and stereo WAV data is averaged (L+R)/2 and
 * written identically to both slots, chunk by chunk.
 *
 * Blocks the calling task until playback completes, fails, or is interrupted
 * by app_audio_stop()/app_audio_deinit(). Between 20 ms chunks the abort flag
 * is checked, so a stop normally takes effect within tens of milliseconds;
 * the worst case is bounded by one codec write (driver timeout 1000 ms).
 * After the last sample a short (up to 120 ms) abortable drain lets the I2S
 * DMA finish. The speaker is closed before returning.
 *
 * The WAV buffer is only read, never modified, and can be freed as soon as
 * this call returns. Its memory must stay valid for the whole call. Do not
 * call this concurrently with itself, with recording, or from a callback.
 *
 * @param handle Handle from app_audio_init().
 * @param wav    WAV bytes; must remain valid until the call returns.
 * @param len    WAV length in bytes.
 * @return ESP_OK when playback completed.
 *         ESP_ERR_INVALID_ARG if handle or wav is NULL.
 *         ESP_ERR_INVALID_SIZE if the RIFF/WAVE structure is malformed,
 *         truncated, has inconsistent block alignment, or has no audio data.
 *         ESP_ERR_NOT_SUPPORTED if the WAV is valid but not PCM16 mono/stereo
 *         at 16/24/48 kHz.
 *         ESP_ERR_INVALID_STATE if playback or recording is already active.
 *         ESP_ERR_NOT_FINISHED if interrupted by app_audio_stop()/deinit.
 *         ESP_FAIL if the speaker cannot be opened or an audio write fails.
 */
esp_err_t app_audio_play_wav(app_audio_handle_t handle, const uint8_t *wav, size_t len);

/**
 * @brief Request an immediate stop of playback and cancel any active recording.
 *
 * Lock-free, non-blocking, idempotent, no allocation, no logging, no codec I/O.
 * Safe to call from a GSP/render callback or another task. It only sets atomic
 * abort requests: the worker's app_audio_play_wav() returns
 * ESP_ERR_NOT_FINISHED and the internal recording task discards its data and
 * releases its buffer. A recording that already auto-stopped is not affected
 * (use record_stop() to collect it or record_cancel() to drop it).
 * No API in this component is ISR-safe; call this from task context.
 *
 * @param handle Handle from app_audio_init(); NULL is ignored.
 */
void app_audio_stop(app_audio_handle_t handle);

/**
 * @brief Set the speaker volume (0..100, default APP_AUDIO_VOLUME_DEFAULT).
 *
 * The value is remembered even when the speaker is closed and applied on the
 * next playback; when playback is active it is applied immediately through
 * esp_codec_dev_set_out_vol(). 0 maps to the codec's minimum level, not a
 * hard mute.
 *
 * @param handle Handle from app_audio_init().
 * @param volume Volume in [APP_AUDIO_VOLUME_MIN, APP_AUDIO_VOLUME_MAX].
 * @return ESP_OK on success (including when stored for later playback).
 *         ESP_ERR_INVALID_ARG if handle is NULL or volume is out of range.
 *         ESP_FAIL if the running speaker rejects the new volume.
 *
 * Call from a worker task only (may briefly block on an in-flight write).
 */
esp_err_t app_audio_set_volume(app_audio_handle_t handle, int volume);

/**
 * @brief Play a short built-in 440 Hz test tone (1 s, 16 kHz mono PCM16 WAV).
 *
 * Synthesizes the WAV in a temporary heap buffer, then behaves exactly like
 * app_audio_play_wav() (same blocking, abort and return-code rules). Useful
 * for a factory/power-on speaker self-test from a worker task.
 *
 * @param handle Handle from app_audio_init().
 * @return Same as app_audio_play_wav(), plus ESP_ERR_NO_MEM if the temporary
 *         WAV buffer cannot be allocated.
 */
esp_err_t app_audio_play_test_tone(app_audio_handle_t handle);

/**
 * @brief Lock-free status query: true while the capture task is recording.
 *
 * Safe from a GSP/render callback. Returns false when the 14 s limit auto-stop
 * has occurred even if the WAV result has not been collected yet. NULL -> false.
 */
bool app_audio_is_recording(app_audio_handle_t handle);

/**
 * @brief Lock-free status query: true while app_audio_play_wav() is active.
 *
 * Safe from a GSP/render callback. NULL -> false.
 */
bool app_audio_is_playing(app_audio_handle_t handle);

#ifdef __cplusplus
}
#endif
