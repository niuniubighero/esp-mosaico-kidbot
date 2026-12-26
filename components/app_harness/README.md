# app_harness — Kids Harness 网关设备端客户端

`app_harness` 是小团子（ESP32-S31）调用 Kids Harness 网关 `/api/v1/*` 的
HTTP(S)/JSON 客户端组件。它封装了配对、启动配置、偏好更新、故事回合、语音识别、
音频下载以及对应的鉴权头和响应校验。组件只负责“发一次请求并解析一次响应”，
不管理 Wi-Fi / 网络连接生命周期，不重试，不持久化任何数据。

接口协议以 `projects/xiaotuanzi/harness/README.md` 和 `harness/server.py` 为准。
本文档说明的是本组件的 API、内存所有权、限制与用法。

## 目录

| 文件 | 说明 |
| --- | --- |
| `include/app_harness.h` | 唯一公开头文件：类型、错误码、API 声明 |
| `app_harness.c` | 请求构造、`esp_http_client` 传输、响应校验、诊断 |
| `app_harness_json.c` / `app_harness_json.h` | 私有、有界的 JSON 解析器与转义写出器 |
| `CMakeLists.txt` | IDF 组件注册与依赖声明 |

## 依赖与编译前提

```cmake
idf_component_register(
    SRCS "app_harness.c" "app_harness_json.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES esp_http_client mbedtls log)
```

- 传输使用 ESP-IDF 自带的 `esp_http_client`；HTTPS 证书校验使用 `mbedtls` 的
  `esp_crt_bundle_attach`（`esp_crt_bundle.h`）。
- **关于 cJSON**：已核实本仓库固定的 ESP-IDF（commit `7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`，
  6.x）**已移除内置 `json` 组件**，`components/json` 与 `cJSON.h` 均不存在；官方迁移说明
  要求改用组件管理器的 `espressif/cjson`。为遵守“只修改 `components/app_harness/**`、
  不改 `managed_components/` 与 `dependencies.lock`”的边界，本组件**没有**引入 cJSON 或
  任何托管组件，也不提供 `idf_component.yml`；协议所需的 JSON 解析/转义由
  `app_harness_json.c` 自带的私有实现完成（UTF-8、深度、节点数、字节数均有上限）。
  接入 `main` 时**不需要**为 `app_harness` 添加 `json`/`cjson` 依赖。
- HTTPS 需要工程配置启用 `CONFIG_ESP_HTTP_CLIENT_ENABLE_HTTPS=y` 和
  `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y`（当前工程的 `sdkconfig` 已启用二者）。
  若证书束未编译进固件，HTTPS 调用返回 `ESP_ERR_NOT_SUPPORTED`，组件不会退化为不校验证书。

### 接线示例（由 main 负责）

`main/CMakeLists.txt` 的 `idf_component_register(... PRIV_REQUIRES ...)` 中加入
`app_harness` 即可（若把本组件头文件暴露到 main 的公开头中，则放 `REQUIRES`）。
本组件自身不需要改动 `main`、`app_story`、配置或 `managed_components`。

```c
#include "app_harness.h"
#include "mbedtls/platform_util.h"
#include <stdlib.h>

/* 示例：在 Wi-Fi 已连接的任务中调用；句柄由调用者保存并串行使用。 */
void example_usage(const char *base_url, const char *saved_token_or_null)
{
    app_harness_handle_t harness = NULL;
    esp_err_t err = app_harness_init(&harness, base_url, saved_token_or_null);
    if (err != ESP_OK) {
        return; /* 参数/内存错误，见 app_harness_strerror(err) */
    }

    app_harness_health_t health;
    if (app_harness_health(harness, &health) == ESP_OK) {
        /* health.ok; health.mode 为 "mock" 或 "live" */
    }

    if (!app_harness_has_token(harness)) {
        /* 配对码由管理台生成，6 位数字，仅一次有效。成功后句柄自动采用新 token。 */
        app_harness_pairing_t pairing;
        err = app_harness_pair(harness, "042816", &pairing);
        if (err == ESP_OK) {
            /* 调用者负责把 pairing.device_id / pairing.device_token 存入 NVS；
             * device_token 只由 /pair 返回一次，组件不落盘。 */
        }
        mbedtls_platform_zeroize(&pairing, sizeof(pairing));
    }

    app_harness_bootstrap_t boot;
    err = app_harness_bootstrap(harness, &boot);
    if (err == ESP_OK) {
        /* boot.age_code(23/45/68), boot.session_limit(10/15/20), boot.theme(0..3), boot.profile */
        (void)app_harness_put_preferences(harness, boot.age_code, boot.session_limit, boot.theme);
    }

    app_harness_turn_t turn;
    err = app_harness_turn(harness, APP_HARNESS_INPUT_SEED, 0, NULL, NULL, NULL, &turn);
    if (err == ESP_OK) {
        for (int i = 0; i < turn.segment_count; i++) {
            const app_harness_segment_t *seg = &turn.segments[i];
            if (seg->audio_url[0] == '\0') {
                continue; /* mock 模式或该段 TTS 失败：audio_url 为 null */
            }
            uint8_t *audio = NULL;
            size_t audio_len = 0;
            if (app_harness_download_audio(harness, seg->audio_url, &audio, &audio_len) == ESP_OK) {
                /* 播放 audio_len 字节；用完必须 free(audio)。 */
                free(audio);
            }
        }
        if (!turn.ending && turn.choice_count > 0) {
            /* 续写：choice_id 必填，session_id 用于指定会话（也可传 NULL）。 */
            (void)app_harness_turn(harness, APP_HARNESS_INPUT_CHOICE, 0, NULL,
                                   turn.choices[0].id, turn.session_id, &turn);
        }
    }

    /* 麦克风录音（WAV 原始字节，1..3 MiB）→ 文本。 */
    char transcript[512];
    /* err = app_harness_asr(harness, wav, wav_len, "audio/wav", transcript, sizeof transcript); */

    app_harness_deinit(harness); /* 清零 token 并释放；NULL 安全 */
}
```

注意事项：

- 这些函数是**同步阻塞**调用，必须在普通任务上下文（非 ISR）中调用，并且调用前网络已就绪。
  HTTPS 握手/TLS 读写会在调用者栈上占用较多空间，建议任务至少留有几 KiB 空闲栈。
- 一个 `app_harness_handle_t` **不是线程安全的**：同一句柄不能并发调用，应串行使用或每任务
  各自创建句柄。不同句柄之间没有共享可变状态。
- 组件**不重试**：超时/传输失败/5xx 由调用者决定是否重试。`POST /api/v1/pair` 是一次性的，
  `POST /api/v1/turns` 也不是幂等操作，盲目重试可能重复消费；请按业务权衡。
- 组件**不持久化** token 或偏好；`pairing.device_token` 仅通过 `/pair` 响应返回一次，
  保存/清除由 main 负责（NVS 等）。
- HTTP 仅作为**显式开发模式**：`base_url` 以 `http://` 开头即可使用（明文、无隐私保护）。
  **生产环境必须使用 HTTPS**（`https://` 反向代理到网关，见网关 README 的 TLS 说明）。
  组件不会把 `http://` 自动升级，也不会在 HTTPS 失败后回退到 HTTP。

## API 一览

```c
typedef struct app_harness *app_harness_handle_t;

typedef struct { char device_id[64]; char device_token[160]; } app_harness_pairing_t;
typedef struct { int age_code; int session_limit; int theme; char profile[48]; } app_harness_bootstrap_t;
typedef struct { char text[320]; char mood[24]; char audio_url[320]; } app_harness_segment_t;
typedef struct { char id[48]; char label[64]; } app_harness_choice_t;
typedef struct {
    char turn_id[64]; char session_id[64];
    app_harness_segment_t segments[5]; int segment_count;
    app_harness_choice_t choices[2]; int choice_count;
    bool ending;
} app_harness_turn_t;
typedef struct { bool ok; char mode[16]; } app_harness_health_t;

typedef enum {
    APP_HARNESS_INPUT_SEED = 0, APP_HARNESS_INPUT_FREE,
    APP_HARNESS_INPUT_TEXT, APP_HARNESS_INPUT_CHOICE,
} app_harness_input_kind_t;

esp_err_t app_harness_init(app_harness_handle_t *out, const char *base_url, const char *device_token_or_null);
void      app_harness_deinit(app_harness_handle_t handle);
esp_err_t app_harness_set_token(app_harness_handle_t handle, const char *device_token_or_null);
bool      app_harness_has_token(app_harness_handle_t handle);
esp_err_t app_harness_set_timeout_ms(app_harness_handle_t handle, int timeout_ms);
esp_err_t app_harness_health(app_harness_handle_t handle, app_harness_health_t *out);
esp_err_t app_harness_pair(app_harness_handle_t handle, const char *code, app_harness_pairing_t *out);
esp_err_t app_harness_bootstrap(app_harness_handle_t handle, app_harness_bootstrap_t *out);
esp_err_t app_harness_put_preferences(app_harness_handle_t handle, int age_code, int limit_minutes, int theme);
esp_err_t app_harness_turn(app_harness_handle_t handle, app_harness_input_kind_t kind,
                           int seed, const char *text, const char *choice_id,
                           const char *session_id, app_harness_turn_t *out);
esp_err_t app_harness_asr(app_harness_handle_t handle, const void *audio, size_t audio_len,
                          const char *content_type, char *text, size_t text_cap);
esp_err_t app_harness_download_audio(app_harness_handle_t handle, const char *url,
                                     uint8_t **out, size_t *out_len);
int         app_harness_last_http_status(app_harness_handle_t handle);
const char *app_harness_last_error_code(app_harness_handle_t handle);
const char *app_harness_strerror(esp_err_t err);
```

### 生命周期与配置

| 函数 | 说明 |
| --- | --- |
| `app_harness_init` | 分配并初始化句柄（`calloc`，约 2.4 KiB）。`base_url` 必填，规则见下；`device_token_or_null` 为 `NULL`/`""` 表示未配对。失败时 `*out = NULL`。 |
| `app_harness_deinit` | 用 `mbedtls_platform_zeroize` 清零句柄内 token 等全部内容后 `free`；`NULL` 安全。 |
| `app_harness_set_token` | 校验并替换 token；`NULL`/`""` 清除。非法 token 返回 `ESP_ERR_INVALID_ARG` 且不改变旧 token。 |
| `app_harness_has_token` | 是否持有非空 token。 |
| `app_harness_set_timeout_ms` | 设置每次 socket 操作的超时，范围 1000..120000 ms；默认 `APP_HARNESS_DEFAULT_TIMEOUT_MS` = 20000 ms。 |

`base_url` 规则：必须以 `http://` 或 `https://` 开头（scheme 不区分大小写），包含非空
authority；不允许 `userinfo@`、`?query`、`#fragment`、反斜杠、空白/控制字符或非 ASCII 字节；
长度必须小于 256 字节。末尾 `/` 会被去掉；host 后可带路径前缀，例如
`https://example.test/prefix` → API 请求为 `https://example.test/prefix/api/v1/...`。
`origin`（`scheme://host[:port]`）在初始化时保存，用于音频相对路径解析。

`device_token` 规则：1..159 个可见 ASCII 字符（`0x21..0x7E`，不含空格/控制字符）。
网关当前签发的是 `secrets.token_urlsafe(32)`（43 个字符），容量有余量。

### 端点方法

| 函数 | 请求 | 说明 |
| --- | --- | --- |
| `app_harness_health` | `GET /api/v1/health`（公开，**不发送** Authorization） | 解析 `ok`(bool) 与 `mode`(非空字符串，≤15 字节) 到 `app_harness_health_t`。 |
| `app_harness_pair` | `POST /api/v1/pair`，`{"code":"<6位数字>"}`（公开） | 本地要求 `code` 恰为 6 个 ASCII 数字。成功解析 `device_id`、`device_token` 写入 `out`，并**自动**把该 token 设入句柄（后续可直接调用受保护接口）。失败时 `out` 被清零。 |
| `app_harness_bootstrap` | `GET /api/v1/bootstrap`（Bearer） | 解析 `age_code`、`session_limit`、`theme`（JSON 整数）和 `profile`（非空字符串）。 |
| `app_harness_put_preferences` | `PUT /api/v1/preferences`（Bearer），`{"age_code":…,"limit_minutes":…,"theme":…}` | 三个字段总是全部发送。客户端先校验 `age_code ∈ {23,45,68}`、`limit_minutes ∈ {10,15,20}`、`theme ∈ {0..3}`，非法直接 `ESP_ERR_INVALID_ARG` 不发请求。要求 2xx 响应的 JSON 对象包含 `"ok": true`。 |
| `app_harness_turn` | `POST /api/v1/turns`（Bearer） | 见下文的 kind 映射与响应校验。 |
| `app_harness_asr` | `POST /api/v1/asr`（Bearer），原始音频字节 | `content_type` 为 `NULL` 时发送 `audio/wav`，否则原样发送（须为 1..63 个可见 ASCII 字节，如 `audio/wav`、`audio/ogg`、`application/octet-stream`）。不接受 multipart 表单（请用原始音频）。响应 JSON 的 `text` 字符串复制到调用者缓冲区并 NUL 结尾；放不下返回 `APP_HARNESS_ERR_RESPONSE_TOO_LONG` 且 `text[0]='\0'`。成功时允许空字符串。 |
| `app_harness_download_audio` | `GET <解析后的音频 URL>`（Bearer，`Accept: audio/*`） | 成功时 `*out` 为 `malloc` 分配的字节缓冲（调用者用 `free()` 释放），`*out_len` 为 1..4 MiB；任何失败都 `*out=NULL, *out_len=0`。2xx 的空响应体视为 `APP_HARNESS_ERR_RESPONSE_FORMAT`。 |
| `app_harness_last_http_status` | — | 最近一次调用收到的 HTTP 状态码；`0` 表示该次调用没有收到 HTTP 响应（含本地参数错误）。 |
| `app_harness_last_error_code` | — | 最近一次非 2xx 响应 JSON 中 `error` 字段的机器码（仅保留 `[a-z0-9_]`，最多 47 字节），例如 `invalid_token`、`invalid_pair_code`、`audio_too_large`；没有则为 `""`。中文 `message` 不保存、不记录。 |
| `app_harness_strerror` | — | 把本组件错误码或常见 `esp_err_t` 映射为静态英文描述；未知码回退到 `esp_err_to_name`。 |

`app_harness_last_http_status` / `app_harness_last_error_code` 在每个公开 API 调用开始时重置，
因此一次失败后的诊断只对应最近那次调用。服务器返回的机器错误码对排查有用，但不包含
token、音频或儿童文本；客户端也不会把响应里的 `message` 回显到日志或诊断。

### `app_harness_turn` 的输入构造

`kind` 决定发送的 JSON；与当前 `kind` 无关的参数被忽略（可为任意值/NULL）：

| `kind` | 发送的 JSON | 客户端本地校验 |
| --- | --- | --- |
| `APP_HARNESS_INPUT_SEED` | `{"input":"seed","seed":N}`；`seed < 0` 时省略 `seed`（网关自动选未用过的主题） | `seed ∈ {-1,0,1,2}` |
| `APP_HARNESS_INPUT_FREE` | `{"input":"free"}` | 无 |
| `APP_HARNESS_INPUT_TEXT` | `{"input":"text","text":"…"}` | `text != NULL`；1..1200 字节；合法 UTF-8。字符串经 JSON 转义（`"`、`\`、控制字符），中文原样发送。 |
| `APP_HARNESS_INPUT_CHOICE` | `{"input":"choice","choice_id":"…"}`，`session_id` 非空时追加 `"session_id":"…"` | `choice_id` 必填，1..63 个可见 ASCII 字符；`session_id` 可 `NULL`/`""`（省略），否则 1..63 个可见 ASCII 字符。 |

说明：网关对 `text` 的正式限制是压缩空白后 1–300 个字符。客户端只做“原始字节 ≤1200 且
合法 UTF-8”的安全上限（300 个 4 字节码点最多 1200 字节），不做空白压缩，也不精确统计
字符数；超限（如 301 个汉字）可能由网关返回 `400`（`APP_HARNESS_ERR_HTTP_STATUS`），
由调用者按错误码处理。请求体总上限 16 KiB（文本最坏转义后仍在上限内）。

### `app_harness_turn` 的响应校验

成功条件（否则 `APP_HARNESS_ERR_RESPONSE_FORMAT` / `APP_HARNESS_ERR_RESPONSE_TOO_LONG`）：

- 顶层是 JSON 对象；`turn_id`、`session_id`：非空字符串且能放入各自 64 字节容量。
- `segments`：数组，1..5 个对象；每个对象 `text` 非空且 `<320` 字节，`mood` 非空且 `<24` 字节，
  `audio_url` 必须存在且为 `null` 或字符串。`null` 或 `""` 都得到 `audio_url[0] == '\0'`；
  非空字符串必须 `<320` 字节。`segments` 超过 5 个返回 `APP_HARNESS_ERR_RESPONSE_TOO_LONG`；
  0 个返回 `FORMAT`。
- `choices`：数组，0..2 个对象；每项 `id` 非空 `<48` 字节，`label` 非空 `<64` 字节；
  超过 2 个返回 `RESPONSE_TOO_LONG`。
- `ending`：布尔。若 `ending == true` 且 `choices` 非空，返回 `FORMAT`（网关不会产生这种
  矛盾响应，客户端拒绝它以免 UI 展示已失效的选项）。
- 未知的额外字段被忽略（向前兼容）；必需字段缺失、类型不对、字段内出现 `\u0000`（内嵌 NUL）
  都返回 `FORMAT`。

**超长策略：不截断，返回错误。** 字符串放不进目标容量、段数超过 5 或选项超过 2 时，调用返回
`APP_HARNESS_ERR_RESPONSE_TOO_LONG`，输出结构体被清零，调用者不会拿到被截断的半个 UTF-8
字符或半个句子。当前网关的协议上限（段文本 84 字、选项 label 14 字、id 24 字符等）都在
上述容量之内，因此正常响应不会触发该错误。

**失败时输出清零**：`app_harness_health` / `pair` / `bootstrap` / `turn` 在返回非 `ESP_OK`
时把 `*out` 整体清零（`pair` 还会 `mbedtls_platform_zeroize`，避免残留 token）；`asr` 把
`text[0]` 置 `'\0'`；`download_audio` 把 `*out = NULL, *out_len = 0`。成功时输出结构体内的
字符串均以 NUL 结尾；调用者持有的旧内容会被覆盖。

### 音频 URL 解析（`app_harness_download_audio`）

`url` 长度 1..511 字节、仅可见 ASCII、不含 `#` 与反斜杠（`?` 允许但网关音频路由不接受查询）。
解析规则：

1. 以 `http://` 或 `https://` 开头的绝对 URL：必须与初始化时保存的 `origin`
   （`scheme://host[:port]`，scheme/host 不区分大小写）完全同源且后面紧跟 `/`，否则
   `ESP_ERR_INVALID_ARG`。**不会把 Bearer token 发给其它主机或降级到 HTTP。**
2. 以 `/` 开头的根相对路径（如网关返回的 `/api/v1/audio/<32hex>`）：拼接到 `origin` 后。
3. 其它相对路径：拼接到 `base_url + "/"` 后。

最终 URL 超过 512 字节缓冲返回 `ESP_ERR_INVALID_SIZE`。解析出的完整 URL 不出现在日志里。

## 内存所有权与上限

### 句柄

- `app_harness_handle_t` 指向堆上的私有结构体（约 2.4 KiB），由 `app_harness_init` 分配，
  只能由 `app_harness_deinit` 释放。句柄内含 base URL、origin、token、Authorization 头临时缓冲、
  last error 机器码、1024 字节 IO 暂存区和 URL 拼接缓冲。
- 句柄内的 token 与 Authorization 缓冲在使用后或 `deinit` 时用 `mbedtls_platform_zeroize` 清零。
- 句柄不含任何响应数据；响应被解析到调用者提供的结构体中，句柄不持有堆指针。
- **同一句柄不可并发使用**；没有全局可变状态。

### 每次调用时的临时堆分配（调用返回前释放）

| 项目 | 上限 / 说明 |
| --- | --- |
| 请求体（JSON） | 写出器硬上限 16 KiB（`APP_HARNESS_REQUEST_MAX`）；仅按需增长。`pair` 请求体（含一次性配对码）与 `turn` 请求体（可能含儿童文本）在释放前清零。 |
| JSON 响应缓冲 | `APP_HARNESS_JSON_MAX_BYTES + 1` = 64 KiB + 1 字节；解析后清零再释放。 |
| JSON DOM | 最多 512 个节点（`APP_HARNESS_JSON_NODE_LIMIT`）、嵌套深度最多 12（`APP_HARNESS_JSON_DEPTH_LIMIT`）；每个节点用 `malloc`，总大小与响应体成比例。 |
| 非 2xx 错误体 | 最多读 1 KiB 仅用于提取 `error` 机器码，随后释放。 |
| 音频下载 | 成功结果 `*out` 由 `malloc`/`realloc` 分配，**归调用者所有，须 `free()`**。上限 `APP_HARNESS_AUDIO_MAX_BYTES` = 4 MiB（与网关单个 TTS 音频 4 MiB 上限一致）；先检查 `Content-Length`，未知长度时从 4 KiB 开始倍增并始终受 4 MiB 硬上限约束。 |

所有可能增长的缓冲区都有硬上限；不存在“按响应内容无上限分配”的路径。若 `Content-Length`
超过上限，会在分配前直接返回 `APP_HARNESS_ERR_RESPONSE_TOO_LARGE`；未知长度（chunked）时在
读取过程中探测并在超过上限时停止、释放缓冲并返回同一错误。不完整的响应（连接提前关闭、
读取超时）映射为 `APP_HARNESS_ERR_TRANSPORT` / `APP_HARNESS_ERR_TIMEOUT`，不会把半截数据
当成功结果返回。

### 调用者负责的内存

- `app_harness_pairing_t`、`app_harness_bootstrap_t`、`app_harness_turn_t`、`app_harness_health_t`
  是调用者拥有的值类型，内部无指针。`pairing.device_token` 是敏感凭据，调用者保存后应自行清零。
- `app_harness_asr` 的 `text` 缓冲由调用者提供（例如 `char transcript[512]`）；容量不足返回
  `APP_HARNESS_ERR_RESPONSE_TOO_LONG`。
- `app_harness_download_audio` 的 `*out` 用 `free()` 释放；失败时无需释放。
- 请求输入缓冲（如 `text`、ASR 音频）只在调用期间被读取，组件不持有其指针，也不修改它们。

## 传输、超时与安全细节

- **超时**：`esp_http_client_config_t.timeout_ms` 设为默认 20000 ms（可用
  `app_harness_set_timeout_ms` 调至 1000..120000 ms）。这是底层每次 socket 连接/读写操作的
  超时，不是整次调用的墙钟时间上限；慢速逐段响应可能使总耗时更长。连接超时、读超时、
  写超时在底层以超时/EAGAIN/`ETIMEDOUT` 形式暴露时映射为 `APP_HARNESS_ERR_TIMEOUT`；
  其余连接/TLS/DNS/写失败/不完整读取映射为 `APP_HARNESS_ERR_TRANSPORT`。
- **重定向**：`disable_auto_redirect = true`，**不跟随任何 3xx**（包括 301/302/303/307/308）。
  3xx 作为 `APP_HARNESS_ERR_HTTP_STATUS` 返回，`last_http_status` 为对应 3xx。这样不会把
  `Authorization` 头转发到其它主机，也不会发生 HTTPS→HTTP 降级。
- **鉴权头**：仅 `bootstrap`、`preferences`、`turns`、`asr`、`audio` 发送
  `Authorization: Bearer <device_token>`；`health` 与 `pair` 是公开接口，不发送任何 token。
  没有 token 时调用受保护接口会在本地直接返回 `APP_HARNESS_ERR_NO_TOKEN`，不建立连接。
- **连接复用**：每次调用都新建 `esp_http_client` 实例并在返回前 `cleanup`；`keep_alive_enable=false`，
  不复用连接，也不在客户端对象上残留上一次请求的头。接收缓冲 1024 字节、发送缓冲 2048 字节
  （足以容纳最长 URL 与 Authorization 头）；`User-Agent: app_harness/1.0`。
- **请求格式**：JSON 端点显式发送 `Content-Type: application/json` 与 `Accept: application/json`；
  ASR 发送调用者指定的音频 `Content-Type` 与 `Accept: application/json`；音频下载发送
  `Accept: audio/*`。请求体通过 `esp_http_client_open(client, len)` + 写循环发送，由 IDF
  自动带上 `Content-Length`（不使用 chunked 上传，网关不支持 chunked 请求）。
- **HTTPS**：仅使用 mbedTLS 证书束校验服务器证书；没有 `skip_cert_common_name_check` 或
  “跳过证书验证”的开关，也不接受自定义 CA 参数。HTTP 仅作显式开发模式，生产必须 HTTPS。
- **TLS 内存**：证书束/握手由 IDF 与 mbedTLS 管理，不在本组件直接分配。

## 错误码与映射

本组件自定义错误码位于 `0x9000` 段（`APP_HARNESS_ERR_BASE = 0x9000`），可用
`app_harness_strerror(err)` 获取英文描述。

| `esp_err_t` | 何时返回 |
| --- | --- |
| `ESP_OK` | 成功（2xx 且响应通过校验）。 |
| `ESP_ERR_INVALID_ARG` | 句柄/输出指针为空；`base_url`/token/code/kind/seed/text/choice_id/session_id/content_type/age_code/limit_minutes/theme/audio URL 不合法；`ASR` 音频长度为 0；`text_cap == 0` 等。未发起网络请求。 |
| `ESP_ERR_NO_MEM` | `calloc`/`malloc`/`realloc` 或 IDF 客户端分配失败。 |
| `ESP_ERR_INVALID_SIZE` | 内部 URL/请求体超过组件内部缓冲上限（正常配置不会出现）。 |
| `ESP_ERR_NOT_SUPPORTED` | `base_url` 为 HTTPS，但编译时未启用 `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE`。未发起网络请求。 |
| `APP_HARNESS_ERR_NO_TOKEN` | 调用受保护接口时句柄没有 token。未发起网络请求。 |
| `APP_HARNESS_ERR_TRANSPORT` | 连接失败、DNS 失败、TLS 失败、写失败、读错误、连接提前关闭导致响应不完整等非超时传输错误。`last_http_status` 可能为 0（未收到响应）或已收到的 2xx（读响应体阶段失败）。 |
| `APP_HARNESS_ERR_TIMEOUT` | 连接/写/读超时（底层暴露为 `ESP_ERR_HTTP_EAGAIN`、`ESP_ERR_HTTP_READ_TIMEOUT`、`ESP_ERR_TIMEOUT`、`ETIMEDOUT`/`EAGAIN` 等时）。 |
| `APP_HARNESS_ERR_HTTP_STATUS` | 收到非 2xx（含 3xx 重定向）。查看 `app_harness_last_http_status()`（如 400/401/404/413/415/429/502/503）和 `app_harness_last_error_code()`（如 `invalid_pair_code`、`pairing_rate_limited`、`invalid_token`、`audio_too_large`）。 |
| `APP_HARNESS_ERR_RESPONSE_TOO_LARGE` | JSON 响应体超过 64 KiB，或音频响应体超过 4 MiB。 |
| `APP_HARNESS_ERR_RESPONSE_FORMAT` | 响应不是合法 JSON、顶层不是对象、必需字段缺失或类型错、必需字符串为空、出现内嵌 NUL、`ending=true` 却带选项、2xx 音频体为空。 |
| `APP_HARNESS_ERR_RESPONSE_TOO_LONG` | 响应字段超过目标缓冲容量，或 `segments > 5`、`choices > 2`（不截断）。ASR `text` 超出调用者 `text_cap` 也返回此码。 |
| `APP_HARNESS_ERR_TOO_LARGE` | 传入 `app_harness_asr` 的音频超过 3 MiB（`APP_HARNESS_ASR_MAX_BYTES`）。未发起网络请求。 |
| `ESP_ERR_TIMEOUT` 等其它 IDF 码 | 不会由组件主动返回（除 `esp_err_to_name` 回退）；若出现属于底层意外。 |

本地参数校验失败、`NO_TOKEN`、`TOO_LARGE` 不产生 HTTP 诊断（`last_http_status == 0`、
`last_error_code == ""`）。对网关错误，客户端只在**收到完整头部**后设置 `last_http_status`；
非 2xx 响应体会被有界读取（最多 1 KiB）以解析机器错误码，但**不会**因为错误体过大而改用
其它错误码——仍返回 `APP_HARNESS_ERR_HTTP_STATUS`。

日志：`TAG = "app_harness"`。成功仅 `ESP_LOGD`（操作名与 HTTP 状态）；失败用 `ESP_LOGW`
输出固定操作名、错误描述、HTTP 状态和机器错误码。**绝不记录** device token、Authorization 头、
配对码、音频字节、儿童输入文本、故事响应体或完整 URL；也不打印网关错误响应中的中文
`message`（只保留过滤后的 ASCII 机器码）。

## 协议字段与容量对照

| 结构体字段 | C 容量（含 NUL） | 网关正常值上限 | 超容量时 |
| --- | --- | --- | --- |
| `pairing.device_id` | 64 | `dev_` + 16 hex（20 字节） | `RESPONSE_TOO_LONG` |
| `pairing.device_token` | 160 | `token_urlsafe(32)`（43 字节） | `RESPONSE_TOO_LONG` |
| `bootstrap.profile` | 48 | 固定“小团子”（9 字节） | `RESPONSE_TOO_LONG` |
| `segment.text` | 320 | 84 个汉字（252 字节） | `RESPONSE_TOO_LONG` |
| `segment.mood` | 24 | 10 项英文白名单（最长 `empathetic`） | `RESPONSE_TOO_LONG` |
| `segment.audio_url` | 320 | `/api/v1/audio/` + 32 hex（46 字节） | `RESPONSE_TOO_LONG` |
| `choice.id` | 48 | 24 个字母/数字/`_`/`-` | `RESPONSE_TOO_LONG` |
| `choice.label` | 64 | 14 个汉字（42 字节） | `RESPONSE_TOO_LONG` |
| `turn.turn_id` | 64 | `turn_` + 24 hex（29 字节） | `RESPONSE_TOO_LONG` |
| `turn.session_id` | 64 | `sess_` + 24 hex（29 字节） | `RESPONSE_TOO_LONG` |
| `health.mode` | 16 | `mock` / `live` | `RESPONSE_TOO_LONG` |
| `turn.segments` | 5 段 | 2/4/5 段（按年龄） | `RESPONSE_TOO_LONG` |
| `turn.choices` | 2 个 | 0..2 个 | `RESPONSE_TOO_LONG` |

客户端不校验 `mood` 是否在白名单内，也不校验 `age_code`/`session_limit`/`theme` 的业务取值
（只做类型、整数性、容量校验）；这些由网关保证。`put_preferences` 的输入取值校验则是
为了尽早阻止明显错误的本地调用。

## 已知限制 / 未覆盖范围

- 不管理 Wi-Fi、DNS、SNTP、TLS 时间校验或网络重连；调用者需先建立网络。
- 不做自动重试、退避、限流或幂等键；`pair` 配对码一次性，重试需业务层谨慎决定。
- 不跟随重定向；不发送 HTTP Range；不支持 gzip 压缩响应（`Accept-Encoding` 不设置）；
  不支持 HTTP 代理、自定义 CA、客户端证书或跳过证书校验。
- 不支持 `multipart/form-data` 形式的 ASR 上传；只支持原始音频字节（`content_type` 由调用者指定）。
- `download_audio` 把整段音频一次性放入内存（上限 4 MiB），不提供流式播放回调。
- `device_token` / 偏好不落盘；没有 NVS 集成；配对 token 只保存在句柄 RAM 中。
- 组件不提供 `POST /api/v1/health`、管理台 `/admin` 或任何其它接口。
- 没有在真机上做设备写操作或端到端联网验证（按任务要求）。已完成的验证见下节。

## 构建与测试记录

环境：ESP-IDF `<ESP_IDF_PATH>`，commit
`7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe`（ESP-IDF 6.x），target `esp32s31`。

1. 新增组件后先重新配置 CMake，使新组件被发现（`idf.py reconfigure`；仅更新构建产物）。
2. 从工作区根运行指定的低噪声构建：

   ```powershell
   python submodule/esp-mosaico-utils/mosaico-tools/skills/idf-low-noise-build/scripts/idf_low_noise_build.py --project projects/xiaotuanzi build
   ```

   结果：
   - `IDF LOW-NOISE BUILD: OK`，`exit_code: 0`，`target: esp32s31`
   - run_id `20261224-074140-build-13740`，耗时约 128.7 s，`warnings: 3`
     （分别是未受信任组件扩展提示、ninja 构建日志版本提示、app 分区大小提示；**没有**
     来自 `app_harness` 的警告）
   - 产物：`build/xiaotuanzi.bin`（6835232 字节）、`build/xiaotuanzi.elf`、
     `build/ota_data_initial.bin`、`build/ui_apps.bin`
   - 组件对象：`build/esp-idf/app_harness/CMakeFiles/__idf_app_harness.dir/app_harness.c.obj`、
     `.../app_harness_json.c.obj`、`build/esp-idf/app_harness/libapp_harness.a`（486552 字节）
   - `build/xiaotuanzi.elf` 中存在 `app_harness_*` 符号（如 `app_harness_init`、
     `app_harness_pair`、`app_harness_turn`、`app_harness_asr`、`app_harness_download_audio`、
     `app_harness_deinit`）。

   日志与完整结果见 `projects/xiaotuanzi/.codex-runs/idf-low-noise-build/20261224-074140-build-13740/`
   （`raw.log`、`clean.log`、`result.json`）。该次构建时 `main` 尚未引用 `app_harness`，
   ESP-IDF 仍会编译并链接组件库；`main` 接入后的构建由接线方再验证。

3. 宿主（Windows MinGW gcc，`-std=c11 -Wall -Wextra -Werror`）对 `app_harness_json.c` 做了
   独立单元测试：覆盖中文/转义/代理对/整数、非法 JSON、嵌套深度与节点数上限、UTF-8 校验、
   writer 转义与硬上限等，共 107 项断言全部通过（测试源码位于构建产物
   `build/app_harness_host_test/`，不属于组件源码）。

4. 宿主集成测试（同样位于 `build/app_harness_host_test/`，用 WinSock 实现的
   `esp_http_client` 替身链接 `app_harness.c`）：连接本机运行的真实 `harness/server.py`
   （mock 模式、明文 HTTP、临时数据目录），执行 145 项断言全部通过，覆盖
   `health` → 错误配对码 → `pair`（成功并自动采用 token）→ 一次性配对码复用失败 →
   `bootstrap` → `put_preferences` 回读 → `seed/free/text/choice` 回合与错误码 →
   `asr`（raw WAV、文本超容量、本地超限）→ 音频 404、同源校验、401 `unauthorized`、
   token 清除/恢复与诊断重置。

5. 宿主音频下载测试（本机临时 HTTP 服务）：29 项断言全部通过，覆盖
   `Content-Length` 与 chunked 两种响应、恰好 4 MiB 成功、超过 4 MiB 被拒绝、
   空响应体、`application/octet-stream` 以及 401 JSON 机器码。

   第 4、5 项使用宿主替身验证的是本组件的请求构造与响应校验逻辑，不能替代真机上的
   IDF 传输/TLS 行为验证；测试服务均在测试结束后关闭，未做任何设备写操作。

未验证项：没有设备写操作，也没有在设备真机上联网；真实 Wi-Fi/TLS（证书束）行为、设备端
与网关的端到端交互（含 401/429、音频下载、Live 长耗时回合）需在 `main` 接线后于设备上验证。
