# app_device — 小团子的设备运行时桥

`app_device` 把便携的 `app_story` 控制器接到本机 WiFi、Harness HTTP 客户端和
ES8311 音频组件。它拥有一个独立 worker task（20 KiB 栈、优先级 5）和两条
FreeRTOS 指针队列：render task 只做非阻塞入队；worker 负责可能阻塞的网络、
录音和播放；结果通过 `platform.service_poll`（GSP render-task 定时器，约 40 ms）
交回控制器。所有控制器状态仍只可能在 render task 上改动。

## 启动与配置

`app_device_start(story, &device)` 必须在 `app_wifi_start()`、`app_story_create()`
之后调用，且在 `iris_ota_support_start()` 之后（需要已启动的 Iris RPC 服务）。
它初始化音频、读取应用自有 NVS（命名空间 `xiaotuanzi_svc`），然后：

- 如果 NVS 有 `harness_url` + `harness_token`：创建 `app_harness` 客户端并安装
  外部故事平台（真实故事/ASR/TTS 音频）。
- 否则**保留控制器内置 mock**，设备仍可演示；worker 等待远程配对配置。

NVS 键：`harness_url`、`harness_id`、`harness_token`（设备令牌为明文存储，当前
未启用 NVS 加密，需在正式产品加固）；偏好键 `age_code`、`limit_minutes`、`theme`；
家长 PIN 键 `parent_pin_hash`：16 字节随机盐 + 32 字节迭代 SHA‑256 摘要
（256 轮，PSA 加密库）。4 位数字 PIN 本身只有 10,000 种，哈希只能避免 NVS 中
直接出现明文，不能当作强口令；验证在 render task 上完成，规模很小但会有毫秒级
阻塞。

## 物理 AI Button

`app_device_start()` 用 BSP `bsp_iot_button_create()` 注册板载顶部 AI Button
（`BSP_BUTTON_AI`），监听 `BUTTON_PRESS_DOWN` / `BUTTON_PRESS_UP`，回调只投递事件，
由 render task 的 `service_poll` 调用 `app_story_ai_button_event()`。短按等同点击
团子，长按约 2 秒停声并进入家长门；控制器自己计时。真机启动日志已出现
`AI Button registered (physical top button)`；尚未用真人物理按压验收短按/长按。

## 早期配置通道（非最终 UI）

最终要求是设备设置页完成 Harness 地址/配对码/模型选择；当前过渡版提供受信任的
Iris RPC `0x5854/1` 供开发和测试配置：

```powershell
# payload 是两行 UTF-8：Harness base URL + 6 位配对码
python mosaico.py iris rpc 0x5854 1 --payload-hex "<UTF-8 十六进制>" --deadline-ms 45000 --project projects/xiaotuanzi --device-id <device-id>
```

成功返回 `ok <device_id>`，凭据写入自有 NVS，800 ms 后自动重启以外部平台启动。
失败返回 `error bad_payload|code_format|wifi|url|pair|store`。此通道不写日志中的
配对码或 token；Iris 访问本身属于设备受信任控制面。UI 表单完成后应复用同一
配对/持久化服务，或移除该过渡入口。

另有验收动作 RPC `0x5854/2`，payload 为 ASCII `seed 0..2`、`choice 0..1`、
`press` 或 `release`；它只把动作事件交给 render-task 的 service_poll，再调用与
屏幕事件相同的 `app_story_request_seed()` / `app_story_select_choice()` /
`app_story_programmatic_face()` 入口，便于硬件自动化触发真实 Harness 故事和
按住说话/ASR 流程（不模拟触摸驱动本身）。UI 自动化完成后可移除。

## 数据流

- `request_turn(SEED/CHOICE)`：render task 分配命令 → worker 等 WiFi → 调 Harness
  `/turns` → 事件队列 → `app_story_deliver_turn`。
- `voice_start`：worker `app_audio_record_start()`（内部录音 task）。
- `voice_stop(cancelled)`：worker 取 WAV → 释放/取消 → `/api/v1/asr` →
  `/api/v1/turns`（`input:\"text\"`）→ `app_story_deliver_turn`。
- `play_audio(url, sequence)`：返回 true 表示已入队；worker 下载音频并
  `app_audio_play_wav()`，完成后 `app_story_deliver_audio_finished(sequence, ok)`。
  下载或播放失败会回 `ok=false`，控制器退回按文字长度估计的定时字幕。
- `stop_audio()`：render task 直接调用 `app_audio_stop()`（该 API 设计为
  lock-free、非阻塞）；不会在 LISTENING 期间调用，以免中断正在采集的语音。
- `preferences_changed`：worker 写 NVS，并在 WiFi 可用时 `PUT /api/v1/preferences`；
  启动时 worker 把本地偏好作为 `EV_PREFS` 交回控制器。

## 状态语义与限制

- 录制格式为 16 kHz/16-bit/mono WAV（14 秒上限，约 448 KiB PCM），符合 Harness
  3 MiB ASR 上限。只支持 PCM16 WAV 播放；Harness live TTS 默认 mp3，尚需把
  TTS format 默认已改为 wav，与 WAV 回放匹配；`XIAOTUANZI_MOCK_AUDIO=1` 时
  Harness mock 每段生成 1.8 秒提示音 WAV，真机已验证下载/播放/`audio_finished` 推进。
  live TTS 的真实供方、采样率和听感仍未验证。
- 所有错误只记录通用类别/HTTP 状态，不记录设备 token、儿童文本、WAV 内容或
  API Key。中文友好错误提示由 worker 产生，交给 `app_story_deliver_error`。
- worker 在 HTTP/playback 期间会串行阻塞；`stop_audio` 可打断播放，其他控制
  在播放返回后处理。对响应速度的影响需真机测量。
- 没有实现 UI 配网/Wi-Fi 管理；Wi-Fi 由 `app_wifi` 的启动凭据（应用自有或 Vibe
  只读过渡）提供。没有模型方案选择。
- 当前外部平台安装是启动期决定；从 mock 切换到外部需要重启（配对 RPC 已这样做）。
- 真机录音/播放路径通过 RPC `press`/`release` 进入同一控制器入口验证，**不是**
  物理触摸/按键按压；物理 AI Button 已注册但还没有人工按压验收。
