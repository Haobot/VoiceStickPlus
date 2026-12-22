#include "voice_net_ota_policy.h"

#include "cJSON.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool copy_string(const cJSON *item, char *dst, size_t cap)
{
    if (!cJSON_IsString(item) || item->valuestring == NULL) return false;
    const size_t n = strlen(item->valuestring);
    if (n == 0 || n >= cap) return false;
    memcpy(dst, item->valuestring, n + 1);
    return true;
}

bool voice_net_https_url_valid(const char *url)
{
    if (url == NULL) return false;
    const size_t n = strlen(url);
    if (n < 9 || n > VOICE_NET_OTA_URL_MAX) return false;
    if (strncmp(url, "https://", 8) != 0) return false;
    // 主机部分不能为空；字符串不能包含空白或控制字符（避免 HTTP 头注入/截断）。
    if (url[8] == '/' || url[8] == '?' || url[8] == '#') return false;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool voice_net_sha256_hex_valid(const char *hex)
{
    if (hex == NULL || strlen(hex) != VOICE_NET_SHA256_HEX_LEN) return false;
    for (size_t i = 0; i < VOICE_NET_SHA256_HEX_LEN; ++i) {
        if (!isxdigit((unsigned char)hex[i])) return false;
    }
    return true;
}

bool voice_net_sha256_hex_equal(const char *a, const char *b)
{
    if (!voice_net_sha256_hex_valid(a) || !voice_net_sha256_hex_valid(b)) return false;
    for (size_t i = 0; i < VOICE_NET_SHA256_HEX_LEN; ++i) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return true;
}

bool voice_net_credentials_lengths_ok(const char *ssid, const char *password,
                                      const char **error_code)
{
    const char *code = NULL;
    if (ssid == NULL || ssid[0] == '\0') {
        code = "invalid_ssid";
    } else if (strlen(ssid) > 32 || strlen(password ? password : "") > 63) {
        code = "payload_too_large";
    }
    if (error_code) *error_code = code;
    return code == NULL;
}

size_t voice_net_json_escape(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) return 0;
    size_t di = 0;
    for (size_t i = 0; src != NULL && src[i] != '\0'; ++i) {
        const unsigned char c = (unsigned char)src[i];
        const char *esc = NULL;
        char unicode[7];
        if (c == '"' || c == '\\') {
            esc = (c == '"') ? "\\\"" : "\\\\";
        } else if (c == '\n') {
            esc = "\\n";
        } else if (c == '\r') {
            esc = "\\r";
        } else if (c == '\t') {
            esc = "\\t";
        } else if (c < 0x20) {
            snprintf(unicode, sizeof(unicode), "\\u%04x", c);
            esc = unicode;
        }
        if (esc != NULL) {
            const size_t n = strlen(esc);
            if (di + n + 1 > cap) break;
            memcpy(dst + di, esc, n);
            di += n;
        } else {
            if (di + 2 > cap) break;
            dst[di++] = (char)c;
        }
    }
    dst[di] = '\0';
    return di;
}

voice_net_manifest_result_t voice_net_manifest_parse(const char *json, size_t len,
                                                     voice_net_manifest_t *out)
{
    if (out != NULL) memset(out, 0, sizeof(*out));
    if (json == NULL || out == NULL) return VOICE_NET_MANIFEST_BAD_JSON;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return VOICE_NET_MANIFEST_BAD_JSON;
    }

    const cJSON *hardware = cJSON_GetObjectItemCaseSensitive(root, "hardware");
    if (!cJSON_IsString(hardware) || strcmp(hardware->valuestring, "stick_s3") != 0) {
        cJSON_Delete(root);
        return VOICE_NET_MANIFEST_BAD_HARDWARE;
    }

    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (!copy_string(version, out->version, sizeof(out->version))) {
        cJSON_Delete(root);
        return VOICE_NET_MANIFEST_BAD_VERSION;
    }

    const cJSON *ota_url = cJSON_GetObjectItemCaseSensitive(root, "ota_url");
    if (!cJSON_IsString(ota_url) || !voice_net_https_url_valid(ota_url->valuestring) ||
        strlen(ota_url->valuestring) > VOICE_NET_OTA_URL_MAX) {
        cJSON_Delete(root);
        return VOICE_NET_MANIFEST_BAD_URL;
    }
    memcpy(out->ota_url, ota_url->valuestring, strlen(ota_url->valuestring) + 1);

    const cJSON *sha = cJSON_GetObjectItemCaseSensitive(root, "ota_sha256");
    if (!cJSON_IsString(sha) || !voice_net_sha256_hex_valid(sha->valuestring) ||
        strlen(sha->valuestring) != VOICE_NET_SHA256_HEX_LEN) {
        cJSON_Delete(root);
        return VOICE_NET_MANIFEST_BAD_SHA256;
    }
    memcpy(out->ota_sha256, sha->valuestring, sizeof(out->ota_sha256));

    const cJSON *size = cJSON_GetObjectItemCaseSensitive(root, "ota_size");
    if (!cJSON_IsNumber(size) || !(size->valuedouble >= 1.0) ||
        size->valuedouble > 4294967295.0) {
        cJSON_Delete(root);
        return VOICE_NET_MANIFEST_BAD_SIZE;
    }
    out->ota_size = (uint32_t)size->valuedouble;
    if ((double)out->ota_size != size->valuedouble) {
        cJSON_Delete(root);
        return VOICE_NET_MANIFEST_BAD_SIZE;
    }

    // 回退源可选：仅当本身是合法 HTTPS URL 时采用，否则忽略（主源仍有效）。
    const cJSON *fallback = cJSON_GetObjectItemCaseSensitive(root, "ota_url_fallback");
    if (cJSON_IsString(fallback) && voice_net_https_url_valid(fallback->valuestring)) {
        strncpy(out->ota_url_fallback, fallback->valuestring, sizeof(out->ota_url_fallback) - 1);
        out->ota_url_fallback[sizeof(out->ota_url_fallback) - 1] = '\0';
        out->has_fallback = true;
    }

    cJSON_Delete(root);
    return VOICE_NET_MANIFEST_OK;
}
