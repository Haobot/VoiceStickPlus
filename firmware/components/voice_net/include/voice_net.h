#pragma once

// Wi-Fi STA 配网 + 从 COS 清单拉取固件做 HTTPS OTA。
// 协议见 Doc/Ref/protocol.md「Wi-Fi Provisioning & COS OTA」，设计见
// Doc/Plan/wifi-provisioning-cos-ota.md。
//
// 模块边界：voice_net 不依赖 voice_ble / main。状态 JSON 经注入的 publish 回调送出，
// “是否允许开始 OTA”经注入的 park query 回调询问；谁接线由 main.c 负责。

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "voice_net_ota_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef esp_err_t (*voice_net_publish_fn)(const char *json);
typedef bool (*voice_net_park_query_fn)(void);

typedef enum {
    VOICE_NET_OTA_EVENT_BEGIN,     // 已接受 wifi_ota（size 可能还是 0，等清单）
    VOICE_NET_OTA_EVENT_PROGRESS,  // 进度（0..100%）；解析出清单后首次带 size
    VOICE_NET_OTA_EVENT_DONE,      // 新固件已设为启动分区，即将重启
    VOICE_NET_OTA_EVENT_FAILED,    // 本轮失败；旧固件继续运行，可重试
} voice_net_ota_event_t;

typedef void (*voice_net_ota_cb_t)(voice_net_ota_event_t event,
                                   uint32_t written,
                                   uint32_t size);

// 初始化 Wi-Fi STA 侧路（不启动射频，不自动连接）。必须在 voice_ble_init 之后调用
// （NVS 已初始化）。publish 回调不可为空：状态 JSON 通过它写 state_tx。
esp_err_t voice_net_init(voice_net_publish_fn publish);

// 收到 BLE control_rx 的 wifi_provision：校验 → 写 NVS → 启动 Wi-Fi STA → 连接。
// 失败不会擦除已有凭据；再次调用即以新凭据重试。密码只存 NVS，绝不进日志。
void voice_net_apply_credentials(const char *ssid, const char *password);

// 收到 wifi_clear：擦除 NVS 凭据并关闭射频（OTA 进行中拒绝，避免中途失配）。
void voice_net_clear_credentials(void);

// 收到 wifi_status_request：立即排队推送一份 wifi_status 快照。
void voice_net_publish_status(void);

// BLE 连接建立后调用：有持久化凭据且当前空闲则异步恢复连接（会重新拉起射频）。
// 多次调用/连接中调用是幂等的。
void voice_net_resume_if_configured(void);

// 收到 wifi_ota：拉取 manifest_url 指定的固件清单（NULL/空 = COS latest 清单），
// 校验后下载 ota_url 的 app 镜像并写入下一个 OTA 槽。若当前未连 Wi-Fi 会先重连
// （最多等 30s）。manifest_url 必须是 HTTPS，<=256 字节。
void voice_net_start_ota(const char *manifest_url);

// 是否正有一次 Wi-Fi OTA 在跑（main 的录音/休眠/关机门控必须检查）。
bool voice_net_ota_is_active(void);

// park query：返回 true 才允许开始 Wi-Fi OTA（录音/BLE OTA/图标传输中拒绝）。
void voice_net_set_park_query(voice_net_park_query_fn cb);
void voice_net_set_ota_callback(voice_net_ota_cb_t cb);

// 录音开始时调用：若 OTA 未进行则立即关掉 Wi-Fi 射频（省电 + 规避 2.4GHz 干扰），
// 凭据保留；下一次 wifi_ota / wifi_provision / BLE 重连可重新拉起。
void voice_net_on_recording_started(void);

// 校验失败的协议回执（main 解析 control_cmd 时发现字段超长/类型缺失时调用）。
void voice_net_report_error(const char *code);
void voice_net_report_ota_error(const char *code);

// 读取当前 Wi-Fi 快照（UI/诊断用）。state 指向静态字符串，无需释放。
void voice_net_get_status(char *ssid, size_t ssid_size,
                          char *ip, size_t ip_size,
                          const char **state);

#ifdef __cplusplus
}
#endif
