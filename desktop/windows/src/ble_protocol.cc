#include "ble_protocol.h"

#include <algorithm>
#include <cctype>
#include <charconv>

namespace voicestick {

namespace {

std::string TrimCopy(std::string_view text) {
    auto begin = text.begin();
    auto end = text.end();
    while (begin != end && std::isspace(static_cast<unsigned char>(*begin))) ++begin;
    while (begin != end && std::isspace(static_cast<unsigned char>(*(end - 1)))) --end;
    return std::string(begin, end);
}

std::string Uppercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return value;
}

bool IsHex4(std::string_view text) {
    return text.size() == 4 && std::all_of(text.begin(), text.end(), [](unsigned char c) {
        return std::isxdigit(c) != 0;
    });
}

// 遍历广播 AD 结构，在 128-bit service UUID 列表（type 0x06 incomplete / 0x07
// complete）中匹配目标 UUID（uuid 为线上小端字节序，16 字节）。
bool ContainsServiceUuid128(std::span<const std::uint8_t> data,
                            std::span<const std::uint8_t, 16> uuid) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto length = data[offset];
        if (length == 0) break;
        if (offset + 1u + length > data.size()) return false;
        const auto type = data[offset + 1];
        if ((type == 0x06 || type == 0x07) && (length - 1) % uuid.size() == 0) {
            for (std::size_t uuid_offset = offset + 2; uuid_offset + uuid.size() <= offset + 1u + length;
                 uuid_offset += uuid.size()) {
                if (std::equal(uuid.begin(), uuid.end(), data.begin() + static_cast<std::ptrdiff_t>(uuid_offset))) {
                    return true;
                }
            }
        }
        offset += 1u + length;
    }
    return false;
}

std::string JsonStringValue(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    auto key_pos = json.find(needle);
    if (key_pos == std::string_view::npos) return {};
    auto colon = json.find(':', key_pos + needle.size());
    if (colon == std::string_view::npos) return {};
    auto first_quote = json.find('"', colon + 1);
    if (first_quote == std::string_view::npos) return {};
    std::string out;
    bool escaped = false;
    for (auto i = first_quote + 1; i < json.size(); ++i) {
        char ch = json[i];
        if (escaped) {
            switch (ch) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: out.push_back(ch); break;
            }
            escaped = false;
        } else if (ch == '\\') {
            escaped = true;
        } else if (ch == '"') {
            return out;
        } else {
            out.push_back(ch);
        }
    }
    return {};
}

std::optional<std::uint32_t> JsonU32Value(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    auto key_pos = json.find(needle);
    if (key_pos == std::string_view::npos) return std::nullopt;
    auto colon = json.find(':', key_pos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    auto begin = colon + 1;
    while (begin < json.size() && std::isspace(static_cast<unsigned char>(json[begin]))) ++begin;
    auto end = begin;
    while (end < json.size() && std::isdigit(static_cast<unsigned char>(json[end]))) ++end;
    if (begin == end) return std::nullopt;
    std::uint32_t value = 0;
    auto result = std::from_chars(json.data() + begin, json.data() + end, value);
    if (result.ec != std::errc()) return std::nullopt;
    return value;
}

std::optional<int> JsonIntValue(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    auto key_pos = json.find(needle);
    if (key_pos == std::string_view::npos) return std::nullopt;
    auto colon = json.find(':', key_pos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    auto begin = colon + 1;
    while (begin < json.size() && std::isspace(static_cast<unsigned char>(json[begin]))) ++begin;
    auto end = begin;
    while (end < json.size() && (std::isdigit(static_cast<unsigned char>(json[end])) || json[end] == '-')) ++end;
    if (begin == end) return std::nullopt;
    int value = 0;
    auto result = std::from_chars(json.data() + begin, json.data() + end, value);
    if (result.ec != std::errc()) return std::nullopt;
    return value;
}

std::optional<bool> JsonBoolValue(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    auto key_pos = json.find(needle);
    if (key_pos == std::string_view::npos) return std::nullopt;
    auto colon = json.find(':', key_pos + needle.size());
    if (colon == std::string_view::npos) return std::nullopt;
    auto begin = colon + 1;
    while (begin < json.size() && std::isspace(static_cast<unsigned char>(json[begin]))) ++begin;
    if (json.substr(begin, 4) == "true") return true;
    if (json.substr(begin, 5) == "false") return false;
    return std::nullopt;
}

std::string JsonEscape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char ch : text) {
        switch (ch) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(ch); break;
        }
    }
    return out;
}

} // namespace

std::optional<AudioFrame> BleProtocol::ParseAudioFrame(std::span<const std::uint8_t> data) {
    if (data.size() < 16 || data[0] != 1 || data[1] != 0x01) return std::nullopt;
    const auto header_len = ReadLe16(data.subspan(2, 2));
    if (header_len != 16 || data.size() < header_len) return std::nullopt;
    const auto payload_len = ReadLe16(data.subspan(14, 2));
    if (data.size() < 16u + payload_len) return std::nullopt;
    AudioFrame frame;
    frame.session_id = ReadLe32(data.subspan(4, 4));
    frame.seq = ReadLe32(data.subspan(8, 4));
    frame.flags = data[12];
    frame.payload.assign(data.begin() + 16, data.begin() + 16 + payload_len);
    return frame;
}

std::optional<StateEvent> BleProtocol::ParseStateEvent(std::span<const std::uint8_t> data) {
    if (data.size() < 4 || data[0] != 1 || data[1] != state_type_json) return std::nullopt;
    const auto payload_len = ReadLe16(data.subspan(2, 2));
    if (data.size() < 4u + payload_len) return std::nullopt;
    const auto json = Utf8FromBytes(data.subspan(4, payload_len));
    StateEvent event;
    event.event = JsonStringValue(json, "event");
    // power_mgmt（供电态自动关机开关）由 ParsePowerMgmtEvent 消费，此处跳过，
    // 否则会以通用 StateEvent 返回并截走分发链（ble_central 的 fallback 顺序）。
    if (event.event.empty() || event.event == "power_mgmt") return std::nullopt;
    event.button = JsonStringValue(json, "button");
    event.session_id = JsonU32Value(json, "session_id");
    event.duration_ms = JsonU32Value(json, "duration_ms");
    event.hardware = JsonStringValue(json, "hardware");
    event.firmware_version = JsonStringValue(json, "firmware_version");
    // encoder_status 事件：{"event":"encoder_status","present":true/false}。
    // 独立小帧上报（device_info 已接近 BLE 通知 MTU 上限，不宜再扩字段）；
    // 老固件不发送此事件，消费端按「在线」处理保持编码器设置可见（向后兼容）。
    if (event.event == "encoder_status") {
        event.encoder_present = JsonBoolValue(json, "present");
    }
    event.battery_level = JsonIntValue(json, "level");
    event.battery_charging = JsonBoolValue(json, "charging");
    event.battery_usb_powered = JsonBoolValue(json, "usb_powered");
    event.direction = JsonStringValue(json, "direction");
    event.steps = JsonU32Value(json, "steps");
    event.source = JsonStringValue(json, "source");
    if (event.event == "last_disconnect") {
        event.dc_reason = JsonU32Value(json, "reason");
        event.dc_conn_ms = JsonU32Value(json, "conn_ms");
        event.dc_itvl = JsonU32Value(json, "itvl");
        event.dc_latency = JsonU32Value(json, "latency");
        event.dc_timeout = JsonU32Value(json, "timeout");
    }
    // 网关按键事件（网关模式软件路由键）：
    // {"event":"gateway_key","key":"back","pressed":true}
    if (event.event == "gateway_key") {
        event.gateway_key = JsonStringValue(json, "key");
        event.gateway_pressed = JsonBoolValue(json, "pressed");
    }
    // 网关模式：{"event":"gateway_status","mode":"gateway"|"normal"}
    // 独立小帧（device_info 已到 MTU 预算）；老固件不发送 ⇒ 保持 nullopt = 未知。
    if (event.event == "gateway_status") {
        const auto mode = JsonStringValue(json, "mode");
        if (!mode.empty()) {
            event.gateway_mode = (mode == "gateway");
        }
    }
    // 网关路由回执（D10）：{"event":"gateway_keymap","routes":[{"key":"back",
    // "route":"software"}, ...]}——按本文件既有字符串扫描风格逐对象提取
    //（macOS 侧已解析；此前 Windows 丢弃 → 路由 UI 无法回显）。
    if (event.event == "proto_info") {
        // D9：{"event":"proto_info","proto":1,"min_proto":1} 独立小帧。
        event.proto = JsonIntValue(json, "proto");
        event.min_proto = JsonIntValue(json, "min_proto");
    }
    // 运行时主页图标替换回执：{"event":"home_icon_status","result":"ok"}。
    // result 短码（ok/crc/size/io/timeout/busy），仅换图标传输的应答帧。
    if (event.event == "home_icon_status") {
        event.home_icon_result = JsonStringValue(json, "result");
    }
    if (event.event == "wifi_status") {
        event.wifi_state = JsonStringValue(json, "state");
        event.wifi_ssid = JsonStringValue(json, "ssid");
        event.wifi_ip = JsonStringValue(json, "ip");
        event.wifi_rssi = JsonIntValue(json, "rssi");
        event.wifi_last_error = JsonStringValue(json, "last_error");
        event.wifi_radio_on = JsonBoolValue(json, "radio_on");
        event.wifi_pending = JsonBoolValue(json, "pending");
    }
    if (event.event == "wifi_ota_status") {
        event.wifi_ota_state = JsonStringValue(json, "ota_state");
        event.wifi_ota_pct = JsonIntValue(json, "pct");
        event.wifi_ota_version = JsonStringValue(json, "version");
        event.wifi_ota_error = JsonStringValue(json, "error");
    }
    if (event.event == "gateway_keymap") {
        // A15：分片字段（缺省 = 旧式完整单帧）。固件格式为 "seq":N、"more":true/false。
        if (const auto seq = JsonU32Value(json, "seq")) {
            event.keymap_seq = (unsigned)*seq;
        }
        event.keymap_more = json.find("\"more\":true") != std::string::npos;
        const auto routes_pos = json.find("\"routes\"");
        const auto arr_open = routes_pos == std::string::npos ? std::string::npos
                                                              : json.find('[', routes_pos);
        const auto arr_close = arr_open == std::string::npos ? std::string::npos
                                                             : json.find(']', arr_open);
        std::size_t pos = arr_open == std::string::npos ? 0 : arr_open + 1;
        while (arr_close != std::string::npos && pos < arr_close) {
            const auto obj_open = json.find('{', pos);
            if (obj_open == std::string::npos || obj_open >= arr_close) break;
            const auto obj_close = json.find('}', obj_open);
            if (obj_close == std::string::npos || obj_close > arr_close) break;
            const auto object = std::string_view(json).substr(obj_open, obj_close - obj_open + 1);
            const auto key = JsonStringValue(object, "key");
            if (!key.empty()) {
                event.keymap_routes.push_back({key, JsonStringValue(object, "route")});
            }
            pos = obj_close + 1;
        }
    }

    return event;
}

bool BleProtocol::AccumulateKeymap(std::vector<StateEvent::KeyRoute>& pending,
                                    const StateEvent& event) {
    if (event.keymap_seq == 0) {
        pending.clear();
    }
    pending.insert(pending.end(), event.keymap_routes.begin(), event.keymap_routes.end());
    return !event.keymap_more;
}

std::optional<MotionEvent> BleProtocol::ParseMotionFrame(std::span<const std::uint8_t> data) {
    // 固定 6 字节：version(1) + type(0x11) + int16 dx + int16 dy，小端。
    if (data.size() < 6 || data[0] != 1 || data[1] != state_type_motion) return std::nullopt;
    MotionEvent event;
    event.dx = static_cast<std::int16_t>(ReadLe16(data.subspan(2, 2)));
    event.dy = static_cast<std::int16_t>(ReadLe16(data.subspan(4, 2)));
    return event;
}

int Base64DigitValue(char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

bool Base64Decode(std::string_view text, ByteVector* out) {
    out->clear();
    if (text.size() % 4 != 0 || text.empty()) return false;
    out->reserve(text.size() / 4 * 3);
    for (std::size_t i = 0; i < text.size(); i += 4) {
        const int d0 = Base64DigitValue(text[i]);
        const int d1 = Base64DigitValue(text[i + 1]);
        if (d0 < 0 || d1 < 0) return false;
        const bool pad2 = text[i + 2] == '=';
        const bool pad3 = text[i + 3] == '=';
        const int d2 = pad2 ? 0 : Base64DigitValue(text[i + 2]);
        const int d3 = pad3 ? 0 : Base64DigitValue(text[i + 3]);
        if (d2 < 0 || d3 < 0) return false;
        if (pad3 && !pad2) return false;  // 非法 padding
        const std::uint32_t n = (static_cast<std::uint32_t>(d0) << 18) |
                                (static_cast<std::uint32_t>(d1) << 12) |
                                (static_cast<std::uint32_t>(d2) << 6) |
                                static_cast<std::uint32_t>(d3);
        out->push_back(static_cast<std::uint8_t>((n >> 16) & 0xFF));
        if (!pad2) out->push_back(static_cast<std::uint8_t>((n >> 8) & 0xFF));
        if (!pad3) out->push_back(static_cast<std::uint8_t>(n & 0xFF));
    }
    return true;
}

std::optional<PowerLogFragment> BleProtocol::ParsePowerLogFragment(std::span<const std::uint8_t> data) {
    if (data.size() < 4 || data[0] != 1 || data[1] != state_type_json) return std::nullopt;
    const auto payload_len = ReadLe16(data.subspan(2, 2));
    if (data.size() < 4u + payload_len) return std::nullopt;
    const auto json = Utf8FromBytes(data.subspan(4, payload_len));
    // 分片帧形如 {"power_log":{"seq":0,"offset":16,"total":1234,"eof":0,"data":"<base64>"}}。
    if (json.find("\"power_log\"") == std::string::npos) return std::nullopt;
    PowerLogFragment fragment;
    fragment.seq = JsonU32Value(json, "seq").value_or(0);
    fragment.offset = JsonU32Value(json, "offset").value_or(0);
    fragment.total = JsonU32Value(json, "total").value_or(0);
    fragment.eof = JsonIntValue(json, "eof").value_or(0) != 0;
    const auto b64 = JsonStringValue(json, "data");
    if (!b64.empty() && !Base64Decode(b64, &fragment.data)) return std::nullopt;
    return fragment;
}

std::optional<bool> BleProtocol::ParsePowerMgmtEvent(std::span<const std::uint8_t> data) {
    if (data.size() < 4 || data[0] != 1 || data[1] != state_type_json) return std::nullopt;
    const auto payload_len = ReadLe16(data.subspan(2, 2));
    if (data.size() < 4u + payload_len) return std::nullopt;
    const auto json = Utf8FromBytes(data.subspan(4, payload_len));
    if (json.find("\"power_mgmt\"") == std::string::npos) return std::nullopt;
    return JsonBoolValue(json, "usb_auto_off");
}

std::optional<FirmwareOtaStateEvent> BleProtocol::ParseFirmwareOtaStateEvent(std::span<const std::uint8_t> data) {
    if (data.size() < 4 || data[0] != 1 || data[1] != ota_type_state) return std::nullopt;
    const auto payload_len = ReadLe16(data.subspan(2, 2));
    if (data.size() < 4u + payload_len) return std::nullopt;
    const auto json = Utf8FromBytes(data.subspan(4, payload_len));
    FirmwareOtaStateEvent event;
    event.event = JsonStringValue(json, "event");
    if (event.event.empty()) return std::nullopt;
    event.transfer_id = JsonU32Value(json, "transfer_id");
    event.written = JsonU32Value(json, "written");
    event.size = JsonU32Value(json, "size");
    event.code = JsonStringValue(json, "code");
    event.esp_err = JsonU32Value(json, "esp_err");
    event.reboot_ms = JsonU32Value(json, "reboot_ms");
    return event;
}

// A14：在 UTF-8 边界去掉末尾一个码点（不产生半截多字节）。
static std::string_view TrimLastUtf8Codepoint(std::string_view s) {
    if (s.empty()) return s;
    std::size_t n = s.size() - 1;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n);
}

ByteVector BleProtocol::UiStatePayload(std::string_view state, std::string_view text) {
    // A14：control_rx 单帧预算 = ATT MTU247-3 = 244B（.withoutResponse 的硬上限）。
    // 原发送端零校验：超长 text 让固件 512B 接收缓冲静默截断 → JSON 半截 parse
    // 失败**整帧丢**（state 一起丢 → 设备屏卡在 thinking），text 字段固件侧
    // char[256] 亦会静默切。按预算 UTF-8 边界截断 text，state 恒短保完整；
    // protocol.md ui_state 行载明同约束（macOS 端同口径 244B）。
    constexpr std::size_t kControlFrameMaxBytes = 244;
    auto build = [](std::string_view s, std::string_view t) {
        return std::string("{\"event\":\"ui_state\",\"state\":\"") +
               JsonEscape(s) + "\",\"text\":\"" + JsonEscape(t) + "\"}";
    };
    auto json = build(state, text);
    while (json.size() > kControlFrameMaxBytes && !text.empty()) {
        text = TrimLastUtf8Codepoint(text);
        json = build(state, text);
    }
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::ProtoNegotiatePayload() {
    const auto json = std::string("{\"event\":\"proto_negotiate\",\"proto\":") +
                      std::to_string(kProtocolVersion) + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::HomeIconBeginPayload(std::uint32_t size) {
    const auto json =
        std::string("{\"event\":\"home_icon_begin\",\"size\":") +
        std::to_string(size) + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::HomeIconEndPayload(std::uint32_t crc32) {
    const auto json =
        std::string("{\"event\":\"home_icon_end\",\"crc32\":") +
        std::to_string(crc32) + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::HomeIconResetPayload() {
    const std::string json = "{\"event\":\"home_icon_reset\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::InteractionModePayload(std::string_view mode) {
    const auto json = std::string("{\"event\":\"interaction_mode\",\"mode\":\"") +
                      JsonEscape(mode) + "\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::ShowImuDebugPayload(bool enabled) {
    const auto json = std::string("{\"event\":\"show_imu_debug\",\"enabled\":") +
                      (enabled ? "true" : "false") + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::TapEnabledPayload(bool enabled) {
    const auto json = std::string("{\"event\":\"tap_enabled\",\"enabled\":") +
                      (enabled ? "true" : "false") + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::EncoderLedColorPayload(std::string_view color) {
    const auto json = std::string("{\"event\":\"encoder_led_color\",\"color\":\"") +
                      JsonEscape(color) + "\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::EncoderRecordingGatePayload(bool enabled) {
    const auto json = std::string("{\"event\":\"encoder_recording_gate\",\"enabled\":") +
                      (enabled ? "true" : "false") + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::GatewayKeymapSetPayload(std::string_view key, bool software) {
    const auto json = std::string("{\"event\":\"gateway_keymap_set\",\"key\":\"") +
                      JsonEscape(key) + "\",\"route\":\"" +
                      (software ? "software" : "passthrough") + "\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::GatewayTargetInfoPayload(std::string_view name) {
    const auto json = std::string("{\"event\":\"gateway_target_info\",\"name\":\"") +
                      JsonEscape(name) + "\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::GatewaySelectTargetPayload(bool self) {
    const std::string json = self
        ? "{\"event\":\"gateway_select_target\",\"self\":true}"
        : "{\"event\":\"gateway_select_target\",\"clear\":true}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::GatewayKeymapGetPayload() {
    const std::string json = "{\"event\":\"gateway_keymap_get\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::WifiProvisionPayload(std::string_view ssid,
                                             std::string_view password) {
    const auto json = std::string("{\"event\":\"wifi_provision\",\"ssid\":\"") +
                      JsonEscape(ssid) + "\",\"password\":\"" +
                      JsonEscape(password) + "\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::WifiClearPayload() {
    const std::string json = "{\"event\":\"wifi_clear\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::WifiStatusRequestPayload() {
    const std::string json = "{\"event\":\"wifi_status_request\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::WifiOtaPayload(std::string_view manifest_url) {
    const auto json = std::string("{\"event\":\"wifi_ota\",\"manifest_url\":\"") +
                      JsonEscape(manifest_url) + "\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::TapSensitivityPayload(int level) {
    const auto json = std::string("{\"event\":\"tap_sensitivity\",\"level\":") +
                      std::to_string(level) + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::AirMouseEnabledPayload(bool enabled) {
    const auto json = std::string("{\"event\":\"air_mouse_enabled\",\"enabled\":") +
                      (enabled ? "true" : "false") + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::ImuWakeSensitivityPayload(int threshold_lsb) {
    const auto json = std::string("{\"event\":\"imu_wake_sensitivity\",\"threshold\":") +
                      std::to_string(threshold_lsb) + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::BatteryStatusRequestPayload() {
    const std::string json = "{\"event\":\"battery_status_request\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::PowerLogDumpPayload(std::uint32_t offset, std::uint32_t max) {
    const std::string json = "{\"power_log\":{\"cmd\":\"dump\",\"offset\":" +
                              std::to_string(offset) + ",\"max\":" +
                              std::to_string(max) + "}}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::PowerLogTimeAnchorPayload(std::uint32_t epoch) {
    const std::string json = "{\"power_log\":{\"cmd\":\"time_anchor\",\"epoch\":" +
                              std::to_string(epoch) + "}}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::PowerLogClearPayload() {
    const std::string json = "{\"power_log\":{\"cmd\":\"clear\"}}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::UsbAutoOffPayload(bool enabled) {
    const std::string json = std::string("{\"event\":\"usb_auto_off\",\"enabled\":") +
                              (enabled ? "true" : "false") + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::UsbAutoOffGetPayload() {
    const std::string json = "{\"event\":\"usb_auto_off_get\"}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::RemoteButtonPayload(std::string_view action,
                                            std::string_view button,
                                            std::string_view source,
                                            std::uint32_t request_id) {
    const auto json = std::string("{\"event\":\"remote_button_") +
                      std::string(action) +
                      "\",\"button\":\"" + JsonEscape(button) +
                      "\",\"source\":\"" + JsonEscape(source) +
                      "\",\"request_id\":" + std::to_string(request_id) + "}";
    return ByteVector(json.begin(), json.end());
}

ByteVector BleProtocol::OtaBeginPayload(std::uint32_t image_size, std::uint32_t transfer_id) {
    ByteVector data = {1, ota_type_begin, 12, 0};
    AppendLe32(data, image_size);
    AppendLe32(data, transfer_id);
    return data;
}

ByteVector BleProtocol::OtaDataPayload(std::uint32_t transfer_id,
                                       std::uint32_t offset,
                                       std::span<const std::uint8_t> chunk) {
    ByteVector data = {1, ota_type_data, 12, 0};
    AppendLe32(data, transfer_id);
    AppendLe32(data, offset);
    data.insert(data.end(), chunk.begin(), chunk.end());
    return data;
}

std::size_t BleProtocol::OtaChunkSizeForPdu(std::size_t max_pdu) {
    constexpr std::size_t kOverhead = 15;  // 12B OTA 数据帧头 + 3B ATT 头（MaxPduSize 口径）
    constexpr std::size_t kMaxChunk = 244;
    if (max_pdu <= kOverhead) return 0;
    return std::min(max_pdu - kOverhead, kMaxChunk);
}

ByteVector BleProtocol::OtaEndPayload(std::uint32_t transfer_id, std::uint32_t image_size) {
    ByteVector data = {1, ota_type_end, 12, 0};
    AppendLe32(data, transfer_id);
    AppendLe32(data, image_size);
    return data;
}

ByteVector BleProtocol::OtaAbortPayload(std::uint32_t transfer_id) {
    ByteVector data = {1, ota_type_abort, 8, 0};
    AppendLe32(data, transfer_id);
    return data;
}

std::size_t BleProtocol::OtaMaxInFlightBytes(std::uint32_t confirmed_written) {
    // 数值语义见头文件注释：首窗覆盖旧固件 32KB 回传间隔，确认流动后收紧 24KB。
    return confirmed_written == 0 ? std::size_t{40} * 1024 : std::size_t{24} * 1024;
}

std::optional<std::string> BleProtocol::DeviceIdFromName(std::string_view name) {
    auto value = Uppercase(TrimCopy(name));
    std::string_view prefix;
    if (value.starts_with("VS-")) {
        prefix = "VS-";
    } else if (value.starts_with("RC-")) {
        prefix = "RC-";
    } else {
        return std::nullopt;
    }
    value = value.substr(prefix.size(), 4);
    if (!IsHex4(value)) return std::nullopt;
    return value;
}

std::optional<std::string> BleProtocol::LocalNameFromAdvertisementData(std::span<const std::uint8_t> data) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto length = data[offset];
        if (length == 0) break;
        if (offset + 1u + length > data.size()) return std::nullopt;
        const auto type = data[offset + 1];
        if (type == 0x08 || type == 0x09) {
            const auto begin = data.begin() + static_cast<std::ptrdiff_t>(offset + 2);
            return std::string(begin, begin + static_cast<std::ptrdiff_t>(length - 1));
        }
        offset += 1u + length;
    }
    return std::nullopt;
}

bool BleProtocol::HasVoiceStickServiceUuid(std::span<const std::uint8_t> data) {
    constexpr std::uint8_t uuid[] = {
        0x00, 0x51, 0xfc, 0xea, 0x3c, 0x3a, 0xf7, 0x88,
        0x23, 0x4b, 0x6f, 0x6e, 0x84, 0x0b, 0x2f, 0x8f,
    };
    return ContainsServiceUuid128(data, uuid);
}

bool BleProtocol::HasXiaomiAtvvServiceUuid(std::span<const std::uint8_t> data) {
    // AB5E0001-5A21-4F05-BC7D-AF01F617B664 的线上小端字节序（与广播 AD 结构一致）。
    constexpr std::uint8_t uuid[] = {
        0x64, 0xb6, 0x17, 0xf6, 0x01, 0xaf, 0x7d, 0xbc,
        0x05, 0x4f, 0x21, 0x5a, 0x01, 0x00, 0x5e, 0xab,
    };
    return ContainsServiceUuid128(data, uuid);
}

std::string BleProtocol::DeviceIdFromBluetoothAddress(std::uint64_t bluetooth_address) {
    char buffer[5]{};
    snprintf(buffer, sizeof(buffer), "%04X", static_cast<unsigned int>(bluetooth_address & 0xffff));
    return buffer;
}

std::string BleProtocol::NormalizeDeviceId(std::string_view text) {
    auto value = Uppercase(TrimCopy(text));
    if (value.starts_with("VS-") || value.starts_with("RC-")) value = value.substr(3);
    value = value.substr(0, std::min<std::size_t>(4, value.size()));
    return IsHex4(value) ? value : std::string();
}

bool BleProtocol::IsXiaomiRemoteName(std::string_view name) {
    auto value = TrimCopy(name);
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    // 中文名无大小写，tolower 只影响 ASCII，UTF-8 字节序列保持原样比较。
    return value == "mi rc" || value == "xiaomi bluetooth remote 2 pro" ||
           value == "小米蓝牙语音遥控器" || value == "rc001" || value == "rc003";
}

std::optional<DeviceClass> BleProtocol::DeviceClassFromName(std::string_view name) {
    if (IsXiaomiRemoteName(name)) return DeviceClass::kXiaomiRemote2Pro;
    const auto value = Uppercase(TrimCopy(name));
    if (value.starts_with("RC-") && IsHex4(value.substr(3, 4))) {
        return DeviceClass::kXiaomiRemote2Pro;
    }
    if (value.starts_with("VS-") && IsHex4(value.substr(3, 4))) return DeviceClass::kStickS3;
    return std::nullopt;
}

ConnectFailureReconnectPlan BleProtocol::PlanReconnectAfterConnectFailure(
    std::string_view failure_reason,
    bool device_still_paired,
    bool zombie_free_retry,
    std::chrono::milliseconds failure_cooldown) {
    // 2026-09-14 事故定案：开机自启的启动直连失败后无人重试——小米遥控器被
    // 系统 HID 连上后不再广播，扫描路径与仅由广播触发的主动重连入队都永远
    // 等不到，应用停在「正在连接...」直到手动忘记重配。凡非取消、仍配对的
    // 失败一律入队心跳兜底直连；设备到位（含已被系统 HID 连上）后一次成功。
    // 取消优先于一切：用户主动取消的连接不得被自动重试复活。
    if (failure_reason == kConnectFailureReasonCancelled || !device_still_paired) {
        return {};
    }
    ConnectFailureReconnectPlan plan;
    plan.schedule = true;
    // 僵尸拆链免退避窗口与失败退避互斥：免退避路径立即到期，心跳下一跳即重试。
    plan.delay = zombie_free_retry ? std::chrono::milliseconds(0) : failure_cooldown;
    return plan;
}

ZombieRecoveryAction BleProtocol::PlanZombieRecovery(bool link_gone,
                                                     std::int64_t silent_ms,
                                                     std::int64_t timeout_ms,
                                                     bool is_voice_stick) {
    // 链路属性已翻 Disconnected：普通断连，重扫等设备回连即可。
    if (link_gone) return ZombieRecoveryAction::kScanOnly;
    if (silent_ms < 0 || silent_ms <= timeout_ms) return ZombieRecoveryAction::kNone;
    // 超时静默但链路属性仍是 Connected ⇒ 僵尸会话：CCCD 订阅与写入全部「假成功」，
    // 设备侧从未登记订阅（固件日志 send_state_json gated: state_sub=0），因此
    // 录音被拒（voice_ble_is_ready 需要 state+audio 均已订阅）。
    // 重扫救不了：VS 设备此际多已被系统 HID 宿主连上并停止广播（voice_ble 连上
    // 即 stop_advertising），应用扫描永远等不到广播 —— 必须按地址主动直连，再按
    // PlanZombieHeal 的梯度升级（2026-09-19 P0，见 Doc/Plan/
    // xiaomi-gateway-p0-zombie-self-heal.md；此前的「只能由用户手动重配」结论已废弃）。
    // 小米遥控器不走本路径：其会话由 ProbeXiaomiSessionAsync 单独探测，且不存在
    // 系统级 bond 概念，误报只会打扰用户。
    return is_voice_stick ? ZombieRecoveryAction::kRepairBond
                          : ZombieRecoveryAction::kScanOnly;
}

ZombieHealLevel BleProtocol::PlanZombieHeal(int light_attempts_in_episode,
                                            int full_repairs_in_episode,
                                            bool full_repair_allowed) {
    // 小米遥控器没有系统级 bond 概念（ATVV GATT 不依赖 OS 配对，HOGP 直通也不适用
    // RC 设备），全量修复对它只有副作用，一律停在轻量重连。
    if (!full_repair_allowed) return ZombieHealLevel::kLightReconnect;
    // 全量修复次数先判：用满即转用户，避免 radio reset 反复中断全链路。
    if (full_repairs_in_episode >= kZombieMaxFullRepairsPerEpisode) {
        return ZombieHealLevel::kUserAction;
    }
    // 轻量重连（只回收 WinRT 对象、按地址直连）零副作用，先用满它再升级。
    if (light_attempts_in_episode >= kZombieLightAttemptsBeforeRepair) {
        return ZombieHealLevel::kFullRepair;
    }
    return ZombieHealLevel::kLightReconnect;
}

OsBondFollowUp BleProtocol::PlanAfterOsBondAttempt(bool bonded, bool bond_required) {
    if (bonded) return OsBondFollowUp::kContinue;
    // 硬前置（小米遥控器）：ATVV GATT 的读取/订阅要求 OS bond，没有 bond 连上也没用，
    // 半可用状态只会让用户困惑，直接中止并给系统蓝牙设置引导。
    if (bond_required) return OsBondFollowUp::kAbortWithError;
    // 软前置（VS 设备）：app 自身 GATT 不需要 bond，只有 HOGP 按键直通需要。
    // 失败降级继续，保住「语音可用」这条既有路径，并用状态栏把补救方式讲清楚。
    // 2026-09-18 定案：不让系统侧的问题把整个设备卡死。
    return OsBondFollowUp::kContinueWithWarning;
}

} // namespace voicestick
