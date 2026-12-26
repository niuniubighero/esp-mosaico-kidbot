<div align="center">

<img src="docs/assets/hero-banner.svg" alt="Kidbot - ESP-Mosaico Grok Ball AI Companion" width="100%"/>

<br/>

[![Target](https://img.shields.io/badge/Target-ESP32--S31-E7352C?style=for-the-badge&logo=espressif&logoColor=white)](https://www.espressif.com/)
[![Framework](https://img.shields.io/badge/ESP--IDF-6.x%20Pinned-0F172A?style=for-the-badge&logo=cmake&logoColor=38BDF8)](CMakeLists.txt)
[![UI Engine](https://img.shields.io/badge/ESP--GSP-1.5.1%20%2B%20Grok%20Ball-16A34A?style=for-the-badge&logo=svg&logoColor=white)](components/app_kid/)
[![Harness](https://img.shields.io/badge/Safety%20Harness-Python%203.10%2B%20Stdlib-3B82F6?style=for-the-badge&logo=python&logoColor=white)](harness/README.md)
[![Display](https://img.shields.io/badge/Display-480%C3%97480%20R60%20OLED-9333EA?style=for-the-badge&logo=display&logoColor=white)](components/app_display/)

<p>
  <strong>面向 2–6 岁儿童的 Grok Ball 纯双眼表情自由对话机器人</strong><br/>
  32 种实时形变矢量表情 · 4 页 iOS 风格控制中心 · 端云双层儿童安全护栏 · PC 与真机同源 C 控制器
</p>

[✨ 核心亮点](#-核心亮点) · [🎭 表情与主题](#-表情与动态主题) · [🏗️ 系统架构](#️-系统架构) · [🕹️ 交互与控制中心](#️-交互与控制中心) · [🚀 快速上手](#-快速上手) · [🛡️ 儿童安全机制](#️-儿童安全机制)

</div>

---

## ✨ 核心亮点

<table>
  <tr>
    <td width="50%" valign="top">
      <h3>👁️ 纯双眼 Grok Ball 30 Hz 矢量形变</h3>
      <p>
        基于 <code>tools/grok_seed.json</code> 的 <strong>26×2×48</strong> 顶点环（含原生微笑环）与 <strong>32 种预设状态</strong>，在 480×480 RGB565 <code>face_canvas</code> 上以 30 Hz 弹簧物理实时插值形变，支持自动单/双眨眼、球面视线透视、呼吸节律与双色滚动字幕；六套主题即时切换，无多余贴图。
      </p>
    </td>
    <td width="50%" valign="top">
      <h3>🛡️ 端云双层儿童安全 Harness</h3>
      <p>
        零第三方依赖的 Python 标准库安全网关：<strong>Pre-LLM 输入门</strong>拦截越狱/隐私/危险话题，<strong>分龄双语提示词</strong>控制句长与语气，<strong>Post-LLM 输出门</strong>强制 JSON Schema、情绪白名单与联系方式剥离，并配套浏览器管理台 <code>/admin</code>。
      </p>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <h3>📱 4 页 iOS 风格控制中心 &amp; 电量/配网</h3>
      <p>
        横向循环滑动 PageFlow 包含 <strong>概览</strong>（BQ27220 电量/电压/充放电、Wi-Fi、Harness 状态）、<strong>控制</strong>（音量、字幕、6 色主题）、<strong>服务</strong>（云端/局域网地址切换、6 位配对码键盘）、<strong>WiFi</strong>（热点扫描与屏幕键盘配网），偏好持久化至 NVS（<code>kidbot_svc</code>）。
      </p>
    </td>
    <td width="50%" valign="top">
      <h3>💻 PC 原生仿真 &amp; 真机同源 C 代码</h3>
      <p>
        设备端与桌面端共用 <code>components/app_kid/app_kid.c</code> 核心状态机与渲染管线；无需开发板即可在 PC 浏览器中实时交互预览，并通过 <code>tools/sim_session.py</code> 运行自动化回归验证。
      </p>
    </td>
  </tr>
</table>

---

## 🎭 表情与动态主题

> 下方展示图由工程真实数据 [`tools/grok_seed.json`](tools/grok_seed.json) 经与 [`components/app_kid/app_kid.c`](components/app_kid/app_kid.c) 一致的球面投影公式直接生成，精确还原 480×480 OLED 上的纯双眼形态与六套配色。

<div align="center">
  <img src="docs/assets/expressions-showcase.svg" alt="Kidbot Real Grok Ball Expressions Across 6 Themes" width="100%"/>
</div>

- **32 种 Grok Ball 预设**（详见 [`app_kid.h`](components/app_kid/include/app_kid.h)）：
  - **生命周期（00–07）**：睡眠（含 `zzz` 粒子）、唤醒、待机放空、好奇、发呆、加载苏醒、休眠、抖动唤醒
  - **核心情绪（10–21）**：开心、疑惑、失落、惊讶、害羞、疲惫、专注、慌张、无奈、满意、困惑、生气
  - **Agent 状态（30–41）**：思考中、接收任务、忙碌、完成、出错、聆听、联网加载、回忆、拒绝/受限、回复中、检索、关机
  - 同时完整兼容 Harness 协议的 10 种标准 `mood` 映射。
- **6 套动态主题**（来自 [`tools/build_scene.py`](tools/build_scene.py)）：Grok 黑 `#000000` · 纯白 `#FFFFFF` · 草绿 `#C7E0AD` · 暖黄 `#DFE0AD` · 冰蓝 `#ADE0E0` · 丁香紫 `#B475E0`。
- **自然待机节律**：20 s 放空 → 45 s 疲惫 → 75 s 休眠 → 105 s 睡眠（唯一附带 `zzz` 浮动粒子的状态），轻触即唤醒。

---

## 🏗️ 系统架构

```mermaid
flowchart LR
    subgraph Device["ESP-Mosaico 设备端 (ESP32-S31 / ESP-IDF)"]
        direction TB
        UI["app_kid\nGrok Ball 矢量双眼 & 4 页控制中心"]
        DISP["app_display\n480×480 CO5300 OLED & 触摸"]
        AUDIO["app_audio\nES8311 录音 / 播放"]
        WIFI["app_wifi & app_config\nWi-Fi 扫描连接 & 系统配置"]
        DEV["app_device\n主控状态机 · BQ27220 · NVS · Iris RPC"]
        HCLI["app_harness\nHTTP/HTTPS 协议客户端"]
        UI <--> DEV
        DISP --> UI
        AUDIO <--> DEV
        WIFI <--> DEV
        DEV <--> HCLI
    end

    subgraph Cloud["Kids Safety Harness (harness/server.py)"]
        direction TB
        API["REST API\n/pair · /bootstrap · /asr · /turns · /audio"]
        INGATE["Pre-LLM 输入安全门\n越狱 / 隐私 / 危险拦截"]
        PROMPT["分龄双语系统提示\n2-4 / 3-5 / 4-6 岁 · 中/英"]
        OUTGATE["Post-LLM 输出安全门\nSchema / 情绪白名单 / 脱敏"]
        ADMIN["Web 管理台 /admin\n6 位配对码 · 模型 Profile · 音色"]
        API --> INGATE --> PROMPT --> OUTGATE --> API
        ADMIN -.管理配置.-> API
    end

    subgraph Upstream["上游 AI 服务 (Mock / Live 可切换)"]
        LLM["LLM\n火山方舟 / OpenAI 兼容"]
        ASR["ASR\n语音转文字"]
        TTS["TTS\n中英双语音色合成"]
    end

    HCLI <-->|"Bearer Token · JSON / WAV"| API
    PROMPT <--> LLM
    API <--> ASR
    API <--> TTS
```

---

## 🕹️ 交互与控制中心

| 交互方式 | 触发条件 | 实际行为与视觉反馈 |
| :--- | :--- | :--- |
| 👆 **轻点脸部** | 短按主屏表情区域 | 触发开心 / 好奇等表情反应（约 3.1 s），或从睡眠/休眠态唤醒 |
| 🎙️ **按住说话** | 按住脸部 `≥ 400 ms` | 进入聆听态（`35 Listening`），松手自动上传录音 → 思考（`30 Thinking`）→ 语音 + 表情 + 双色滚动字幕回复 |
| 🔘 **长按物理 AI 键** | 按住右上角顶部 AI 键 `≈ 1.5 s` | 顶部右侧出现 **3 层渐进式触感条**（`ai_detent_1/2/3`），触发弹簧下拉展开 **4 页控制中心** |
| 📄 **4 页横向切换** | 点击顶部 4 标签胶囊或左右滑动 | **概览**（BQ27220 电量/Wi-Fi/Harness/快捷磁贴）↔ **控制**（音量/字幕/6 色主题）↔ **服务**（云端或局域网改地址 + 6 位配对码键盘）↔ **WiFi**（扫描/手动/屏幕键盘配网） |
| 🔁 **返回主屏** | 点击底部完成 / 短按 AI 键 / 自动超时 | 控制页闲置 20 s（配对页 45 s）平滑收起，回到全屏纯双眼主屏 |

---

## 🚀 快速上手

### 1. 环境准备

- **主机环境**：Python 3.10+、Git 2.28+、Host C 编译器与 CMake（用于 PC 原生仿真）。
- **固件环境**：ESP-Mosaico 工作区固定版本 ESP-IDF（目标 `esp32s31`），详见工作区根目录 `README_CN.md`。

### 2. 启动儿童安全 Harness 网关

```powershell
# 离线 Mock 模式（无需任何 API Key 即可验证完整对话与音频链路）
python harness/server.py --mock

# 局域网联调模式（仅限可信家庭/开发 Wi-Fi）
python harness/server.py --mock --host 0.0.0.0 --port 8787
```

> 浏览器打开 `http://127.0.0.1:8787/admin`（账号 `admin`，密码由 `KIDBOT_ADMIN_PASSWORD` 指定或首次自动写入 `harness/data/admin_password.txt`），即可生成 **6 位一次性配对码** 并管理 LLM / ASR / TTS 模型配置。详见 [`harness/README.md`](harness/README.md)。

### 3. PC 原生 GSP 仿真预览（无需开发板）

在工作区根目录执行：

```powershell
# 1) 重新生成 GSP 场景 (main.json) 与 32 表情 C 数据表 (kid_face_data.inc)
python projects/kidbot/tools/build_scene.py

# 2) 解析 ESP-GSP 1.5.1 等组件依赖（激活固定版本 ESP-IDF 后）
idf.py -C projects/kidbot -D IDF_TARGET=esp32s31 reconfigure

# 3) 启动交互式原生仿真（浏览器实时点击、长按与切换 4 页设置）
python mosaico.py project sim --project projects/kidbot --interactive

# 4) 或运行自动化场景验收脚本
python projects/kidbot/tools/sim_session.py --scenario tools/scenarios/verify_all.json
```

### 4. 真机安装与调试（统一通过 `mosaico.py`）

```powershell
# 首次初始化空白/未验证设备（写入基础固件并就绪 Vibe Mode）
python mosaico.py recover

# 安装或全量更新应用（新应用 / 分区或外部资源变更）
python mosaico.py iris system-update --project projects/kidbot

# 仅代码改动快速更新（完整分区表和资源一致时）
python mosaico.py iris app-update --project projects/kidbot

# 打开 Gateway Web 工作台 / 查看实时日志
python mosaico.py iris run --project projects/kidbot
python mosaico.py iris logs --project projects/kidbot --timeout 20
```

> ⚠️ **注意**：设备端默认云端/局域网地址为示例占位符（`http://kidbot.example.com:8788` / `http://192.168.1.100:8788`），真机配对前请在设备「服务 → 改地址」中填写你自己的网关地址。

### 5. 运行单元测试

```powershell
python -m unittest discover -s harness/tests -v
```

---

## 🛡️ 儿童安全机制

1. **Pre-LLM 输入门**：清洗输入并限制长度（300 字符）；内置中英文越狱、套取提示词、隐私信息（姓名/住址/学校/电话/密码/照片）及自伤/危险话题检测，命中即直接返回固定安全回复，不调用上游模型。
2. **分龄与双语约束**：
   - `24`（2–4 岁，默认）：回复 `≤ 2` 句，词汇简单温和
   - `35`（3–5 岁）：回复 `≤ 3` 句
   - `46`（4–6 岁）：回复 `≤ 4` 句
3. **Post-LLM 输出门**：强制校验 JSON Schema、情绪白名单与句长上限，自动剥离 URL / 邮箱 / 手机号；失败重试一次，仍失败则降级为固定安全兜底回复。
4. **隐私最小化**：原始录音不落盘，日志不记录儿童原文与明文 Token；设备令牌仅存 SHA-256 哈希；短期对话上下文仅驻留内存并自动过期。

> **安全声明**：本项目的安全护栏为原型级工程防护，**不构成**儿童产品合规认证；请勿让儿童在无成人看管的情况下独立使用。

---

## 📂 项目目录结构

```text
kidbot/
├── main/                           # 应用入口与依赖组装 (app_main)
├── components/
│   ├── app_kid/                    # 👁️ 纯双眼 Grok Ball 控制器、GSP 场景 (ui/)、PC 适配 (host/)
│   ├── app_display/                # 🖥️ 480×480 CO5300 OLED 显示与触摸封装
│   ├── app_audio/                  # 🔊 ES8311 录音与音频播放服务
│   ├── app_wifi/                   # 📶 Wi-Fi 扫描与连接管理
│   ├── app_config/                 # ⚙️ Vibe Mode 共享配置读取
│   ├── app_harness/                # 🌐 设备端 Harness HTTP/HTTPS 协议客户端
│   └── app_device/                 # 🧠 设备主控状态机、BQ27220 电量、NVS 与 Iris RPC
├── harness/                        # 🛡️ Python 儿童安全网关、Web 管理台与单元测试
│   ├── server.py                   #    REST API + 双层安全门 + 上游 LLM/ASR/TTS 适配
│   ├── admin_ui.html               #    浏览器管理台 (/admin)
│   └── tests/test_server.py        #    安全对抗语料与接口单元测试
├── tools/                          # 🛠️ 场景生成器、仿真验证脚本与代码质量配置
│   ├── build_scene.py              #    从 grok_seed.json 生成 main.json 与 kid_face_data.inc
│   ├── grok_seed.json              #    25×2×48 Grok Ball 原始顶点与 32 表情种子数据
│   ├── sim_session.py              #    PC 原生仿真自动化验收驱动
│   ├── scenarios/verify_all.json   #    标准 UI/交互回归场景
│   └── quality/                    #    astyle / ruff / pre-commit 质量策略
└── docs/assets/                    # 🎨 由 grok_seed.json 同源生成的 README 矢量动效图
```

<details>
<summary><strong>📖 各组件详细文档索引</strong></summary>

- [`main/README.md`](main/README.md) — 应用启动流程与模块编排
- [`components/app_display/README.md`](components/app_display/README.md) — 显示与触摸策略
- [`components/app_audio/README.md`](components/app_audio/README.md) — 音频采集与播放契约
- [`components/app_wifi/README.md`](components/app_wifi/README.md) — Wi-Fi 状态与事件契约
- [`components/app_config/README.md`](components/app_config/README.md) — 系统共享配置接入
- [`components/app_harness/README.md`](components/app_harness/README.md) — 设备端 Harness 客户端契约
- [`components/app_device/README.md`](components/app_device/README.md) — 设备状态机与 Iris RPC
- [`harness/README.md`](harness/README.md) — 儿童安全网关部署与 API 契约
- [`tools/quality/README.md`](tools/quality/README.md) — 代码格式化与静态检查指南

</details>

---

<div align="center">
  <sub>Built with ❤️ on <strong>ESP-Mosaico</strong> · Powered by ESP-IDF &amp; ESP-GSP</sub>
</div>
