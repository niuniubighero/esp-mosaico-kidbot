# app_audio

ESP-Mosaico（ESP32-S31）的音频应用组件：通过 BSP 的 ES8311 麦克风/扬声器接口完成**按住录音（16 kHz / 16-bit / 单声道 WAV）**和**播放 PCM16 WAV**，并支持播放中止、音量设置和内置测试音。为小团圆故事机的“按住说话 → 上传 ASR → 播放回复”链路提供音频底座。

> 状态：已通过 `esp32s31` 目标的工作区低噪声构建（见文末“构建验证”）；**尚未做硬件实测**（录音/播放音质、实际时延需在设备上确认）。

## 职责与边界

- 不直接操作 I2S / I2C / GPIO，不修改 BSP 或 `esp_codec_dev`。只调用：
  - `bsp_audio_codec_microphone_init()`、`bsp_audio_codec_speaker_init()`
  - `esp_codec_dev_open/close/read/write/set_in_gain/set_out_vol`
- 不负责：ASR 上传、网络、WAV 压缩解码（MP3/Opus）、重采样、混音、回声消除。
- BSP 的麦克风和扬声器句柄是进程级单例，因此**同一时刻只允许一个存活的 `app_audio_handle_t`**。
- 目录内容：

```
components/app_audio/
├── CMakeLists.txt
├── README.md
├── app_audio.c
└── include/app_audio.h
```

## 依赖

- `esp-mosaico-bsp`：由项目 `main/idf_component.yml` 的 `override_path` 引入，提供 `bsp/audio.h` 与 ES8311 初始化。
- `espressif__esp_codec_dev`：BSP 的 public 依赖带入（`managed_components/espressif__esp_codec_dev`，约 1.6），提供 `esp_codec_dev.h`。
- ESP-IDF：`esp_common`、`freertos`、`heap`、`esp_hw_support`、`log`、`esp_driver_i2s`（`bsp/audio.h` 需要 `driver/i2s_std.h`）。
- CMake（实际声明）：

```cmake
idf_component_register(
    SRCS "app_audio.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES
        esp-mosaico-bsp
        espressif__esp_codec_dev
        esp_driver_i2s
        driver
        freertos
        heap
        esp_hw_support
        log
)
```

`main` 接线时在自己的 `CMakeLists.txt` 中加入 `app_audio`（例如 `PRIV_REQUIRES app_audio`），并 `#include "app_audio.h"`。本组件不依赖 `main`、`app_story`、`app_display` 等其它应用组件。

## 录音格式与上限

| 项目 | 值 |
| --- | --- |
| 输出 WAV 格式 | RIFF/WAVE，PCM，16 kHz，16-bit，单声道（`format tag = 1`，44 字节头） |
| I2S 采集格式 | 16 kHz，16-bit，双声道（与 BSP `audio_loopback` 示例一致的 stereo slot 布局） |
| 下混 | 内部录制任务把每个 L/R 帧平均为单声道样本后再写入 WAV |
| 单次最长 | `APP_AUDIO_RECORD_MAX_SECONDS = 14` 秒（到点自动停止） |
| 最大 PCM | 16 × 2 × 1 × 14 = **448,000 字节** |
| 最大 WAV | **448,044 字节**（约 438 KiB，明显低于 Harness 3 MiB 的 ASR 限制） |
| 麦克风增益 | 30.0 dB（沿用 BSP loopback 示例的取值） |

设计取舍：没有采用 48 kHz 立体声 WAV（14 秒约 2.69 MB，虽在 3 MiB 内但上传更慢、占用更多内存），而是用与 BSP 示例一致的 16 kHz 双声道 I2S 采集再做软件下混，输出 16 kHz 单声道 WAV。ES8311 的采样率系数表支持 16 kHz（`MCLK = 256 × fs = 4.096 MHz`），采样率和 slot 的重新配置由 `esp_codec_dev_open()` 内部完成。录音格式目前固定为 16 kHz 单声道，不做运行时切换。

内存：每次 `app_audio_record_start()` 只分配**一块** `APP_AUDIO_RECORD_MAX_WAV_BYTES`（448,044 字节）的缓冲区（优先 PSRAM，失败回退内部 RAM），WAV 头直接写在这块缓冲区开头。`app_audio_record_stop()` 成功后所有权转交调用方，调用方必须用 `heap_caps_free()` 释放；缓冲区按最大时长分配，所以可能略大于返回的 `*out_len`。

14 秒上限到达时录制任务自动停止、关闭麦克风并保留结果；UI 可通过 `app_audio_is_recording()` 变为 `false` 感知到，然后照常调用 `app_audio_record_stop()` 取回 WAV。

## 播放格式

- 输入：完整 RIFF/WAVE 字节，`fmt ` 块中的格式为 PCM（`1`）或 `WAVE_FORMAT_EXTENSIBLE`（`0xFFFE`）且子格式为 PCM；`bits_per_sample == 16`；声道 `1` 或 `2`；采样率仅支持 **16000 / 24000 / 48000 Hz**。
- 解析会遍历 RIFF chunk（不假设固定 44 字节头，容忍 `LIST`/`fact` 等额外块），取 `data` 块；`data` 尾部不足一帧的多余字节省略，`data` 为空则报错。
- 扬声器以 WAV 的采样率、16-bit、**双声道 I2S** 打开（与 BSP loopback 示例相同的 2-slot 布局）。ES8311 的 DAC 与板载扬声器都是单声道，因此每个 20 ms 块都统一成“左右相同的单声道”再写入：
  - 单声道 WAV：每个样本复制到 L 和 R 两个 slot；
  - 立体声 WAV：按 `(L + R) / 2` 下混为单声道后复制到两个 slot（不依赖 ES8311 选择哪一个 I2S slot）。
- 音量：`app_audio_set_volume()` 的 0..100 直接交给 `esp_codec_dev_set_out_vol()`（ES8311 硬件音量），默认 70。0 对应 codec 的最小档（约 -50 dB），不是硬件静音。
- **不做重采样**：例如 8 kHz、22.05 kHz、44.1 kHz、32 kHz 会返回 `ESP_ERR_NOT_SUPPORTED`。
- 播放按 20 ms 一块写入扬声器，每块之间以及写前/写后检查原子停止标志；最后一块写完后最多做 120 ms 的可中断 DMA 排空（drain），然后关闭扬声器。WAV 缓冲区只读不改，调用返回后即可释放。立体声 WAV 会被下混为单声道输出（单扬声器），不会保留左右声道差异。

## 公共 API

完整契约见 [`include/app_audio.h`](include/app_audio.h) 的头注释。常量：

```c
#define APP_AUDIO_RECORD_SAMPLE_RATE_HZ   16000
#define APP_AUDIO_RECORD_BITS_PER_SAMPLE  16
#define APP_AUDIO_RECORD_CHANNELS         1
#define APP_AUDIO_RECORD_MAX_SECONDS      14
#define APP_AUDIO_WAV_HEADER_BYTES        44
#define APP_AUDIO_RECORD_MAX_PCM_BYTES    448000
#define APP_AUDIO_RECORD_MAX_WAV_BYTES    448044
#define APP_AUDIO_VOLUME_MIN              0
#define APP_AUDIO_VOLUME_MAX              100
#define APP_AUDIO_VOLUME_DEFAULT          70
```

函数签名：

```c
typedef struct app_audio *app_audio_handle_t;

esp_err_t app_audio_init(app_audio_handle_t *out_handle);
void      app_audio_deinit(app_audio_handle_t handle);

esp_err_t app_audio_record_start(app_audio_handle_t handle);
esp_err_t app_audio_record_stop(app_audio_handle_t handle, uint8_t **out_wav, size_t *out_len);
void      app_audio_record_cancel(app_audio_handle_t handle);

esp_err_t app_audio_play_wav(app_audio_handle_t handle, const uint8_t *wav, size_t len);
void      app_audio_stop(app_audio_handle_t handle);
esp_err_t app_audio_set_volume(app_audio_handle_t handle, int volume);
esp_err_t app_audio_play_test_tone(app_audio_handle_t handle);

bool      app_audio_is_recording(app_audio_handle_t handle);
bool      app_audio_is_playing(app_audio_handle_t handle);
```

### 生命周期与状态

- `app_audio_init()`：只分配句柄/同步对象/两个小复用缓冲（录音 raw 块 1,280 B、播放 scratch 3,840 B），并调用 BSP 获取 codec 句柄；**不打开** codec。重复调用（已有存活句柄）返回 `ESP_ERR_INVALID_STATE`。BSP 初始化失败返回 `ESP_FAIL`；内存不足返回 `ESP_ERR_NO_MEM`。
- `app_audio_deinit()`：可传 `NULL`。先请求中止，再等待在途播放/录制退出，释放未取走的 WAV 缓冲、同步对象与句柄；对 BSP 单例 codec 只调用 `esp_codec_dev_close()`，**从不 `esp_codec_dev_delete()`**（否则 BSP 缓存的指针会悬空，重新 init 会出问题）。调用前不得有其它任务正在使用同一个句柄。
- 录音与播放**互斥**：录制中调用 `app_audio_play_wav()` 返回 `ESP_ERR_INVALID_STATE`；播放中调用 `app_audio_record_start()` 返回 `ESP_ERR_INVALID_STATE`。需要切换时先 `app_audio_stop()` 并等 worker 返回，或等播放自然结束。
- 同一时刻只允许一次播放（并发的第二次 `app_audio_play_wav()` 返回 `ESP_ERR_INVALID_STATE`）。
- 可多次、交替调用 `record_start/stop`、`play_wav`、`play_test_tone`、`deinit/init`；内部会清掉上一次的完成信号，状态机会回到空闲。

### 录音状态机

```
IDLE --record_start()--> RECORDING --record_stop()--> DONE --record_stop()--> IDLE（交出 WAV）
                                  \--14 s 到点/错误--> DONE / FAILED --record_stop()--> IDLE
RECORDING --record_cancel()/app_audio_stop()--> IDLE（丢弃缓冲）
任何非 RECORDING 状态 --record_cancel()--> IDLE（同时释放未取走的 DONE 结果）
```

- `record_start()` 很快返回：分配缓冲、打开麦克风（I2C/寄存器配置）、创建内部录制任务（`app_audio_rec`，栈 4096 B，优先级 `tskIDLE_PRIORITY + 3`）。若上一次自动停止的结果尚未取走，会先释放旧缓冲再开始新录音（**旧结果丢失**，需要保留请在再次 start 前 stop 取走）。
- `record_stop()`：置“完成并保留”请求，等待录制任务退出（**有界**，见下节），补写 RIFF 头并把缓冲交给调用方。若 14 秒已自动停止，则直接取走结果。若当前没有录音也没有待取结果（例如从未开始、已 stop 过、被 cancel/stop 中止、被 `app_audio_stop()` 丢弃），返回 `ESP_ERR_INVALID_STATE`，`*out_wav=NULL`、`*out_len=0`。捕获到 0 个样本返回 `ESP_ERR_NOT_FOUND`；读失败返回 `ESP_FAIL`（两者都不返回缓冲）。
- `record_cancel()`：中止并**丢弃**录制/待取结果，等待录制任务退出；幂等，可传 `NULL`。
- `app_audio_stop()`：对录音而言等价于“中止并丢弃”（不是“完成并保留”）。如果录音已自动停止并处于待取状态，`app_audio_stop()` 不影响该结果，仍可用 `record_stop()` 取走或用 `record_cancel()` 丢弃。
- `record_stop()` / `record_cancel()` 与 `record_start()` 由内部 `ctrl_lock` 串行化；另一个任务同时调用时会先等待（通常几十毫秒）。

### 播放与停止

- `app_audio_play_wav()` **在调用任务里阻塞**直到播完/被中止/出错。它只适合独占的播放 worker task；不要在 GSP/render 回调、按键回调或持有 UI 锁时调用。
- 每块（20 ms 音频）写入前后都会检查原子 `play_abort_req`。
- `app_audio_stop()`：仅做原子存储（`play_abort_req = true`、`rec_abort_req = true`），**无锁、无阻塞、无内存分配、无日志、无 codec I/O**，幂等、可传 `NULL`。可在 GSP/render 回调（任务上下文）或其它任务里调用：
  - 正在播放的 `app_audio_play_wav()` 会在当前块附近退出，关闭扬声器并返回 `ESP_ERR_NOT_FINISHED`；
  - 正在录制的内部任务会丢弃数据、关闭麦克风并释放缓冲。
  - 若空闲时调用，只是留下中止请求；下一次 `record_start()` / `play_wav()` 会清零对应请求。
- `app_audio_play_test_tone()`：合成 1 秒 440 Hz 正弦（16 kHz 单声道 WAV，带 10 ms 淡入淡出），临时分配约 32 KB 缓冲后走 `app_audio_play_wav()`，返回码同播放（可能额外返回 `ESP_ERR_NO_MEM`）。

### 音量

- `app_audio_set_volume(handle, 0..100)`：范围外返回 `ESP_ERR_INVALID_ARG`。值保存在句柄里；播放未开启时只记录，下次 `esp_codec_dev_open()` 后自动应用；播放进行中则立即调用 `esp_codec_dev_set_out_vol()`（持 `codec_lock`，最多等待一次在途写入）。
- 注意：0 不是硬件静音，只是最小音量档。

## 线程安全与调用上下文

| API | 是否阻塞 | 可在 GSP/render 回调调用？ | 备注 |
| --- | --- | --- | --- |
| `app_audio_init` / `app_audio_deinit` | 是（初始化/等待回收） | **否** | 只在启动/退出或设置页 worker 里调用；deinit 不得与其它调用并发 |
| `app_audio_record_start` | 短暂（分配 + 打开麦克风 + 建任务） | **否** | 涉及 I2C/codec 配置 |
| `app_audio_record_stop` | 是，等待录制任务退出 | **否** | 通常约一个 20 ms 读块；最坏约 1.1 s（见下） |
| `app_audio_record_cancel` | 是（同上，等任务退出） | **否** | 无返回值，可传 `NULL` |
| `app_audio_play_wav` | 是，阻塞到播完/被中止 | **否** | 必须在独立 worker task 调用 |
| `app_audio_play_test_tone` | 是，约 1 秒 + 排空 | **否** | 工厂/上电自检 worker |
| `app_audio_stop` | **否**（纯原子操作） | **可以**（任务上下文） | 幂等；清理由 worker/内部任务完成 |
| `app_audio_set_volume` | 很短（可能等一次在途写） | **否** | 需要 codec I/O |
| `app_audio_is_recording` / `app_audio_is_playing` | **否**（原子读） | **可以**（任务上下文） | 不可作为严格同步原语 |

- **没有任何 API 是 ISR 安全的**。`app_audio_stop()` 只保证无锁、非阻塞、任务上下文可调用（GSP/render 回调是任务上下文）。
- 推荐的并发结构：一个按键/录音 worker（处理 press → `record_start`，release → `record_stop`，取消 → `record_cancel`，以及 ASR 上传）；一个播放 worker（`play_wav` / `play_test_tone`）；GSP/render 回调里只发事件，或在需要“立即闭嘴/立刻停止录音”时直接调用 `app_audio_stop()`。
- 因为 `play_wav` 会阻塞调用它的 worker，**不要让同一个 worker 在播放期间还需要处理按键事件**；把播放放到独立任务，停止由回调/其它任务调用 `app_audio_stop()` 完成。
- `app_audio_play_wav()` 对 WAV 缓冲只读，但调用期间 WAV 内存必须保持有效；返回后即可释放。它不会修改传入的字节。
- 内部互斥层次：`ctrl_lock`（录音控制）→ `state_lock`（短临界区）和 `codec_lock`（串行化 codec 调用）；`codec_lock` → `state_lock`（播放/音量）。`app_audio_stop()` 不取任何锁，因此不会与上述路径死锁。

## 时延上界

- `app_audio_record_start()`：正常为 O(数百 µs~数 ms) 的缓冲分配 + 一次 ES8311 打开（I2C）+ 建任务；若恰有 `record_stop/cancel` 持有 `ctrl_lock`，需等待其完成（有界，见下）。
- `app_audio_record_stop()` / `app_audio_record_cancel()`：置位后等待内部录制任务退出。录制任务每次读取 20 ms 音频（320 帧，16 kHz 双声道 = 1,280 B）；I2S 正常时**通常 ≤ ~20–40 ms** 返回。`esp_codec_dev_read()` 内部 I2S 读超时为 **1000 ms**，因此最坏情况约 **≤ 1.1 s**（任务恰好卡在一次超时读上，加调度）。
- `app_audio_play_wav()`：阻塞时长 ≈ 音频时长 + 最多 120 ms 的排空（被中止则立即结束排空）。中止检查粒度为 20 ms 音频；`esp_codec_dev_write()` 内部 I2S 写超时 1000 ms，因此 `app_audio_stop()` 到播放任务返回：**通常几十毫秒**，最坏受一次在途写超时约束（约 1 s）。
- `app_audio_stop()`：O(1) 原子写，无等待。

## 返回码约定

| 返回码 | 含义 |
| --- | --- |
| `ESP_OK` | 成功：初始化/开始录音/取到 WAV/播放完成/音量已生效或已记录 |
| `ESP_ERR_INVALID_ARG` | `handle` 为空（或需要的输出指针为空）、WAV 指针为空、音量越界 |
| `ESP_ERR_INVALID_STATE` | 重复 `init`；录音或播放状态不允许当前操作（同时录音+播放、重复播放、无录音时 `record_stop`、被 `app_audio_stop()` 中止后 `record_stop` 等） |
| `ESP_ERR_NO_MEM` | 无法分配句柄/同步对象/录音缓冲/测试音缓冲 |
| `ESP_ERR_NOT_FOUND` | `record_stop()` 时录音已停止但未捕获到任何样本（通常按住时间 < 一个 20 ms 读块） |
| `ESP_ERR_INVALID_SIZE` | WAV 结构错误：不是 RIFF/WAVE、chunk 截断、缺少 `fmt `/`data`、`block_align` 不一致、数据为空 |
| `ESP_ERR_NOT_SUPPORTED` | WAV 结构有效但不是受支持的 PCM16 单/双声道 16/24/48 kHz |
| `ESP_ERR_NOT_FINISHED` | `play_wav`/`play_test_tone` 被 `app_audio_stop()` 或 `app_audio_deinit()` 中断（属于正常取消，不是故障） |
| `ESP_FAIL` | BSP/codec 操作失败（打开失败、读/写失败、设置音量失败等）；具体 codec 返回值见日志 |

`record_stop()` 失败时保证 `*out_wav == NULL`、`*out_len == 0`。只有 `ESP_OK` 时返回的指针才非空，必须 `heap_caps_free()`。

## 用法示例

```c
#include "app_audio.h"
#include "esp_heap_caps.h"

static app_audio_handle_t s_audio;

/* 在初始化/设置 worker 中调用一次。 */
void audio_setup(void)
{
    ESP_ERROR_CHECK(app_audio_init(&s_audio));
    ESP_ERROR_CHECK(app_audio_set_volume(s_audio, APP_AUDIO_VOLUME_DEFAULT));
}

/* 按键 worker：按住时。 */
void on_ptt_pressed(void)
{
    esp_err_t err = app_audio_record_start(s_audio);
    if (err != ESP_OK) {
        /* 例如播放尚未结束：等待播放 worker 返回后再 start，或先 app_audio_stop()。 */
    }
}

/* 按键 worker：松开时（会等待最多约 1.1 s，但通常只等一个读块）。 */
void on_ptt_released(void)
{
    uint8_t *wav = NULL;
    size_t len = 0;
    if (app_audio_record_stop(s_audio, &wav, &len) == ESP_OK) {
        /* 交给上传 worker：上传完成后或取消时必须 heap_caps_free(wav)。 */
        asr_upload_enqueue(wav, len);
    }
}

/* 按键 worker：取消本次录音。 */
void on_ptt_cancelled(void)
{
    app_audio_record_cancel(s_audio);
}

/* 独立播放 worker：阻塞直到播完或被 app_audio_stop() 中断。 */
void on_play_job(const uint8_t *wav, size_t len)
{
    esp_err_t err = app_audio_play_wav(s_audio, wav, len);
    if (err == ESP_ERR_NOT_FINISHED) {
        /* 被 stop 中断，正常。 */
    }
    heap_caps_free((void *)wav); /* 若所有权在本 worker */
}

/* GSP/render 回调（任务上下文）：立即打断正在进行的播放/录音（录音数据丢弃）。
 * 注意：如果录音是“松开按键”要保留数据，请在按键 worker 调 record_stop()，而不是这里。 */
void on_stop_pressed_from_ui(void)
{
    app_audio_stop(s_audio);
    /* 播放 worker 会在几十毫秒内从 play_wav 返回；其后再 start 新录音。 */
}

/* 工厂/上电自检（在 worker 中调用）：1 秒 440 Hz 测试音。 */
void audio_factory_self_test(void)
{
    esp_err_t err = app_audio_play_test_tone(s_audio);
    /* ESP_OK = 播放完成；ESP_ERR_NOT_FINISHED = 被停止。 */
}

/* 退出/关闭音频（确保没有其它任务还在使用句柄）。 */
void audio_teardown(void)
{
    app_audio_deinit(s_audio);
    s_audio = NULL;
}
```

> 示例中的 `asr_upload_enqueue()` 等为上层占位。上传 worker 完成或取消上传后必须 `heap_caps_free()` WAV。若 UI 需要在录音时显示状态，可在渲染循环里读 `app_audio_is_recording()`（原子读）；超过 14 秒它会自动变成 `false`，此时仍可调 `record_stop()` 取回已录内容。

## 构建验证

在 `esp-mosaico-vibe-git` 工作区根执行（工作区配置的 IDF 为 `D:/code/esp-idf-pinned`，目标 `esp32s31`）：

```powershell
python submodule/esp-mosaico-utils/mosaico-tools/skills/idf-low-noise-build/scripts/idf_low_noise_build.py --project projects/xiaotuanzi build
```

结果（`app_audio` 已纳入配置；最终源码 = 16 kHz 录音 + 立体声下混播放）：

- **最终整机构建通过**：`run_id: 20261224-074437-build-53188`，`IDF LOW-NOISE BUILD: OK`，exit code 0，duration 20.3 s，target `esp32s31`，`xiaotuanzi.bin` 6,835,232 字节
- 该轮日志中可见 `app_audio.c.obj` 从最终源码重新编译并归档为 `projects/xiaotuanzi/build/esp-idf/app_audio/libapp_audio.a`（`[4/11] Building C object ... app_audio.c.obj`、`[6/11] Linking C static library ... libapp_audio.a`），`app_audio` **没有任何编译 warning**
- 构建汇总的 2 条 warning 是既有的 “untrusted component extension” 与 `vibe_mode` 分区容量提示，与 `app_audio` 无关
- 说明：验证期间其它组件在并行开发，`app_audio` 目录之外的临时编译错误/构建目录竞争曾导致个别整机构建失败（与本组件无关，也未修改那些文件）；上列最终整机构建为实际执行命令的通过记录

说明：本组件是在已有 `build/` 目录存在之后新增的，直接运行上面的 `build` 时 ninja 不会自动发现新的组件目录；需先用同一 IDF 环境执行一次 `idf.py reconfigure`（本次已执行，未改动任何项目配置/清单文件），之后上述 `build` 命令正常通过。全新 clone 或 `fullclean` 后直接运行 build 会自动扫描到 `components/app_audio`。

当前 `main` 尚未引用 `app_audio`，所以 `libapp_audio.a` 已编译但未被链接进 `xiaotuanzi.elf`；主代理接线（在 `main` 的 `CMakeLists.txt` 增加 `app_audio` 并在代码里调用）后才会进入最终镜像。

## 已知限制与未验证项

- **未做硬件实测**：按要求没有触发物理录音/播放。实际 ES8311 在 16 kHz 双声道采集 → 下混的电平/增益、噪声、PA 音量听感、`app_audio_stop()` 的实际中断时延、14 秒自停的真实时长都需在设备上验证。
- 采集固定为 16 kHz 单声道 WAV；播放不支持 8/22.05/32/44.1 kHz 及非 PCM16（如 24-bit、float、ADPCM、MP3、Opus）。
- 录音与播放互斥且无 AEC/回声消除；播放时不能同时录音。
- `app_audio_stop()` 对录音是丢弃语义；要保留数据请在按键 worker 调 `app_audio_record_stop()`。
- 每次录音会分配约 438 KiB（优先 PSRAM）；若 PSRAM 不可用且内部 RAM 碎片化，`record_start()` 可能返回 `ESP_ERR_NO_MEM`。返回的 WAV 由调用方负责释放，反复 start 而不 stop 时旧结果会被自动释放（数据丢失）。
- 若 `record_stop()` 与另一任务的 `app_audio_stop()` 竞争，结果可能被丢弃并返回 `ESP_ERR_INVALID_STATE`；按键释放与“停止”按钮不要同时驱动同一次录音。
- BSP 单例 codec 在 `app_audio_deinit()` 后仍由 BSP 持有；再次 `app_audio_init()` 可复用。不要绕过本组件直接长期占用同一个 ES8311，否则 I2S 采样率/声道会互相冲突。
- `esp_codec_dev_open()` 的 I2S 重配置依赖上游 `espressif__esp_codec_dev` 1.6（当前 `managed_components` 版本）；升级该依赖后需重新验证 16/24/48 kHz 播放与 16 kHz 录音。
