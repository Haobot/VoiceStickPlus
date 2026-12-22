#pragma once

// Wi-Fi 配网 / COS OTA 的纯逻辑策略（无 ESP-IDF 依赖，宿主编译单测）。
// 协议与错误码见 Doc/Ref/protocol.md「Wi-Fi Provisioning & COS OTA」；
// 设计见 Doc/Plan/wifi-provisioning-cos-ota.md。

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VOICE_NET_MANIFEST_URL_MAX 256
#define VOICE_NET_OTA_URL_MAX      256
#define VOICE_NET_VERSION_MAX      32
#define VOICE_NET_SHA256_HEX_LEN   64
#define VOICE_NET_OTA_ERROR_MAX    24
#define VOICE_NET_WIFI_ERROR_MAX   24

#define VOICE_NET_DEFAULT_MANIFEST_URL \
    "https://dl.davenger.cloud/firmware/latest/manifest.json"

typedef enum {
    VOICE_NET_MANIFEST_OK = 0,
    VOICE_NET_MANIFEST_BAD_JSON,
    VOICE_NET_MANIFEST_BAD_HARDWARE,
    VOICE_NET_MANIFEST_BAD_VERSION,
    VOICE_NET_MANIFEST_BAD_URL,
    VOICE_NET_MANIFEST_BAD_SHA256,
    VOICE_NET_MANIFEST_BAD_SIZE,
} voice_net_manifest_result_t;

typedef struct {
    char version[VOICE_NET_VERSION_MAX + 1];
    char ota_url[VOICE_NET_OTA_URL_MAX + 1];
    char ota_sha256[VOICE_NET_SHA256_HEX_LEN + 1];
    uint32_t ota_size;
    bool has_fallback;
    char ota_url_fallback[VOICE_NET_OTA_URL_MAX + 1];
} voice_net_manifest_t;

// 解析并校验固件清单（Doc/Ref/cos-distribution.md 的 latest/manifest.json）。
// 只接受 hardware=="stick_s3"、HTTPS ota_url、64 位 hex SHA-256、1..UINT32_MAX 的
// ota_size；ota_url_fallback 可选，无效时按缺失处理。失败不改 out 的有效字段语义，
// 调用方只需按结果整体丢弃。
voice_net_manifest_result_t voice_net_manifest_parse(const char *json, size_t len,
                                                     voice_net_manifest_t *out);

// OTA / 清单 URL 策略：仅 https://，长度 <= 256，不含空格/控制字符。
bool voice_net_https_url_valid(const char *url);

// 64 位十六进制 SHA-256（大小写均可）。
bool voice_net_sha256_hex_valid(const char *hex);
bool voice_net_sha256_hex_equal(const char *a, const char *b);

// SSID 1..32 字节、密码 0..63 字节（Wi-Fi 标准的字节长度上限，UTF-8 SSID 按字节）。
// 返回 false 时 *error_code 指向协议错误码（payload_too_large / invalid_ssid）。
bool voice_net_credentials_lengths_ok(const char *ssid, const char *password,
                                      const char **error_code);

// JSON 字符串字段转义（双引号/反斜杠/控制字符），总是 NUL 结尾。返回写入字节数
// （不含结尾 NUL）。
size_t voice_net_json_escape(char *dst, size_t cap, const char *src);

#ifdef __cplusplus
}
#endif
