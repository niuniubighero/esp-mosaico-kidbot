# app_wifi — 小团子的独立 Wi-Fi Station 服务

`app_wifi` 只负责 ESP32-S31 的 Wi-Fi STA 连接、断开和扫描；它不包含 UI、HTTP
或 Harness 协议。网络状态通过 `app_wifi_get_state()` 查询，GSP 回调可以安全调用。

## 凭据来源和所有权

1. 先读应用自有 NVS 命名空间 `xiaotuanzi_net` 的 `ssid` / `password`（`app_wifi_connect(..., save=true)` 才会写入）。
2. 如果还没有应用自有配置，则通过 `app_config_load_wifi()` 读取 Vibe Mode 的只读共享
   Wi-Fi 快照作为启动过渡，**不把该共享值复制到应用 NVS**。
3. UI 的「忘记网络」只擦除 `xiaotuanzi_net`，不会改 Vibe 共享配置。

Wi-Fi 驱动使用 `WIFI_STORAGE_RAM`，不由驱动再保存另一份配置。应用 NVS 未启用
额外加密；设备物理访问者可以读取其中 Wi-Fi 密码，正式产品应结合 NVS 加密或
设备侧安全存储。

## API 和线程契约

- `app_wifi_start()`：一次性初始化 netif、默认事件循环、STA 和重试定时器，非阻塞；
  应在 `nvs_flash_init()` 成功后调用。
- `app_wifi_connect(ssid, password, save)`：最多 32 字节 SSID、64 字节密码；空密码
  按开放网络处理。`save=true` 时原子写入自有 NVS 后重启连接。可从任意任务调用。
- `app_wifi_forget()` / `app_wifi_disconnect()`：清除自有凭据并发起断开；前者同时
  擦除自有 NVS。不会擦除 Vibe 共享配置。
- `app_wifi_get_state(&state, ip, ip_cap)`：线程安全快照，状态为
  `STOPPED / CONNECTING / CONNECTED / DISCONNECTED / FAILED`。
- `app_wifi_wait_connected(timeout_ms, ip, ip_cap)`：阻塞轮询，**只能在 worker
  task** 调用，不能从 GSP/render/事件回调调用。失败/断开提前返回 `ESP_FAIL`，超时返回
  `ESP_ERR_TIMEOUT`。
- `app_wifi_scan(out, capacity, out_count)`：阻塞扫描，按 SSID 去重、RSSI 从高到低、
  过滤隐藏 SSID；同样不能从 GSP/render 回调调用。

## 重试

断开后自动重试最多 8 次，每次间隔 1.5 秒；成功后计数清零。凭据缺失时不主动连接。
错误日志不输出密码。

## 用法

```c
ESP_ERROR_CHECK(app_wifi_start());
// 之后从联网 worker：
char ip[16];
if (app_wifi_wait_connected(15000, ip, sizeof(ip)) == ESP_OK) {
    // 用 Harness 客户端访问 http(s)://...
}
```

依赖：`app_config`、`esp_wifi`、`esp_netif`、`esp_event`、`nvs_flash`、`esp_timer`、
`freertos`、`lwip`。当前只连接 WPA2/开放网络（`WIFI_AUTH_WPA2_PSK` 门限）；
WPA3-only、企业认证、Captive Portal 和自动回退需要后续扩展。
