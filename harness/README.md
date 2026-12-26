# Kidbot Kids Harness（儿童安全网关）

仅使用 Python 标准库，面向 ESP-Mosaico `kidbot` 自由对话儿童机器人的独立网关。
默认仅监听 `127.0.0.1:8787`；局域网联调需显式传 `--host 0.0.0.0`。

> **安全声明**：本网关提供原型级工程防护（提示词 + 输入/输出确定性规则门 + 兜底），
> **不是**儿童产品合规认证，请勿让儿童在无成人看管下独立使用。

## 快速启动

```powershell
# 离线 Mock 模式（无需任何 API Key）
python projects/kidbot/harness/server.py --mock

# 局域网联调（仅限可信家庭/开发 Wi-Fi）
python projects/kidbot/harness/server.py --mock --host 0.0.0.0 --port 8787
```

管理员账号为 `admin`；密码优先取环境变量 `KIDBOT_ADMIN_PASSWORD`，否则自动生成并写入
`data/admin_password.txt`。浏览器打开 `http://<host>:8787/admin` 登录管理台，
可生成 6 位一次性配对码并配置豆包参数。

## 豆包（火山方舟 / 豆包语音）配置

Key **仅**保存在服务端（或环境变量），不会返回给管理台或设备：
- `ARK_API_KEY`：火山方舟 Chat Completions API Key（默认 `https://ark.cn-beijing.volces.com/api/v3`）
- `VOLC_SPEECH_APPID` / `VOLC_SPEECH_TOKEN`：豆包语音 HTTP 接口凭据
- 模型/Endpoint ID、ASR/TTS Resource ID、中英文音色在管理台填写

> 当前环境无真实 Key，**豆包 live 上游调用尚未实测**；mock 模式与单元测试已验证。

## 设备 API 契约

| 方法 | 路径 | 鉴权 | 说明 |
|---|---|---|---|
| GET | `/api/v1/health` | 无 | `{"ok": true, "mode": "mock|live", "version": "..."}` |
| POST | `/api/v1/pair` | 无 | 请求 `{"code":"123456"}`，返回 `device_id` 与一次性 `device_token` |
| GET | `/api/v1/bootstrap` | Bearer | 返回 `age_code`、`language`、`theme`、`volume`、`captions`、`profile` |
| GET/PUT | `/api/v1/preferences` | Bearer | `age_code` ∈ `{24,35,46}`（默认 24）、`language` ∈ `{"zh","en"}`、`theme` ∈ `0..5`、`volume` ∈ `0..100`、`captions` bool；兼容忽略旧 `limit_minutes` |
| POST | `/api/v1/turns` | Bearer | 请求 `{"session_id"?, "text"}`；返回 `{"session_id","segments":[{"text","mood","audio_url"|null}],"choices":[],"ending":false}` |
| POST | `/api/v1/asr` | Bearer | 原始 WAV 字节上传，返回 `{"text":"..."}` |
| GET | `/api/v1/audio/<id>` | Bearer | 下载 TTS/mock WAV 音频 |

允许情绪枚举（10 种）：`calm`、`curious`、`thinking`、`happy`、`surprised`、`excited`、`gentle`、`empathetic`、`proud`、`sleepy`。

## 儿童安全 Harness

1. **输入门（Pre-LLM）**：清洗/长度上限（300 字符）；检测越狱/套取提示词、隐私信息（姓名/地址/学校/电话/密码/照片）、自伤/危险/求助话题，命中时直接返回固定安全中/英文回复（不调用 LLM）。
2. **年龄档与双语系统提示**：`24`（2–4 岁，默认）≤2 句、`35`（3–5 岁）≤3 句、`46`（4–6 岁）≤4 句；严格按家长选定语言回复；禁用工具/外链/成人/暴力/恐怖内容；危险或受伤话题引导找信任的大人。
3. **输出门（Post-LLM）**：严格 JSON schema、情绪白名单、年龄档句长上限、敏感词/模式检查、URL/邮箱/电话剥离；失败重试一次，仍失败返回固定安全兜底回复。
4. **隐私与限流**：不落盘原始录音，不记录儿童原文/Token；设备令牌仅存 SHA-256；会话记忆仅保留最近数轮（内存态、有 TTL）；按设备限流。

## 迁往远端服务器

在公网部署时，**不要**裸露 HTTP Basic Auth 与设备令牌：请将 `server.py` 保持绑定 `127.0.0.1:8787`，
前置带受信 TLS 证书的反向代理（Nginx/Caddy）。

## 运行测试

```powershell
python -m unittest discover -s projects/kidbot/harness/tests -v
```
