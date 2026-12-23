#include "app_config.h"

#include "builtin_secrets.h"

#include "ble_protocol.h"
#include "cJSON.h"
#include "key_spec.h"
#include "log.h"
#include "tencent_asr_engine.h"
#include "toml.hpp"
#include "xiaomi_buttons.h"

#include <Windows.h>
#include <ShlObj.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <functional>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace voicestick {

namespace {

constexpr const char* kVolcengineUrl = "wss://openspeech.bytedance.com/api/v3/sauc/bigmodel_async";

// UTF-8 <-> UTF-16 转换：std::filesystem::path 在 Windows 按 ACP(GBK) 解析 std::string，
// 而 TOML 字符串是 UTF-8。直接 path(utf8_string) 会让含非 ASCII 的路径乱码；
// path.string() 按 ACP 输出时，含 ACP 无法表示字符会抛 system_error。用这两个 helper
// 在 path 与 UTF-8 字符串间显式转换，绕开 ACP。
std::wstring Utf16FromUtf8(std::string_view text) {
    if (text.empty()) return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), len);
    return wide;
}

std::string Utf8FromUtf16(std::wstring_view text) {
    if (text.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                        nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), len, nullptr, nullptr);
    return out;
}

std::filesystem::path KnownFolder(REFKNOWNFOLDERID folder_id, const wchar_t* fallback_env) {
    PWSTR path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(folder_id, 0, nullptr, &path)) && path != nullptr) {
        std::filesystem::path result(path);
        CoTaskMemFree(path);
        return result;
    }
    wchar_t buffer[MAX_PATH] = {};
    const DWORD len = GetEnvironmentVariableW(fallback_env, buffer, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(buffer);
    }
    return std::filesystem::current_path();
}

std::string Trim(std::string value) {
    auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    value.erase(value.begin(), std::find_if_not(value.begin(), value.end(), is_space));
    value.erase(std::find_if_not(value.rbegin(), value.rend(), is_space).base(), value.end());
    return value;
}

std::wstring Lowercase(std::wstring value) {
    std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
        return static_cast<wchar_t>(std::towlower(ch));
    });
    return value;
}

std::string Unquote(std::string value) {
    value = Trim(std::move(value));
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        value = value.substr(1, value.size() - 2);
    }
    std::string out;
    out.reserve(value.size());
    bool escaped = false;
    for (char ch : value) {
        if (escaped) {
            out.push_back(ch);
            escaped = false;
        } else if (ch == '\\') {
            escaped = true;
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

bool BoolValue(const std::string& value, bool fallback) {
    std::string lower = value;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (lower == "true" || lower == "yes" || lower == "1" || lower == "on") return true;
    if (lower == "false" || lower == "no" || lower == "0" || lower == "off") return false;
    return fallback;
}

int IntValue(const std::string& value, int fallback) {
    if (value.empty()) return fallback;
    try {
        std::size_t pos = 0;
        const int parsed = std::stoi(value, &pos);
        if (pos != value.size()) return fallback;
        return parsed;
    } catch (...) {
        return fallback;
    }
}

double DoubleValue(const std::string& value, double fallback) {
    if (value.empty()) return fallback;
    try {
        std::size_t pos = 0;
        const double parsed = std::stod(value, &pos);
        if (pos != value.size()) return fallback;
        return parsed;
    } catch (...) {
        return fallback;
    }
}

bool IsValidEncoderButtonAction(const std::string& value) {
    return value == "recording" || value == "key";
}

bool IsValidEncoderLedColor(const std::string& value) {
    return value == "red" || value == "green" || value == "blue" || value == "yellow" ||
           value == "purple" || value == "cyan" || value == "white" || value == "off";
}

std::string TomlEscape(std::string_view value) {
    std::string out;
    out.reserve(value.size());
    for (char ch : value) {
        switch (ch) {
            case '\\': out += "\\\\"; break;
            case '"':  out += "\\\""; break;
            case '\b': out += "\\b";  break;
            case '\t': out += "\\t";  break;
            case '\n': out += "\\n";  break;
            case '\f': out += "\\f";  break;
            case '\r': out += "\\r";  break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    // 其他控制字符用 \uXXXX 转义
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04X", static_cast<unsigned char>(ch));
                    out += buf;
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

std::optional<std::string> TomlString(const toml::table& table, std::string_view key) {
    return table[key].value<std::string>();
}

std::optional<std::string> TomlTrimmedString(const toml::table& table, std::string_view key) {
    if (auto value = TomlString(table, key)) return Trim(*value);
    return std::nullopt;
}

std::optional<bool> TomlBool(const toml::table& table, std::string_view key) {
    return table[key].value<bool>();
}

std::optional<int> TomlInt(const toml::table& table, std::string_view key) {
    return table[key].value<int>();
}

std::optional<double> TomlDouble(const toml::table& table, std::string_view key) {
    // TOML 里数值可能被写成整数（如 1）或浮点（1.0），两者都接受。
    if (auto value = table[key].value<double>()) return value;
    if (auto value = table[key].value<int>()) return static_cast<double>(*value);
    return std::nullopt;
}

std::vector<std::string> TomlStringArray(const toml::table& table, std::string_view key) {
    std::vector<std::string> values;
    const auto* array = table[key].as_array();
    if (!array) return values;
    for (const auto& node : *array) {
        if (auto value = node.value<std::string>()) {
            values.push_back(*value);
        }
    }
    return values;
}

template <typename Value>
std::map<std::string, Value> ParseDeviceValueMap(
    std::string_view text,
    std::function<Value(std::string_view)> parse_value) {
    std::map<std::string, Value> result;
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto comma = text.find(',', start);
        const auto part = comma == std::string_view::npos
            ? text.substr(start)
            : text.substr(start, comma - start);
        const auto colon = part.find(':');
        if (colon != std::string_view::npos) {
            auto device_id = BleProtocol::NormalizeDeviceId(part.substr(0, colon));
            auto value = Trim(std::string(part.substr(colon + 1)));
            std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (device_id.size() == 4 && !value.empty()) {
                result[device_id] = parse_value(value);
            }
        }
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return result;
}

template <typename Value>
std::string FormatDeviceValueMap(const std::map<std::string, Value>& values,
                                 const std::vector<std::string>& paired_device_ids,
                                 Value default_value,
                                 std::function<std::string(Value)> format_value) {
    std::ostringstream out;
    bool first = true;
    for (const auto& [device_id, value] : values) {
        if (value == default_value) continue;
        if (std::find(paired_device_ids.begin(), paired_device_ids.end(), device_id) ==
            paired_device_ids.end()) {
            continue;
        }
        if (!first) out << ",";
        first = false;
        out << device_id << ":" << format_value(value);
    }
    return out.str();
}

} // namespace

const std::vector<std::string>& AppConfig::SupportedResourceIds() {
    // Mirrors macOS AppConfig.supportedResourceIDs so both platforms expose the
    // same Volcengine model options.
    static const std::vector<std::string> ids = {
        "volc.seedasr.sauc.duration",
        "volc.seedasr.sauc.concurrent",
        "volc.bigasr.sauc.duration",
        "volc.bigasr.sauc.concurrent",
    };
    return ids;
}

std::filesystem::path AppConfig::PortableBaseDirectory() {
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    while (length == path.size()) {
        path.resize(path.size() * 2);
        length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    }
    path.resize(length);
    return std::filesystem::path(path).parent_path();
}

bool AppConfig::IsPortableMode() {
    std::error_code ec;
    return std::filesystem::exists(PortableBaseDirectory() / L"config.toml", ec);
}

std::filesystem::path AppConfig::ConfigDirectory() {
    if (IsPortableMode()) {
        return PortableBaseDirectory();
    }
    return KnownFolder(FOLDERID_RoamingAppData, L"APPDATA") / L"VoiceStick";
}

std::filesystem::path AppConfig::ConfigPath() {
    return ConfigDirectory() / L"config.toml";
}

bool AppConfig::SeedConfigFromTemplate(const std::filesystem::path& template_path,
                                       const std::filesystem::path& target_path) {
    std::error_code ec;
    // 目标已存在 → 不覆盖，保护用户已有配置（含升级场景）。
    if (std::filesystem::exists(target_path, ec)) return false;
    // 模板不存在（如未随安装分发）→ 静默跳过，回退 Defaults。
    if (!std::filesystem::exists(template_path, ec)) return false;
    if (target_path.has_parent_path()) {
        std::filesystem::create_directories(target_path.parent_path(), ec);
    }
    std::filesystem::copy_file(template_path, target_path, ec);
    return !ec;
}

std::filesystem::path AppConfig::DefaultDebugAudioDirectory() {
    if (IsPortableMode()) {
        return PortableBaseDirectory() / L"DebugAudio";
    }
    return KnownFolder(FOLDERID_LocalAppData, L"LOCALAPPDATA") / L"VoiceStick" / L"DebugAudio";
}

AppConfig AppConfig::Defaults() {
    AppConfig config;
    config.debug_audio_directory = DefaultDebugAudioDirectory();
    return config;
}

namespace {

PairedDeviceEntry ParsePairedDeviceEntry(std::string_view line) {
    PairedDeviceEntry entry;
    // Format: device_id,bluetooth_address_hex,address_kind,name[,hardware,firmware_version]
    std::size_t start = 0;
    auto next_field = [&]() -> std::string {
        if (start > line.size()) return {};
        auto comma = line.find(',', start);
        auto part = (comma == std::string_view::npos)
                        ? line.substr(start)
                        : line.substr(start, comma - start);
        start = (comma == std::string_view::npos) ? line.size() + 1 : comma + 1;
        return std::string(part);
    };
    entry.device_id = next_field();
    auto addr_str = next_field();
    if (!addr_str.empty()) {
        entry.bluetooth_address = std::strtoull(addr_str.c_str(), nullptr, 16);
    }
    auto kind_str = next_field();
    if (kind_str == "1") entry.address_kind = BluetoothAddressKind::kPublic;
    else if (kind_str == "2") entry.address_kind = BluetoothAddressKind::kRandom;
    entry.name = next_field();
    entry.hardware = next_field();
    entry.firmware_version = next_field();
    return entry;
}

std::string FormatPairedDeviceEntry(const PairedDeviceEntry& entry) {
    char addr_buf[17]{};
    snprintf(addr_buf, sizeof(addr_buf), "%012llX", static_cast<unsigned long long>(entry.bluetooth_address));
    return entry.device_id + "," + addr_buf + "," +
           std::to_string(static_cast<int>(entry.address_kind)) + "," + entry.name + "," +
           entry.hardware + "," + entry.firmware_version;
}

} // namespace

namespace {

void ApplyConfigValue(AppConfig& config, const std::string& key, const std::string& value) {
    if (key == "asr_provider") config.asr_provider = AsrProviderFromName(value);
    if (key == "voicestick_api_key") config.voicestick_api_key = value;
    if (key == "voicestick_cloud_url") config.voicestick_cloud_url = value;
    if (key == "volcengine_api_key" || key == "api_key") config.volcengine_api_key = value;
    if (key == "volcengine_boosting_table_id") config.volcengine_boosting_table_id = value;
    if (key == "volcengine_correct_table_id") config.volcengine_correct_table_id = value;
    if (key == "tencent_secret_id") config.tencent_secret_id = value;
    if (key == "tencent_secret_key") config.tencent_secret_key = value;
    if (key == "tencent_appid") config.tencent_appid = value;
    if (key == "tencent_engine_model_type") config.tencent_engine_model_type = NormalizeTencentAsrEngine(value);
    if (key == "tencent_hotword_id") config.tencent_hotword_id = value;
    if (key == "llm_base_url") config.llm_base_url = value;
    if (key == "llm_api_key") config.llm_api_key = value;
    if (key == "llm_model") config.llm_model = value;
    if (key == "llm_disable_thinking") config.llm_disable_thinking = BoolValue(value, config.llm_disable_thinking);
    if (key == "refine_enabled") config.refine_enabled = BoolValue(value, config.refine_enabled);
    if (key == "refine_prompt") config.refine_prompt = value;
    if (key == "hotword_process_enabled") config.hotword_process_enabled = BoolValue(value, config.hotword_process_enabled);
    if (key == "hotword_mining_enabled") config.hotword_mining_enabled = BoolValue(value, config.hotword_mining_enabled);
    if (key == "smart_hotword_enabled") config.smart_hotword_enabled = BoolValue(value, config.smart_hotword_enabled);
    if (key == "hotword_tray_enabled") config.hotword_tray_enabled = BoolValue(value, config.hotword_tray_enabled);
    if (key == "hotword_tray_size") config.hotword_tray_size = HotwordTraySizeClamp(IntValue(value, config.hotword_tray_size));
    if (key == "hotword_tray_min_score") config.hotword_tray_min_score = DoubleValue(value, config.hotword_tray_min_score);
    if (key == "hotword_process_prompt") config.hotword_process_prompt = value;
    if (key == "interaction_mode") config.interaction_mode = InteractionModeFromName(value);
    if (key == "ui_language") config.ui_language = UiLanguageFromName(value);
    if (key == "resource_id") config.resource_id = value;
    if (key == "asr_hotwords") config.asr_hotwords = ParseHotwordList(value);
    if (key == "punctuation_hotwords_enabled") {
        config.punctuation_hotwords_enabled = BoolValue(value, config.punctuation_hotwords_enabled);
    }
    if (key == "hotword_categories") config.hotword_categories = ParseHotwordCategories(value);
    if (key == "active_hotword_category") config.active_hotword_category = value;
    if (key == "paired_device_ids") config.paired_device_ids = ParseDeviceIdList(value);
    if (key == "device_theme_colors") {
        config.device_theme_colors = ParseDeviceValueMap<OverlayThemeColor>(value, OverlayThemeColorFromName);
    }
    if (key == "device_theme_sizes") {
        config.device_theme_sizes = ParseDeviceValueMap<OverlayThemeSize>(value, OverlayThemeSizeFromName);
    }
    if (key == "device_overlay_positions") {
        config.device_overlay_positions = ParseDeviceValueMap<OverlayPosition>(value, OverlayPositionFromName);
    }
    if (key == "output_target") config.default_output_profile.target = OutputTargetFromName(value);
    if (key == "text_transform") config.default_output_profile.transform = TextTransformFromName(value);
    if (key == "translation_target" && !value.empty()) config.default_output_profile.translation_target = value;
    if (key == "wechat_input_method_hotkey") config.wechat_input_method.hotkey = value;
    if (key == "wechat_input_method_hotkey_hold") config.wechat_input_method.hotkey_hold = value;
    if (key == "wechat_input_method_hotkey_click") config.wechat_input_method.hotkey_click = value;
    if (key == "wechat_input_method_virtual_mic") config.wechat_input_method.virtual_mic_playback_name = value;
    if (key == "wechat_input_method_virtual_mic_capture_name") config.wechat_input_method.virtual_mic_capture_name = value;
    if (key == "wechat_input_method_auto_switch") {
        config.wechat_input_method.auto_switch_default_recording_device = BoolValue(value, false);
    }
    if (key == "auto_enter") config.auto_enter = BoolValue(value, config.auto_enter);
    if (key == "midline_strip_period") config.midline_strip_period = BoolValue(value, config.midline_strip_period);
    if (key == "global_hotkey_enabled") config.global_hotkey_enabled = BoolValue(value, config.global_hotkey_enabled);
    if (key == "global_hotkey") config.global_hotkey = value;
    if (key == "show_imu_debug") config.show_imu_debug = BoolValue(value, config.show_imu_debug);
    if (key == "subtitle_font_size") config.subtitle_font_size = SubtitleFontSizeClamp(IntValue(value, config.subtitle_font_size));
    if (key == "imu_wake_sensitivity") config.default_interaction_settings.imu_wake_sensitivity = ImuWakeSensitivityFromName(value);
    if (key == "tap_to_arrow") config.default_interaction_settings.tap_to_arrow = BoolValue(value, config.default_interaction_settings.tap_to_arrow);
    if (key == "encoder_to_arrow") config.default_encoder_settings.to_arrow = BoolValue(value, config.default_encoder_settings.to_arrow);
    if (key == "encoder_rotation_invert") config.default_encoder_settings.rotation_invert = BoolValue(value, config.default_encoder_settings.rotation_invert);
    if (key == "encoder_rotate_cw_key" && ParseKeySpec(value).has_value()) config.default_encoder_settings.rotate_cw_key = value;
    if (key == "encoder_rotate_ccw_key" && ParseKeySpec(value).has_value()) config.default_encoder_settings.rotate_ccw_key = value;
    if (key == "encoder_rotate_fast_threshold") {
        const int parsed = IntValue(value, config.default_encoder_settings.rotate_fast_threshold);
        if (parsed > 0) config.default_encoder_settings.rotate_fast_threshold = parsed;
    }
    if (key == "encoder_rotate_cw_fast_key" && ParseKeySpec(value).has_value()) config.default_encoder_settings.rotate_cw_fast_key = value;
    if (key == "encoder_rotate_ccw_fast_key" && ParseKeySpec(value).has_value()) config.default_encoder_settings.rotate_ccw_fast_key = value;
    if (key == "encoder_rotate_decide_window_ms") {
        const int parsed = IntValue(value, config.default_encoder_settings.rotate_decide_window_ms);
        if (parsed >= 0) config.default_encoder_settings.rotate_decide_window_ms = parsed;
    }
    if (key == "encoder_led_color" && IsValidEncoderLedColor(value)) config.default_encoder_settings.led_color = value;
    if (key == "encoder_press_action" && IsValidEncoderButtonAction(value)) config.default_encoder_settings.press_action = value;
    if (key == "encoder_press_key" && (value.empty() || ParseKeySpec(value).has_value())) config.default_encoder_settings.press_key = value;
    if (key == "encoder_double_click_action" && IsValidEncoderButtonAction(value)) config.default_encoder_settings.double_click_action = value;
    if (key == "encoder_double_click_key" && ParseKeySpec(value).has_value()) config.default_encoder_settings.double_click_key = value;
    if (key == "tap_sensitivity") config.default_interaction_settings.tap_sensitivity = TapSensitivityClamp(IntValue(value, config.default_interaction_settings.tap_sensitivity));
    if (key == "air_mouse_sensitivity_x") config.default_interaction_settings.air_mouse_sensitivity_x = AirMouseSensitivityClamp(IntValue(value, config.default_interaction_settings.air_mouse_sensitivity_x));
    if (key == "air_mouse_sensitivity_y") config.default_interaction_settings.air_mouse_sensitivity_y = AirMouseSensitivityClamp(IntValue(value, config.default_interaction_settings.air_mouse_sensitivity_y));
    if (key == "air_mouse_tau") config.air_mouse_tau = AirMouseTauClamp(DoubleValue(value, config.air_mouse_tau));
    if (key == "air_mouse_invert_y") config.air_mouse_invert_y = BoolValue(value, config.air_mouse_invert_y);
    if (key == "air_mouse_curve_low_thresh") config.air_mouse_curve_low_thresh = DoubleValue(value, config.air_mouse_curve_low_thresh);
    if (key == "air_mouse_curve_high_thresh") config.air_mouse_curve_high_thresh = DoubleValue(value, config.air_mouse_curve_high_thresh);
    if (key == "air_mouse_curve_low_factor") config.air_mouse_curve_low_factor = DoubleValue(value, config.air_mouse_curve_low_factor);
    if (key == "air_mouse_curve_high_factor") config.air_mouse_curve_high_factor = DoubleValue(value, config.air_mouse_curve_high_factor);
    if (key == "air_mouse_neutral_deadzone") config.air_mouse_neutral_deadzone = AirMouseNeutralDeadzoneClamp(DoubleValue(value, config.air_mouse_neutral_deadzone));
    if (key == "air_mouse_control_mode") config.air_mouse_control_mode = AirMouseControlModeName(AirMouseControlModeFromName(value));
    if (key == "air_mouse_rate_gain") config.air_mouse_rate_gain = AirMouseRateGainClamp(DoubleValue(value, config.air_mouse_rate_gain));
    if (key == "air_mouse_rate_friction") config.air_mouse_rate_friction = AirMouseRateFrictionClamp(DoubleValue(value, config.air_mouse_rate_friction));
    if (key == "air_mouse_rate_max_speed") config.air_mouse_rate_max_speed = AirMouseRateMaxSpeedClamp(DoubleValue(value, config.air_mouse_rate_max_speed));
    if (key == "launch_at_login") config.launch_at_login = BoolValue(value, config.launch_at_login);
    if (key == "selection_hotword_enabled") config.selection_hotword_enabled = BoolValue(value, config.selection_hotword_enabled);
    if (key == "debug_audio_cache") config.debug_audio_cache = BoolValue(value, config.debug_audio_cache);
    if (key == "audio_noise_suppression") config.audio_noise_suppression = BoolValue(value, config.audio_noise_suppression);
    if (key == "developer_mode") config.developer_mode = BoolValue(value, config.developer_mode);
    if (key == "debug_audio_dir" && !value.empty()) config.debug_audio_directory = std::filesystem::path(Utf16FromUtf8(value));
    if (key == "paired_device") {
        auto entry = ParsePairedDeviceEntry(value);
        if (!entry.device_id.empty()) config.paired_devices.push_back(entry);
    }
}

AppConfig LoadLegacyConfig(std::istream& input) {
    AppConfig config = AppConfig::Defaults();

    std::string line;
    while (std::getline(input, line)) {
        line = Trim(line);
        if (line.empty() || line.starts_with("#")) continue;
        const auto equals = line.find('=');
        if (equals == std::string::npos) continue;
        const auto key = Trim(line.substr(0, equals));
        const auto value = Unquote(line.substr(equals + 1));
        ApplyConfigValue(config, key, value);
    }
    return config;
}

OutputProfile ParseOutputProfile(const toml::table& table, const OutputProfile& fallback, bool include_target) {
    OutputProfile profile = fallback;
    if (include_target) {
        if (auto value = TomlString(table, "target")) profile.target = OutputTargetFromName(*value);
    }
    if (auto value = TomlString(table, "transform")) profile.transform = TextTransformFromName(*value);
    if (auto value = TomlString(table, "translation_target"); value && !value->empty()) {
        profile.translation_target = Trim(*value);
        if (profile.translation_target.empty()) profile.translation_target = fallback.translation_target;
    }
    return profile;
}

// 解析 [device.<id>.encoder] 覆盖表：以全局默认填平所有字段，出现的键逐项覆盖；
// 非法值（非法 key_spec/action/led_color、非正阈值）保留 fallback，与顶层解析语义一致。
EncoderSettings ParseEncoderSettings(const toml::table& table, const EncoderSettings& fallback) {
    EncoderSettings settings = fallback;
    if (auto value = TomlBool(table, "to_arrow")) settings.to_arrow = *value;
    if (auto value = TomlBool(table, "rotation_invert")) settings.rotation_invert = *value;
    if (auto value = TomlString(table, "rotate_cw_key"); value && ParseKeySpec(*value).has_value()) settings.rotate_cw_key = *value;
    if (auto value = TomlString(table, "rotate_ccw_key"); value && ParseKeySpec(*value).has_value()) settings.rotate_ccw_key = *value;
    if (auto value = TomlInt(table, "rotate_fast_threshold"); value && *value > 0) settings.rotate_fast_threshold = static_cast<int>(*value);
    if (auto value = TomlString(table, "rotate_cw_fast_key"); value && ParseKeySpec(*value).has_value()) settings.rotate_cw_fast_key = *value;
    if (auto value = TomlString(table, "rotate_ccw_fast_key"); value && ParseKeySpec(*value).has_value()) settings.rotate_ccw_fast_key = *value;
    if (auto value = TomlInt(table, "rotate_decide_window_ms"); value && *value >= 0) settings.rotate_decide_window_ms = static_cast<int>(*value);
    if (auto value = TomlString(table, "led_color"); value && IsValidEncoderLedColor(*value)) settings.led_color = *value;
    if (auto value = TomlString(table, "press_action"); value && IsValidEncoderButtonAction(*value)) settings.press_action = *value;
    if (auto value = TomlString(table, "press_key"); value && (value->empty() || ParseKeySpec(*value).has_value())) settings.press_key = *value;
    if (auto value = TomlString(table, "double_click_action"); value && IsValidEncoderButtonAction(*value)) settings.double_click_action = *value;
    if (auto value = TomlString(table, "double_click_key"); value && ParseKeySpec(*value).has_value()) settings.double_click_key = *value;
    return settings;
}

// 解析 [device.<id>.interaction] 覆盖表：以全局默认填平所有字段，出现的键逐项覆盖；
// 非法值（越界灵敏度）保留 fallback，与顶层解析语义一致。
InteractionSettings ParseInteractionSettings(const toml::table& table, const InteractionSettings& fallback) {
    InteractionSettings settings = fallback;
    if (auto value = TomlString(table, "imu_wake_sensitivity")) settings.imu_wake_sensitivity = ImuWakeSensitivityFromName(*value);
    if (auto value = TomlBool(table, "tap_to_arrow")) settings.tap_to_arrow = *value;
    if (auto value = TomlInt(table, "tap_sensitivity")) settings.tap_sensitivity = TapSensitivityClamp(*value);
    if (auto value = TomlInt(table, "air_mouse_sensitivity_x")) settings.air_mouse_sensitivity_x = AirMouseSensitivityClamp(*value);
    if (auto value = TomlInt(table, "air_mouse_sensitivity_y")) settings.air_mouse_sensitivity_y = AirMouseSensitivityClamp(*value);
    return settings;
}

// 解析 [xiaomi.keys] / [device.<id>.xiaomi.keys] 按键映射子表：只接受
// IsXiaomiMappableButton 的键名；值必须为空串（显式取消该键映射）或合法 key_spec，
// 非法键名/非法值忽略并警告。从 fallback 拷贝后逐项覆盖（空串条目保留，
// 以区别"未覆盖"）。
std::map<std::string, std::string> ParseXiaomiKeyMap(
    const toml::table& keys, std::map<std::string, std::string> fallback) {
    for (const auto& [key, node] : keys) {
        const std::string button_id(key.str());
        if (!IsXiaomiMappableButton(button_id)) {
            LogApp("xiaomi keys: 忽略未知按键 id=" + button_id);
            continue;
        }
        const auto value = node.value<std::string>();
        if (!value) {
            LogApp("xiaomi keys: 忽略非字符串值 id=" + button_id);
            continue;
        }
        if (!value->empty() && !ParseKeySpec(*value).has_value()) {
            LogApp("xiaomi keys: 忽略非法 key_spec id=" + button_id + " value=" + *value);
            continue;
        }
        fallback[button_id] = *value;
    }
    return fallback;
}

// 解析 [device.<id>.xiaomi] 覆盖表：以全局默认填平所有字段，出现的键逐项覆盖；
// 非法值（非正双击窗）保留 fallback。gain_db 的 ±24 限幅在消费侧（后处理）完成。
XiaomiSettings ParseXiaomiSettings(const toml::table& table, const XiaomiSettings& fallback) {
    XiaomiSettings settings = fallback;
    if (auto value = TomlDouble(table, "gain_db")) settings.gain_db = *value;
    if (auto value = TomlInt(table, "double_click_ms"); value && *value > 0) settings.double_click_ms = static_cast<int>(*value);
    if (auto value = TomlBool(table, "hid_tap_enabled")) settings.hid_tap_enabled = *value;
    if (auto value = TomlBool(table, "hpf")) settings.hpf = *value;
    if (auto value = TomlBool(table, "agc")) settings.agc = *value;
    if (const auto* keys = table["keys"].as_table()) {
        settings.key_map = ParseXiaomiKeyMap(*keys, settings.key_map);
    }
    return settings;
}

// 从配置文件原文里取 config_version（没有/非法 = 0，即 config_version 引入前的旧文件）。
// 逐行扫而不依赖 TOML 解析：legacy 逐行回退路径看不到未知键，同样要用它判断旧默认值迁移。
// 句柄是函数内局部变量，返回前即关闭——随后的迁移回写要原子替换该文件，不能有占用句柄（B9）。
int ConfigVersionInFile(const std::filesystem::path& path) {
    std::ifstream input(path);
    std::string line;
    bool first_line = true;
    while (std::getline(input, line)) {
        if (first_line) {
            first_line = false;
            // 记事本存出的 UTF-8 可能带 BOM（toml++ 解析时会跳过它，这里得跟上），而 app 写出的
            // 文件里 config_version 恒在首行：不剥掉就会把用户明确写的 16k_zh 误判成旧默认值。
            constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";
            if (line.starts_with(kUtf8Bom)) line.erase(0, kUtf8Bom.size());
        }
        const std::string trimmed = Trim(line);
        if (!trimmed.starts_with("config_version")) continue;
        const auto eq = trimmed.find('=');
        if (eq == std::string::npos) return 0;
        // 去掉行内注释（config_version = 1  # …），IntValue 要求整串是整数。
        std::string value = trimmed.substr(eq + 1);
        const auto comment = value.find('#');
        if (comment != std::string::npos) value.resize(comment);
        return IntValue(Trim(value), 0);
    }
    return 0;
}

// 修复早期设置/引导对话框在 ASR 提供商切换时的字段映射 bug：Tencent SecretId
// 被误写入 volcengine_api_key。触发回迁的条件：
// - 当前提供商为 Tencent
// - volcengine_api_key 看起来像 Tencent SecretId（以 AKID 开头）
// - tencent_secret_id 为空或不以 AKID 开头
// 满足时把 volcengine_api_key 移回 tencent_secret_id，避免 4002 密钥不存在。
bool MaybeRecoverTencentSecretId(AppConfig& config) {
    if (config.asr_provider != AsrProvider::kTencent) return false;
    if (config.volcengine_api_key.empty()) return false;
    if (!config.volcengine_api_key.starts_with("AKID")) return false;
    if (!config.tencent_secret_id.empty() &&
        config.tencent_secret_id.starts_with("AKID")) {
        return false;
    }
    config.tencent_secret_id = config.volcengine_api_key;
    config.volcengine_api_key.clear();
    return true;
}

} // namespace

AppConfig AppConfig::Load() {
    // 非便携模式下，首次启动从 exe 同级模板种子一份配置到 %APPDATA%，方便 MSI 分发预设配置。
    // 已有配置不覆盖；便携模式直接读 exe 目录，无需种子。
    if (!IsPortableMode()) {
        SeedConfigFromTemplate(PortableBaseDirectory() / L"config.template.toml", ConfigPath());
    }
    AppConfig config = Load(ConfigPath());
    config.portable_mode = IsPortableMode();
    return config;
}

AppConfig AppConfig::Load(const std::filesystem::path& path) {
    AppConfig config = Defaults();
    // 旧配置迁移要用的版本号：从原文取（两条解析路径共用，见 ConfigVersionInFile），
    // 在打开下面的读句柄之前取好。
    const int file_config_version = ConfigVersionInFile(path);
    std::ifstream input(path);
    if (!input) {
        // 首启无配置文件：也要预置热词分区并初始化活跃分类。
        NormalizeHotwordCategories(config);
        return config;
    }

    try {
        auto table = toml::parse(input, path.native());
        // 立即关闭读句柄：下方迁移回写会 Save 到同一路径，原子替换（MoveFileEx）
        // 要求目标无占用句柄，自持读句柄会 ERROR_ACCESS_DENIED（B9，CI 实锤）。
        input.close();
        bool needs_wechat_trigger_migration_save = false;

        if (auto value = TomlString(table, "asr_provider")) config.asr_provider = AsrProviderFromName(*value);
        if (auto value = TomlTrimmedString(table, "voicestick_api_key")) config.voicestick_api_key = *value;
        if (auto value = TomlString(table, "voicestick_cloud_url")) config.voicestick_cloud_url = *value;
        if (auto value = TomlTrimmedString(table, "volcengine_api_key")) config.volcengine_api_key = *value;
        if (auto value = TomlTrimmedString(table, "api_key")) config.volcengine_api_key = *value;
        if (auto value = TomlTrimmedString(table, "volcengine_boosting_table_id")) config.volcengine_boosting_table_id = *value;
        if (auto value = TomlTrimmedString(table, "volcengine_correct_table_id")) config.volcengine_correct_table_id = *value;
        if (auto value = TomlTrimmedString(table, "tencent_secret_id")) config.tencent_secret_id = *value;
        if (auto value = TomlTrimmedString(table, "tencent_secret_key")) config.tencent_secret_key = *value;
        if (auto value = TomlTrimmedString(table, "tencent_appid")) config.tencent_appid = *value;
        if (auto value = TomlString(table, "tencent_engine_model_type")) {
            config.tencent_engine_model_type = NormalizeTencentAsrEngine(*value);
        }
        // 旧配置迁移：config_version 引入前落盘的 16k_zh 是旧默认值而非用户选择，换用新默认值
        // 并回写（见 IsLegacyTencentAsrDefault）。
        const bool needs_engine_default_migration_save = IsLegacyTencentAsrDefault(
            config.tencent_engine_model_type, file_config_version);
        if (needs_engine_default_migration_save) {
            config.tencent_engine_model_type = std::string(kTencentHyAsrEngine);
        }
        if (auto value = TomlTrimmedString(table, "tencent_hotword_id")) config.tencent_hotword_id = *value;
        if (auto value = TomlTrimmedString(table, "llm_base_url")) config.llm_base_url = *value;
        if (auto value = TomlTrimmedString(table, "llm_api_key")) config.llm_api_key = *value;
        if (auto value = TomlString(table, "llm_model")) config.llm_model = *value;
        if (auto value = TomlBool(table, "llm_disable_thinking")) config.llm_disable_thinking = *value;
        if (auto value = TomlBool(table, "refine_enabled")) config.refine_enabled = *value;
        if (auto value = TomlString(table, "refine_prompt")) config.refine_prompt = *value;
        if (auto value = TomlBool(table, "hotword_process_enabled")) config.hotword_process_enabled = *value;
        if (auto value = TomlBool(table, "hotword_mining_enabled")) config.hotword_mining_enabled = *value;
        if (auto value = TomlBool(table, "smart_hotword_enabled")) config.smart_hotword_enabled = *value;
        if (auto value = TomlBool(table, "hotword_tray_enabled")) config.hotword_tray_enabled = *value;
        if (auto value = TomlInt(table, "hotword_tray_size")) {
            config.hotword_tray_size = HotwordTraySizeClamp(static_cast<int>(*value));
        }
        if (auto value = TomlDouble(table, "hotword_tray_min_score")) {
            config.hotword_tray_min_score = *value;
        }
        if (auto value = TomlString(table, "hotword_process_prompt")) config.hotword_process_prompt = *value;
        if (auto value = TomlString(table, "interaction_mode")) config.interaction_mode = InteractionModeFromName(*value);
        if (auto value = TomlString(table, "ui_language")) config.ui_language = UiLanguageFromName(*value);
        if (auto value = TomlString(table, "resource_id")) config.resource_id = *value;
        if (auto value = TomlString(table, "asr_hotwords")) config.asr_hotwords = ParseHotwordList(*value);
        if (auto value = TomlBool(table, "punctuation_hotwords_enabled")) {
            config.punctuation_hotwords_enabled = *value;
        }
        if (auto value = TomlString(table, "hotword_categories")) {
            config.hotword_categories = ParseHotwordCategories(*value);
        }
        if (auto value = TomlString(table, "active_hotword_category")) {
            config.active_hotword_category = *value;
        }
        if (auto value = TomlString(table, "paired_device_ids")) config.paired_device_ids = ParseDeviceIdList(*value);
        if (auto value = TomlString(table, "device_theme_colors")) {
            config.device_theme_colors = ParseDeviceValueMap<OverlayThemeColor>(*value, OverlayThemeColorFromName);
        }
        if (auto value = TomlString(table, "device_theme_sizes")) {
            config.device_theme_sizes = ParseDeviceValueMap<OverlayThemeSize>(*value, OverlayThemeSizeFromName);
        }
        if (auto value = TomlString(table, "device_overlay_positions")) {
            config.device_overlay_positions = ParseDeviceValueMap<OverlayPosition>(*value, OverlayPositionFromName);
        }
        if (auto value = TomlString(table, "output_target")) {
            config.default_output_profile.target = OutputTargetFromName(*value);
        }
        if (auto value = TomlString(table, "text_transform")) {
            config.default_output_profile.transform = TextTransformFromName(*value);
        }
        if (auto value = TomlString(table, "translation_target"); value && !value->empty()) {
            config.default_output_profile.translation_target = Trim(*value);
        }
        if (const auto* output = table["output"].as_table()) {
            config.default_output_profile = ParseOutputProfile(
                *output, config.default_output_profile, true);
            if (auto value = TomlBool(*output, "midline_strip_period")) {
                config.midline_strip_period = *value;
            }
        }
        if (const auto* wechat = table["wechat_input_method"].as_table()) {
            // legacy hotkey 字段：旧配置只有它，回退到 hotkey_hold/hotkey_click，不丢用户自定义。
            const std::optional<std::string> legacy_hotkey = TomlString(*wechat, "hotkey");
            if (legacy_hotkey) {
                config.wechat_input_method.hotkey = *legacy_hotkey;
            }
            if (auto value = TomlString(*wechat, "hotkey_hold")) {
                config.wechat_input_method.hotkey_hold = *value;
            } else if (legacy_hotkey) {
                config.wechat_input_method.hotkey_hold = *legacy_hotkey;
            }
            if (auto value = TomlString(*wechat, "hotkey_click")) {
                config.wechat_input_method.hotkey_click = *value;
            } else if (legacy_hotkey) {
                config.wechat_input_method.hotkey_click = *legacy_hotkey;
            }
            if (auto value = TomlString(*wechat, "virtual_mic_playback_name")) {
                config.wechat_input_method.virtual_mic_playback_name = *value;
            }
            if (auto value = TomlString(*wechat, "virtual_mic_capture_name")) {
                config.wechat_input_method.virtual_mic_capture_name = *value;
            }
            if (auto value = TomlBool(*wechat, "auto_switch_default_recording_device")) {
                config.wechat_input_method.auto_switch_default_recording_device = *value;
            }
            if (auto value = TomlString(*wechat, "trigger_mode")) {
                config.wechat_input_method.trigger_mode = InteractionModeFromName(*value);
            } else {
                // 旧配置迁移：trigger_mode 字段缺失，从顶层 interaction_mode 继承（保留用户
                // 之前为 wechat 选的点按式），并把顶层 interaction_mode 重置为 kHoldToTalk
                //（focused_app/字幕不再继承 wechat 的点按式，修复切输出目标后长按失效）。
                config.wechat_input_method.trigger_mode = config.interaction_mode;
                config.interaction_mode = InteractionMode::kHoldToTalk;
                needs_wechat_trigger_migration_save = true;
            }
            if (auto value = TomlString(*wechat, "session_model")) {
                config.wechat_input_method.session_model = InteractionModeFromName(*value);
            }
            // 未配置保持 nullopt：运行时经 EffectiveSessionModel() 按 trigger_mode
            // 推导（click_to_talk→click 保持 Typeless 现状；方案 A 用户显式配
            // session_model = "hold_to_talk" 覆盖）。
        }
        // [local_asr]：本机麦克风模式（local-mic 会话 + SenseVoice 本地识别）。
        if (const auto* local_asr = table["local_asr"].as_table()) {
            if (auto value = TomlBool(*local_asr, "enabled")) {
                config.local_asr.enabled = *value;
            }
            if (auto value = TomlString(*local_asr, "models_dir")) {
                config.local_asr.models_dir = *value;
            }
            if (auto value = TomlString(*local_asr, "model")) {
                config.local_asr.model = Trim(*value);
            }
            if (auto value = TomlString(*local_asr, "push_to_talk_key")) {
                config.local_asr.push_to_talk_key = Trim(*value);
            }
            if (auto value = TomlBool(*local_asr, "refine_enabled")) {
                config.local_asr.refine_enabled = *value;
            }
            if (auto value = TomlString(*local_asr, "refine_model")) {
                config.local_asr.refine_model = Trim(*value);
            }
            if (auto value = TomlInt(*local_asr, "refine_num_threads")) {
                if (*value >= 1 && *value <= 32) {
                    config.local_asr.refine_num_threads = *value;
                }
            }
            if (auto value = TomlString(*local_asr, "refine_prompt")) {
                config.local_asr.refine_prompt = *value;  // 多行不 Trim
            }
            if (auto value = TomlBool(*local_asr, "refine_cross_turn")) {
                config.local_asr.refine_cross_turn = *value;
            }
            if (auto value = TomlInt(*local_asr, "partial_interval_ms")) {
                if (*value >= 50 && *value <= 2000) {
                    config.local_asr.partial_interval_ms = *value;
                }
            }
        }
        // [license]：离线授权（串码激活 + 试用锚点 + 防回拨 last_seen）。
        // 串码是密文签名，落盘无妨；不敏感之外的内容不落盘。
        if (const auto* license = table["license"].as_table()) {
            if (auto value = TomlString(*license, "serial")) {
                config.license.serial = Trim(*value);
            }
            if (auto value = TomlInt(*license, "trial_anchor_days")) {
                if (*value >= 0) {
                    config.license.trial_anchor_days = static_cast<std::uint32_t>(*value);
                }
            }
            if (auto value = TomlInt(*license, "last_seen_days")) {
                if (*value >= 0) {
                    config.license.last_seen_days = static_cast<std::uint32_t>(*value);
                }
            }
        }
        // [voice_edit]：语音编辑指令（Doc/Plan/voice-edit-commands.md）。默认开启；
        // 数值越界钳位到合法区间（与设置 UI/文档一致），verify_mode 未知值回落 auto。
        if (const auto* voice_edit = table["voice_edit"].as_table()) {
            if (auto value = TomlBool(*voice_edit, "enabled")) {
                config.voice_edit.enabled = *value;
            }
            if (auto value = TomlInt(*voice_edit, "default_chars")) {
                config.voice_edit.default_chars =
                    std::clamp(*value, kVoiceEditDefaultCharsMin, kVoiceEditDefaultCharsMax);
            }
            if (auto value = TomlInt(*voice_edit, "max_chars")) {
                config.voice_edit.max_chars =
                    std::clamp(*value, kVoiceEditMaxCharsMin, kVoiceEditMaxCharsMax);
            }
            if (auto value = TomlInt(*voice_edit, "scope_seconds")) {
                config.voice_edit.scope_seconds =
                    std::clamp(*value, kVoiceEditScopeSecondsMin, kVoiceEditScopeSecondsMax);
            }
            if (auto value = TomlString(*voice_edit, "verify_mode")) {
                config.voice_edit.verify_mode =
                    VoiceEditVerifyModeFromName(Trim(*value), config.voice_edit.verify_mode);
            }
            if (auto value = TomlInt(*voice_edit, "unverified_seconds")) {
                config.voice_edit.unverified_seconds = std::clamp(
                    *value, kVoiceEditUnverifiedSecondsMin, kVoiceEditUnverifiedSecondsMax);
                // 2026-12-10 策略迁移：历史默认 8 秒盲删窗随「删除不要时限/读不到
                // 字段一律拒绝」关闭。旧配置文件里显式写着 8（Save 会全量落盘，
                // 分不清「用户主动设的 8」与「旧默认」）统一按未配置处理迁到 0；
                // 想恢复盲删请改用 1..7 或 9..30。
                if (config.voice_edit.unverified_seconds == 8) {
                    config.voice_edit.unverified_seconds = 0;
                }
            }
            if (auto value = TomlBool(*voice_edit, "field_scope")) {
                config.voice_edit.field_scope = *value;
            }
            if (auto value = TomlString(*voice_edit, "domain_mode")) {
                config.voice_edit.domain_mode = VoiceEditDomainModeFromName(
                    Trim(*value), config.voice_edit.domain_mode);
            }
        }
        // whole_field 依赖整框域（批次 2）：强制启用 field_scope，避免「整框配置
        // 却走旧批次 1 路径」的冲突。
        if (config.voice_edit.domain_mode == VoiceEditDomainMode::kWholeField) {
            config.voice_edit.field_scope = true;
        }
        // 顶层 [hotword_corrections]：热词纠错映射（错误文本 -> 正确文本）。
        if (const auto* corrections = table["hotword_corrections"].as_table()) {
            for (const auto& [key, node] : *corrections) {
                const auto value = node.value<std::string>();
                if (!value) {
                    LogApp("hotword_corrections: 忽略非字符串值 key=" +
                           std::string(key.str()));
                    continue;
                }
                if (key.str().empty() || value->empty()) continue;
                config.hotword_corrections[std::string(key.str())] = *value;
            }
        }
        // 顶层 [hotword_domain_map]：内置领域 -> 用户分类映射（上下文自动切换目标解析）。
        if (const auto* domain_map = table["hotword_domain_map"].as_table()) {
            for (const auto& [key, node] : *domain_map) {
                const auto value = node.value<std::string>();
                if (!value) {
                    LogApp("hotword_domain_map: 忽略非字符串值 key=" +
                           std::string(key.str()));
                    continue;
                }
                if (key.str().empty() || value->empty()) continue;
                config.hotword_domain_map[std::string(key.str())] = *value;
            }
        }
        // 顶层 [xiaomi.keys]：全局按键映射默认。必须先于 [device] 循环解析，
        // 设备表填平（ParseXiaomiSettings 的 fallback 拷贝）才能带上全局默认。
        if (const auto* xiaomi = table["xiaomi"].as_table()) {
            if (const auto* keys = (*xiaomi)["keys"].as_table()) {
                config.default_xiaomi_settings.key_map =
                    ParseXiaomiKeyMap(*keys, config.default_xiaomi_settings.key_map);
            }
        }
        if (const auto* devices = table["device"].as_table()) {
            for (const auto& [key, node] : *devices) {
                const auto device_id = BleProtocol::NormalizeDeviceId(std::string_view(key.str()));
                if (device_id.size() != 4) continue;
                const auto* device_table = node.as_table();
                if (!device_table) continue;
                if (const auto* output = (*device_table)["output"].as_table()) {
                    // 设备级输出覆盖：transform/translation_target 以全局默认填平；
                    // target 键（麦克风模式设备级覆盖）存在则保留，缺失跟随全局默认。
                    config.device_output_profiles[device_id] = ParseOutputProfile(
                        *output, config.default_output_profile, true);
                }
                if (const auto* encoder = (*device_table)["encoder"].as_table()) {
                    config.device_encoder_settings[device_id] = ParseEncoderSettings(
                        *encoder, config.default_encoder_settings);
                }
                if (const auto* interaction = (*device_table)["interaction"].as_table()) {
                    config.device_interaction_settings[device_id] = ParseInteractionSettings(
                        *interaction, config.default_interaction_settings);
                }
                if (const auto* xiaomi = (*device_table)["xiaomi"].as_table()) {
                    config.device_xiaomi_settings[device_id] = ParseXiaomiSettings(
                        *xiaomi, config.default_xiaomi_settings);
                }
            }
        }
        if (auto value = TomlBool(table, "auto_enter")) config.auto_enter = *value;
        if (auto value = TomlBool(table, "global_hotkey_enabled")) config.global_hotkey_enabled = *value;
        if (auto value = TomlString(table, "global_hotkey")) config.global_hotkey = *value;
        if (auto value = TomlBool(table, "show_imu_debug")) config.show_imu_debug = *value;
        if (auto value = TomlInt(table, "subtitle_font_size")) {
            config.subtitle_font_size = SubtitleFontSizeClamp(static_cast<int>(*value));
        }
        if (auto value = TomlBool(table, "xiaomi_suppress_f5")) config.xiaomi_suppress_f5 = *value;
        if (auto value = TomlInt(table, "xiaomi_gateway_repeat_interval_ms")) config.xiaomi_gateway_repeat_interval_ms = *value;
        if (auto value = TomlString(table, "imu_wake_sensitivity")) config.default_interaction_settings.imu_wake_sensitivity = ImuWakeSensitivityFromName(*value);
        if (auto value = TomlBool(table, "tap_to_arrow")) config.default_interaction_settings.tap_to_arrow = *value;
        if (auto value = TomlBool(table, "encoder_to_arrow")) config.default_encoder_settings.to_arrow = *value;
        if (auto value = TomlBool(table, "encoder_rotation_invert")) config.default_encoder_settings.rotation_invert = *value;
        if (auto value = TomlString(table, "encoder_rotate_cw_key"); value && ParseKeySpec(*value).has_value()) config.default_encoder_settings.rotate_cw_key = *value;
        if (auto value = TomlString(table, "encoder_rotate_ccw_key"); value && ParseKeySpec(*value).has_value()) config.default_encoder_settings.rotate_ccw_key = *value;
        if (auto value = TomlInt(table, "encoder_rotate_fast_threshold"); value && *value > 0) config.default_encoder_settings.rotate_fast_threshold = static_cast<int>(*value);
        if (auto value = TomlString(table, "encoder_rotate_cw_fast_key"); value && ParseKeySpec(*value).has_value()) config.default_encoder_settings.rotate_cw_fast_key = *value;
        if (auto value = TomlString(table, "encoder_rotate_ccw_fast_key"); value && ParseKeySpec(*value).has_value()) config.default_encoder_settings.rotate_ccw_fast_key = *value;
        if (auto value = TomlInt(table, "encoder_rotate_decide_window_ms"); value && *value >= 0) config.default_encoder_settings.rotate_decide_window_ms = static_cast<int>(*value);
        if (auto value = TomlString(table, "encoder_led_color"); value && IsValidEncoderLedColor(*value)) config.default_encoder_settings.led_color = *value;
        if (auto value = TomlString(table, "encoder_press_action"); value && IsValidEncoderButtonAction(*value)) config.default_encoder_settings.press_action = *value;
        if (auto value = TomlString(table, "encoder_press_key"); value && (value->empty() || ParseKeySpec(*value).has_value())) config.default_encoder_settings.press_key = *value;
        if (auto value = TomlString(table, "encoder_double_click_action"); value && IsValidEncoderButtonAction(*value)) config.default_encoder_settings.double_click_action = *value;
        if (auto value = TomlString(table, "encoder_double_click_key"); value && ParseKeySpec(*value).has_value()) config.default_encoder_settings.double_click_key = *value;
        if (auto value = TomlInt(table, "tap_sensitivity")) config.default_interaction_settings.tap_sensitivity = TapSensitivityClamp(*value);
        if (auto value = TomlInt(table, "air_mouse_sensitivity_x")) config.default_interaction_settings.air_mouse_sensitivity_x = AirMouseSensitivityClamp(*value);
        if (auto value = TomlInt(table, "air_mouse_sensitivity_y")) config.default_interaction_settings.air_mouse_sensitivity_y = AirMouseSensitivityClamp(*value);
        if (auto value = TomlDouble(table, "air_mouse_tau")) config.air_mouse_tau = AirMouseTauClamp(*value);
        if (auto value = TomlBool(table, "air_mouse_invert_y")) config.air_mouse_invert_y = *value;
        if (auto value = TomlDouble(table, "air_mouse_curve_low_thresh")) config.air_mouse_curve_low_thresh = *value;
        if (auto value = TomlDouble(table, "air_mouse_curve_high_thresh")) config.air_mouse_curve_high_thresh = *value;
        if (auto value = TomlDouble(table, "air_mouse_curve_low_factor")) config.air_mouse_curve_low_factor = *value;
        if (auto value = TomlDouble(table, "air_mouse_curve_high_factor")) config.air_mouse_curve_high_factor = *value;
        if (auto value = TomlDouble(table, "air_mouse_neutral_deadzone")) config.air_mouse_neutral_deadzone = AirMouseNeutralDeadzoneClamp(*value);
        if (auto value = TomlString(table, "air_mouse_control_mode")) config.air_mouse_control_mode = AirMouseControlModeName(AirMouseControlModeFromName(*value));
        if (auto value = TomlDouble(table, "air_mouse_rate_gain")) config.air_mouse_rate_gain = AirMouseRateGainClamp(*value);
        if (auto value = TomlDouble(table, "air_mouse_rate_friction")) config.air_mouse_rate_friction = AirMouseRateFrictionClamp(*value);
        if (auto value = TomlDouble(table, "air_mouse_rate_max_speed")) config.air_mouse_rate_max_speed = AirMouseRateMaxSpeedClamp(*value);
        if (auto value = TomlBool(table, "launch_at_login")) config.launch_at_login = *value;
        if (auto value = TomlBool(table, "selection_hotword_enabled")) config.selection_hotword_enabled = *value;
        if (auto value = TomlBool(table, "debug_audio_cache")) config.debug_audio_cache = *value;
        if (auto value = TomlBool(table, "audio_noise_suppression")) config.audio_noise_suppression = *value;
        if (auto value = TomlBool(table, "developer_mode")) config.developer_mode = *value;
        if (auto value = TomlString(table, "debug_audio_dir"); value && !value->empty()) {
            config.debug_audio_directory = std::filesystem::path(Utf16FromUtf8(*value));
        }
        for (const auto& value : TomlStringArray(table, "paired_device")) {
            auto entry = ParsePairedDeviceEntry(value);
            if (!entry.device_id.empty()) config.paired_devices.push_back(entry);
        }
        // 热词分区对齐：预置/迁移/活跃分类回退/投影同步（先于迁移保存，
        // 使旧 asr_hotwords 迁入默认分类的结果随迁移 Save 一并落盘）。
        NormalizeHotwordCategories(config);
        if (MaybeRecoverTencentSecretId(config) || needs_wechat_trigger_migration_save ||
            needs_engine_default_migration_save) {
            config.Save(path);
        }
        return config;
    } catch (const toml::parse_error&) {
        input.clear();
        input.seekg(0);
        AppConfig legacy_config = LoadLegacyConfig(input);
        // legacy 扁平格式无 trigger_mode 字段：从顶层 interaction_mode 继承并重置为 hold。
        legacy_config.wechat_input_method.trigger_mode = legacy_config.interaction_mode;
        legacy_config.interaction_mode = InteractionMode::kHoldToTalk;
        // 旧配置迁移在 legacy 路径只在内存里生效、不为此回写：逐行解析读不全嵌套表，
        // 拿它回写会丢配置（macOS 侧同策略）。
        if (IsLegacyTencentAsrDefault(legacy_config.tencent_engine_model_type, file_config_version)) {
            legacy_config.tencent_engine_model_type = std::string(kTencentHyAsrEngine);
        }
        NormalizeHotwordCategories(legacy_config);
        if (MaybeRecoverTencentSecretId(legacy_config)) {
            legacy_config.Save(path);
        }
        return legacy_config;
    }
    return config;
}

void AppConfig::Save() const {
    Save(ConfigPath());
}

void AppConfig::SavePreservingDiskCredentials() const {
    SavePreservingDiskCredentials(ConfigPath());
}

void AppConfig::SavePreservingDiskCredentials(const std::filesystem::path& path) const {
    // 磁盘不存在则无凭据可保留，直接落盘。
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        Save(path);
        return;
    }
    // 重读磁盘最新凭据，拷贝到副本，再全量写回。副本凭据=磁盘值，非凭据=this 内存值。
    // 修复路径 A：程序运行时不重读 config.toml，运行时 Save 若用内存过期凭据会覆盖用户手改的 key。
    AppConfig disk = Load(path);
    AppConfig merged = *this;
    // [license] 磁盘即权威（B9）：本对象是运行期副本，license 可能早于激活/锚点写入。
    merged.license = disk.license;
    merged.voicestick_api_key = disk.voicestick_api_key;
    merged.voicestick_cloud_url = disk.voicestick_cloud_url;
    merged.volcengine_api_key = disk.volcengine_api_key;
    merged.volcengine_boosting_table_id = disk.volcengine_boosting_table_id;
    merged.volcengine_correct_table_id = disk.volcengine_correct_table_id;
    merged.tencent_secret_id = disk.tencent_secret_id;
    merged.tencent_secret_key = disk.tencent_secret_key;
    merged.tencent_appid = disk.tencent_appid;
    merged.tencent_engine_model_type = disk.tencent_engine_model_type;
    merged.tencent_hotword_id = disk.tencent_hotword_id;
    merged.llm_base_url = disk.llm_base_url;
    merged.llm_api_key = disk.llm_api_key;
    merged.llm_model = disk.llm_model;
    merged.llm_disable_thinking = disk.llm_disable_thinking;
    merged.refine_prompt = disk.refine_prompt;
    merged.hotword_process_prompt = disk.hotword_process_prompt;
    merged.Save(path);
}

void AppConfig::SaveSettingsDialog() const {
    SaveSettingsDialog(ConfigPath());
}

// 设置/Onboarding 对话框专用保存：本对象内存中非空的凭据优先（用户刚输入），
// 磁盘值仅兜底内存中的空字段。区别于 SavePreservingDiskCredentials（无条件用磁盘
// 值覆盖全部凭据，会丢掉用户新输入的 key），也区别于普通 Save（用内存空/旧凭据
// 覆盖磁盘 key）。
void AppConfig::SaveSettingsDialog(const std::filesystem::path& path) const {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        Save(path);
        return;
    }
    AppConfig disk = Load(path);
    AppConfig merged = *this;
    // [license] 磁盘即权威（B9）：同 SavePreservingDiskCredentials。
    merged.license = disk.license;
    // 内存值（用户刚输入的）优先；空字段用磁盘值兜底，避免内存过期空值覆盖磁盘 key。
    auto keep_memory_if_nonempty = [](const std::string& memory_value,
                                      const std::string& disk_value) {
        return memory_value.empty() ? disk_value : memory_value;
    };
    merged.voicestick_api_key = keep_memory_if_nonempty(voicestick_api_key, disk.voicestick_api_key);
    merged.voicestick_cloud_url =
        keep_memory_if_nonempty(voicestick_cloud_url, disk.voicestick_cloud_url);
    merged.volcengine_api_key = keep_memory_if_nonempty(volcengine_api_key, disk.volcengine_api_key);
    merged.volcengine_boosting_table_id =
        keep_memory_if_nonempty(volcengine_boosting_table_id, disk.volcengine_boosting_table_id);
    merged.volcengine_correct_table_id =
        keep_memory_if_nonempty(volcengine_correct_table_id, disk.volcengine_correct_table_id);
    merged.tencent_secret_id = keep_memory_if_nonempty(tencent_secret_id, disk.tencent_secret_id);
    merged.tencent_secret_key = keep_memory_if_nonempty(tencent_secret_key, disk.tencent_secret_key);
    merged.tencent_appid = keep_memory_if_nonempty(tencent_appid, disk.tencent_appid);
    merged.tencent_engine_model_type =
        keep_memory_if_nonempty(tencent_engine_model_type, disk.tencent_engine_model_type);
    merged.tencent_hotword_id =
        keep_memory_if_nonempty(tencent_hotword_id, disk.tencent_hotword_id);
    merged.llm_base_url = keep_memory_if_nonempty(llm_base_url, disk.llm_base_url);
    merged.llm_api_key = keep_memory_if_nonempty(llm_api_key, disk.llm_api_key);
    merged.llm_model = keep_memory_if_nonempty(llm_model, disk.llm_model);
    merged.llm_disable_thinking = llm_disable_thinking;
    merged.refine_prompt = keep_memory_if_nonempty(refine_prompt, disk.refine_prompt);
    merged.hotword_process_prompt =
        keep_memory_if_nonempty(hotword_process_prompt, disk.hotword_process_prompt);
    merged.Save(path);
}

void AppConfig::Save(const std::filesystem::path& path) const {
    // [license] 语义（B9 定案）：Save 写**本对象**的 license——LicenseRuntime 经
    // config_->Save() 持久化激活/锚点/last_seen，必须写内存值，故此处不做全局重取。
    // 持有陈旧副本的保存方由各合并路径自行重取磁盘（SavePreservingDiskCredentials /
    // SaveSettingsDialog / SavePairedDeviceInfo），谁的副本谁负责。
    WriteTo(path);
}

void AppConfig::WriteTo(const std::filesystem::path& path) const {
    // create_directories 用 error_code 版本：目录已存在或创建失败都不抛，
    // 避免路径无效时抛 filesystem_error（ofstream 后续会兜底报错）。
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    // 原子写（B9）：先写同目录 .tmp，完整落盘后原子替换——崩溃/断电最多丢本次
    // 修改，绝不产生半截 config.toml（原 trunc 直写窗口 = 数据丢失面）。
    std::filesystem::path tmp = path;
    tmp += ".tmp";
    std::ofstream output(tmp, std::ios::trunc);
    if (!output) {
        throw std::runtime_error("failed to open config for writing");
    }
    std::ostringstream paired;
    for (std::size_t i = 0; i < paired_device_ids.size(); ++i) {
        if (i != 0) paired << ",";
        paired << paired_device_ids[i];
    }
    output << "config_version = " << kConfigVersion << "\n";
    output << "asr_provider = \"" << AsrProviderName(asr_provider) << "\"\n";
    output << "voicestick_api_key = \"" << TomlEscape(voicestick_api_key) << "\"\n";
    output << "voicestick_cloud_url = \"" << TomlEscape(voicestick_cloud_url) << "\"\n";
    output << "volcengine_api_key = \"" << TomlEscape(volcengine_api_key) << "\"\n";
    output << "volcengine_boosting_table_id = \"" << TomlEscape(volcengine_boosting_table_id) << "\"\n";
    output << "volcengine_correct_table_id = \"" << TomlEscape(volcengine_correct_table_id) << "\"\n";
    output << "tencent_secret_id = \"" << TomlEscape(tencent_secret_id) << "\"\n";
    output << "tencent_secret_key = \"" << TomlEscape(tencent_secret_key) << "\"\n";
    output << "tencent_appid = \"" << TomlEscape(tencent_appid) << "\"\n";
    output << "tencent_engine_model_type = \"" << TomlEscape(tencent_engine_model_type) << "\"\n";
    output << "tencent_hotword_id = \"" << TomlEscape(tencent_hotword_id) << "\"\n";
    output << "llm_base_url = \"" << TomlEscape(llm_base_url) << "\"\n";
    output << "llm_api_key = \"" << TomlEscape(llm_api_key) << "\"\n";
    output << "llm_model = \"" << TomlEscape(llm_model) << "\"\n";
    output << "llm_disable_thinking = " << (llm_disable_thinking ? "true" : "false") << "\n";
    output << "refine_enabled = " << (refine_enabled ? "true" : "false") << "\n";
    output << "refine_prompt = \"" << TomlEscape(refine_prompt) << "\"\n";
    output << "hotword_process_enabled = " << (hotword_process_enabled ? "true" : "false") << "\n";
    output << "hotword_mining_enabled = " << (hotword_mining_enabled ? "true" : "false") << "\n";
    output << "smart_hotword_enabled = " << (smart_hotword_enabled ? "true" : "false") << "\n";
    output << "hotword_tray_enabled = " << (hotword_tray_enabled ? "true" : "false") << "\n";
    output << "hotword_tray_size = " << HotwordTraySizeClamp(hotword_tray_size) << "\n";
    output << "hotword_tray_min_score = " << hotword_tray_min_score << "\n";
    output << "hotword_process_prompt = \"" << TomlEscape(hotword_process_prompt) << "\"\n";
    output << "interaction_mode = \"" << InteractionModeName(interaction_mode) << "\"\n";
    output << "ui_language = \"" << UiLanguageName(ui_language) << "\"\n";
    output << "resource_id = \"" << TomlEscape(resource_id) << "\"\n";
    std::ostringstream hotwords;
    for (std::size_t i = 0; i < asr_hotwords.size(); ++i) {
        if (i != 0) hotwords << ",";
        hotwords << asr_hotwords[i];
    }
    output << "asr_hotwords = \"" << TomlEscape(hotwords.str()) << "\"\n";
    output << "punctuation_hotwords_enabled = " << (punctuation_hotwords_enabled ? "true" : "false") << "\n";
    // 热词分区事实源 + 活跃分类；asr_hotwords（上行）为活跃分类的投影，供老版本兼容。
    output << "hotword_categories = \"" << TomlEscape(EncodeHotwordCategories(hotword_categories)) << "\"\n";
    output << "active_hotword_category = \"" << TomlEscape(active_hotword_category) << "\"\n";
    output << "paired_device_ids = \"" << paired.str() << "\"\n";
    output << "device_theme_colors = \"" << TomlEscape(FormatDeviceValueMap<OverlayThemeColor>(
        device_theme_colors, paired_device_ids, DefaultOverlayThemeColor(), OverlayThemeColorName)) << "\"\n";
    output << "device_theme_sizes = \"" << TomlEscape(FormatDeviceValueMap<OverlayThemeSize>(
        device_theme_sizes, paired_device_ids, OverlayThemeSize::kBig, OverlayThemeSizeName)) << "\"\n";
    output << "device_overlay_positions = \"" << TomlEscape(FormatDeviceValueMap<OverlayPosition>(
        device_overlay_positions, paired_device_ids, DefaultOverlayPosition(), OverlayPositionName)) << "\"\n";
    output << "auto_enter = " << (auto_enter ? "true" : "false") << "\n";
    output << "global_hotkey_enabled = " << (global_hotkey_enabled ? "true" : "false") << "\n";
    output << "global_hotkey = \"" << TomlEscape(global_hotkey) << "\"\n";
    output << "show_imu_debug = " << (show_imu_debug ? "true" : "false") << "\n";
    output << "subtitle_font_size = " << subtitle_font_size << "\n";
    output << "xiaomi_suppress_f5 = " << (xiaomi_suppress_f5 ? "true" : "false") << "\n";
    output << "imu_wake_sensitivity = \"" << ImuWakeSensitivityName(default_interaction_settings.imu_wake_sensitivity) << "\"\n";
    output << "tap_to_arrow = " << (default_interaction_settings.tap_to_arrow ? "true" : "false") << "\n";
    output << "encoder_to_arrow = " << (default_encoder_settings.to_arrow ? "true" : "false") << "\n";
    output << "encoder_rotation_invert = " << (default_encoder_settings.rotation_invert ? "true" : "false") << "\n";
    output << "encoder_rotate_cw_key = \"" << TomlEscape(default_encoder_settings.rotate_cw_key) << "\"\n";
    output << "encoder_rotate_ccw_key = \"" << TomlEscape(default_encoder_settings.rotate_ccw_key) << "\"\n";
    output << "encoder_rotate_fast_threshold = " << default_encoder_settings.rotate_fast_threshold << "\n";
    output << "encoder_rotate_cw_fast_key = \"" << TomlEscape(default_encoder_settings.rotate_cw_fast_key) << "\"\n";
    output << "encoder_rotate_ccw_fast_key = \"" << TomlEscape(default_encoder_settings.rotate_ccw_fast_key) << "\"\n";
    output << "encoder_rotate_decide_window_ms = " << default_encoder_settings.rotate_decide_window_ms << "\n";
    output << "encoder_led_color = \"" << TomlEscape(default_encoder_settings.led_color) << "\"\n";
    output << "encoder_press_action = \"" << TomlEscape(default_encoder_settings.press_action) << "\"\n";
    output << "encoder_press_key = \"" << TomlEscape(default_encoder_settings.press_key) << "\"\n";
    output << "encoder_double_click_action = \"" << TomlEscape(default_encoder_settings.double_click_action) << "\"\n";
    output << "encoder_double_click_key = \"" << TomlEscape(default_encoder_settings.double_click_key) << "\"\n";
    output << "tap_sensitivity = " << default_interaction_settings.tap_sensitivity << "\n";
    output << "air_mouse_sensitivity_x = " << default_interaction_settings.air_mouse_sensitivity_x << "\n";
    output << "air_mouse_sensitivity_y = " << default_interaction_settings.air_mouse_sensitivity_y << "\n";
    output << "air_mouse_tau = " << air_mouse_tau << "\n";
    output << "air_mouse_invert_y = " << (air_mouse_invert_y ? "true" : "false") << "\n";
    output << "air_mouse_curve_low_thresh = " << air_mouse_curve_low_thresh << "\n";
    output << "air_mouse_curve_high_thresh = " << air_mouse_curve_high_thresh << "\n";
    output << "air_mouse_curve_low_factor = " << air_mouse_curve_low_factor << "\n";
    output << "air_mouse_curve_high_factor = " << air_mouse_curve_high_factor << "\n";
    output << "air_mouse_neutral_deadzone = " << air_mouse_neutral_deadzone << "\n";
    output << "air_mouse_control_mode = \"" << AirMouseControlModeName(AirMouseControlModeFromName(air_mouse_control_mode)) << "\"\n";
    output << "air_mouse_rate_gain = " << air_mouse_rate_gain << "\n";
    output << "air_mouse_rate_friction = " << air_mouse_rate_friction << "\n";
    output << "air_mouse_rate_max_speed = " << air_mouse_rate_max_speed << "\n";
    output << "launch_at_login = " << (launch_at_login ? "true" : "false") << "\n";
    output << "selection_hotword_enabled = " << (selection_hotword_enabled ? "true" : "false") << "\n";
    output << "debug_audio_cache = " << (debug_audio_cache ? "true" : "false") << "\n";
    output << "audio_noise_suppression = " << (audio_noise_suppression ? "true" : "false") << "\n";
    output << "developer_mode = " << (developer_mode ? "true" : "false") << "\n";
    output << "debug_audio_dir = \"" << TomlEscape(Utf8FromUtf16(debug_audio_directory.wstring())) << "\"\n";
    if (!paired_devices.empty()) {
        output << "paired_device = [\n";
        for (const auto& entry : paired_devices) {
            output << "  \"" << TomlEscape(FormatPairedDeviceEntry(entry)) << "\",\n";
        }
        output << "]\n";
    }
    if (!default_xiaomi_settings.key_map.empty()) {
        // 顶层 [xiaomi.keys] 全局按键映射。TOML 表头会吞后续裸键，故写在
        // 顶层标量区末尾、[output] 之前。
        output << "\n[xiaomi.keys]\n";
        for (const auto& [button_id, spec] : default_xiaomi_settings.key_map) {
            output << button_id << " = \"" << TomlEscape(spec) << "\"\n";
        }
    }
    if (!hotword_corrections.empty()) {
        // 顶层 [hotword_corrections] 表：错误文本 -> 正确文本。TOML 表头会吞
        // 后续裸键，故写在顶层标量区末尾、[output] 之前。
        output << "\n[hotword_corrections]\n";
        for (const auto& [wrong, right] : hotword_corrections) {
            output << "\"" << TomlEscape(wrong) << "\" = \""
                   << TomlEscape(right) << "\"\n";
        }
    }
    if (!hotword_domain_map.empty()) {
        // 顶层 [hotword_domain_map] 表：内置领域 -> 用户分类映射（同上表头规则）。
        output << "\n[hotword_domain_map]\n";
        for (const auto& [domain, category] : hotword_domain_map) {
            output << TomlEscape(domain) << " = \""
                   << TomlEscape(category) << "\"\n";
        }
    }
    output << "\n[output]\n";
    output << "target = \"" << OutputTargetName(default_output_profile.target) << "\"\n";
    output << "transform = \"" << TextTransformName(default_output_profile.transform) << "\"\n";
    output << "translation_target = \"" << TomlEscape(default_output_profile.translation_target) << "\"\n";
    output << "midline_strip_period = " << (midline_strip_period ? "true" : "false") << "\n";
    output << "\n[wechat_input_method]\n";
    output << "hotkey_hold = \"" << TomlEscape(wechat_input_method.hotkey_hold) << "\"\n";
    output << "hotkey_click = \"" << TomlEscape(wechat_input_method.hotkey_click) << "\"\n";
    output << "trigger_mode = \"" << InteractionModeName(wechat_input_method.trigger_mode) << "\"\n";
    output << "session_model = \"" << InteractionModeName(
                   wechat_input_method.EffectiveSessionModel()) << "\"\n";
    output << "virtual_mic_playback_name = \"" << TomlEscape(wechat_input_method.virtual_mic_playback_name) << "\"\n";
    output << "virtual_mic_capture_name = \"" << TomlEscape(wechat_input_method.virtual_mic_capture_name) << "\"\n";
    output << "auto_switch_default_recording_device = "
           << (wechat_input_method.auto_switch_default_recording_device ? "true" : "false") << "\n";
    output << "\n[local_asr]\n";
    output << "enabled = " << (local_asr.enabled ? "true" : "false") << "\n";
    output << "models_dir = \"" << TomlEscape(local_asr.models_dir) << "\"\n";
    output << "model = \"" << TomlEscape(local_asr.model) << "\"\n";
    output << "push_to_talk_key = \"" << TomlEscape(local_asr.push_to_talk_key) << "\"\n";
    output << "refine_enabled = " << (local_asr.refine_enabled ? "true" : "false") << "\n";
    output << "refine_model = \"" << TomlEscape(local_asr.refine_model) << "\"\n";
    output << "refine_num_threads = " << local_asr.refine_num_threads << "\n";
    output << "partial_interval_ms = " << local_asr.partial_interval_ms << "\n";
    if (!local_asr.refine_prompt.empty()) {  // 空=内置默认，不落盘降噪
        output << "refine_prompt = \"" << TomlEscape(local_asr.refine_prompt) << "\"\n";
    }
    if (local_asr.refine_cross_turn) {  // 默认关不落盘降噪
        output << "refine_cross_turn = true\n";
    }
    // [voice_edit]：语音编辑指令。全字段落盘（含默认值），便于用户手改与排障；
    // 注意 WriteTo 白名单——漏写即「设置保存后重启回默认」（xiaomi_gateway_repeat_interval_ms
    // 的既有坑）。
    output << "\n[voice_edit]\n";
    output << "enabled = " << (voice_edit.enabled ? "true" : "false") << "\n";
    output << "default_chars = " << voice_edit.default_chars << "\n";
    output << "max_chars = " << voice_edit.max_chars << "\n";
    output << "scope_seconds = " << voice_edit.scope_seconds << "\n";
    output << "verify_mode = \""
           << std::string(VoiceEditVerifyModeName(voice_edit.verify_mode)) << "\"\n";
    output << "unverified_seconds = " << voice_edit.unverified_seconds << "\n";
    output << "field_scope = " << (voice_edit.field_scope ? "true" : "false") << "\n";
    output << "domain_mode = \""
           << std::string(VoiceEditDomainModeName(voice_edit.domain_mode)) << "\"\n";
    output << "\n[license]\n";
    output << "serial = \"" << TomlEscape(license.serial) << "\"\n";
    if (license.trial_anchor_days) {  // 未锚定（试用未开始）不落盘
        output << "trial_anchor_days = " << *license.trial_anchor_days << "\n";
    }
    if (license.last_seen_days) {  // 未写过不落盘
        output << "last_seen_days = " << *license.last_seen_days << "\n";
    }
    for (const auto& [device_id, profile] : device_output_profiles) {
        if (std::find(paired_device_ids.begin(), paired_device_ids.end(), device_id) == paired_device_ids.end()) {
            continue;
        }
        // target 为设备级覆盖（麦克风模式）：与全局默认不同时落盘 target 键；
        // transform/translation_target 维度与全局相同且 target 未覆盖则整表跳过。
        const bool target_overridden = profile.target != default_output_profile.target;
        OutputProfile comparable = profile;
        comparable.target = default_output_profile.target;
        if (!target_overridden && comparable == default_output_profile) continue;
        output << "\n[device." << device_id << ".output]\n";
        if (target_overridden) {
            output << "target = \"" << OutputTargetName(profile.target) << "\"\n";
        }
        output << "transform = \"" << TextTransformName(profile.transform) << "\"\n";
        output << "translation_target = \"" << TomlEscape(profile.translation_target) << "\"\n";
    }
    for (const auto& [device_id, settings] : device_encoder_settings) {
        if (std::find(paired_device_ids.begin(), paired_device_ids.end(), device_id) == paired_device_ids.end()) {
            continue;
        }
        // 与全局默认相同则跳过，不落盘冗余覆盖。
        if (settings == default_encoder_settings) continue;
        // 覆盖表全量写出 13 个字段（键名去 encoder_ 前缀），保证表自含、加载顺序无关。
        output << "\n[device." << device_id << ".encoder]\n";
        output << "to_arrow = " << (settings.to_arrow ? "true" : "false") << "\n";
        output << "rotation_invert = " << (settings.rotation_invert ? "true" : "false") << "\n";
        output << "rotate_cw_key = \"" << TomlEscape(settings.rotate_cw_key) << "\"\n";
        output << "rotate_ccw_key = \"" << TomlEscape(settings.rotate_ccw_key) << "\"\n";
        output << "rotate_fast_threshold = " << settings.rotate_fast_threshold << "\n";
        output << "rotate_cw_fast_key = \"" << TomlEscape(settings.rotate_cw_fast_key) << "\"\n";
        output << "rotate_ccw_fast_key = \"" << TomlEscape(settings.rotate_ccw_fast_key) << "\"\n";
        output << "rotate_decide_window_ms = " << settings.rotate_decide_window_ms << "\n";
        output << "led_color = \"" << TomlEscape(settings.led_color) << "\"\n";
        output << "press_action = \"" << TomlEscape(settings.press_action) << "\"\n";
        output << "press_key = \"" << TomlEscape(settings.press_key) << "\"\n";
        output << "double_click_action = \"" << TomlEscape(settings.double_click_action) << "\"\n";
        output << "double_click_key = \"" << TomlEscape(settings.double_click_key) << "\"\n";
    }
    for (const auto& [device_id, settings] : device_interaction_settings) {
        if (std::find(paired_device_ids.begin(), paired_device_ids.end(), device_id) == paired_device_ids.end()) {
            continue;
        }
        // 与全局默认相同则跳过，不落盘冗余覆盖。
        if (settings == default_interaction_settings) continue;
        // 覆盖表全量写出 5 个字段（键名去前缀），保证表自含、加载顺序无关。
        output << "\n[device." << device_id << ".interaction]\n";
        output << "imu_wake_sensitivity = \"" << ImuWakeSensitivityName(settings.imu_wake_sensitivity) << "\"\n";
        output << "tap_to_arrow = " << (settings.tap_to_arrow ? "true" : "false") << "\n";
        output << "tap_sensitivity = " << settings.tap_sensitivity << "\n";
        output << "air_mouse_sensitivity_x = " << settings.air_mouse_sensitivity_x << "\n";
        output << "air_mouse_sensitivity_y = " << settings.air_mouse_sensitivity_y << "\n";
    }
    for (const auto& [device_id, settings] : device_xiaomi_settings) {
        if (std::find(paired_device_ids.begin(), paired_device_ids.end(), device_id) == paired_device_ids.end()) {
            continue;
        }
        // 与全局默认相同则跳过，不落盘冗余覆盖。
        if (settings == default_xiaomi_settings) continue;
        // 覆盖表全量写出 5 个字段，保证表自含、加载顺序无关。
        output << "\n[device." << device_id << ".xiaomi]\n";
        output << "gain_db = " << settings.gain_db << "\n";
        output << "double_click_ms = " << settings.double_click_ms << "\n";
        output << "hid_tap_enabled = " << (settings.hid_tap_enabled ? "true" : "false") << "\n";
        output << "hpf = " << (settings.hpf ? "true" : "false") << "\n";
        output << "agc = " << (settings.agc ? "true" : "false") << "\n";
        // key_map 只写与全局默认不同的条目（设备端空串 = 显式取消全局映射，也算不同）。
        bool keys_header_written = false;
        for (const auto& [button_id, spec] : settings.key_map) {
            const auto it = default_xiaomi_settings.key_map.find(button_id);
            if (it != default_xiaomi_settings.key_map.end() && it->second == spec) continue;
            if (!keys_header_written) {
                output << "\n[device." << device_id << ".xiaomi.keys]\n";
                keys_header_written = true;
            }
            output << button_id << " = \"" << TomlEscape(spec) << "\"\n";
        }
    }

    output.close();
    if (!output) {
        std::filesystem::remove(tmp, ec);
        throw std::runtime_error("failed to write config: " + path.string() +
                                 " err=" + std::to_string(GetLastError()));
    }
    // 原子替换：MoveFileExW 同卷原子替换 + WRITE_THROUGH（半截文件不再可能）。
    if (!MoveFileExW(tmp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD move_err = GetLastError();
        std::error_code rename_ec;
        std::filesystem::rename(tmp, path, rename_ec);
        if (rename_ec) {
            // 目标被无 FILE_SHARE_DELETE 的句柄占用（外部编辑器打开 config.toml 等）：
            // 原子替换物理不可行，降级为原地覆盖（CopyFile 走写共享，fopen 类句柄
            // 默认允许）——保保存成功而不是抛错丢配置（与 B9 前行为对齐）。
            std::error_code copy_ec;
            std::filesystem::copy_file(tmp, path,
                                       std::filesystem::copy_options::overwrite_existing,
                                       copy_ec);
            std::filesystem::remove(tmp, ec);
            if (copy_ec) {
                throw std::runtime_error(
                    "failed to replace config: path=" + path.string() +
                    " tmp=" + tmp.string() +
                    " move_err=" + std::to_string(move_err) +
                    " rename_err=" + rename_ec.message() +
                    " copy_err=" + copy_ec.message());
            }
        }
    }
}

std::string BuiltinApiKey() {
    // 编译期常量来自 builtin_secrets.h（CMake VOICESTICK_BUILTIN_* 注入）。
    // 公开构建为空字符串，回退不生效，正常读用户配置。
    return kBuiltinAsrApiKey;
}

std::string BuiltinTencentSecretId() { return kBuiltinTencentSecretId; }
std::string BuiltinTencentSecretKey() { return kBuiltinTencentSecretKey; }
std::string BuiltinTencentAppid() { return kBuiltinTencentAppid; }
std::string BuiltinLlmApiKey() { return kBuiltinLlmApiKey; }
std::string BuiltinLlmBaseUrl() { return kBuiltinLlmBaseUrl; }
std::string BuiltinLlmModel() { return kBuiltinLlmModel; }

// 通用回退：配置值优先，空则回退内置值。供腾讯云 SecretKey/AppId 与 LLM 字段复用。
std::string ResolveActiveString(std::string_view config_value, std::string_view builtin_value) {
    return !config_value.empty() ? std::string(config_value) : std::string(builtin_value);
}

std::string ResolveActiveApiKey(AsrProvider provider,
                                std::string_view voicestick_key,
                                std::string_view volcengine_key,
                                std::string_view tencent_id,
                                std::string_view builtin_volcengine_key,
                                std::string_view builtin_tencent_id) {
    switch (provider) {
        case AsrProvider::kVoiceStickCloud: return std::string(voicestick_key);
        case AsrProvider::kVolcengine:
            // 配置文件 key 优先；空则回退编译期内置 key（预配置 MSI 分发场景）。
            return !volcengine_key.empty() ? std::string(volcengine_key) : std::string(builtin_volcengine_key);
        case AsrProvider::kTencent:
            // 配置文件 secret_id 优先；空则回退编译期内置 tencent_secret_id。
            return !tencent_id.empty() ? std::string(tencent_id) : std::string(builtin_tencent_id);
    }
    return {};
}

std::string AppConfig::ActiveApiKey() const {
    return ResolveActiveApiKey(asr_provider, voicestick_api_key, volcengine_api_key,
                               tencent_secret_id, BuiltinApiKey(), BuiltinTencentSecretId());
}

std::string AppConfig::ActiveTencentSecretId() const {
    return ResolveActiveString(tencent_secret_id, BuiltinTencentSecretId());
}
std::string AppConfig::ActiveTencentSecretKey() const {
    return ResolveActiveString(tencent_secret_key, BuiltinTencentSecretKey());
}
std::string AppConfig::ActiveTencentAppid() const {
    return ResolveActiveString(tencent_appid, BuiltinTencentAppid());
}
std::string AppConfig::ActiveLlmApiKey() const {
    return ResolveActiveString(llm_api_key, BuiltinLlmApiKey());
}
std::string AppConfig::ActiveLlmBaseUrl() const {
    return ResolveActiveString(llm_base_url, BuiltinLlmBaseUrl());
}
std::string AppConfig::ActiveLlmModel() const {
    return ResolveActiveString(llm_model, BuiltinLlmModel());
}

bool NeedsAsrStep(const AppConfig& config) {
    // 内置 key（ActiveApiKey 非空）时向导跳过 kAsr 步；公开版无 key 仍需用户填写。
    return config.ActiveApiKey().empty();
}

std::string AppConfig::ActiveWebsocketUrl() const {
    if (asr_provider == AsrProvider::kVolcengine) return kVolcengineUrl;
    if (asr_provider == AsrProvider::kTencent) {
        // 腾讯云 WebSocket URL 由 AsrClientTencent 动态构建（含签名），此处返回静态前缀仅供诊断
        return "wss://asr.cloud.tencent.com/asr/v2/" + tencent_appid;
    }
    auto url = Trim(voicestick_cloud_url);
    return url.empty() ? AppConfig{}.voicestick_cloud_url : url;
}

std::string AppConfig::ActiveResourceId() const {
    // resource_id 为空时回退 SupportedResourceIds().front()（volc.seedasr.sauc.duration）。
    // 修复首启 config.template.toml resource_id="" 覆盖成员默认值，致 volcengine ASR
    // 缺 X-Api-Resource-Id 失败、需进设置切换一次供应商才可用的问题。
    const auto& ids = SupportedResourceIds();
    return ResolveActiveString(resource_id, ids.empty() ? std::string{} : ids.front());
}

void AppConfig::SavePairedDevice(const PairedDeviceEntry& entry) {
    bool found = false;
    for (auto& existing : paired_devices) {
        if (existing.device_id == entry.device_id) {
            existing = entry;
            found = true;
            break;
        }
    }
    if (!found) {
        paired_devices.push_back(entry);
    }
    if (std::find(paired_device_ids.begin(), paired_device_ids.end(), entry.device_id) == paired_device_ids.end()) {
        paired_device_ids.push_back(entry.device_id);
    }
    Save();
}

void AppConfig::SavePairedDeviceInfo(const std::string& device_id,
                                     const std::string& hardware,
                                     const std::string& firmware_version) {
    SavePairedDeviceInfo(ConfigPath(), device_id, hardware, firmware_version);
}

void AppConfig::SavePairedDeviceInfo(const std::filesystem::path& path,
                                     const std::string& device_id,
                                     const std::string& hardware,
                                     const std::string& firmware_version) {
    bool found = false;
    for (auto& existing : paired_devices) {
        if (existing.device_id == device_id) {
            if (!hardware.empty()) existing.hardware = hardware;
            if (!firmware_version.empty()) existing.firmware_version = firmware_version;
            found = true;
            break;
        }
    }
    if (!found) {
        // 内存配对列表无此设备（未配对或来自无配对状态的配置副本）时不新建条目：
        // 新建的零地址条目对用户无价值（启动排队连接要求地址非零），且随后的全量
        // Save 会用这份（可能缺配对/凭据的）配置覆盖真实 config.toml——2026-09-11
        // 事故：测试进程经此路径把用户配置整份抹成 Defaults。hardware 只对既有
        // 配对条目的自愈有意义，此处直接跳过。
        return;
    }
    if (std::find(paired_device_ids.begin(), paired_device_ids.end(), device_id) == paired_device_ids.end()) {
        paired_device_ids.push_back(device_id);
    }
    // license 段归 LicenseRuntime（win32_app 内存）所有：协调器持有的 config_ 副本
    // 可能早于试用锚点/last_seen/串码写入，直接全量 Save 会把磁盘上的新值抹掉。
    // 磁盘是 license 的最新可信源（激活/锚点/last_seen 写入都立即落盘），保存前重取。
    ReloadLicenseFromDisk(path);
    Save(path);
}

void AppConfig::ReloadLicenseFromDisk(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return;
    license = Load(path).license;
}

void AppConfig::RemovePairedDevice(const std::string& device_id) {
    paired_devices.erase(
        std::remove_if(paired_devices.begin(), paired_devices.end(),
                       [&](const PairedDeviceEntry& e) { return e.device_id == device_id; }),
        paired_devices.end());
    paired_device_ids.erase(
        std::remove(paired_device_ids.begin(), paired_device_ids.end(), device_id),
        paired_device_ids.end());
    device_theme_colors.erase(device_id);
    device_theme_sizes.erase(device_id);
    device_overlay_positions.erase(device_id);
    device_output_profiles.erase(device_id);
    device_encoder_settings.erase(device_id);
    device_interaction_settings.erase(device_id);
    device_xiaomi_settings.erase(device_id);
    Save();
}

OutputProfile AppConfig::OutputProfileForDevice(const std::optional<std::string>& device_id) const {
    if (!device_id.has_value()) return default_output_profile;
    const auto normalized = BleProtocol::NormalizeDeviceId(*device_id);
    auto it = device_output_profiles.find(normalized);
    if (it == device_output_profiles.end()) return default_output_profile;
    // target 含设备级覆盖（麦克风模式 = wechat_input_method）；无覆盖时
    // 加载/写入侧已用全局默认填平，返回覆盖表即可。
    return it->second;
}

const EncoderSettings& AppConfig::EncoderSettingsForDevice(
    const std::optional<std::string>& device_id) const {
    if (!device_id.has_value()) return default_encoder_settings;
    const auto normalized = BleProtocol::NormalizeDeviceId(*device_id);
    auto it = device_encoder_settings.find(normalized);
    if (it == device_encoder_settings.end()) return default_encoder_settings;
    // 覆盖表加载时已用全局默认填平所有字段，整表返回即可。
    return it->second;
}

const InteractionSettings& AppConfig::InteractionSettingsForDevice(
    const std::optional<std::string>& device_id) const {
    if (!device_id.has_value()) return default_interaction_settings;
    const auto normalized = BleProtocol::NormalizeDeviceId(*device_id);
    auto it = device_interaction_settings.find(normalized);
    if (it == device_interaction_settings.end()) return default_interaction_settings;
    // 覆盖表加载时已用全局默认填平所有字段，整表返回即可。
    return it->second;
}

const XiaomiSettings& AppConfig::XiaomiSettingsForDevice(
    const std::optional<std::string>& device_id) const {
    if (!device_id.has_value()) return default_xiaomi_settings;
    const auto normalized = BleProtocol::NormalizeDeviceId(*device_id);
    auto it = device_xiaomi_settings.find(normalized);
    if (it == device_xiaomi_settings.end()) return default_xiaomi_settings;
    // 覆盖表加载时已用全局默认填平所有字段，整表返回即可。
    return it->second;
}

std::string AsrProviderName(AsrProvider provider) {
    switch (provider) {
        case AsrProvider::kVoiceStickCloud: return "voicestick_cloud";
        case AsrProvider::kVolcengine: return "volcengine";
        case AsrProvider::kTencent: return "tencent";
    }
    return "voicestick_cloud";
}

AsrProvider AsrProviderFromName(std::string_view name) {
    if (name == "voicestick_cloud") return AsrProvider::kVoiceStickCloud;
    if (name == "tencent") return AsrProvider::kTencent;
    return AsrProvider::kVolcengine;
}

std::string InteractionModeName(InteractionMode mode) {
    switch (mode) {
    case InteractionMode::kClickToTalk:
        return "click_to_talk";
    case InteractionMode::kHoldToTalkInstant:
        return "hold_to_talk_instant";
    case InteractionMode::kHoldToTalk:
    default:
        return "hold_to_talk";
    }
}

InteractionMode InteractionModeFromName(std::string_view name) {
    // 不解析 hold_to_talk_instant：该值仅运行期派生，配置文件只存用户可见的两值。
    return name == "click_to_talk" ? InteractionMode::kClickToTalk : InteractionMode::kHoldToTalk;
}

std::string UiLanguageName(UiLanguage language) {
    switch (language) {
    case UiLanguage::kEnglish: return "en";
    case UiLanguage::kSimplifiedChinese: return "zh-Hans";
    case UiLanguage::kSystem:
    default:
        return "system";
    }
}

UiLanguage UiLanguageFromName(std::string_view name) {
    if (name == "en") return UiLanguage::kEnglish;
    if (name == "zh-Hans" || name == "zh_CN" || name == "zh-CN" || name == "zh") {
        return UiLanguage::kSimplifiedChinese;
    }
    return UiLanguage::kSystem;
}

UiLanguage UiLanguageFromLocaleName(std::wstring_view locale_name) {
    if (locale_name.empty()) return UiLanguage::kEnglish;
    auto locale = Lowercase(std::wstring(locale_name));
    if (locale == L"zh" || locale.starts_with(L"zh-") || locale.starts_with(L"zh_")) {
        return UiLanguage::kSimplifiedChinese;
    }
    if (locale == L"en" || locale.starts_with(L"en-") || locale.starts_with(L"en_")) {
        return UiLanguage::kEnglish;
    }
    return UiLanguage::kEnglish;
}

UiLanguage EffectiveUiLanguage(UiLanguage configured) {
    if (configured != UiLanguage::kSystem) return configured;

    ULONG count = 0;
    ULONG buffer_length = 0;
    if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &buffer_length) && buffer_length > 0) {
        std::wstring buffer(buffer_length, L'\0');
        if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(), &buffer_length)) {
            const wchar_t* first = buffer.c_str();
            if (*first != L'\0') return UiLanguageFromLocaleName(first);
        }
    }

    wchar_t locale_name[LOCALE_NAME_MAX_LENGTH] = {};
    if (GetUserDefaultLocaleName(locale_name, LOCALE_NAME_MAX_LENGTH) > 0) {
        return UiLanguageFromLocaleName(locale_name);
    }
    return UiLanguage::kEnglish;
}

OverlayThemeColor DefaultOverlayThemeColor() {
    return OverlayThemeColor::kAuto;
}

OverlayPosition DefaultOverlayPosition() {
    return OverlayPosition::kBottomCenter;
}

std::string OverlayThemeColorName(OverlayThemeColor color) {
    switch (color) {
    case OverlayThemeColor::kAuto: return "auto";
    case OverlayThemeColor::kBlack: return "black";
    case OverlayThemeColor::kPink: return "pink";
    case OverlayThemeColor::kGreen: return "green";
    case OverlayThemeColor::kYellow: return "yellow";
    case OverlayThemeColor::kBlue: return "blue";
    case OverlayThemeColor::kPurple: return "purple";
    case OverlayThemeColor::kWhite:
    default:
        return "white";
    }
}

OverlayThemeColor OverlayThemeColorFromName(std::string_view name) {
    if (name == "auto") return OverlayThemeColor::kAuto;
    if (name == "black") return OverlayThemeColor::kBlack;
    if (name == "pink") return OverlayThemeColor::kPink;
    if (name == "green") return OverlayThemeColor::kGreen;
    if (name == "yellow") return OverlayThemeColor::kYellow;
    if (name == "blue") return OverlayThemeColor::kBlue;
    if (name == "purple") return OverlayThemeColor::kPurple;
    return OverlayThemeColor::kWhite;
}

std::string OverlayThemeColorDisplayName(OverlayThemeColor color) {
    switch (color) {
    case OverlayThemeColor::kAuto: return "Auto";
    case OverlayThemeColor::kBlack: return "Black";
    case OverlayThemeColor::kPink: return "Pink";
    case OverlayThemeColor::kGreen: return "Green";
    case OverlayThemeColor::kYellow: return "Yellow";
    case OverlayThemeColor::kBlue: return "Blue";
    case OverlayThemeColor::kPurple: return "Purple";
    case OverlayThemeColor::kWhite:
    default:
        return "White";
    }
}

std::string OverlayThemeSizeName(OverlayThemeSize size) {
    switch (size) {
    case OverlayThemeSize::kMedium: return "medium";
    case OverlayThemeSize::kSmall: return "small";
    case OverlayThemeSize::kBig:
    default:
        return "big";
    }
}

OverlayThemeSize OverlayThemeSizeFromName(std::string_view name) {
    if (name == "medium") return OverlayThemeSize::kMedium;
    if (name == "small") return OverlayThemeSize::kSmall;
    return OverlayThemeSize::kBig;
}

std::string OverlayThemeSizeDisplayName(OverlayThemeSize size) {
    switch (size) {
    case OverlayThemeSize::kMedium: return "Medium";
    case OverlayThemeSize::kSmall: return "Small";
    case OverlayThemeSize::kBig:
    default:
        return "Big";
    }
}

std::string OverlayPositionName(OverlayPosition position) {
    switch (position) {
    case OverlayPosition::kBottomCenter: return "bottom_center";
    case OverlayPosition::kTopLeft: return "top_left";
    case OverlayPosition::kTopRight: return "top_right";
    case OverlayPosition::kBottomLeft: return "bottom_left";
    case OverlayPosition::kBottomRight: return "bottom_right";
    case OverlayPosition::kCenter:
    default:
        return "center";
    }
}

OverlayPosition OverlayPositionFromName(std::string_view name) {
    if (name == "bottom_center" || name == "middle_bottom") return OverlayPosition::kBottomCenter;
    if (name == "top_left") return OverlayPosition::kTopLeft;
    if (name == "top_right") return OverlayPosition::kTopRight;
    if (name == "bottom_left") return OverlayPosition::kBottomLeft;
    if (name == "bottom_right") return OverlayPosition::kBottomRight;
    return OverlayPosition::kCenter;
}

std::string OverlayPositionDisplayName(OverlayPosition position) {
    switch (position) {
    case OverlayPosition::kBottomCenter: return "Bottom Center";
    case OverlayPosition::kTopLeft: return "Top Left";
    case OverlayPosition::kTopRight: return "Top Right";
    case OverlayPosition::kBottomLeft: return "Bottom Left";
    case OverlayPosition::kBottomRight: return "Bottom Right";
    case OverlayPosition::kCenter:
    default:
        return "Center";
    }
}

std::string OutputTargetName(OutputTarget target) {
    switch (target) {
        case OutputTarget::kSubtitle: return "subtitle";
        case OutputTarget::kWechatInputMethod: return "wechat_input_method";
        case OutputTarget::kVirtualMic: return "virtual_mic";
        case OutputTarget::kFocusedApp: return "focused_app";
    }
    return "focused_app";
}

OutputTarget OutputTargetFromName(std::string_view name) {
    if (name == "subtitle") return OutputTarget::kSubtitle;
    if (name == "wechat_input_method") return OutputTarget::kWechatInputMethod;
    if (name == "virtual_mic") return OutputTarget::kVirtualMic;
    return OutputTarget::kFocusedApp;
}

std::string OutputTargetDisplayName(OutputTarget target) {
    switch (target) {
        case OutputTarget::kSubtitle: return "Subtitle";
        case OutputTarget::kWechatInputMethod: return "Third-party Input Method";
        case OutputTarget::kVirtualMic: return "Virtual Microphone";
        case OutputTarget::kFocusedApp: return "Focused App";
    }
    return "Focused App";
}

std::string TextTransformName(TextTransform transform) {
    return transform == TextTransform::kTranslate ? "translate" : "original";
}

TextTransform TextTransformFromName(std::string_view name) {
    return name == "translate" ? TextTransform::kTranslate : TextTransform::kOriginal;
}

std::string TextTransformDisplayName(TextTransform transform) {
    return transform == TextTransform::kTranslate ? "Translate" : "Original";
}

std::string ImuWakeSensitivityName(ImuWakeSensitivity sensitivity) {
    switch (sensitivity) {
    case ImuWakeSensitivity::kMedium: return "medium";
    case ImuWakeSensitivity::kHigh: return "high";
    case ImuWakeSensitivity::kLow:
    default:
        return "low";
    }
}

ImuWakeSensitivity ImuWakeSensitivityFromName(std::string_view name) {
    if (name == "medium") return ImuWakeSensitivity::kMedium;
    if (name == "high") return ImuWakeSensitivity::kHigh;
    return ImuWakeSensitivity::kLow;
}

std::string ImuWakeSensitivityDisplayName(ImuWakeSensitivity sensitivity) {
    switch (sensitivity) {
    case ImuWakeSensitivity::kMedium: return "Medium";
    case ImuWakeSensitivity::kHigh: return "High";
    case ImuWakeSensitivity::kLow:
    default:
        return "Low";
    }
}

int ImuWakeSensitivityThresholdLsb(ImuWakeSensitivity sensitivity) {
    switch (sensitivity) {
    case ImuWakeSensitivity::kMedium: return 500;
    case ImuWakeSensitivity::kHigh: return 250;
    case ImuWakeSensitivity::kLow:
    default:
        return 800;
    }
}

int TapSensitivityClamp(int level) {
    if (level < 1 || level > 10) return 5;
    return level;
}

int AirMouseSensitivityClamp(int level) {
    // 灵敏度档位 1~10，越界回落默认 5。
    if (level < 1 || level > 10) return 5;
    return level;
}

double AirMouseTauClamp(double tau) {
    // 速度环时间常数约束在 [0.02, 0.5]，越界回落默认 0.05（手停即停）。
    if (!(tau > 0.0) || tau > 0.5 || tau < 0.02) return 0.05;
    return tau;
}

double AirMouseNeutralDeadzoneClamp(double deadzone) {
    // 方向锁中立区死区约束在 [1.0, 10.0]，越界回落默认 3.0。
    if (!(deadzone > 0.0) || deadzone < 1.0 || deadzone > 10.0) return 3.0;
    return deadzone;
}

double AirMouseRateGainClamp(double gain) {
    if (!(gain > 0.0) || gain < 10.0 || gain > 500.0) return 80.0;
    return gain;
}

double AirMouseRateFrictionClamp(double friction) {
    if (!(friction >= 0.0) || friction < 0.0 || friction > 0.5) return 0.05;
    return friction;
}

double AirMouseRateMaxSpeedClamp(double max_speed) {
    if (!(max_speed > 0.0) || max_speed < 500.0 || max_speed > 8000.0) return 4000.0;
    return max_speed;
}

std::vector<std::string> ParseDeviceIdList(std::string_view text) {
    std::vector<std::string> ids;
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto comma = text.find(',', start);
        const auto part = text.substr(start, comma == std::string_view::npos ? text.size() - start : comma - start);
        auto id = BleProtocol::NormalizeDeviceId(part);
        if (!id.empty() && std::find(ids.begin(), ids.end(), id) == ids.end()) {
            ids.push_back(id);
        }
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return ids;
}

std::vector<std::string> ParseHotwordList(std::string_view text) {
    std::vector<std::string> hotwords;
    std::size_t start = 0;
    while (start <= text.size()) {
        auto end = text.find_first_of(",\r\n", start);
        const auto part = text.substr(start, end == std::string_view::npos ? text.size() - start : end - start);
        auto hotword = Trim(std::string(part));
        if (!hotword.empty() && std::find(hotwords.begin(), hotwords.end(), hotword) == hotwords.end()) {
            hotwords.push_back(std::move(hotword));
        }
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return hotwords;
}

std::vector<HotwordCategory> DefaultHotwordCategories() {
    std::vector<HotwordCategory> categories;
    for (const char* name : {"", "语文", "数学", "程序", "AI"}) {
        HotwordCategory category;
        category.name = name;
        categories.push_back(std::move(category));
    }
    return categories;
}

std::string EncodeHotwordCategories(const std::vector<HotwordCategory>& categories) {
    cJSON* root = cJSON_CreateArray();
    for (const auto& category : categories) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "name", category.name.c_str());
        std::string joined;
        for (std::size_t i = 0; i < category.words.size(); ++i) {
            if (i != 0) joined += ",";
            joined += category.words[i];
        }
        cJSON_AddStringToObject(item, "words", joined.c_str());
        cJSON_AddItemToArray(root, item);
    }
    char* text = cJSON_PrintUnformatted(root);
    std::string result = text ? text : "[]";
    if (text) cJSON_free(text);
    cJSON_Delete(root);
    return result;
}

std::vector<HotwordCategory> ParseHotwordCategories(std::string_view json) {
    std::vector<HotwordCategory> categories;
    cJSON* root = cJSON_ParseWithLength(json.data(), json.size());
    if (!root || !cJSON_IsArray(root)) {
        if (root) cJSON_Delete(root);
        return categories;
    }
    cJSON* item = nullptr;
    cJSON_ArrayForEach(item, root) {
        if (!cJSON_IsObject(item)) continue;
        HotwordCategory category;
        const cJSON* name = cJSON_GetObjectItemCaseSensitive(item, "name");
        if (cJSON_IsString(name) && name->valuestring != nullptr) {
            category.name = name->valuestring;
        }
        const cJSON* words = cJSON_GetObjectItemCaseSensitive(item, "words");
        if (cJSON_IsString(words) && words->valuestring != nullptr) {
            category.words = ParseHotwordList(words->valuestring);
        }
        categories.push_back(std::move(category));
    }
    cJSON_Delete(root);
    return categories;
}

HotwordCategory* FindHotwordCategory(AppConfig& config, const std::string& name) {
    for (auto& category : config.hotword_categories) {
        if (category.name == name) return &category;
    }
    return nullptr;
}

const HotwordCategory* FindHotwordCategory(const AppConfig& config, const std::string& name) {
    for (const auto& category : config.hotword_categories) {
        if (category.name == name) return &category;
    }
    return nullptr;
}

void SetActiveHotwordCategory(AppConfig& config, const std::string& name) {
    if (!FindHotwordCategory(config, name) && !config.hotword_categories.empty()) {
        config.active_hotword_category = config.hotword_categories.front().name;
    } else {
        config.active_hotword_category = name;
    }
    if (const auto* active = FindHotwordCategory(config, config.active_hotword_category)) {
        config.asr_hotwords = active->words;
    }
}

bool AddHotwordToActiveCategory(AppConfig& config, const std::string& word) {
    auto* active = FindHotwordCategory(config, config.active_hotword_category);
    if (active == nullptr) return false;
    if (word.empty() ||
        std::find(active->words.begin(), active->words.end(), word) != active->words.end() ||
        active->words.size() >= HotwordCategory::kMaxWords) {
        return false;
    }
    active->words.push_back(word);
    config.asr_hotwords = active->words;
    return true;
}

void NormalizeHotwordCategories(AppConfig& config) {
    // 无分区数据（老配置或首启）：预置默认分类组，旧热词迁入默认分类。
    if (config.hotword_categories.empty()) {
        config.hotword_categories = DefaultHotwordCategories();
        if (!config.asr_hotwords.empty()) {
            for (auto& category : config.hotword_categories) {
                if (category.name.empty()) {
                    category.words = config.asr_hotwords;
                    break;
                }
            }
        }
    }
    // 活跃分类无效时回退第一个分类（默认分类）。
    if (!FindHotwordCategory(config, config.active_hotword_category)) {
        config.active_hotword_category =
            config.hotword_categories.empty() ? std::string() : config.hotword_categories.front().name;
    }
    // 强制对齐投影：asr_hotwords = 活跃分类 words。
    if (const auto* active = FindHotwordCategory(config, config.active_hotword_category)) {
        config.asr_hotwords = active->words;
    } else {
        config.asr_hotwords.clear();
    }
}

std::string ApplyHotwordCorrections(
    const std::string& text,
    const std::map<std::string, std::string>& corrections) {
    if (corrections.empty() || text.empty()) return text;
    // 从左到右单遍扫描：每个位置查所有错误文本是否命中，命中即替换并跳过替换
    // 结果（防 A->B、B->C 链式循环）。热词库规模（百级）× 文本长度（百级）在
    // 最终文本产出路径上开销可接受。
    std::string result;
    result.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        bool replaced = false;
        for (const auto& [wrong, right] : corrections) {
            if (wrong.empty() || wrong.size() > text.size() - i) continue;
            if (text.compare(i, wrong.size(), wrong) == 0) {
                result += right;
                i += wrong.size();
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            result += text[i];
            ++i;
        }
    }
    return result;
}

} // namespace voicestick
