// voice_net_ota_policy host 单测：manifest 解析 / URL 策略 / SHA-256 校验 / JSON 转义。
// 纯逻辑零 ESP 依赖，由 gateway/test/run_tests.py 目标 voice_net_ota_policy 运行。
#include "voice_net_ota_policy.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *kRealManifest =
    "{\n"
    "  \"hardware\": \"stick_s3\",\n"
    "  \"version\": \"2.6.0\",\n"
    "  \"min_version\": \"0.3.0\",\n"
    "  \"ota_url\": \"https://dl.davenger.cloud/firmware/v2.6.0/voicestick-firmware-sticks3-ota-2.6.0.bin\",\n"
    "  \"ota_url_fallback\": \"https://github.com/Haobot/VoiceStickPlus/releases/download/v2.6.0/voicestick-firmware-sticks3-ota-2.6.0.bin\",\n"
    "  \"ota_sha256\": \"41b830a16f26d08fc6274d6b7614848a7d9db8dbbba597a8a4fe09bca153033f\",\n"
    "  \"ota_size\": 1304016,\n"
    "  \"merged_url\": \"https://dl.davenger.cloud/firmware/latest/x-merged.bin\",\n"
    "  \"merged_sha256\": \"2513aafcabed3f843f97b9184b609ac41c5e2a8ff418cb7a96ece22854630739\",\n"
    "  \"merged_size\": 1369552\n"
    "}\n";

static const char *kMinimal =
    "{\"hardware\":\"stick_s3\",\"version\":\"9.9.9\","
    "\"ota_url\":\"https://example.com/fw.bin\","
    "\"ota_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\","
    "\"ota_size\":1234567}";

static void test_real_manifest(void)
{
    voice_net_manifest_t m;
    assert(voice_net_manifest_parse(kRealManifest, strlen(kRealManifest), &m) ==
           VOICE_NET_MANIFEST_OK);
    assert(strcmp(m.version, "2.6.0") == 0);
    assert(strcmp(m.ota_url,
                  "https://dl.davenger.cloud/firmware/v2.6.0/voicestick-firmware-sticks3-ota-2.6.0.bin") == 0);
    assert(strcmp(m.ota_sha256,
                  "41b830a16f26d08fc6274d6b7614848a7d9db8dbbba597a8a4fe09bca153033f") == 0);
    assert(m.ota_size == 1304016u);
    assert(m.has_fallback);
    assert(strstr(m.ota_url_fallback, "github.com/Haobot/VoiceStickPlus") != NULL);
}

static void test_manifest_rejections(void)
{
    voice_net_manifest_t m;
    assert(voice_net_manifest_parse(NULL, 0, &m) == VOICE_NET_MANIFEST_BAD_JSON);
    assert(voice_net_manifest_parse("{bad", 4, &m) == VOICE_NET_MANIFEST_BAD_JSON);
    assert(voice_net_manifest_parse("[]", 2, &m) == VOICE_NET_MANIFEST_BAD_JSON);
    // hardware 必须是 stick_s3
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", kMinimal);
    char *p = strstr(buf, "stick_s3");
    assert(p != NULL);
    memcpy(p, "stick_s4", 8);
    assert(voice_net_manifest_parse(buf, strlen(buf), &m) == VOICE_NET_MANIFEST_BAD_HARDWARE);
    // ota_url 只接受 https；http 被拒
    {
        const char *s = "{\"hardware\":\"stick_s3\",\"version\":\"1\",\"ota_url\":\"http://e.com/x\",\"ota_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\",\"ota_size\":1}";
        assert(voice_net_manifest_parse(s, strlen(s), &m) == VOICE_NET_MANIFEST_BAD_URL);
    }
    // sha 必须 64 位 hex
    snprintf(buf, sizeof(buf), "%s", kMinimal);
    p = strstr(buf, "0000000000000000000000000000000000000000000000000000000000000000");
    assert(p != NULL);
    p[0] = 'g';
    assert(voice_net_manifest_parse(buf, strlen(buf), &m) == VOICE_NET_MANIFEST_BAD_SHA256);
    // sha 太短（直接构造合法 JSON，避免破坏转义后结构）
    {
        const char *s = "{\"hardware\":\"stick_s3\",\"version\":\"1\",\"ota_url\":\"https://e.com/x\",\"ota_sha256\":\"abc\",\"ota_size\":1}";
        assert(voice_net_manifest_parse(s, strlen(s), &m) == VOICE_NET_MANIFEST_BAD_SHA256);
    }
    // size 必须 >=1 且为整数
    {
        const char *s = "{\"hardware\":\"stick_s3\",\"version\":\"1\",\"ota_url\":\"https://e.com/x\",\"ota_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\",\"ota_size\":0}";
        assert(voice_net_manifest_parse(s, strlen(s), &m) == VOICE_NET_MANIFEST_BAD_SIZE);
    }
    {
        const char *s = "{\"hardware\":\"stick_s3\",\"version\":\"1\",\"ota_url\":\"https://e.com/x\",\"ota_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\",\"ota_size\":1.5}";
        assert(voice_net_manifest_parse(s, strlen(s), &m) == VOICE_NET_MANIFEST_BAD_SIZE);
    }
    {
        const char *s = "{\"hardware\":\"stick_s3\",\"version\":\"1\",\"ota_url\":\"https://e.com/x\",\"ota_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\",\"ota_size\":\"12\"}";
        assert(voice_net_manifest_parse(s, strlen(s), &m) == VOICE_NET_MANIFEST_BAD_SIZE);
    }
    // 版本缺 / 空 -> BAD_VERSION
    {
        const char *s = "{\"hardware\":\"stick_s3\",\"ota_url\":\"https://e.com/x\",\"ota_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\",\"ota_size\":1}";
        assert(voice_net_manifest_parse(s, strlen(s), &m) == VOICE_NET_MANIFEST_BAD_VERSION);
    }
    // fallback 非 https 只是可选项，忽略但主字段仍解析成功
    {
        const char *s = "{\"hardware\":\"stick_s3\",\"version\":\"1\",\"ota_url\":\"https://e.com/x\",\"ota_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\",\"ota_size\":1,\"ota_url_fallback\":\"http://insecure\"}";
        assert(voice_net_manifest_parse(s, strlen(s), &m) == VOICE_NET_MANIFEST_OK);
        assert(!m.has_fallback);
    }
}

static void test_urls_and_sha(void)
{
    assert(voice_net_https_url_valid("https://dl.davenger.cloud/firmware/latest/manifest.json"));
    assert(voice_net_https_url_valid("https://e.com/x"));
    assert(!voice_net_https_url_valid("http://dl.davenger.cloud/x"));
    assert(!voice_net_https_url_valid("https:///x"));
    assert(!voice_net_https_url_valid("https://e.com/a b"));
    assert(!voice_net_https_url_valid("https://e.com/x\n"));
    assert(!voice_net_https_url_valid("ftp://e.com/x"));
    assert(!voice_net_https_url_valid(NULL));
    assert(!voice_net_https_url_valid(""));
    char long_url[400];
    memset(long_url, 'a', sizeof(long_url));
    memcpy(long_url, "https://", 8);
    long_url[sizeof(long_url) - 1] = '\0';
    assert(!voice_net_https_url_valid(long_url));   // >256
    long_url[VOICE_NET_OTA_URL_MAX] = '\0';
    assert(voice_net_https_url_valid(long_url));    // exactly 256

    assert(voice_net_sha256_hex_valid("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
    assert(voice_net_sha256_hex_valid("0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF"));
    assert(!voice_net_sha256_hex_valid("abc"));
    assert(!voice_net_sha256_hex_valid("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg"));
    assert(voice_net_sha256_hex_equal("AaBbCcDdEeFf00112233445566778899AaBbCcDdEeFf00112233445566778899",
                                      "aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899"));
    assert(!voice_net_sha256_hex_equal("0000000000000000000000000000000000000000000000000000000000000000",
                                       "0000000000000000000000000000000000000000000000000000000000000001"));
    assert(!voice_net_sha256_hex_equal("bad", "0000000000000000000000000000000000000000000000000000000000000000"));
}

static void test_credentials_and_escape(void)
{
    const char *code = "unchanged";
    assert(voice_net_credentials_lengths_ok("MyHomeWiFi", "p@ss", &code));
    assert(code == NULL);
    assert(voice_net_credentials_lengths_ok("MyHomeWiFi", "", &code));
    assert(!voice_net_credentials_lengths_ok("", "", &code));
    assert(code != NULL && strcmp(code, "invalid_ssid") == 0);
    assert(!voice_net_credentials_lengths_ok(NULL, "", &code));
    char ssid33[34];
    memset(ssid33, 's', 33); ssid33[33] = '\0';
    assert(!voice_net_credentials_lengths_ok(ssid33, "", &code));
    assert(strcmp(code, "payload_too_large") == 0);
    char ssid32[33];
    memset(ssid32, 's', 32); ssid32[32] = '\0';
    assert(voice_net_credentials_lengths_ok(ssid32, "", &code));
    char pass64[65];
    memset(pass64, 'p', 64); pass64[64] = '\0';
    assert(!voice_net_credentials_lengths_ok("s", pass64, &code));
    pass64[63] = '\0';
    assert(voice_net_credentials_lengths_ok("s", pass64, &code));

    char out[64];
    voice_net_json_escape(out, sizeof(out), "My\"Wi\\Fi\n\t\x01");
    assert(strcmp(out, "My\\\"Wi\\\\Fi\\n\\t\\u0001") == 0);
    char small[4];
    voice_net_json_escape(small, sizeof(small), "abcdef");
    assert(strcmp(small, "abc") == 0);
    assert(small[sizeof(small) - 1] == '\0');
    voice_net_json_escape(small, 0, "abc");   // 不崩溃
    voice_net_json_escape(small, sizeof(small), NULL);
    assert(small[0] == '\0');
}

int main(void)
{
    test_real_manifest();
    test_manifest_rejections();
    test_urls_and_sha();
    test_credentials_and_escape();
    printf("voice_net_ota_policy_test: ALL PASS\n");
    return 0;
}
