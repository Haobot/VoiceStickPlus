#include "win32_app.h"

#include "asr_client_win.h"
#include "asr_client_tencent.h"
#include "ble_central_win.h"
#include "focus_text_reader.h"
#include "feedback_wake.h"
#include "hotword_extractor.h"
#include "hotword_selector.h"  // ValidateHotword（B14 统一口径）
#include "license_runtime.h"
#include "local_asr_client_win.h"
#include "machine_guid_win.h"
#ifdef VOICESTICK_LOCAL_REFINE_ENABLED
#include "llama_cpp_engine.h"
#include "local_refinement_client.h"
#endif
#include "localization.h"
#include "log.h"
#include "llm_refinement_client.h"
#include "mic_mode_hotkey.h"
#include "push_to_talk_key.h"
#include "resource.h"
#include "wasapi_mic_capture.h"

#include <Shellapi.h>
#include <commdlg.h>
#include <tlhelp32.h>
#include <winsparkle.h>
#include <winrt/base.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <optional>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "win32_app_util.h"
namespace voicestick {

namespace {

constexpr UINT kTrayCallbackMessage = WM_APP + 1;
constexpr UINT kUiDispatchMessage = WM_APP + 2;
constexpr UINT kMenuRestore = 1001;
constexpr UINT kMenuSettings = 1002;
constexpr UINT kMenuQuit = 1005;
constexpr UINT kMenuPairScan = 1006;
constexpr UINT kMenuCheckAppUpdates = 1008;
constexpr UINT kMenuAirMouseTuning = 1007;
constexpr UINT kMenuHoldToTalk = 1009;
constexpr UINT kMenuClickToTalk = 1010;
constexpr UINT kMenuAutoEnter = 1011;
constexpr UINT kMenuLaunchAtLogin = 1014;
constexpr UINT kMenuRelaunchElevated = 1015;
constexpr UINT kMenuSelectionHotword = 1016;
constexpr UINT kMenuFeedback = 1017;
constexpr UINT kMenuOutputFocusedApp = 1012;
constexpr UINT kMenuOutputSubtitle = 1013;
constexpr UINT kMenuForgetBase = 2100;
constexpr UINT kMenuForgetEnd = 2199;
constexpr UINT kMenuUpdateFirmwareBase = 2200;
constexpr UINT kMenuUpdateFirmwareEnd = 2299;
constexpr UINT kMenuThemeColorBase = 2300;
constexpr UINT kMenuThemeColorEnd = 2899;
constexpr UINT kMenuThemeSizeBase = 2900;
constexpr UINT kMenuThemeSizeEnd = 3399;
constexpr UINT kMenuOverlayPositionBase = 3400;
constexpr UINT kMenuOverlayPositionEnd = 3999;
constexpr UINT kMenuTranslationBase = 4000;
constexpr UINT kMenuTranslationEnd = 5799;
constexpr UINT kMenuUpdateFirmwareFromFileBase = 5900;
constexpr UINT kMenuUpdateFirmwareFromFileEnd = 5999;
// 设备级编码器设置入口：每设备一项（kMenuEncoderSettingsBase + 设备索引）。
constexpr UINT kMenuEncoderSettingsBase = 6000;
constexpr UINT kMenuEncoderSettingsEnd = 6199;
// 设备级电池电压监测入口：每设备一项（kMenuBatteryMonitorBase + 设备索引，仅连接设备显示）。
constexpr UINT kMenuBatteryMonitorBase = 6400;
constexpr UINT kMenuBatteryMonitorEnd = 6599;
// 设备级交互设置入口：每设备一项（kMenuInteractionSettingsBase + 设备索引）。
constexpr UINT kMenuInteractionSettingsBase = 6200;
constexpr UINT kMenuInteractionSettingsEnd = 6399;
// 设备级遥控器设置入口：每设备一项（kMenuRemoteSettingsBase + 设备索引，仅小米遥控器显示）。
constexpr UINT kMenuRemoteSettingsBase = 6600;
constexpr UINT kMenuRemoteSettingsEnd = 6699;
// 设备级按键映射入口：每设备一项（kMenuXiaomiKeymapBase + 设备索引，仅小米遥控器显示）。
constexpr UINT kMenuXiaomiKeymapBase = 6700;
constexpr UINT kMenuXiaomiKeymapEnd = 6799;
// 设备级麦克风模式复选框：每设备一项（kMenuMicModeBase + 设备索引）。
constexpr UINT kMenuMicModeBase = 6800;
constexpr UINT kMenuMicModeEnd = 6899;
// 设备级主页图标替换入口：每设备两项（更换 / 恢复默认，仅 StickS3 且已连接显示）。
constexpr UINT kMenuHomeIconBase = 7100;
constexpr UINT kMenuHomeIconEnd = 7199;
constexpr UINT kMenuHomeIconResetBase = 7200;
constexpr UINT kMenuHomeIconResetEnd = 7299;
constexpr UINT kMenuOptionsPerDevice = 24;
constexpr UINT kMenuTranslationsPerDevice = 24;
constexpr UINT kMenuHotkeyEnabled = 5801;
constexpr UINT kMenuHotkeyCustom = 5802;
// 按住说话热键（本地语音识别 [local_asr].push_to_talk_key）设置入口。
constexpr UINT kMenuLocalMicHotkey = 5803;
constexpr UINT kMenuHotkeyBase = 5810;
constexpr UINT kMenuHotkeyEnd = 5899;
// COM 口固件烧录工具入口（VoiceStickFlash.exe），菜单 ID 新段 7000 起。
constexpr UINT kMenuFlashTool = 7000;
// 语料标记工具入口（内嵌页面经浏览器打开，音频从调试音频目录运行时加载）。
constexpr UINT kMenuCorpusTool = 7001;

struct HotkeyPreset {
    const char* name;
    const wchar_t* display_name;
};

constexpr HotkeyPreset kHotkeyPresets[] = {
    {"Alt+X", L"Alt + X"},
    {"Win+Alt+X", L"Win + Alt + X"},
    {"Ctrl+Alt+X", L"Ctrl + Alt + X"},
};

#ifndef VOICESTICK_APPCAST_URL
// 国内 COS 分发面（Doc/Rfc/tencent-cos-domestic-distribution-2026-09-09.md）：
// WinSparkle 仅支持单一 appcast URL，不做运行时回退；github.io feed 由 deploy workflow 继续更新兜底
#define VOICESTICK_APPCAST_URL "https://dl.davenger.cloud/appcast.xml"
#endif


std::wstring CurrentExecutableCommand() {
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    while (length == path.size()) {
        path.resize(path.size() * 2);
        length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    }
    if (length == 0) return {};
    path.resize(length);
    return L"\"" + path + L"\"";
}

// exe 所在目录（无引号）：相对资源路径（本机麦克风模型目录等）的解析基准。
std::wstring CurrentExecutableDir() {
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    while (length == path.size()) {
        path.resize(path.size() * 2);
        length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    }
    if (length == 0) return {};
    path.resize(length);
    return std::filesystem::path(path).parent_path().wstring();
}

// 探测前台窗口所属进程是否高于本进程完整性：asInvoker（Medium）对 High 进程
// OpenProcess(PROCESS_QUERY_INFORMATION) 返回 ERROR_ACCESS_DENIED，借此判断 UIPI 隔离。
// 进程名用 Toolhelp32 快照获取（不依赖对目标进程二次 OpenProcess，免受其 DACL 影响）。
class Win32ForegroundProcessProbe : public IForegroundProcessProbe {
public:
    // 语音编辑（Doc/Plan/voice-edit-commands.md §6.1/§6.2）：记录并校验注入目标前台
    // 窗口身份（HWND + 进程 exe 名）。两次读取间若前台变化，L0 会按不一致拒绝（安全方向）。
    std::uintptr_t ForegroundWindow() override {
        return reinterpret_cast<std::uintptr_t>(GetForegroundWindow());
    }

    std::string ForegroundProcessName() override {
        const HWND foreground = GetForegroundWindow();
        if (!foreground) return {};
        DWORD pid = 0;
        GetWindowThreadProcessId(foreground, &pid);
        if (pid == 0) return {};
        return Utf8FromUtf16(ProcessExeNameByPid(pid));
    }

    bool IsForegroundHigherIntegrity(std::wstring& process_name) override {
        const HWND foreground = GetForegroundWindow();
        if (!foreground) return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(foreground, &pid);
        if (pid == 0) return false;
        // QUERY_INFORMATION(0x0400) 对同会话同级进程默认放行；失败且 ACCESS_DENIED 提示对方更高 IL。
        const HANDLE handle = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, pid);
        if (handle) {
            CloseHandle(handle);
            return false;
        }
        if (GetLastError() != ERROR_ACCESS_DENIED) return false;
        process_name = ProcessExeNameByPid(pid);
        return true;
    }

private:
    static std::wstring ProcessExeNameByPid(DWORD pid) {
        const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return L"(unknown)";
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        std::wstring name = L"(unknown)";
        if (Process32FirstW(snap, &entry)) {
            do {
                if (entry.th32ProcessID == pid) {
                    name = entry.szExeFile;
                    break;
                }
            } while (Process32NextW(snap, &entry));
        }
        CloseHandle(snap);
        return name;
    }
};



// 本机显示名（网关目标表用，P1）：Windows 计算机名转 UTF-8，按固件侧
// GATEWAY_TARGET_NAME_MAX(24) 截断到 23 字节，避免被固件判为超长丢弃。
// 定义在文件前部：协调器创建处（约 line 508）就要用它注入。
std::string LocalHostNameForGatewayTarget() {
    wchar_t buffer[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD size = static_cast<DWORD>(std::size(buffer));
    if (!GetComputerNameW(buffer, &size) || size == 0) {
        return "Windows PC";
    }
    auto name = Utf8FromUtf16(std::wstring_view(buffer, size));
    if (name.size() > 23) {
        name.resize(23);
    }
    return name;
}

std::wstring FormatText(std::wstring text, std::initializer_list<std::wstring> values) {
    for (const auto& value : values) {
        const auto pos = text.find(L"%s");
        if (pos == std::wstring::npos) break;
        text.replace(pos, 2, value);
    }
    return text;
}


std::wstring FirmwareIdentityText(const std::string& hardware, const std::string& version) {
    if (!hardware.empty() && !version.empty()) {
        return Utf16FromUtf8(hardware + " " + version);
    }
    if (!hardware.empty()) {
        return Utf16FromUtf8(hardware);
    }
    if (!version.empty()) {
        return L"Firmware " + Utf16FromUtf8(version);
    }
    return L"Firmware Unknown";
}

constexpr OverlayThemeColor kOverlayThemeColors[] = {
    OverlayThemeColor::kAuto,
    OverlayThemeColor::kWhite,
    OverlayThemeColor::kBlack,
    OverlayThemeColor::kPink,
    OverlayThemeColor::kGreen,
    OverlayThemeColor::kYellow,
    OverlayThemeColor::kBlue,
    OverlayThemeColor::kPurple,
};

constexpr OverlayThemeSize kOverlayThemeSizes[] = {
    OverlayThemeSize::kBig,
    OverlayThemeSize::kMedium,
    OverlayThemeSize::kSmall,
};

constexpr OverlayPosition kOverlayPositions[] = {
    OverlayPosition::kCenter,
    OverlayPosition::kBottomCenter,
    OverlayPosition::kTopLeft,
    OverlayPosition::kTopRight,
    OverlayPosition::kBottomLeft,
    OverlayPosition::kBottomRight,
};

struct TranslationTarget {
    const char* code;
    const wchar_t* name;
};

constexpr TranslationTarget kTranslationTargets[] = {
    {"en", L"English"},
    {"zh-Hans", L"Chinese (Simplified)"},
    {"zh-Hant", L"Chinese (Traditional)"},
    {"ja", L"Japanese"},
    {"ko", L"Korean"},
    {"ru", L"Russian"},
    {"fr", L"French"},
    {"de", L"German"},
    {"es", L"Spanish"},
    {"it", L"Italian"},
    {"pt", L"Portuguese"},
    {"nl", L"Dutch"},
    {"sv", L"Swedish"},
    {"pl", L"Polish"},
    {"tr", L"Turkish"},
    {"ar", L"Arabic"},
    {"hi", L"Hindi"},
    {"id", L"Indonesian"},
    {"vi", L"Vietnamese"},
    {"th", L"Thai"},
};

std::wstring LocalizedThemeColorName(OverlayThemeColor color, UiLanguage language) {
    if (language != UiLanguage::kSimplifiedChinese) return Utf16FromUtf8(OverlayThemeColorDisplayName(color));
    switch (color) {
    case OverlayThemeColor::kAuto: return L"自动";
    case OverlayThemeColor::kBlack: return L"黑色";
    case OverlayThemeColor::kPink: return L"粉色";
    case OverlayThemeColor::kGreen: return L"绿色";
    case OverlayThemeColor::kYellow: return L"黄色";
    case OverlayThemeColor::kBlue: return L"蓝色";
    case OverlayThemeColor::kPurple: return L"紫色";
    case OverlayThemeColor::kWhite:
    default:
        return L"白色";
    }
}

std::wstring LocalizedThemeSizeName(OverlayThemeSize size, UiLanguage language) {
    if (language != UiLanguage::kSimplifiedChinese) return Utf16FromUtf8(OverlayThemeSizeDisplayName(size));
    switch (size) {
    case OverlayThemeSize::kMedium: return L"中";
    case OverlayThemeSize::kSmall: return L"小";
    case OverlayThemeSize::kBig:
    default:
        return L"大";
    }
}

std::wstring LocalizedOverlayPositionName(OverlayPosition position, UiLanguage language) {
    if (language != UiLanguage::kSimplifiedChinese) return Utf16FromUtf8(OverlayPositionDisplayName(position));
    switch (position) {
    case OverlayPosition::kBottomCenter: return L"底部居中";
    case OverlayPosition::kTopLeft: return L"左上";
    case OverlayPosition::kTopRight: return L"右上";
    case OverlayPosition::kBottomLeft: return L"左下";
    case OverlayPosition::kBottomRight: return L"右下";
    case OverlayPosition::kCenter:
    default:
        return L"居中";
    }
}

std::wstring LocalizedTranslationTargetName(const TranslationTarget& target, UiLanguage language) {
    if (language != UiLanguage::kSimplifiedChinese) return target.name;
    const std::string_view code(target.code);
    if (code == "en") return L"英文";
    if (code == "zh-Hans") return L"简体中文";
    if (code == "zh-Hant") return L"繁体中文";
    if (code == "ja") return L"日文";
    if (code == "ko") return L"韩文";
    if (code == "ru") return L"俄文";
    if (code == "fr") return L"法文";
    if (code == "de") return L"德文";
    if (code == "es") return L"西班牙文";
    if (code == "it") return L"意大利文";
    if (code == "pt") return L"葡萄牙文";
    if (code == "nl") return L"荷兰文";
    if (code == "sv") return L"瑞典文";
    if (code == "pl") return L"波兰文";
    if (code == "tr") return L"土耳其文";
    if (code == "ar") return L"阿拉伯文";
    if (code == "hi") return L"印地文";
    if (code == "id") return L"印尼文";
    if (code == "vi") return L"越南文";
    if (code == "th") return L"泰文";
    return target.name;
}


} // namespace

// 升级首启解绑标记（方案 2，见 Win32App 构造函数内的消费点）：MSI 每次安装/
// 升级经 SeedUnpairSticks CustomAction 写入，app 首启消费后删除。键路径与
// 卸载清理（RemoveUserDataExec）的 TenClass\VoiceStick 同根，卸载时一并移除。
namespace {
constexpr wchar_t kSeedUnpairFlagKey[] = L"Software\\TenClass\\VoiceStick";
constexpr wchar_t kSeedUnpairFlagName[] = L"SeedUnpairSticks";

bool ReadSeedUnpairSticksFlag() {
    DWORD value = 0;
    DWORD size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, kSeedUnpairFlagKey, kSeedUnpairFlagName,
                        RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS &&
           value != 0;
}

void DeleteSeedUnpairSticksFlag() {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kSeedUnpairFlagKey, kSeedUnpairFlagName);
}

// 待解绑地址清单（REG_SZ，逗号分隔十进制地址）：OS 侧解绑的持久待办。
// MSI 标记只表示「本次升级需要清 StickS3 配对」，消费后即删；地址清单由 app
// 维护到 OS 解绑真正完成为止（后台执行可能跨越本次进程生命周期）。
constexpr wchar_t kSeedUnpairPendingName[] = L"SeedUnpairPendingAddresses";

std::vector<std::uint64_t> ReadSeedUnpairPendingAddresses() {
    std::vector<std::uint64_t> out;
    wchar_t buf[1024] = {};
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, kSeedUnpairFlagKey, kSeedUnpairPendingName,
                     RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) {
        return out;
    }
    std::wstring raw(buf);
    std::size_t pos = 0;
    while (pos < raw.size()) {
        const std::size_t comma = raw.find(L',', pos);
        const std::wstring token = raw.substr(
            pos, comma == std::wstring::npos ? std::wstring::npos : comma - pos);
        if (!token.empty()) {
            try {
                out.push_back(std::stoull(token));
            } catch (...) {
                // 坏段跳过（手工改动防御），不阻断其余地址。
            }
        }
        if (comma == std::wstring::npos) break;
        pos = comma + 1;
    }
    return out;
}

void WriteSeedUnpairPendingAddresses(const std::vector<std::uint64_t>& addresses) {
    std::wstring raw;
    for (std::size_t i = 0; i < addresses.size(); i++) {
        if (i > 0) raw += L',';
        raw += std::to_wstring(addresses[i]);
    }
    RegSetKeyValueW(HKEY_CURRENT_USER, kSeedUnpairFlagKey, kSeedUnpairPendingName,
                    REG_SZ, raw.c_str(),
                    static_cast<DWORD>((raw.size() + 1) * sizeof(wchar_t)));
}

void DeleteSeedUnpairPendingAddresses() {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kSeedUnpairFlagKey, kSeedUnpairPendingName);
}
} // namespace

Win32App* Win32App::active_instance_ = nullptr;

Win32App::Win32App(HINSTANCE instance) : instance_(instance), config_(AppConfig::Load()) {
    active_instance_ = this;    LogApp("Config loaded from: " + AppConfig::ConfigPath().string() +
           " portable_mode=" + std::string(config_.portable_mode ? "true" : "false") +
           " provider=" + AsrProviderName(config_.asr_provider));
    LogApp("local_asr boot: enabled=" + std::string(config_.local_asr.enabled ? "true" : "false") +
           " models_dir=" + config_.local_asr.models_dir +
           " ptt=" + config_.local_asr.push_to_talk_key);
    if (config_.asr_provider == AsrProvider::kTencent) {
        LogApp("Tencent config appid=" + config_.tencent_appid +
               " secret_id=" + config_.tencent_secret_id.substr(0, 8) + "..." +
               " secret_key_len=" + std::to_string(config_.tencent_secret_key.size()));
    }
    // 升级首启解绑（方案 2）：MSI 升级安装写入标记 → 此处解除所有 StickS3 的
    // OS 级配对并清本地配对条目，让下次绑定从干净状态开始；小米遥控器条目
    // 保留（其 OS bond 承载 HOGP 按键直通，解绑会弄死按键，绝不可动）。
    // 必须在 paired_device_ids_/device_info_map_ 同步与 BLE 协调器创建之前
    // 完成，避免旧配对参与首轮自动重连。解绑失败保留标记，下次启动重试
    //（按地址匹配，无系统配对记录的地址按已清除处理，天然幂等）。
    if (ReadSeedUnpairSticksFlag()) {
        std::vector<std::uint64_t> stick_addresses;
        std::vector<std::string> stick_ids;
        for (const auto& entry : config_.paired_devices) {
            if (entry.hardware != kHardwareXiaomiRemote2Pro && entry.bluetooth_address != 0) {
                stick_addresses.push_back(entry.bluetooth_address);
                stick_ids.push_back(entry.device_id);
            }
        }
        LogApp("seed unpair: flag present, " + std::to_string(stick_addresses.size()) +
               " StickS3 device(s) to clear");
        for (const auto& device_id : stick_ids) {
            // 内部含 Save() 与 per-device 配置段清理；此时协调器尚未创建，
            // 无需会话侧清理。本地条目即时清除 → BLE 协调器拿到干净的配对
            // 列表，启动后直接进配对引导（升级后绑定流畅的关键）。
            config_.RemovePairedDevice(device_id);
            LogApp("seed unpair: forgot " + device_id);
        }
        // OS 侧解绑移交后台（WinRT 枚举冷启动可达 15s+ 且不可预测，实测同步
        // 等待两轮分别 15s/45s 超时——不能阻塞启动路径）。地址并入持久待办
        // 清单，coordinator 创建后逐个消费；进程中途退出由下次启动续做。
        auto pending = ReadSeedUnpairPendingAddresses();
        for (const auto& address : stick_addresses) {
            if (std::find(pending.begin(), pending.end(), address) == pending.end()) {
                pending.push_back(address);
            }
        }
        WriteSeedUnpairPendingAddresses(pending);
        DeleteSeedUnpairSticksFlag();
    }
    seed_unpair_pending_ = ReadSeedUnpairPendingAddresses();
    if (!seed_unpair_pending_.empty()) {
        LogApp("seed unpair: " + std::to_string(seed_unpair_pending_.size()) +
               " OS bond(s) pending removal (background)");
    }
    paired_device_ids_ = config_.paired_device_ids;
    for (const auto& entry : config_.paired_devices) {
        if (entry.device_id.empty()) continue;
        if (!entry.hardware.empty() || !entry.firmware_version.empty()) {
            device_info_map_[entry.device_id] = DeviceInfo{
                entry.device_id,
                entry.hardware,
                entry.firmware_version,
            };
        }
    }
}

Win32App::~Win32App() {
    active_instance_ = nullptr;
}

int Win32App::Run() {
    try {
        LogLine("VoiceStickApp starting");
        ui_thread_id_ = GetCurrentThreadId();
        LogLine("Creating main window");
        if (!CreateWindowInternal()) {
            LogLine("CreateWindowInternal failed");
            return 1;
        }
        LogLine("Main window created");

        RegisterTaskbarMessage();
        AddTrayIcon();
        if (!config_.portable_mode) {
            try {
                SyncLaunchAtLogin();
            } catch (const std::exception& error) {
                LogLine(std::string("Launch at login sync skipped: ") + error.what());
            }
        } else {
            LogLine("Portable mode — skipping launch-at-login registration");
        }
        // 根据配置启用划词监测（默认关闭）。
        SyncSelectionHotword();

        if (!config_.portable_mode) {
            LogLine("Initializing WinSparkle");
            win_sparkle_set_appcast_url(VOICESTICK_APPCAST_URL);
            // 自带定时检查改为手动驱动：did_find_update 无 UI 回调链让我们能以托盘
            // 气泡（可点击）代替 WinSparkle 默认的静默后台下载/弹窗节奏。首查延迟
            // 30s 避开启动带宽争抢，此后每 24h 静默检查一次（见 WM_TIMER 104）。
            win_sparkle_set_automatic_check_for_updates(0);
            win_sparkle_set_did_find_update_callback(&WinSparkleFoundUpdateBridge);
            // 更新安装链：先探询可关闭，再请求优雅退出（托盘清理+协调器 Shutdown），
            // 应用退出后 WinSparkle 等安装器完成并自动重启新版本。
            win_sparkle_set_can_shutdown_callback(&WinSparkleCanShutdownBridge);
            win_sparkle_set_shutdown_request_callback(&WinSparkleShutdownRequestBridge);
            win_sparkle_init();
            SetTimer(hwnd_, kAppUpdateSilentCheckTimerId, kAppUpdateFirstCheckDelayMs, nullptr);
            LogLine("WinSparkle initialized");
        } else {
            LogLine("Portable mode — skipping WinSparkle init");
        }
        // 固件 manifest 周期检查：每 12h 静默拉取；已连接设备落后时协调器发气泡。
        SetTimer(hwnd_, kFirmwarePeriodicCheckTimerId, kFirmwarePeriodicCheckIntervalMs, nullptr);

        LogLine("Creating BLE coordinator");
        auto ble = std::make_unique<BleCentralWin>(config_.paired_device_ids, hwnd_);
        ble_central_ = ble.get();

        // 方案 2 升级解绑的 OS 侧收尾：待办地址逐个解除 Windows 配对（复用
        // 「忘记设备」的 UnpairOsBondAsync，幂等——系统无该地址记录按成功）。
        // 全程后台，不阻塞启动；全部完成后把失败子集写回持久待办（空则删），
        // 进程中途退出/回调未派发时待办保留，下次启动续做。remote 拒绝或
        // rolled keys 的特例见 UnpairOsBondAsync 注释（升级解绑场景无在连
        // 会话，无此分支）。
        if (!seed_unpair_pending_.empty()) {
            LogLine("seed unpair: removing " + std::to_string(seed_unpair_pending_.size()) +
                    " OS bond(s) in background");
            const auto failed = std::make_shared<std::vector<std::uint64_t>>();
            const auto remaining =
                std::make_shared<std::atomic<std::size_t>>(seed_unpair_pending_.size());
            for (const auto& address : seed_unpair_pending_) {
                ble_central_->UnpairOsBondAsync(
                    std::to_string(address), address,
                    [this, failed, remaining, address](bool ok) {
                        if (!ok) failed->push_back(address);
                        if (remaining->fetch_sub(1) == 1) {
                            if (failed->empty()) {
                                DeleteSeedUnpairPendingAddresses();
                                LogApp("seed unpair: all OS bonds removed");
                            } else {
                                WriteSeedUnpairPendingAddresses(*failed);
                                LogApp("seed unpair: " + std::to_string(failed->size()) +
                                       " bond(s) failed, kept for retry");
                            }
                            seed_unpair_pending_.clear();
                        }
                    });
            }
        }

        // 小米遥控器接线：MIC_OPEN 时刻写入原子量供 F5 抑制钩子消费；ATVV 会话
        // Options 在会话创建时（UI 线程）从 config_ 现取，配置热更对新连接生效。
        ble->SetXiaomiMicOpenSink(&xiaomi_last_mic_open_ms_);
        ble->SetXiaomiSessionOptionsResolver([this](const std::string& device_id) {
            XiaomiAtvvSession::Options options;
            const auto& xiaomi = config_.XiaomiSettingsForDevice(device_id);
            options.gain_db = xiaomi.gain_db;
            options.double_click_window_ms = xiaomi.double_click_ms;
            options.hpf = xiaomi.hpf;
            options.agc = xiaomi.agc;
            options.interaction_mode =
                config_.OutputProfileForDevice(device_id).target ==
                        OutputTarget::kWechatInputMethod
                    ? config_.wechat_input_method.trigger_mode
                    : config_.interaction_mode;
            // 方案 A：wechat 点按触发 + 按住式输入法（WeType）——语音键折叠为
            // click toggle（音频弃用，改由本机麦克风供给）。
            options.wechat_click_toggle =
                config_.OutputProfileForDevice(device_id).target ==
                    OutputTarget::kWechatInputMethod &&
                config_.wechat_input_method.trigger_mode == InteractionMode::kClickToTalk &&
                config_.wechat_input_method.EffectiveSessionModel() == InteractionMode::kHoldToTalk;
            return options;
        });

        // 根据 asr_provider 创建对应的 ASR 客户端
        auto make_asr = [](const AppConfig& cfg) -> std::unique_ptr<AsrClient> {
            LogApp("make_asr: provider=" + AsrProviderName(cfg.asr_provider) +
                   " appid=" + cfg.tencent_appid);
            if (cfg.asr_provider == AsrProvider::kTencent) {
                LogApp("make_asr: creating AsrClientTencent");
                return std::make_unique<AsrClientTencent>(cfg);
            }
            LogApp("make_asr: creating AsrClientWin");
            return std::make_unique<AsrClientWin>(cfg);
        };

        coordinator_ = std::make_unique<VoiceStickCoordinator>(
            config_,
            std::move(ble),
            make_asr(config_),
            this,
            &input_injector_,
            [make_asr](const AppConfig& config) {
                return make_asr(config);
            });
        // P0-3：ASR/精修/翻译完成回调统一封送回 UI 线程再进入协调器状态机。
        // DispatchToUi 在 UI 线程内联执行，非 UI 线程 PostMessage 到消息循环。
        coordinator_->SetUiDispatcher([this](std::function<void()> action) {
            DispatchToUi(std::move(action));
        });
        // P1 目标表：注入本机显示名（主机名）。实际发送在协调器的「设备已连接」回调里
        //（那时会话才 ready——gateway_status 帧先于 ready 到达，提前发会被丢弃）。
        coordinator_->SetLocalHostName(LocalHostNameForGatewayTarget());
#ifdef VOICESTICK_LICENSE_ENABLED
        // 离线授权运行时：授权状态装配（设备 ID + MachineGuid + config）与
        // 试用锚点/last_seen 持久化。config 取 Win32App::config_ 地址——
        // 设置保存/引导完成时的 move 赋值不改变该对象地址，指针不悬垂。
        // 默认不编译（VOICESTICK_ENABLE_LICENSE=OFF）：runtime 恒空，授权闸
        // 不装配（协调器默认放行），last_seen 定时器回调按空指针短路。
        license_runtime_ = std::make_unique<LicenseRuntime>(&config_, coordinator_.get());
#endif
        LogLine("Starting coordinator");
        coordinator_->on_air_mouse_active_changed = [this](bool active) {
            // 有设备进入体感时启动 60Hz 定时器驱动 AirMouseTick；全部退出时停止。
            if (active && !air_mouse_timer_active_) {
                SetTimer(hwnd_, kAirMouseTimerId, kAirMouseTickIntervalMs, nullptr);
                air_mouse_timer_active_ = true;
            } else if (!active && air_mouse_timer_active_) {
                KillTimer(hwnd_, kAirMouseTimerId);
                air_mouse_timer_active_ = false;
            }
        };
        coordinator_->on_encoder_rotate_pending_changed = [this](bool pending) {
            // 慢速注入挂起时启动 30ms 定时器驱动 EncoderRotateTick 到期冲刷；清空后停止。
            if (pending && !encoder_rotate_pending_timer_active_) {
                SetTimer(hwnd_, kEncoderRotatePendingTimerId, kEncoderRotatePendingTickMs, nullptr);
                encoder_rotate_pending_timer_active_ = true;
            } else if (!pending && encoder_rotate_pending_timer_active_) {
                KillTimer(hwnd_, kEncoderRotatePendingTimerId);
                encoder_rotate_pending_timer_active_ = false;
            }
        };
        // 网关按键沿（P1 隧道融合）：软件路由键的 gateway_key 事件 → keymap hook
        // 查映射注入（主线程：BLE 状态事件已在 UI 线程派发）。未挂载时丢弃
        //（无映射配置则路由本不应为 software）。
        coordinator_->on_gateway_key = [this](const std::string& key, bool pressed) {
            if (xiaomi_keymap_hook_) {
                xiaomi_keymap_hook_->OnGatewayKeyEdge(key, pressed);
            }
        };
        // power_log 分片路由到电池电压监测窗口（UI 线程回调，窗口未开时丢弃）。
        coordinator_->on_power_log_fragment = [this](std::string device_id,
                                                     PowerLogFragment fragment) {
            if (battery_monitor_dialog_) {
                battery_monitor_dialog_->OnPowerLogFragment(device_id, fragment);
            }
        };
        // 供电态（USB）自动关机开关状态：缓存最新值 + 路由到监测窗口勾选框。
        coordinator_->on_power_mgmt_state = [this](std::string device_id, bool usb_auto_off) {
            usb_auto_off_state_[device_id] = usb_auto_off;
            if (battery_monitor_dialog_) {
                battery_monitor_dialog_->OnPowerMgmtState(device_id, usb_auto_off);
            }
        };
        // 智能热词管理：协调器后台线程自动切换分类/逐出回收后回传配置拷贝。仅
        // 同步本地副本，严禁调用 UpdateConfig/ApplyUpdatedConfig（会取消进行中会话）。
        coordinator_->on_config_mutated = [this](AppConfig cfg) {
            DispatchToUi([this, cfg = std::move(cfg)]() mutable {
                config_ = cfg;
                // 设置页打开期间后台自动切换/逐出/回收：同步热词区显示
                // （对话框持有 config 快照，不自动感知外部变更）。
                if (settings_dialog_) {
                    settings_dialog_->SyncExternalHotwordConfig(cfg);
                }
            });
        };
        // 注入前台进程完整性探测：asInvoker 实例在微信等高权限前台按下设备键时气泡提醒提权。
        // 语音编辑（Doc/Plan/voice-edit-commands.md）复用同一探针的前台窗口/进程身份做 L0。
        coordinator_->SetForegroundProbe(std::make_unique<Win32ForegroundProcessProbe>());
        // 注入焦点输入框 UIA 读取（语音编辑 L1 目标校验；仅 UI 线程调用，COM STA）。
        coordinator_->SetFocusTextReader(CreateFocusTextReader());
        // 注入 targeted 编辑平台出口（UIA TextRange 精确选区 + 读回 + 末尾光标；
        // 仅 UI 线程调用，COM STA）。
        coordinator_->SetTargetedFieldEditor(CreateTargetedFieldEditor());
        // 注入剪贴板回读通道（微信 4.x MMUI 等不暴露 UIA 的自绘编辑框兜底；
        // 仅 UI 线程调用，内部 SendInput Ctrl+A/C，读完恢复剪贴板并取消选区）。
        coordinator_->SetClipboardFieldReader(CreateClipboardFieldReader());
#ifdef VOICESTICK_LOCAL_ASR_ENABLED
        // 本机麦克风模式（[local_asr]，Doc/Plan/local-mic-mode.md）：安装 WASAPI
        // 采集器 + 本地 SenseVoice ASR 与按住说话热键。模型缺失不在启动期报错
        // ——首次会话 LocalAsrClient::Start 失败走既有 ASR 错误路径如实提示。
        SyncLocalMicRuntime();
#endif
        coordinator_->Start();
        LogLine("Coordinator started");

        // 离线授权（Doc/Plan/offline-license-activation.md）：首次启用本地识别
        // 立即写试用锚点；启动即推进 last_seen（防时钟回拨基准），此后每 6h 定时推进。
        if (license_runtime_) {
            license_runtime_->EnsureTrialAnchor();
            license_runtime_->AdvanceLastSeen();
            license_runtime_->LogStatus("startup");
        }
        SetTimer(hwnd_, kLicenseLastSeenTimerId, kLicenseLastSeenIntervalMs, nullptr);

        f5_suppressor_ = std::make_unique<VoiceF5Suppressor>();
        SyncF5Suppressor();
        xiaomi_keymap_hook_ = std::make_unique<XiaomiKeymapHook>();
        SyncXiaomiKeymapHook();

        LogLine("Initializing global hotkey");
        global_hotkey_ = std::make_unique<GlobalHotkeyWin>(hwnd_);
        global_hotkey_->on_pressed = [this] {
            if (coordinator_) coordinator_->HandleGlobalHotkeyPressed();
        };
        global_hotkey_->on_released = [this] {
            if (coordinator_) coordinator_->HandleGlobalHotkeyReleased();
        };
        if (config_.global_hotkey_enabled) {
            if (!global_hotkey_->Register(config_.global_hotkey)) {
                LogLine("Global hotkey registration failed, hotkey conflict or invalid");
                if (config_.debug_audio_cache) {
                    const auto language = EffectiveUiLanguage(config_.ui_language);
                    ShowNotification(Tr(StringId::kNotificationHotkeyConflictTitle, language),
                                     config_.global_hotkey + " " + Tr(StringId::kNotificationHotkeyConflictBody, language));
                }
                SetStatus("Hotkey registration failed: " + config_.global_hotkey + " (conflict)");
            } else {
                LogLine("Global hotkey registered: " + config_.global_hotkey);
                SetStatus("Global hotkey: " + config_.global_hotkey);
            }
        } else {
            LogLine("Global hotkey disabled by config");
        }

        // 手动输 ID 配对的 RC 设备（PairDeviceByManualId 存的 entry hardware 为空）在
        // 重启后首轮会按 StickS3 连接序列直连并失败（对端无 VoiceStick GATT 服务）；
        // 随后广告包在 HandleAdvertisement 按名称/ATVV UUID 重新分类，以正确类别重连
        // 并把 hardware 落盘自愈。属可自愈的边缘场景，仅注释说明，不做启动期特殊处理。
        for (const auto& entry : config_.paired_devices) {
            if (entry.bluetooth_address != 0) {
                const bool is_xiaomi = entry.hardware == kHardwareXiaomiRemote2Pro;
                LogLine("Queueing paired device connect " +
                        std::string(is_xiaomi ? "RC-" : "VS-") + entry.device_id);
                coordinator_->ConnectPairedDevice(entry.device_id, entry.bluetooth_address,
                                                 entry.address_kind, entry.name,
                                                 is_xiaomi ? DeviceClass::kXiaomiRemote2Pro
                                                           : DeviceClass::kStickS3);
            }
        }

        LogLine("Checking onboarding");
        if (!ShowOnboardingIfNeeded()) {
            LogLine("Onboarding did not complete; exiting");
            ShutdownAndQuit();
            win_sparkle_cleanup();
            RemoveTrayIcon();
            return 0;
        }
        LogLine("Startup complete; entering message loop");

        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        win_sparkle_cleanup();
        RemoveTrayIcon();
        return static_cast<int>(message.wParam);
    } catch (const winrt::hresult_error& error) {
        LogLine("Fatal WinRT error: hr=" + std::to_string(static_cast<std::int32_t>(error.code())) +
                " message=" + winrt::to_string(error.message()));
    } catch (const std::exception& error) {
        LogLine(std::string("Fatal exception: ") + error.what());
    } catch (...) {
        LogLine("Fatal unknown exception");
    }
    RemoveTrayIcon();
    return 1;
}

void Win32App::SetStatus(const std::string& status) {
    DispatchToUi([this, status] {
        status_ = status;
        RebuildTooltip();
    });
}

void Win32App::SetConnectedDevices(const std::vector<ConnectedDevice>& devices) {
    DispatchToUi([this, devices] {
        connected_devices_ = devices;
        if (pair_device_dialog_) pair_device_dialog_->SetConnectedDevices(devices);
        // 连接集合变化会影响「网关是否活跃」（网关设备可能刚连上/刚断开）。
        SyncGatewayModeSuppression();
        UpdateTrayIcon();
        // 授权状态依赖已连接设备列表：连接集合变化时记录一次（启动时设备未连，
        // 日志会误导为 expired/trial——此处的记录才是带设备的真实状态）。
        if (license_runtime_ && last_logged_device_ids_ != devices) {
            last_logged_device_ids_ = devices;
            license_runtime_->LogStatus("devices_changed");
        }
        // 电池电压监测窗口：监测中链路断开时转入等待重连（设备端 power_log
        // 持续记录，数据不丢）；设备重新在线（GATT 已就绪）时恢复增量续传。
        if (battery_monitor_dialog_) {
            bool monitor_device_connected = false;
            for (const auto& dev : devices) {
                if (battery_monitor_dialog_->IsSameDevice(dev.id)) {
                    monitor_device_connected = true;
                    break;
                }
            }
            if (monitor_device_connected) {
                battery_monitor_dialog_->NotifyDeviceReconnected();
            } else {
                battery_monitor_dialog_->NotifyAllDisconnected();
            }
        }
        // 命令行 --control 自启动场景：连上设备后补发控制帧。
        if (pending_raw_control_.has_value() && !connected_devices_.empty()) {
            const auto json = *pending_raw_control_;
            pending_raw_control_.reset();
            ApplyRawControl(json);
        }
        // 命令行 --gateway-target 自启动场景：连上设备后补发目标选择。
        if (pending_gateway_target_.has_value() && !connected_devices_.empty()) {
            const bool self = *pending_gateway_target_;
            pending_gateway_target_.reset();
            ApplyGatewayTargetSelection(self);
        }
        // 命令行 --ota 自启动场景：连上设备后触发 pending 请求。
        if (pending_ota_request_ && !connected_devices_.empty()) {
            auto req = std::move(*pending_ota_request_);
            pending_ota_request_.reset();
            StartOtaFromFile(req.file_path, req.device_id);
        }
        // 小米 ATVV 会话泵：有小米遥控器连接时启动 50ms Tick 定时器，全部断开时停止。
        bool has_xiaomi = false;
        for (const auto& dev : devices) {
            if (dev.hardware == kHardwareXiaomiRemote2Pro) {
                has_xiaomi = true;
                break;
            }
        }
        if (has_xiaomi && !xiaomi_tick_timer_active_) {
            SetTimer(hwnd_, kXiaomiSessionTickTimerId, kXiaomiSessionTickMs, nullptr);
            xiaomi_tick_timer_active_ = true;
        } else if (!has_xiaomi && xiaomi_tick_timer_active_) {
            KillTimer(hwnd_, kXiaomiSessionTickTimerId);
            xiaomi_tick_timer_active_ = false;
        }
        // 连接集变化同步刷新 F5 钩子门控（连接态可见 RC 设备时也视为有小米）。
        SyncF5Suppressor();
        // 活跃 RC 设备可能变化（key_map 按活跃设备取覆盖），同步刷新映射钩子。
        SyncXiaomiKeymapHook();
    });
}

void Win32App::SetDeviceInfo(const DeviceInfo& info) {
    DispatchToUi([this, info] {
        LogLine("SetDeviceInfo VS-" + info.device_id +
                " hardware=" + (info.hardware.empty() ? "<empty>" : info.hardware) +
                " firmware=" + (info.firmware_version.empty() ? "<empty>" : info.firmware_version));
        device_info_map_[info.device_id] = info;
        if (pair_device_dialog_) {
            pair_device_dialog_->SetDeviceInfo(info);
        }
    });
}

void Win32App::ApplyRawControl(const std::string& json) {
    LogLine("ApplyRawControl " + json);
    if (!coordinator_) return;
    if (connected_devices_.empty()) {
        // 显式记一行：静默入队曾让一次验收误判为"命令没生效"（2026-09-20 真机）。
        LogLine("ApplyRawControl queued (no connected device yet)");
        pending_raw_control_ = json;  // 连上设备后由 SetConnectedDevices 补发
        return;
    }
    coordinator_->SendRawControl(json);
}

void Win32App::ApplyGatewayTargetSelection(bool self) {
    LogLine(std::string("ApplyGatewayTargetSelection ") + (self ? "self" : "clear"));
    if (!coordinator_) return;
    if (connected_devices_.empty()) {
        // 还没连上设备：记下待发，连上后由 SetConnectedDevices 补发（对齐 pending_ota 手法）。
        pending_gateway_target_ = self;
        return;
    }
    coordinator_->SelectGatewayTarget(self);
}

void Win32App::SetDeviceGatewayMode(const std::string& device_id, bool gateway) {
    DispatchToUi([this, device_id, gateway] {
        // device_info 尚未到达时先建条目（同 SetDeviceEncoderPresent 手法）。
        auto& info = device_info_map_[device_id];
        if (info.device_id.empty()) info.device_id = device_id;
        if (info.gateway_mode == gateway) return;
        info.gateway_mode = gateway;
        LogLine("SetDeviceGatewayMode VS-" + device_id +
                (gateway ? " mode=gateway (direct ATVV to remotes suppressed)"
                         : " mode=normal"));
        SyncGatewayModeSuppression();
    });
}

// 网关抑制态汇总：任一台已连接 StickS3 处于网关模式 ⇒ 配对对话框禁用遥控器行。
// 与 BleCentralWin::GatewayModeActiveLocked 同一判据（那边管自动连接，这边管 UI）。
void Win32App::SyncGatewayModeSuppression() {
    bool active = false;
    for (const auto& device : connected_devices_) {
        const auto it = device_info_map_.find(device.id);
        if (it != device_info_map_.end() && it->second.hardware != kHardwareXiaomiRemote2Pro &&
            it->second.gateway_mode) {
            active = true;
            break;
        }
    }
    if (pair_device_dialog_) {
        pair_device_dialog_->SetGatewayModeActive(active);
    }
}

void Win32App::SetDeviceEncoderPresent(const std::string& device_id, bool present) {
    DispatchToUi([this, device_id, present] {
        LogLine("SetDeviceEncoderPresent VS-" + device_id +
                " encoder_present=" + (present ? "true" : "false"));
        // device_info 可能因 MTU 截断解析失败而缺条目，这里按 device_id 兜底建条目。
        auto& info = device_info_map_[device_id];
        if (info.device_id.empty()) info.device_id = device_id;
        info.encoder_present = present;
    });
}

void Win32App::SetDeviceBattery(const std::string& device_id, int level_percent,
                                 bool charging, bool usb_powered) {
    DispatchToUi([this, device_id, level_percent, charging, usb_powered] {
        LogLine("SetDeviceBattery VS-" + device_id +
                " level=" + std::to_string(level_percent) +
                " charging=" + std::to_string(charging) +
                " usb=" + std::to_string(usb_powered));
        device_battery_map_[device_id] = {level_percent, charging, usb_powered};
        // 实时电池状态路由到监测窗口左上角的供电指示器（窗口未开时丢弃）。
        if (battery_monitor_dialog_) {
            battery_monitor_dialog_->OnBatteryStatus(device_id, level_percent, charging,
                                                      usb_powered);
        }
        UpdateTrayIcon();
    });
}

void Win32App::SetFirmwareInfo(const std::map<std::string, DeviceFirmwareInfo>& info_by_device_id) {
    DispatchToUi([this, info_by_device_id] {
        firmware_info_map_ = info_by_device_id;
    });
}

void Win32App::HandlePairingCompleted(const std::string& device_id, std::optional<DeviceInfo> info) {
    const bool is_xiaomi =
        (info && info->hardware == kHardwareXiaomiRemote2Pro) ||
        (pending_pairing_entry_ && pending_pairing_entry_->device_id == device_id &&
         BleProtocol::DeviceClassFromName(pending_pairing_entry_->name)
                 .value_or(DeviceClass::kStickS3) == DeviceClass::kXiaomiRemote2Pro);
    const char* id_prefix = is_xiaomi ? "RC-" : "VS-";
    LogLine("Pairing completed " + std::string(id_prefix) + device_id +
            (info && !info->firmware_version.empty()
                 ? " firmware=" + info->firmware_version
                 : " firmware=<unknown>"));
    if (pending_pairing_entry_ && pending_pairing_entry_->device_id == device_id) {
        if (info) {
            // hardware 仅在 device_info 实际携带时覆盖：PairDevice 已按设备类别
            // 写入兜底值，空 hardware 不得清掉它。
            if (!info->hardware.empty()) {
                pending_pairing_entry_->hardware = info->hardware;
            }
            pending_pairing_entry_->firmware_version = info->firmware_version;
        }
        config_.SavePairedDevice(*pending_pairing_entry_);
        pending_pairing_entry_.reset();
        paired_device_ids_ = config_.paired_device_ids;
        if (coordinator_) coordinator_->ConfirmPairedDeviceIds(config_.paired_device_ids);
        if (coordinator_) coordinator_->CheckFirmwareAfterPairing(device_id);
        LogLine("Confirmed paired device " + std::string(id_prefix) + device_id);
        // 配对完成即刻刷新 F5 钩子门控（新配对的小米遥控器无需等下次启动/热更）。
        SyncF5Suppressor();
        // 新配对的小米遥控器即刻生效其按键映射。
        SyncXiaomiKeymapHook();
    }
    std::string detail = std::string(id_prefix) + device_id + " paired";
    if (info && !info->hardware.empty()) detail += " (" + info->hardware + ")";
    if (info && !info->firmware_version.empty()) {
        detail += ", firmware " + info->firmware_version;
    }
    ShowNotification(Tr(StringId::kNotificationPairedTitle, EffectiveUiLanguage(config_.ui_language)), detail);
    RebuildTooltip();
}

void Win32App::SetPairingError(const std::string& device_id, const std::string& message) {
    DispatchToUi([this, device_id, message] {
        const bool is_xiaomi =
            pending_pairing_entry_ && pending_pairing_entry_->device_id == device_id &&
            BleProtocol::DeviceClassFromName(pending_pairing_entry_->name)
                    .value_or(DeviceClass::kStickS3) == DeviceClass::kXiaomiRemote2Pro;
        if (pending_pairing_entry_ && pending_pairing_entry_->device_id == device_id) {
            pending_pairing_entry_.reset();
        }
        if (pair_device_dialog_) pair_device_dialog_->SetPairingError(device_id, message);
        LogLine("Pairing error " + std::string(is_xiaomi ? "RC-" : "VS-") + device_id +
                ": " + message);
    });
}

void Win32App::ShowFirmwareUpdatePrompt(const std::string& device_id,
                                        const std::string& current_version,
                                        const std::string& latest_version,
                                        bool is_below_minimum) {
    DispatchToUi([this, device_id, current_version, latest_version, is_below_minimum] {
        const auto language = EffectiveUiLanguage(config_.ui_language);
        const auto message = FormatText(TrW(StringId::kFirmwareUpdatePromptBody, language),
                                        {Utf16(device_id), Utf16(current_version), Utf16(latest_version)});
        const int result = MessageBoxW(
            hwnd_,
            message.c_str(),
            TrW(is_below_minimum ? StringId::kFirmwareUpdatePromptTitleRequired
                                 : StringId::kFirmwareUpdatePromptTitleAvailable,
                language).c_str(),
            MB_ICONINFORMATION | MB_YESNO | MB_DEFBUTTON1);
        if (result == IDYES) {
            StartFirmwareUpdate(device_id);
        }
    });
}

void Win32App::SetPairedDeviceIds(const std::vector<std::string>& ids) {
    DispatchToUi([this, ids] {
        paired_device_ids_ = ids;
    });
}

void Win32App::SetHasRecoverableInput(bool has_recoverable_input) {
    DispatchToUi([this, has_recoverable_input] {
        has_recoverable_input_ = has_recoverable_input;
    });
}

void Win32App::ShowListening(const std::optional<std::string>& device_id) {
    DispatchToUi([this, device_id] {
        ApplyOverlayStyle(std::optional<std::string>(device_id));
        if (overlay_) overlay_->ShowListening();
    });
}

void Win32App::ShowPartial(const std::string& text, const std::optional<std::string>& device_id) {
    DispatchToUi([this, text, device_id] {
        ApplyOverlayStyle(std::optional<std::string>(device_id));
        if (overlay_) overlay_->ShowPartial(text);
    });
}

void Win32App::AppendPartial(const std::string& text, const std::optional<std::string>& device_id) {
    DispatchToUi([this, text, device_id] {
        ApplyOverlayStyle(std::optional<std::string>(device_id));
        if (overlay_) overlay_->AppendPartial(text);
    });
}

void Win32App::ShowRefining(const std::string& text, const std::optional<std::string>& device_id) {
    DispatchToUi([this, text, device_id] {
        ApplyOverlayStyle(std::optional<std::string>(device_id));
        if (overlay_) overlay_->ShowRefining(text);
    });
}

void Win32App::ShowFinalCountdown(const std::string& text,
                                  const std::optional<std::string>& device_id,
                                  std::function<void()> on_complete) {
    DispatchToUi([this, text, device_id, on_complete = std::move(on_complete)]() mutable {
        ApplyOverlayStyle(device_id);
        if (overlay_) overlay_->ShowFinalCountdown(text, std::move(on_complete));
    });
}

void Win32App::ShowPausedFinal(const std::string& text, const std::optional<std::string>& device_id) {
    DispatchToUi([this, text, device_id] {
        ApplyOverlayStyle(device_id);
        if (overlay_) overlay_->ShowPausedFinal(text);
    });
}

void Win32App::ShowError(const std::string& text,
                         const std::optional<std::string>& device_id,
                         std::function<void()> on_complete) {
    DispatchToUi([this, text, device_id, on_complete = std::move(on_complete)]() mutable {
        ApplyOverlayStyle(device_id);
        if (overlay_) overlay_->ShowError(text, std::move(on_complete));
    });
}

void Win32App::ShowCloudUpgrade(const std::string& message,
                                const std::string& url,
                                const std::optional<std::string>& device_id) {
    DispatchToUi([this, message, url, device_id] {
        ApplyOverlayStyle(device_id);
        auto show_dialog = [this, message, url] {
            const auto language = EffectiveUiLanguage(config_.ui_language);
            const auto text = Utf16(message) + L"\n\n" + TrW(StringId::kCloudOpenPageQuestion, language);
            const int result = MessageBoxW(hwnd_, text.c_str(),
                                           TrW(StringId::kCloudNeedsAttentionTitle, language).c_str(),
                                           MB_ICONINFORMATION | MB_YESNO | MB_DEFBUTTON1);
            if (result == IDYES) {
                const auto wide_url = Utf16(url);
                ShellExecuteW(hwnd_, L"open", wide_url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
        };
        if (overlay_) {
            overlay_->Hide(std::move(show_dialog));
        } else {
            show_dialog();
        }
    });
}

void Win32App::HideOverlay(std::function<void()> on_hidden) {
    DispatchToUi([this, on_hidden = std::move(on_hidden)]() mutable {
        if (overlay_) overlay_->Hide(std::move(on_hidden));
    });
}

void Win32App::ShowSubtitle(const std::string& text,
                            const std::string& device_id,
                            OverlayThemeColor color) {
    DispatchToUi([this, text, device_id, color] {
        if (subtitles_) subtitles_->ShowSubtitle(text, device_id, color);
    });
}

void Win32App::HideSubtitles() {
    DispatchToUi([this] {
        if (subtitles_) subtitles_->HideAll();
    });
}

LRESULT CALLBACK Win32App::WindowProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param) {
    auto* app = reinterpret_cast<Win32App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(l_param);
        app = reinterpret_cast<Win32App*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        return TRUE;
    }
    return app ? app->HandleMessage(message, w_param, l_param) : DefWindowProcW(hwnd, message, w_param, l_param);
}


LRESULT Win32App::HandleMessage(UINT message, WPARAM w_param, LPARAM l_param) {
    if (message == kUiDispatchMessage) {
        std::unique_ptr<std::function<void()>> action(
            reinterpret_cast<std::function<void()>*>(w_param));
        if (action && *action) (*action)();
        return 0;
    }
    if (message == BleCentralWin::WM_BLE_DISPATCH) {
        if (ble_central_) ble_central_->ProcessDispatchedCallbacks();
        return 0;
    }
    if (message == WM_COPYDATA) {
        const auto* cds = reinterpret_cast<COPYDATASTRUCT*>(l_param);
        if (cds && cds->dwData == kOtaCopyDataId && cds->lpData && cds->cbData > 0) {
            // payload 格式："<path>\n<device_id>"，device_id 可缺。
            std::string payload(static_cast<const char*>(cds->lpData), cds->cbData);
            // 去末尾 \0（SendMessage 跨进程 cbData 含终止符）。
            const auto nul = payload.find('\0');
            if (nul != std::string::npos) payload.resize(nul);
            std::string path;
            std::optional<std::string> device_id;
            const auto nl = payload.find('\n');
            if (nl == std::string::npos) {
                path = payload;
            } else {
                path = payload.substr(0, nl);
                device_id = payload.substr(nl + 1);
            }
            if (!path.empty()) {
                DispatchToUi([this, path, device_id] {
                    StartOtaFromFile(path, device_id);
                });
            }
        } else if (cds && cds->dwData == kGatewayTargetCopyDataId && cds->lpData &&
                   cds->cbData > 0) {
            // payload 格式："self" 或 "clear"（P1 切换器目标选择）。
            std::string payload(static_cast<const char*>(cds->lpData), cds->cbData);
            const auto nul = payload.find('\0');
            if (nul != std::string::npos) payload.resize(nul);
            if (payload == "self" || payload == "clear") {
                const bool self = payload == "self";
                DispatchToUi([this, self] { ApplyGatewayTargetSelection(self); });
            }
        } else if (cds && cds->dwData == kControlCopyDataId && cds->lpData && cds->cbData > 0) {
            // payload 为完整控制帧 JSON（--control，调试/自动化用）。
            std::string payload(static_cast<const char*>(cds->lpData), cds->cbData);
            const auto nul = payload.find('\0');
            if (nul != std::string::npos) payload.resize(nul);
            if (!payload.empty()) {
                DispatchToUi([this, payload] { ApplyRawControl(payload); });
            }
        }
        return 0;
    }
    if (global_hotkey_ && global_hotkey_->HandleMessage(message, w_param, l_param)) {
        return 0;
    }
    if (message == taskbar_created_message_) {
        AddTrayIcon();
        return 0;
    }
    if (message == kTrayCallbackMessage) {
        const auto event = static_cast<UINT>(LOWORD(l_param));
        if (event == NIN_POPUPOPEN || event == WM_MOUSEMOVE) {
            RebuildTooltip();
            RequestConnectedBatteryStatus();
            return 0;
        }
        if (event == NIN_BALLOONUSERCLICK) {
            // 只在动作仍挂着时消费：普通气泡（无动作）被点击不触发任何流程。
            const auto action = std::move(pending_balloon_action_);
            pending_balloon_action_.reset();
            if (action.has_value()) {
                if (action->kind == BalloonAction::Kind::kAppUpdate) {
                    if (!config_.portable_mode) {
                        win_sparkle_check_update_with_ui();
                    }
                } else if (action->kind == BalloonAction::Kind::kFirmwareUpdate) {
                    StartFirmwareUpdate(action->device_id);
                }
            }
            return 0;
        }
        if (event == NIN_BALLOONTIMEOUT || event == NIN_BALLOONHIDE) {
            // 气泡未被点击即消失：动作作废，避免下次点击普通气泡误触发。
            pending_balloon_action_.reset();
            return 0;
        }
        if (event == WM_RBUTTONUP || event == WM_LBUTTONUP ||
            event == WM_CONTEXTMENU || event == NIN_SELECT || event == NIN_KEYSELECT) {
            ShowTrayMenu();
            return 0;
        }
    }
    switch (message) {
    case WM_COMMAND:
        switch (LOWORD(w_param)) {
        case kMenuRestore:
            if (coordinator_) coordinator_->RestoreLastInputConfirmation();
            return 0;
        case kMenuPairScan:
            ShowPairDeviceDialog();
            return 0;
        case kMenuCheckAppUpdates:
            if (!config_.portable_mode) {
                win_sparkle_check_update_with_ui();
            }
            return 0;
        case kMenuFlashTool:
            LaunchFlashToolExe(hwnd_);
            return 0;
        case kMenuCorpusTool:
            LaunchCorpusTool(hwnd_, config_.debug_audio_directory);
            return 0;
        case kMenuHoldToTalk:
            config_.interaction_mode = InteractionMode::kHoldToTalk;
            SaveInputOptions();
            return 0;
        case kMenuClickToTalk:
            config_.interaction_mode = InteractionMode::kClickToTalk;
            SaveInputOptions();
            return 0;
        case kMenuAutoEnter:
            config_.auto_enter = !config_.auto_enter;
            SaveInputOptions();
            return 0;
        case kMenuLaunchAtLogin:
            config_.launch_at_login = !config_.launch_at_login;
            SaveInputOptions();
            return 0;
        case kMenuSelectionHotword:
            config_.selection_hotword_enabled = !config_.selection_hotword_enabled;
            SaveInputOptions();
            return 0;
        case kMenuOutputFocusedApp:
            config_.default_output_profile.target = OutputTarget::kFocusedApp;
            SaveInputOptions();
            return 0;
        case kMenuOutputSubtitle:
            config_.default_output_profile.target = OutputTarget::kSubtitle;
            SaveInputOptions();
            return 0;
        case kMenuSettings:
            ShowSettings();
            return 0;
        case kMenuAirMouseTuning:
            ShowAirMouseTuning();
            return 0;
        case kMenuFeedback: {
            // 反馈入口位于托盘一级菜单，不绑定具体设备；有设备时仍带上首个已连接
            //（否则首个已配对）设备的编号与固件版本，便于定位问题。
            std::string device_id;
            if (!connected_devices_.empty()) {
                device_id = connected_devices_.front().id;
            } else if (!paired_device_ids_.empty()) {
                device_id = paired_device_ids_.front();
            }
            ShowFeedbackDialog(device_id);
            return 0;
        }
        case kMenuQuit:
            ShutdownAndQuit();
            return 0;
        case kMenuRelaunchElevated:
            RelaunchElevatedAndQuit();
            return 0;
        case kMenuHotkeyEnabled:
            config_.global_hotkey_enabled = !config_.global_hotkey_enabled;
            SaveInputOptions();
            if (config_.global_hotkey_enabled) {
                SetStatus("Global hotkey enabled: " + config_.global_hotkey);
            } else {
                SetStatus("Global hotkey disabled");
            }
            return 0;
        case kMenuHotkeyCustom: {
            auto dialog = std::make_unique<HotkeySettingsDialog>(
                instance_, hwnd_, EffectiveUiLanguage(config_.ui_language));
            dialog->on_hotkey_confirmed = [this](const std::string& hotkey) {
                config_.global_hotkey = hotkey;
                config_.global_hotkey_enabled = true;
                SaveInputOptions();
                SetStatus("Global hotkey set to: " + hotkey);
            };
            dialog->Show();
            return 0;
        }
        case kMenuLocalMicHotkey: {
            // 按住说话热键录入：单键模式（修饰键本身可作键），确认后经
            // SaveInputOptions（内含 ApplyUpdatedConfig → SyncLocalMicRuntime）热更重装钩子。
            auto dialog = std::make_unique<HotkeySettingsDialog>(
                instance_, hwnd_, EffectiveUiLanguage(config_.ui_language),
                HotkeySettingsDialog::Mode::kPushToTalk,
                config_.local_asr.push_to_talk_key);
            dialog->on_hotkey_confirmed = [this](const std::string& key) {
                config_.local_asr.push_to_talk_key = key;
                SaveInputOptions();
                SetStatus("Local mic push-to-talk key set to: " + key);
            };
            dialog->Show();
            return 0;
        }
        default: {
            UINT cmd = LOWORD(w_param);
            if (cmd >= kMenuHotkeyBase && cmd <= kMenuHotkeyEnd) {
                std::size_t index = cmd - kMenuHotkeyBase;
                if (index < sizeof(kHotkeyPresets) / sizeof(kHotkeyPresets[0])) {
                    config_.global_hotkey = kHotkeyPresets[index].name;
                    config_.global_hotkey_enabled = true;
                    SaveInputOptions();
                    SetStatus("Global hotkey set to: " + config_.global_hotkey);
                }
                return 0;
            }
            if (cmd >= kMenuForgetBase && cmd <= kMenuForgetEnd) {
                std::size_t index = cmd - kMenuForgetBase;
                if (index < paired_device_ids_.size() && coordinator_) {
                    auto device_id = paired_device_ids_[index];
                    // 类别前缀取自 config 持久化的 hardware（删除前判定）。
                    const auto entry_it =
                        std::find_if(config_.paired_devices.begin(), config_.paired_devices.end(),
                                     [&](const PairedDeviceEntry& e) { return e.device_id == device_id; });
                    const bool is_xiaomi = entry_it != config_.paired_devices.end() &&
                                           entry_it->hardware == kHardwareXiaomiRemote2Pro;
                    // OS bond 清理按地址匹配系统配对记录，删除前先取地址
                    //（RemovePairedDevice 后迭代器失效）。
                    const std::uint64_t os_unpair_address =
                        entry_it != config_.paired_devices.end() ? entry_it->bluetooth_address : 0;
                    coordinator_->RemovePairedDevice(device_id);
                    config_.RemovePairedDevice(device_id);
                    // 忘掉最后一台 RC 设备时卸载 F5 键盘钩子（按需装载的逆操作）。
                    SyncF5Suppressor();
                    const std::string label = std::string(is_xiaomi ? "RC-" : "VS-") + device_id;
                    LogLine("Forgot device " + label);
                    // 同步清除 Windows 系统级配对记录：设备不再残留于系统蓝牙
                    // 设备列表，用户无需再去系统设置删除（失败时状态栏兜底提示）。
                    if (ble_central_ && os_unpair_address != 0) {
                        ble_central_->UnpairOsBondAsync(device_id, os_unpair_address,
                                                        [this, label](bool ok) {
                                                            SetStatus(ok ? "Forgot " + label +
                                                                      " (removed from Windows Bluetooth)"
                                                                        : "Forgot " + label +
                                                                      "; remove it in Windows Bluetooth settings");
                                                        });
                    } else {
                        SetStatus("Forgot device " + label);
                    }
                }
            } else if (cmd >= kMenuUpdateFirmwareBase && cmd <= kMenuUpdateFirmwareEnd) {
                std::size_t index = cmd - kMenuUpdateFirmwareBase;
                if (index < paired_device_ids_.size()) {
                    StartFirmwareUpdate(paired_device_ids_[index]);
                }
            } else if (cmd >= kMenuUpdateFirmwareFromFileBase &&
                       cmd <= kMenuUpdateFirmwareFromFileEnd) {
                std::size_t index = cmd - kMenuUpdateFirmwareFromFileBase;
                if (index < paired_device_ids_.size()) {
                    StartFirmwareUpdateFromFile(paired_device_ids_[index]);
                }
            } else if (cmd >= kMenuHomeIconBase && cmd <= kMenuHomeIconEnd) {
                std::size_t index = cmd - kMenuHomeIconBase;
                if (index < paired_device_ids_.size()) {
                    StartHomeIconChange(paired_device_ids_[index]);
                }
            } else if (cmd >= kMenuHomeIconResetBase && cmd <= kMenuHomeIconResetEnd) {
                std::size_t index = cmd - kMenuHomeIconResetBase;
                if (index < paired_device_ids_.size()) {
                    StartHomeIconReset(paired_device_ids_[index]);
                }
            } else if (cmd >= kMenuThemeColorBase && cmd <= kMenuThemeColorEnd) {
                const std::size_t offset = cmd - kMenuThemeColorBase;
                const std::size_t index = offset / kMenuOptionsPerDevice;
                const std::size_t color_index = offset % kMenuOptionsPerDevice;
                if (index < paired_device_ids_.size() &&
                    color_index < (sizeof(kOverlayThemeColors) / sizeof(kOverlayThemeColors[0]))) {
                    SaveDeviceThemeColor(paired_device_ids_[index], kOverlayThemeColors[color_index]);
                }
            } else if (cmd >= kMenuThemeSizeBase && cmd <= kMenuThemeSizeEnd) {
                const std::size_t offset = cmd - kMenuThemeSizeBase;
                const std::size_t index = offset / kMenuOptionsPerDevice;
                const std::size_t size_index = offset % kMenuOptionsPerDevice;
                if (index < paired_device_ids_.size() &&
                    size_index < (sizeof(kOverlayThemeSizes) / sizeof(kOverlayThemeSizes[0]))) {
                    SaveDeviceThemeSize(paired_device_ids_[index], kOverlayThemeSizes[size_index]);
                }
            } else if (cmd >= kMenuOverlayPositionBase && cmd <= kMenuOverlayPositionEnd) {
                const std::size_t offset = cmd - kMenuOverlayPositionBase;
                const std::size_t index = offset / kMenuOptionsPerDevice;
                const std::size_t position_index = offset % kMenuOptionsPerDevice;
                if (index < paired_device_ids_.size() &&
                    position_index < (sizeof(kOverlayPositions) / sizeof(kOverlayPositions[0]))) {
                    SaveDeviceOverlayPosition(paired_device_ids_[index], kOverlayPositions[position_index]);
                }
            } else if (cmd >= kMenuTranslationBase && cmd <= kMenuTranslationEnd) {
                const std::size_t offset = cmd - kMenuTranslationBase;
                const std::size_t index = offset / kMenuTranslationsPerDevice;
                const std::size_t translation_index = offset % kMenuTranslationsPerDevice;
                if (index < paired_device_ids_.size()) {
                    auto profile = config_.OutputProfileForDevice(paired_device_ids_[index]);
                    if (translation_index == 0) {
                        profile.transform = TextTransform::kOriginal;
                    } else {
                        const std::size_t target_index = translation_index - 1;
                        if (target_index < std::size(kTranslationTargets)) {
                            profile.transform = TextTransform::kTranslate;
                            profile.translation_target = kTranslationTargets[target_index].code;
                        }
                    }
                    SaveDeviceOutputProfile(paired_device_ids_[index], profile);
                }
            } else if (cmd >= kMenuEncoderSettingsBase && cmd <= kMenuEncoderSettingsEnd) {
                std::size_t index = cmd - kMenuEncoderSettingsBase;
                if (index < paired_device_ids_.size()) {
                    ShowEncoderSettingsDialog(paired_device_ids_[index]);
                }
            } else if (cmd >= kMenuBatteryMonitorBase && cmd <= kMenuBatteryMonitorEnd) {
                std::size_t index = cmd - kMenuBatteryMonitorBase;
                if (index < paired_device_ids_.size()) {
                    ShowBatteryMonitorDialog(paired_device_ids_[index]);
                }
            } else if (cmd >= kMenuInteractionSettingsBase && cmd <= kMenuInteractionSettingsEnd) {
                std::size_t index = cmd - kMenuInteractionSettingsBase;
                if (index < paired_device_ids_.size()) {
                    ShowInteractionSettingsDialog(paired_device_ids_[index]);
                }
            } else if (cmd >= kMenuRemoteSettingsBase && cmd <= kMenuRemoteSettingsEnd) {
                std::size_t index = cmd - kMenuRemoteSettingsBase;
                if (index < paired_device_ids_.size()) {
                    ShowRemoteSettingsDialog(paired_device_ids_[index]);
                }
            } else if (cmd >= kMenuXiaomiKeymapBase && cmd <= kMenuXiaomiKeymapEnd) {
                std::size_t index = cmd - kMenuXiaomiKeymapBase;
                if (index < paired_device_ids_.size()) {
                    // 按设备类型分发：直连遥控器编辑其设备覆盖；StickS3 设备项
                    // 是网关模式遥控器映射（编辑全局默认 [xiaomi.keys]）。
                    const auto& id = paired_device_ids_[index];
                    const auto entry_it = std::find_if(
                        config_.paired_devices.begin(), config_.paired_devices.end(),
                        [&id](const auto& e) { return e.device_id == id; });
                    const bool is_xiaomi = entry_it != config_.paired_devices.end() &&
                                           entry_it->hardware == kHardwareXiaomiRemote2Pro;
                    if (is_xiaomi) {
                        ShowXiaomiKeymapDialog(id);
                    } else {
                        ShowGatewayKeymapDialog();
                    }
                }
            } else if (cmd >= kMenuMicModeBase && cmd <= kMenuMicModeEnd) {
                std::size_t index = cmd - kMenuMicModeBase;
                if (index < paired_device_ids_.size()) {
                    ToggleDeviceMicMode(paired_device_ids_[index]);
                }
            }
            return 0;
        }
        }
        return 0;
    case WM_TIMER:
        if (w_param == kAirMouseTimerId && coordinator_) {
            coordinator_->AirMouseTick();
            return 0;
        }
        if (w_param == kEncoderRotatePendingTimerId && coordinator_) {
            coordinator_->EncoderRotateTick();
            return 0;
        }
        if (w_param == kXiaomiSessionTickTimerId && ble_central_) {
            ble_central_->TickXiaomiSessions();
            return 0;
        }
        if (w_param == kResumeRestartTimerId) {
            KillTimer(hwnd_, kResumeRestartTimerId);
            LogLine("resume timer fired: restarting BLE after power resume");
            if (ble_central_) ble_central_->RestartForResume();
            return 0;
        }
        if (w_param == kAppUpdateSilentCheckTimerId) {
            // 首查后转为 24h 周期；portable 模式不 init WinSparkle 也不会设此 timer。
            SetTimer(hwnd_, kAppUpdateSilentCheckTimerId, kAppUpdateCheckIntervalMs, nullptr);
            LogLine("app update silent check triggered");
            win_sparkle_check_update_without_ui();
            return 0;
        }
        if (w_param == kFirmwarePeriodicCheckTimerId && coordinator_) {
            // 周期静默拉 manifest；协调器 12h 缓存内直接复用，真拉由后台线程完成。
            coordinator_->CheckFirmwareUpdatesPeriodically();
            return 0;
        }
        if (w_param == kLicenseLastSeenTimerId && license_runtime_) {
            // now > last_seen 才推进并落盘（幂等，时钟回拨时自动跳过）。
            license_runtime_->AdvanceLastSeen();
            return 0;
        }
        break;
    case WM_POWERBROADCAST:
        // 休眠/睡眠恢复后 BluetoothLEAdvertisementWatcher 会静默失效：仍报告
        // Started 却不再投递广告包。延迟 1.5s 等蓝牙无线电就绪后彻底重启扫描
        // 与会话。SetTimer 对同一 id 重复设置会重置计时器，自动去抖连续事件；
        // 非 resume 类电源事件放行给 DefWindowProcW。
        if (w_param == PBT_APMRESUMEAUTOMATIC ||
            w_param == PBT_APMRESUMESUSPEND ||
            w_param == PBT_APMRESUMECRITICAL) {
            LogLine(std::string("power broadcast: resume event=") +
                    std::to_string(w_param) + "; scheduling BLE restart");
            // 休眠期间 ASR 保活 WebSocket 底层 TCP 已断，但 AsrClientWin 状态机仍认为
            // kReady，唤醒后首次录音会复用死连接致握手失败。立即标记失效，下次录音
            // 强制重新握手（与 BLE 重启不同，ASR 不依赖无线电就绪，无需延迟）。
            if (coordinator_) {
                LogLine("power resume: invalidating ASR connection");
                coordinator_->InvalidateAsrConnection();
            }
            SetTimer(hwnd_, kResumeRestartTimerId, kResumeRestartDelayMs, nullptr);
            return TRUE;
        }
        break;
    case WM_DESTROY:
        pair_device_dialog_.reset();
        ble_central_ = nullptr;
        coordinator_.reset();
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd_, message, w_param, l_param);
    }
    return DefWindowProcW(hwnd_, message, w_param, l_param);
}

void Win32App::ShutdownAndQuit() {
    if (is_shutting_down_) return;
    is_shutting_down_ = true;
    if (global_hotkey_) {
        global_hotkey_->Unregister();
    }
    // 先拆本机麦克风热键（LL 钩子）再 Shutdown 协调器：避免关停期间按键事件
    // 继续进入协调器。
    mic_mode_hotkey_.reset();
    pair_device_dialog_.reset();
    if (coordinator_) coordinator_->Shutdown();
    DestroyWindow(hwnd_);
}

void Win32App::RelaunchElevatedAndQuit() {
    // 取自身 exe 纯路径（不带引号，ShellExecuteW lpFile 需纯路径）。
    std::wstring path(MAX_PATH, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    while (length == path.size()) {
        path.resize(path.size() * 2);
        length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    }
    if (length == 0) {
        LogLine("RelaunchElevatedAndQuit: GetModuleFileNameW failed err=" + std::to_string(GetLastError()));
        const auto language = EffectiveUiLanguage(config_.ui_language);
        ShowNotification(Tr(StringId::kRelaunchFailedTitle, language),
                         Tr(StringId::kRelaunchFailedPath, language));
        return;
    }
    path.resize(length);
    // runas 触发 UAC 提权；--relaunch 参数让新实例跳过单例立即退出、改为等待旧实例释放
    // 单例 Mutex 后再接管（否则旧实例尚未退出、新实例拿到 ALREADY_EXISTS 被赶走，新旧都没了）。
    const HINSTANCE inst = ShellExecuteW(hwnd_, L"runas", path.c_str(), L"--relaunch", nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(inst) <= 32) {
        LogLine("RelaunchElevatedAndQuit: ShellExecuteW runas failed code=" +
                std::to_string(static_cast<int>(reinterpret_cast<INT_PTR>(inst))));
        const auto language = EffectiveUiLanguage(config_.ui_language);
        ShowNotification(Tr(StringId::kRelaunchFailedTitle, language),
                         Tr(StringId::kRelaunchFailedUac, language));
        return;
    }
    ShutdownAndQuit();
}

void Win32App::DispatchToUi(std::function<void()> action) {
    if (!action) return;
    if (ui_thread_id_ == 0 || GetCurrentThreadId() == ui_thread_id_) {
        action();
        return;
    }

    auto* heap_action = new std::function<void()>(std::move(action));
    if (!PostMessageW(hwnd_, kUiDispatchMessage, reinterpret_cast<WPARAM>(heap_action), 0)) {
        std::unique_ptr<std::function<void()>> cleanup(heap_action);
    }
}

void Win32App::SyncF5Suppressor() {
    if (!f5_suppressor_) return;
    // 按需装载：仅「开关开且有已配对/已连接 RC 设备」时挂全局钩子，从未配对
    // 小米的用户不承受 WH_KEYBOARD_LL 的常驻开销。刷新时机：启动、配对完成
    //（HandlePairingCompleted）、配置热更（ApplyUpdatedConfig）、连接集变化
    //（SetConnectedDevices，覆盖历史配置丢 hardware 字段等边界）。
    bool has_xiaomi = false;
    for (const auto& entry : config_.paired_devices) {
        if (entry.hardware == kHardwareXiaomiRemote2Pro) {
            has_xiaomi = true;
            break;
        }
    }
    if (!has_xiaomi) {
        for (const auto& dev : connected_devices_) {
            if (dev.hardware == kHardwareXiaomiRemote2Pro) {
                has_xiaomi = true;
                break;
            }
        }
    }
    if (config_.xiaomi_suppress_f5 && has_xiaomi) {
        f5_suppressor_->Start(&xiaomi_last_mic_open_ms_);
    } else {
        f5_suppressor_->Stop();
    }
}

void Win32App::SyncXiaomiKeymapHook() {
    if (!xiaomi_keymap_hook_) return;
    // 连发间隔先于启停判定热更：配置滑块保存路径（ApplyUpdatedConfig）在钩子
    // 未运行时也把新值带入，Start 后立即按新节拍工作。
    xiaomi_keymap_hook_->SetGatewayRepeatIntervalMs(
        config_.xiaomi_gateway_repeat_interval_ms);
    // 按需装载：「有已配对/已连接 RC 设备（直连模式）或有 StickS3 设备（网关
    // 模式，P1） 且 有效 key_map 非空」时挂钩。key_map 非空即用户显式配置了映射
    //（空串显式取消留在表内，由决策层放行），不再叠加全局开关。
    // 刷新时机与 SyncF5Suppressor 一致。
    std::optional<std::string> active_rc;
    for (const auto& dev : connected_devices_) {
        if (dev.hardware == kHardwareXiaomiRemote2Pro) {
            active_rc = dev.id;
            break;
        }
    }
    if (!active_rc.has_value()) {
        for (const auto& entry : config_.paired_devices) {
            if (entry.hardware == kHardwareXiaomiRemote2Pro) {
                active_rc = entry.device_id;
                break;
            }
        }
    }
    // 网关模式（遥控器只连 StickS3）：映射消费走 gateway_key 事件，挂载条件放宽
    // 到「存在 StickS3 设备」，key_map 取全局默认（RC 设备不存在）。
    bool gateway_stick_present = false;
    if (!active_rc.has_value()) {
        for (const auto& dev : connected_devices_) {
            if (dev.hardware == kHardwareStickS3) {
                gateway_stick_present = true;
                break;
            }
        }
        if (!gateway_stick_present) {
            for (const auto& entry : config_.paired_devices) {
                if (entry.hardware == kHardwareStickS3) {
                    gateway_stick_present = true;
                    break;
                }
            }
        }
    }
    if (!active_rc.has_value() && !gateway_stick_present) {
        xiaomi_keymap_hook_->Stop();
        return;
    }
    // Raw Input 佐证只有 VID/PID 粒度（同型号多台无法区分），key_map 统一取
    // 活跃 RC 设备的有效映射（设备覆盖填平后回落全局默认）；网关模式取全局默认。
    const auto xiaomi_settings = config_.XiaomiSettingsForDevice(active_rc);
    auto key_map = xiaomi_settings.key_map;
    bool has_mapping = false;
    for (const auto& [button, spec] : key_map) {
        if (!spec.empty()) { has_mapping = true; break; }
    }
    if (has_mapping) {
        // usage tap 探针链路随钩子启停，开关为设备级设置（按键映射对话框）。
        // 网关模式遥控器不经 Windows HID 栈，探针自然闲置（无管道对端即静默）。
        xiaomi_keymap_hook_->Start(std::move(key_map),
                                   xiaomi_settings.hid_tap_enabled);
    } else {
        xiaomi_keymap_hook_->Stop();
    }
}

// 本机麦克风模式运行件与按住说话热键的启停/热更（幂等，设置保存与启动共用）。
// 模型目录（空→"models"，相对→exe 目录基准，与旧启动逻辑同口径）变化才重建
// 运行件；热键解析失败如实记日志不装钩子。
void Win32App::SyncLocalMicRuntime() {
#ifdef VOICESTICK_LOCAL_ASR_ENABLED
    if (coordinator_ == nullptr) return;

    // 授权闸（离线授权）：会话将路由本地引擎时按当前授权状态放行
    // （试用期内或已激活）。空/缺 runtime 时协调器默认放行，行为不变。
    if (license_runtime_) {
        coordinator_->SetLicenseGate(
            [this] { return license_runtime_->LocalAsrAllowed(); });
        // 用户本次才启用本地识别：立即写试用锚点（幂等，已有锚点跳过）。
        license_runtime_->EnsureTrialAnchor();
    }

    // 方案 A（Doc/Rfc/xiaomi-wechat-click-toggle-2026-09-12.md）：wechat 点按触发
    // 组合（trigger=click_to_talk + session_model=hold_to_talk）下小米会话的音频
    // 来自本机麦克风——不依赖 [local_asr] enabled，注入采集器即可（不加载模型）。
    const bool wechat_click_hold =
        config_.default_output_profile.target == OutputTarget::kWechatInputMethod &&
        config_.wechat_input_method.trigger_mode == InteractionMode::kClickToTalk &&
        config_.wechat_input_method.EffectiveSessionModel() == InteractionMode::kHoldToTalk;

    if (config_.local_asr.enabled) {
        // 空 = exe/models、相对路径锚 exe 目录（口径与设置界面状态检查共用）。
        const std::string models_dir = ResolveLocalMicModelsDir(
            config_.local_asr.models_dir,
            std::filesystem::path(CurrentExecutableDir()).string());
        // 模型族参与幂等键：切换模型族必须重建运行件（换模型族要重建 recognizer，
        // 复用旧引擎会继续按旧配置解码；两模型均自动识别语言，无语言键）。
        const LocalAsrModel model = LocalAsrModelFromConfig(config_.local_asr.model);
        const std::string runtime_key =
            models_dir + "|" + LocalAsrModelConfigName(model) + "|" +
            std::to_string(config_.local_asr.partial_interval_ms);
        if (runtime_key != local_mic_models_dir_applied_) {
            coordinator_->SetLocalMicRuntime(
                std::make_unique<WasapiMicCapture>(),
                std::make_unique<LocalAsrClient>(models_dir, 2, nullptr, model,
                                                 config_.local_asr.partial_interval_ms));
            local_mic_models_dir_applied_ = runtime_key;
            LogLine("Local mic runtime ready, models: " + models_dir +
                    " model: " + LocalAsrModelConfigName(model));
        }
    } else if (wechat_click_hold) {
        // 仅方案 A：注入采集器不建本地 ASR（WeType 识别，不占模型内存）。
        if (local_mic_models_dir_applied_.empty()) {
            coordinator_->SetLocalMicRuntime(std::make_unique<WasapiMicCapture>(), nullptr);
            local_mic_models_dir_applied_ = "wechat-click-hold";
            LogLine("Local mic capture ready for wechat click toggle (no local ASR)");
        }
    } else if (!local_mic_models_dir_applied_.empty()) {
        // 关闭：拆运行件与热键（协调器侧负责取消活跃会话，采集器析构即 Stop）。
        coordinator_->SetLocalMicRuntime(nullptr, nullptr);
        local_mic_models_dir_applied_.clear();
        mic_mode_hotkey_.reset();
        LogLine("Local mic mode disabled");
        return;
    }

    const auto ptt_vk = ParsePushToTalkKey(config_.local_asr.push_to_talk_key);
    if (config_.local_asr.enabled && ptt_vk) {
        if (!mic_mode_hotkey_) {
            mic_mode_hotkey_ = std::make_unique<MicModeHotkey>();
            mic_mode_hotkey_->on_pressed = [this] {
                if (coordinator_) coordinator_->HandleLocalMicHotkeyPressed();
            };
            mic_mode_hotkey_->on_released = [this] {
                if (coordinator_) coordinator_->HandleLocalMicHotkeyReleased();
            };
        }
        if (!mic_mode_hotkey_->Start(*ptt_vk)) {
            mic_mode_hotkey_.reset();
            SetStatus("Local mic hotkey install failed");
        }
    } else {
        if (config_.local_asr.enabled) {
            LogLine("local_asr push_to_talk_key invalid: " +
                    config_.local_asr.push_to_talk_key);
        }
        mic_mode_hotkey_.reset();
    }

#ifdef VOICESTICK_LOCAL_REFINE_ENABLED
    SyncLocalRefiner();
#endif
#endif
}

#ifdef VOICESTICK_LOCAL_REFINE_ENABLED
void Win32App::SyncLocalRefiner() {
    if (coordinator_ == nullptr) return;

    std::string model_path;
    if (config_.local_asr.enabled && config_.local_asr.refine_enabled) {
        const std::string models_dir = ResolveLocalMicModelsDir(
            config_.local_asr.models_dir,
            std::filesystem::path(CurrentExecutableDir()).string());
        // 跨轮开时优先 4B（解析口径与设置界面回显一致）；4B 缺失回退
        // 1.7B——纠正能力降级为安全弱档（守卫保底不变），日志明示。
        model_path = ResolveLocalRefineModelPath(
            models_dir, config_.local_asr.refine_model,
            config_.local_asr.refine_cross_turn);
        if (config_.local_asr.refine_cross_turn && !model_path.empty() &&
            model_path.find("Qwen3-4B") == std::string::npos) {
            LogLine("Cross-turn refine prefers Qwen3-4B (missing); "
                    "falling back with weaker correction: " + model_path);
        }
    }
    // 幂等键含提示词：自定义 few-shot 变化 → 前缀变 → 必须重建引擎
    //（llama.cpp KV 前缀按首次 Chat 的 system+few-shot 钉住，改提示词
    // 不重建会继续用旧前缀解码）。
    const std::string key = model_path + "#" +
                            std::to_string(config_.local_asr.refine_num_threads) +
                            "#" + config_.local_asr.refine_prompt;
    if (key == local_refine_key_applied_) return;  // 幂等：状态未变不重建
    local_refine_key_applied_ = key;

    if (model_path.empty()) {
        coordinator_->SetLocalRefiner(nullptr);
        if (config_.local_asr.enabled && config_.local_asr.refine_enabled) {
            LogLine("Local refine model missing; local ASR falls back to "
                    "rule-only passthrough");
        }
        return;
    }
    auto engine = LlamaCppEngine::Create(model_path,
                                         config_.local_asr.refine_num_threads);
    if (!engine) {
        // 加载失败（损坏/显存与内存不足等）：注入空指针退化直通，并清空幂等键
        // 让下次 Sync（如设置再保存）重试。
        LogLine("Local refine engine init failed: " + model_path);
        coordinator_->SetLocalRefiner(nullptr);
        local_refine_key_applied_.clear();
        return;
    }
    coordinator_->SetLocalRefiner(std::make_unique<LocalRefinementClient>(
        std::move(engine), config_.local_asr.refine_prompt,
        [](std::string_view message) {
            LogLine("Local refine " + std::string(message));
        }));
    LogLine("Local refine engine ready: " + model_path);
}
#endif  // VOICESTICK_LOCAL_REFINE_ENABLED

void Win32App::ApplyUpdatedConfig() {
    if (coordinator_) coordinator_->UpdateConfig(config_);
    if (subtitles_) subtitles_->SetFontSize(config_.subtitle_font_size);
    SyncF5Suppressor();
    SyncXiaomiKeymapHook();
    SyncLocalMicRuntime();
}

bool Win32App::CreateWindowInternal() {
    LogLine("Registering window class");
    WNDCLASSW wc{};
    wc.lpfnWndProc = Win32App::WindowProc;
    wc.hInstance = instance_;
    wc.lpszClassName = L"VoiceStickWindow";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_VOICESTICK_APP));
    RegisterClassW(&wc);
    LogLine("Creating hidden app window");
    hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"VoiceStick", 0, 0, 0, 0, 0,
                            nullptr, nullptr, instance_, this);
    if (!hwnd_) return false;

    LogLine("Creating overlay window object");
    overlay_ = std::make_unique<OverlayWindow>(instance_, hwnd_);
    LogLine("Creating subtitle window object");
    subtitles_ = std::make_unique<SubtitleWindow>(instance_, hwnd_);
    subtitles_->SetFontSize(config_.subtitle_font_size);
    LogLine("Creating selection hotword manager");
    selection_hotword_manager_ = std::make_unique<SelectionHotwordManager>(instance_, hwnd_);
    if (selection_hotword_manager_) {
        selection_hotword_manager_->SetLanguage(
            EffectiveUiLanguage(config_.ui_language));
        // on_add_hotword 回调：规范化后写入 config_.asr_hotwords，去重后保存并通知。
        selection_hotword_manager_->on_add_hotword =
            [this](const std::string& text) {
                if (text.empty()) {
                    const auto lang = EffectiveUiLanguage(config_.ui_language);
                    ShowNotification(Tr(StringId::kSelectionHotwordEmptyTitle, lang),
                                     Tr(StringId::kSelectionHotwordEmptyBody, lang));
                    return;
                }
                // 热词处理：长文送 LLM 提炼，只把提炼结果写入热词表。
                if (config_.hotword_process_enabled) {
                    ProcessHotwordWithLlm(text);
                    return;
                }
                AddHotwordAndNotify(text);
            };
        // on_correction_requested 回调：弹出纠错对话框（错误文本 + AI 建议输入）。
        selection_hotword_manager_->on_correction_requested =
            [this](const std::string& text, HWND target_hwnd) {
                if (text.empty() || !correction_dialog_) return;
                POINT pt{};
                GetCursorPos(&pt);
                correction_dialog_->Show(text, pt, target_hwnd, config_);
            };
    }
    LogLine("Creating correction dialog");
    correction_dialog_ = std::make_unique<CorrectionDialog>(instance_, hwnd_);
    if (correction_dialog_) {
        correction_dialog_->SetLanguage(EffectiveUiLanguage(config_.ui_language));
        // on_save 回调：写入热词纠错映射（错误文本 -> 正确文本），正确文本同时加入
        // 热词表（提升后续 ASR 识别），持久化并应用到协调器；随后把正确文本粘贴回
        // 划词目标窗口的选区，原地替换错误文本（一步到位，无需手动删改）。
        correction_dialog_->on_save =
            [this](const std::string& wrong, const std::string& right,
                   HWND target_hwnd) {
                const auto lang = EffectiveUiLanguage(config_.ui_language);
                const bool is_update = config_.hotword_corrections.contains(wrong);
                config_.hotword_corrections[wrong] = right;
                // 正确文本加入活跃热词分类（best-effort）。智能热词管理开启时经
                // 协调器加词（满 25 逐冷腾位）：返回的配置拷贝不含刚写入的纠错
                // 映射，覆盖后需补写再统一保存。
                if (right.size() <= SelectionHotwordManager::kMaxHotwordLen) {
                    if (config_.smart_hotword_enabled && coordinator_) {
                        if (auto updated = coordinator_->AddHotwordWithEviction(right)) {
                            config_ = std::move(*updated);
                            config_.hotword_corrections[wrong] = right;
                        }
                    } else {
                        AddHotwordToActiveCategory(config_, right);
                    }
                }
                try {
                    config_.SavePreservingDiskCredentials();
                } catch (const std::exception& e) {
                    LogLine(std::string("Save config on correction save failed: ") + e.what());
                }
                ApplyUpdatedConfig();
                // 原地替换：激活划词目标窗口，把正确文本粘贴到原选区（粘贴自动替换
                // 选中内容）。对话框刚隐藏，本进程仍是前台进程，SetForegroundWindow
                // 允许。窗口失效（已关闭/极小化）则跳过替换，仅保存规则。
                if (target_hwnd && IsWindow(target_hwnd) && IsWindowVisible(target_hwnd)) {
                    if (SetForegroundWindow(target_hwnd)) {
                        // 等焦点切换完成再粘贴（Paste 内部还有 40ms 剪贴板缓冲）。
                        Sleep(100);
                        input_injector_.Paste(right, false);
                    } else {
                        LogLine("Correction replace: SetForegroundWindow failed err=" +
                                std::to_string(GetLastError()));
                    }
                }
                ShowNotification(
                    Tr(StringId::kCorrectionSavedTitle, lang),
                    Tr(is_update ? StringId::kCorrectionDuplicateBody
                                 : StringId::kCorrectionSavedBody,
                       lang) +
                        wrong + " -> " + right);
            };
    }
    return true;
}

void Win32App::AddHotwordAndNotify(const std::string& text) {
    const auto lang = EffectiveUiLanguage(config_.ui_language);
    // 添加到当前活跃分类（去重 + 每分类 25 上限，同步 asr_hotwords 投影）。
    auto& hotwords = config_.asr_hotwords;
    if (std::find(hotwords.begin(), hotwords.end(), text) != hotwords.end()) {
        ShowNotification(Tr(StringId::kSelectionHotwordDuplicateTitle, lang),
                         Tr(StringId::kSelectionHotwordDuplicateBody, lang) + text);
        return;
    }
    if (text.size() > static_cast<std::size_t>(
                          SelectionHotwordManager::kMaxHotwordLen)) {
        ShowNotification(Tr(StringId::kSelectionHotwordTooLongTitle, lang),
                         Tr(StringId::kSelectionHotwordTooLongBody, lang));
        return;
    }
    // B14：统一口径（原只查重复+长度，空格/标点可入配置却被下游过滤 →
    //「加进去但不生效」且无提示）。拒绝时给出具体原因提示。
    if (ValidateHotword(text) != HotwordRejectReason::kNone) {
        ShowNotification(Tr(StringId::kSelectionHotwordInvalidTitle, lang),
                         Tr(StringId::kSelectionHotwordInvalidBody, lang) + text);
        return;
    }
    // 智能热词管理开启时经协调器加词：满 25 自动逐出低活跃度词腾位，
    // 返回已落盘的最新配置拷贝（不能再走 Save+ApplyUpdatedConfig，避免
    // 用本地旧副本覆盖协调器新状态）。
    if (config_.smart_hotword_enabled && coordinator_) {
        if (auto updated = coordinator_->AddHotwordWithEviction(text)) {
            config_ = std::move(*updated);
            ShowNotification(Tr(StringId::kSelectionHotwordAddedTitle, lang),
                             Tr(StringId::kSelectionHotwordAddedBody, lang) + text);
            return;
        }
        ShowNotification(Tr(StringId::kSelectionHotwordCategoryFullTitle, lang),
                         Tr(StringId::kSelectionHotwordCategoryFullBody, lang));
        return;
    }
    if (!AddHotwordToActiveCategory(config_, text)) {
        ShowNotification(Tr(StringId::kSelectionHotwordCategoryFullTitle, lang),
                         Tr(StringId::kSelectionHotwordCategoryFullBody, lang));
        return;
    }
    try {
        config_.SavePreservingDiskCredentials();
    } catch (const std::exception& e) {
        LogLine(std::string("Save config on hotword add failed: ") + e.what());
    }
    ApplyUpdatedConfig();
    ShowNotification(Tr(StringId::kSelectionHotwordAddedTitle, lang),
                     Tr(StringId::kSelectionHotwordAddedBody, lang) + text);
}

void Win32App::OpenSelectionCorrectionDialog(const std::string& wrong_text) {
    if (wrong_text.empty()) return;
    // 已开着先关（新错词顶替旧会话）。
    selection_correction_dialog_.reset();
    // 记录回写目标：弹层 WS_EX_NOACTIVATE 不抢前台，此刻前台即划词所在的
    // 目标应用窗口（纠错确认后把选中的错词替换为正确词）。
    selection_correction_target_hwnd_ = GetForegroundWindow();

    // 候选提供器：云端 LLM（llm_* 配置齐备）优先，退本地精修引擎，再退纯手输。
    // 热词表注入候选 prompt（触类旁通：错词是热词漏字变体时候选仍可出现）。
    const std::string context = coordinator_
                                    ? coordinator_->RecentRefineContextText()
                                    : std::string();
    const std::vector<std::string> hotwords = config_.asr_hotwords;
    SelectionCorrectionDialog::CandidatesProvider provider =
        [this, wrong_text, context, hotwords](
            std::function<void(bool ok, std::vector<std::string> candidates)>
                on_done) {
        if (!config_.llm_api_key.empty() && !config_.llm_model.empty()) {
            LlmCorrectionCandidatesClient client(config_);
            client.Request(wrong_text, context, hotwords, std::move(on_done));
            return;
        }
        if (coordinator_) {
            coordinator_->GenerateCorrectionCandidates(wrong_text, context,
                                                       hotwords,
                                                       std::move(on_done));
            return;
        }
        on_done(false, {});
    };

    selection_correction_dialog_ =
        std::make_unique<SelectionCorrectionDialog>(
            instance_, hwnd_, wrong_text,
            EffectiveUiLanguage(config_.ui_language), std::move(provider));
    selection_correction_dialog_->on_confirm =
        [this](const std::string& correct_word) {
            // 纠错确认是词级输入：不走长文 LLM 提炼分支。
            const std::string normalized = correct_word;
            if (normalized.empty()) return;
            AddHotwordAndNotify(normalized);
            ReplaceSelectionInTarget(normalized);
        };
    selection_correction_dialog_->Show();
}

void Win32App::ReplaceSelectionInTarget(const std::string& replacement) {
    const HWND target = selection_correction_target_hwnd_;
    selection_correction_target_hwnd_ = nullptr;
    if (!target || !IsWindow(target) || replacement.empty()) return;
    // 对话框已在 ConfirmWord 中先销毁（激活权仍在本进程，可切前台）。
    // SetForegroundWindow 异步生效，短暂等待激活完成再注入，否则 Ctrl+V
    // 可能仍打进销毁对话框前的旧前台。Paste 内含剪贴板快照与恢复。
    if (!SetForegroundWindow(target)) return;
    Sleep(60);
    input_injector_.Paste(replacement, /*press_enter=*/false);
    LogLine("selection correction replaced in target window");
}

void Win32App::AddTrayIcon() {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = hwnd_;
    data.uID = kTrayIconId;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = kTrayCallbackMessage;
    data.hIcon = static_cast<HICON>(LoadImageW(
        instance_, MAKEINTRESOURCEW(IDI_VOICESTICK_TRAY), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    if (!data.hIcon) data.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_VOICESTICK_APP));
    if (!data.hIcon) data.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wcscpy_s(data.szTip, L"VoiceStick - Not connected");
    if (!Shell_NotifyIconW(NIM_ADD, &data)) {
        LogLine("Shell_NotifyIcon NIM_ADD failed: " + std::to_string(GetLastError()));
        return;
    }

    data.uVersion = NOTIFYICON_VERSION_4;
    if (!Shell_NotifyIconW(NIM_SETVERSION, &data)) {
        LogLine("Shell_NotifyIcon NIM_SETVERSION failed: " + std::to_string(GetLastError()));
        return;
    }
    LogLine("Shell_NotifyIcon registered");
}

void Win32App::RemoveTrayIcon() {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = hwnd_;
    data.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &data);
}

void Win32App::ShowFeedbackDialog(const std::string& device_id,
                                  const std::string& initial_content) {
    if (!feedback_dialog_) {
        feedback_dialog_ = std::make_unique<FeedbackDialog>(instance_, hwnd_);
    }
    std::string firmware_version;
    const auto info = device_info_map_.find(device_id);
    if (info != device_info_map_.end()) {
        firmware_version = info->second.firmware_version;
    } else if (const auto firmware = firmware_info_map_.find(device_id);
               firmware != firmware_info_map_.end()) {
        firmware_version = firmware->second.current_version;
    }
    feedback_dialog_->Show(config_, device_id, firmware_version,
                           EffectiveUiLanguage(config_.ui_language), initial_content);
}

void Win32App::ShowFeedbackDraft(const std::string& raw_content,
                                 const std::string& device_id) {
    DispatchToUi([this, raw_content, device_id] {
        if (raw_content.empty()) {
            // 只说了唤醒词、没有实质内容：打开空输入框让用户直接补写。
            ShowFeedbackDialog(device_id);
            return;
        }
        const UiLanguage language = EffectiveUiLanguage(config_.ui_language);
        ShowTimedMessage(Tr(StringId::kFeedbackSummarizing, language), 30000);
        // ChatAsync 内部拷贝配置并 detached 线程执行，栈上临时对象安全。
        LLMRefinementClient(config_).SummarizeFeedback(
            raw_content, [this, raw_content, device_id](bool ok, std::string summary) {
                if (!ok) {
                    LogLine("feedback wake: summarization failed: " + summary);
                } else if (summary.empty()) {
                    LogLine("feedback wake: empty summary; using raw transcript");
                }
                DispatchToUi([this, ok, summary = std::move(summary), raw_content,
                              device_id]() mutable {
                    const std::string draft =
                        ChooseFeedbackDraft(ok, summary, raw_content);
                    // 摘要等待期间用户可能已开始新一轮录音；仅在空闲时收起进度提示，
                    // 避免误隐藏新会话的浮窗。
                    if (overlay_ && !(coordinator_ && coordinator_->HasActiveSession())) {
                        overlay_->Hide();
                    }
                    ShowFeedbackDialog(device_id, draft);
                });
            });
    });
}

void Win32App::ShowTrayMenu() {
    RequestConnectedBatteryStatus();
    HMENU menu = CreatePopupMenu();
    const UiLanguage language = EffectiveUiLanguage(config_.ui_language);
    if (has_recoverable_input_) {
        AppendMenuW(menu, MF_STRING, kMenuRestore,
                    TrW(StringId::kMenuRestoreLastInput, language).c_str());
    }
    AppendMenuW(menu, MF_STRING, kMenuPairScan, TrW(StringId::kMenuPairDevice, language).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    // 体感鼠标模式激活时在顶部提示，避免用户不知情下主键变鼠标左键误判"按下没反应"。
    if (coordinator_) {
        bool any_air_mouse = false;
        for (const auto& dev : connected_devices_) {
            if (coordinator_->IsAirMouseActive(dev.id)) { any_air_mouse = true; break; }
        }
        if (any_air_mouse) {
            AppendMenuW(menu, MF_STRING | MF_DISABLED, 0,
                        TrW(StringId::kStatusAirMouseActive, language).c_str());
        }
    }

    if (paired_device_ids_.empty() && connected_devices_.empty()) {
        AppendMenuW(menu, MF_STRING | MF_DISABLED, 0,
                    TrW(StringId::kStatusNoPairedDevices, language).c_str());
    }

    auto find_connected = [&](const std::string& id) -> const ConnectedDevice* {
        for (const auto& device : connected_devices_) {
            if (device.id == id) return &device;
        }
        return nullptr;
    };

    // 小米遥控器判定：连接态 device_info / 固件信息 map 的 hardware 优先，
    // 未连接时回落 config_.paired_devices 持久化的 hardware（配对时写入）。
    auto is_xiaomi_device = [&](const std::string& device_id) {
        const auto info_it = device_info_map_.find(device_id);
        if (info_it != device_info_map_.end() &&
            info_it->second.hardware == kHardwareXiaomiRemote2Pro) {
            return true;
        }
        const auto firmware_it = firmware_info_map_.find(device_id);
        if (firmware_it != firmware_info_map_.end() &&
            firmware_it->second.hardware == kHardwareXiaomiRemote2Pro) {
            return true;
        }
        for (const auto& entry : config_.paired_devices) {
            if (entry.device_id == device_id && entry.hardware == kHardwareXiaomiRemote2Pro) {
                return true;
            }
        }
        return false;
    };

    for (std::size_t i = 0; i < paired_device_ids_.size() && i < 100; ++i) {
        const auto& id = paired_device_ids_[i];
        const auto* connected = find_connected(id);
        const bool is_xiaomi = is_xiaomi_device(id);
        std::string title;
        if (is_xiaomi) {
            // 小米遥控器统一用短名 + MAC 低 4 位（即设备 ID），不用冗长的 BLE local name。
            title = Tr(StringId::kDeviceTypeXiaomiRemote2Pro, language) + "-" + id;
        } else {
            title = connected
                ? (connected->name.empty() ? "VS-" + id : connected->name)
                : "VS-" + id;
        }

        HMENU submenu = CreatePopupMenu();

        // Status
        auto status_text = TrW(connected ? StringId::kStatusConnected : StringId::kStatusScanning, language);
        AppendMenuW(submenu, MF_STRING | MF_DISABLED, 0, status_text.c_str());

        // Hardware + firmware version
        auto info_it = device_info_map_.find(id);
        auto firmware_it = firmware_info_map_.find(id);
        const std::string hardware =
            info_it != device_info_map_.end() && !info_it->second.hardware.empty()
                ? info_it->second.hardware
                : (firmware_it != firmware_info_map_.end() ? firmware_it->second.hardware : std::string{});
        const std::string firmware_version =
            info_it != device_info_map_.end() && !info_it->second.firmware_version.empty()
                ? info_it->second.firmware_version
                : (firmware_it != firmware_info_map_.end() ? firmware_it->second.current_version : std::string{});
        auto identity_text = FirmwareIdentityText(hardware, firmware_version);
        AppendMenuW(submenu, MF_STRING | MF_DISABLED, 0, identity_text.c_str());
        // 设备状态显示：麦克风模式启用时明确标识（与复选框勾选态一致）。
        // virtual_mic（直通）与 wechat_input_method（第三方输入法）都算麦克风模式启用。
        if (config_.OutputProfileForDevice(id).target == OutputTarget::kVirtualMic ||
            config_.OutputProfileForDevice(id).target == OutputTarget::kWechatInputMethod) {
            AppendMenuW(submenu, MF_STRING | MF_DISABLED, 0,
                        TrW(StringId::kStatusMicModeEnabled, language).c_str());
        }

        HMENU theme_menu = CreatePopupMenu();
        const auto theme_it = config_.device_theme_colors.find(id);
        const auto current_theme = theme_it != config_.device_theme_colors.end()
            ? theme_it->second
            : DefaultOverlayThemeColor();
        for (std::size_t color_index = 0;
             color_index < sizeof(kOverlayThemeColors) / sizeof(kOverlayThemeColors[0]);
             ++color_index) {
            const auto color = kOverlayThemeColors[color_index];
            AppendMenuW(
                theme_menu,
                MF_STRING | (current_theme == color ? MF_CHECKED : 0),
                kMenuThemeColorBase + static_cast<UINT>(i * kMenuOptionsPerDevice + color_index),
                LocalizedThemeColorName(color, language).c_str());
        }
        AppendMenuW(submenu, MF_POPUP, reinterpret_cast<UINT_PTR>(theme_menu),
                    TrW(StringId::kMenuThemeColor, language).c_str());

        HMENU size_menu = CreatePopupMenu();
        const auto size_it = config_.device_theme_sizes.find(id);
        const auto current_size = size_it != config_.device_theme_sizes.end()
            ? size_it->second
            : OverlayThemeSize::kBig;
        for (std::size_t size_index = 0;
             size_index < sizeof(kOverlayThemeSizes) / sizeof(kOverlayThemeSizes[0]);
             ++size_index) {
            const auto sz = kOverlayThemeSizes[size_index];
            AppendMenuW(
                size_menu,
                MF_STRING | (current_size == sz ? MF_CHECKED : 0),
                kMenuThemeSizeBase + static_cast<UINT>(i * kMenuOptionsPerDevice + size_index),
                LocalizedThemeSizeName(sz, language).c_str());
        }
        AppendMenuW(submenu, MF_POPUP, reinterpret_cast<UINT_PTR>(size_menu),
                    TrW(StringId::kMenuThemeSize, language).c_str());

        HMENU position_menu = CreatePopupMenu();
        const auto position_it = config_.device_overlay_positions.find(id);
        const auto current_position = position_it != config_.device_overlay_positions.end()
            ? position_it->second
            : DefaultOverlayPosition();
        for (std::size_t position_index = 0;
             position_index < sizeof(kOverlayPositions) / sizeof(kOverlayPositions[0]);
             ++position_index) {
            const auto position = kOverlayPositions[position_index];
            AppendMenuW(
                position_menu,
                MF_STRING | (current_position == position ? MF_CHECKED : 0),
                kMenuOverlayPositionBase + static_cast<UINT>(i * kMenuOptionsPerDevice + position_index),
                LocalizedOverlayPositionName(position, language).c_str());
        }
        AppendMenuW(submenu, MF_POPUP, reinterpret_cast<UINT_PTR>(position_menu),
                    TrW(StringId::kMenuOverlayPosition, language).c_str());

        HMENU translation_menu = CreatePopupMenu();
        const auto current_profile = config_.OutputProfileForDevice(id);
        AppendMenuW(
            translation_menu,
            MF_STRING | (current_profile.transform == TextTransform::kOriginal ? MF_CHECKED : 0),
            kMenuTranslationBase + static_cast<UINT>(i * kMenuTranslationsPerDevice),
            TrW(StringId::kMenuOriginal, language).c_str());
        AppendMenuW(translation_menu, MF_SEPARATOR, 0, nullptr);
        for (std::size_t target_index = 0; target_index < std::size(kTranslationTargets); ++target_index) {
            const auto& target = kTranslationTargets[target_index];
            const auto checked = current_profile.transform == TextTransform::kTranslate &&
                                 current_profile.translation_target == target.code;
            auto title = language == UiLanguage::kSimplifiedChinese
                ? std::wstring(L"翻译为 ") + LocalizedTranslationTargetName(target, language)
                : std::wstring(L"Translate to ") + LocalizedTranslationTargetName(target, language);
            AppendMenuW(
                translation_menu,
                MF_STRING | (checked ? MF_CHECKED : 0),
                kMenuTranslationBase + static_cast<UINT>(i * kMenuTranslationsPerDevice + target_index + 1),
                title.c_str());
        }
        AppendMenuW(submenu, MF_POPUP, reinterpret_cast<UINT_PTR>(translation_menu),
                    TrW(StringId::kMenuTranslation, language).c_str());

        // 麦克风模式复选框：勾选后该设备输出目标覆盖为 virtual_mic（音频只渲染到系统
        // 虚拟麦克风，由当前应用自行取音识别，不触发第三方输入法热键），取消即恢复全局
        // 默认输出。StickS3 与小米遥控器音频在协调器前已归一化，通用。
        const OutputTarget device_mic_target =
            config_.OutputProfileForDevice(id).target;
        const bool mic_mode_enabled =
            device_mic_target == OutputTarget::kVirtualMic ||
            device_mic_target == OutputTarget::kWechatInputMethod;
        AppendMenuW(submenu,
                    MF_STRING | (mic_mode_enabled ? MF_CHECKED : 0),
                    kMenuMicModeBase + static_cast<UINT>(i),
                    TrW(StringId::kMenuMicMode, language).c_str());

        // 编码器设置入口：仅 StickS3 且编码器在线（encoder_present）时显示；
        // 未知（老固件/未上报）默认显示，避免误隐藏；小米遥控器无编码器，不显示。
        const bool encoder_present =
            info_it == device_info_map_.end() || info_it->second.encoder_present;
        if (!is_xiaomi && encoder_present) {
            AppendMenuW(submenu, MF_STRING,
                        kMenuEncoderSettingsBase + static_cast<UINT>(i),
                        TrW(StringId::kMenuEncoderSettings, language).c_str());
        }

        // 设备交互设置入口：仅 StickS3 显示（IMU 唤醒灵敏度/敲击方向键/体感灵敏度
        // 均为 StickS3 能力，小米遥控器无对应实现）。
        if (!is_xiaomi) {
            AppendMenuW(submenu, MF_STRING,
                        kMenuInteractionSettingsBase + static_cast<UINT>(i),
                        TrW(StringId::kMenuInteractionSettings, language).c_str());
        }

        // 遥控器设置入口：仅小米遥控器显示（gain_db/double_click_ms 由桌面端
        // XiaomiAtvvSession::Options 消费，resolver 在会话创建时执行——热更对已连接
        // 会话不生效，重连后生效）。
        if (is_xiaomi) {
            AppendMenuW(submenu, MF_STRING,
                        kMenuRemoteSettingsBase + static_cast<UINT>(i),
                        TrW(StringId::kMenuRemoteSettings, language).c_str());
            // 按键映射入口：key_map 由桌面端 XiaomiAtvvSession 按键分发消费。
            AppendMenuW(submenu, MF_STRING,
                        kMenuXiaomiKeymapBase + static_cast<UINT>(i),
                        TrW(StringId::kMenuXiaomiKeymap, language).c_str());
        } else {
            // 网关模式按键映射入口（P1）：遥控器配对在 StickS3 上（不直连桌面端），
            // 映射编辑走全局默认 [xiaomi.keys]，协调器经 gateway_keymap_set 下发
            // 固件软件路由，按键沿以 gateway_key 事件回流注入。
            AppendMenuW(submenu, MF_STRING,
                        kMenuXiaomiKeymapBase + static_cast<UINT>(i),
                        TrW(StringId::kMenuXiaomiKeymap, language).c_str());
        }

        // 电池电压监测入口：仅 StickS3 连接设备显示（power_log 导出需要活跃 BLE
        // 连接；小米遥控器电池经标准 Battery Service 显示，无此工具）。
        if (!is_xiaomi && connected) {
            AppendMenuW(submenu, MF_STRING,
                        kMenuBatteryMonitorBase + static_cast<UINT>(i),
                        TrW(StringId::kMenuBatteryMonitor, language).c_str());
        }

        // 固件更新块：仅 StickS3（小米遥控器无 VoiceStick OTA 链路）。
        if (!is_xiaomi && firmware_it != firmware_info_map_.end()) {
            const auto& firmware = firmware_it->second;
            if (firmware.is_checking) {
                AppendMenuW(submenu, MF_STRING | MF_DISABLED, 0,
                            TrW(StringId::kFirmwareChecking, language).c_str());
            } else if (!firmware.error_message.empty()) {
                auto error_text = TrW(StringId::kFirmwareCheckFailed, language);
                AppendMenuW(submenu, MF_STRING | MF_DISABLED, 0, error_text.c_str());
            } else if (firmware.update_available && !firmware.latest_version.empty()) {
                auto update_text = FormatText(TrW(StringId::kFirmwareUpdateAvailableMenu, language),
                                              {Utf16(firmware.latest_version)});
                AppendMenuW(submenu, MF_STRING | MF_DISABLED, 0, update_text.c_str());
                auto update_action = FormatText(TrW(StringId::kFirmwareUpdateTo, language),
                                                {Utf16(firmware.latest_version)});
                AppendMenuW(submenu,
                            connected ? MF_STRING : (MF_STRING | MF_DISABLED),
                            kMenuUpdateFirmwareBase + static_cast<UINT>(i),
                            update_action.c_str());
            } else if (!firmware.latest_version.empty() && !firmware.current_version.empty()) {
                AppendMenuW(submenu, MF_STRING | MF_DISABLED, 0,
                            TrW(StringId::kMenuFirmwareUpToDate, language).c_str());
            } else if (!firmware.latest_version.empty()) {
                auto latest_text = FormatText(TrW(StringId::kFirmwareLatestMenu, language),
                                             {Utf16(firmware.latest_version)});
                AppendMenuW(submenu, MF_STRING | MF_DISABLED, 0, latest_text.c_str());
                auto update_action = FormatText(TrW(StringId::kFirmwareUpdateTo, language),
                                                {Utf16(firmware.latest_version)});
                AppendMenuW(submenu,
                            connected ? MF_STRING : (MF_STRING | MF_DISABLED),
                            kMenuUpdateFirmwareBase + static_cast<UINT>(i),
                            update_action.c_str());
            }
        }

        if (!is_xiaomi && connected) {
            AppendMenuW(submenu, MF_STRING,
                        kMenuUpdateFirmwareFromFileBase + static_cast<UINT>(i),
                        TrW(StringId::kMenuUpdateFirmwareFromFile, language).c_str());
            // 运行时主页图标替换（StickS3，固件需含 home_icon_* 协议；见 protocol.md）
            AppendMenuW(submenu, MF_STRING,
                        kMenuHomeIconBase + static_cast<UINT>(i),
                        TrW(StringId::kMenuHomeIconChange, language).c_str());
            AppendMenuW(submenu, MF_STRING,
                        kMenuHomeIconResetBase + static_cast<UINT>(i),
                        TrW(StringId::kMenuHomeIconReset, language).c_str());
        }
        AppendMenuW(submenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(submenu, MF_STRING, kMenuForgetBase + static_cast<UINT>(i),
                    TrW(StringId::kMenuForgetDevice, language).c_str());

        std::wstring menu_title = Utf16(title);
        // 小米遥控器标题已含「小米遥控器2Pro」短名，无需再追加类型后缀（StickS3 标题保持原样）。
        const auto battery_it = device_battery_map_.find(id);
        if (battery_it != device_battery_map_.end()) {
            const auto& battery = battery_it->second;
            menu_title = DeviceTitleWithBattery(menu_title,
                                                battery.level_percent,
                                                battery.charging,
                                                battery.usb_powered,
                                                language);
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(submenu), menu_title.c_str());
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    HMENU interaction_menu = CreatePopupMenu();
    AppendMenuW(interaction_menu,
                MF_STRING | (config_.interaction_mode == InteractionMode::kHoldToTalk ? MF_CHECKED : 0),
                kMenuHoldToTalk,
                TrW(StringId::kMenuHoldToTalk, language).c_str());
    AppendMenuW(interaction_menu,
                MF_STRING | (config_.interaction_mode == InteractionMode::kClickToTalk ? MF_CHECKED : 0),
                kMenuClickToTalk,
                TrW(StringId::kMenuClickToTalk, language).c_str());
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(interaction_menu),
                TrW(StringId::kMenuInteraction, language).c_str());

    HMENU hotkey_menu = CreatePopupMenu();
    AppendMenuW(hotkey_menu,
                MF_STRING | (config_.global_hotkey_enabled ? MF_CHECKED : 0),
                kMenuHotkeyEnabled,
                TrW(StringId::kMenuHotkeyEnabled, language).c_str());
    AppendMenuW(hotkey_menu, MF_SEPARATOR, 0, nullptr);
    bool is_custom_hotkey = true;
    for (std::size_t i = 0; i < sizeof(kHotkeyPresets) / sizeof(kHotkeyPresets[0]); ++i) {
        const auto& preset = kHotkeyPresets[i];
        const auto checked = config_.global_hotkey_enabled && config_.global_hotkey == preset.name;
        if (config_.global_hotkey == preset.name) {
            is_custom_hotkey = false;
        }
        AppendMenuW(
            hotkey_menu,
            MF_STRING | (checked ? MF_CHECKED : 0),
            kMenuHotkeyBase + static_cast<UINT>(i),
            preset.display_name);
    }
    AppendMenuW(hotkey_menu, MF_SEPARATOR, 0, nullptr);
    std::wstring custom_menu_text = TrW(StringId::kMenuHotkeyCustom, language);
    UINT custom_menu_flags = MF_STRING;
    if (is_custom_hotkey && !config_.global_hotkey.empty()) {
        custom_menu_text = TrW(StringId::kMenuHotkeyCustom, language) + L" " + Utf16FromUtf8(config_.global_hotkey);
        if (config_.global_hotkey_enabled) {
            custom_menu_flags |= MF_CHECKED;
        }
    }
    AppendMenuW(hotkey_menu, custom_menu_flags, kMenuHotkeyCustom, custom_menu_text.c_str());
    // 按住说话热键（本地语音识别）：常驻显示当前键名，点击打开录入对话框
    //（HotkeySettingsDialog PTT 模式，单键语义如 right ctrl）。
    std::wstring ptt_menu_text = TrW(StringId::kMenuLocalMicHotkey, language);
    if (!config_.local_asr.push_to_talk_key.empty()) {
        ptt_menu_text += L" " + Utf16FromUtf8(config_.local_asr.push_to_talk_key);
    }
    AppendMenuW(hotkey_menu, MF_STRING, kMenuLocalMicHotkey, ptt_menu_text.c_str());
    if (global_hotkey_ && !global_hotkey_->IsRegistered()) {
        AppendMenuW(hotkey_menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(hotkey_menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0,
                    TrW(StringId::kMenuHotkeyConflictTitle, language).c_str());
    }
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(hotkey_menu),
                TrW(StringId::kMenuHotkey, language).c_str());

    HMENU output_menu = CreatePopupMenu();
    AppendMenuW(output_menu,
                MF_STRING | (config_.default_output_profile.target == OutputTarget::kFocusedApp ? MF_CHECKED : 0),
                kMenuOutputFocusedApp,
                TrW(StringId::kMenuOutputFocusedApp, language).c_str());
    AppendMenuW(output_menu,
                MF_STRING | (config_.default_output_profile.target == OutputTarget::kSubtitle ? MF_CHECKED : 0),
                kMenuOutputSubtitle,
                TrW(StringId::kMenuOutputSubtitle, language).c_str());
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(output_menu),
                TrW(StringId::kMenuOutput, language).c_str());

    AppendMenuW(menu,
                MF_STRING | (config_.auto_enter ? MF_CHECKED : 0),
                kMenuAutoEnter,
                TrW(StringId::kMenuAutoEnter, language).c_str());
    if (!config_.portable_mode) {
        AppendMenuW(menu,
                    MF_STRING | (config_.launch_at_login ? MF_CHECKED : 0),
                    kMenuLaunchAtLogin,
                    TrW(StringId::kMenuLaunchAtLogin, language).c_str());
    }
    AppendMenuW(menu,
                MF_STRING | (config_.selection_hotword_enabled ? MF_CHECKED : 0),
                kMenuSelectionHotword,
                TrW(StringId::kMenuSelectionHotword, language).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuSettings, TrW(StringId::kMenuSettings, language).c_str());
    // 体感鼠标调参入口已从托盘菜单隐藏；kMenuAirMouseTuning 命令处理与
    // air_mouse_tuning_window 保留，需要时可恢复菜单项重新启用。
    if (!config_.portable_mode) {
        AppendMenuW(menu, MF_STRING, kMenuCheckAppUpdates,
                    TrW(StringId::kMenuCheckAppUpdates, language).c_str());
    }
    AppendMenuW(menu, MF_STRING, kMenuFlashTool,
                TrW(StringId::kMenuFlashTool, language).c_str());
    AppendMenuW(menu, MF_STRING, kMenuCorpusTool,
                TrW(StringId::kMenuCorpusTool, language).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuRelaunchElevated,
                TrW(StringId::kMenuRelaunchElevated, language).c_str());
    AppendMenuW(menu, MF_STRING, kMenuFeedback,
                TrW(StringId::kMenuFeedback, language).c_str());
    AppendMenuW(menu, MF_STRING, kMenuQuit, TrW(StringId::kMenuQuit, language).c_str());
    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}

void Win32App::SyncLaunchAtLogin() {
    if (config_.portable_mode) {
        LogLine("Portable mode — skipping launch-at-login sync");
        return;
    }
    // 清单为 asInvoker 不提权，开机自启用标准 HKCU\...\Run 注册表项即可，无需任务计划程序。
    // 一次性迁移：删除历史 requireAdministrator 方案遗留的"VoiceStickAutoStart"任务计划程序
    // 任务，避免它仍以 Highest 权限拉起本 asInvoker exe（导致去管理员后仍弹 UAC）。best-effort，
    // 失败忽略（任务从未注册过时 schtasks 退出码非 0，属正常情况）。
    static std::once_flag legacy_task_cleaned;
    std::call_once(legacy_task_cleaned, [] {
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::wstring cmd =
            L"C:\\Windows\\System32\\schtasks.exe /Delete /TN VoiceStickAutoStart /F";
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 3000);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            LogLine("Legacy autostart scheduled task cleanup attempted");
        } else {
            LogLine("Legacy autostart cleanup skipped (schtasks launch failed)");
        }
    });
    constexpr const wchar_t* kRunKeyPath =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    constexpr const wchar_t* kRunValueName = L"VoiceStick";

    const std::wstring command = CurrentExecutableCommand();
    if (command.empty()) {
        LogLine("Launch at login sync failed: failed to resolve executable path");
        throw std::runtime_error("failed to resolve executable path for launch-at-login");
    }

    HKEY key = nullptr;
    LSTATUS status = RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0,
                                   KEY_SET_VALUE, &key);
    if (status != ERROR_SUCCESS) {
        LogLine("Launch at login sync failed: RegOpenKeyExW hr=" + std::to_string(status));
        throw std::runtime_error("failed to open HKCU Run key for launch-at-login");
    }

    if (!config_.launch_at_login) {
        status = RegDeleteValueW(key, kRunValueName);
        RegCloseKey(key);
        if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND) {
            LogLine("Launch at login sync failed: RegDeleteValueW hr=" + std::to_string(status));
            throw std::runtime_error("failed to delete launch-at-login run value");
        }
        LogLine("Launch at login disabled (run value deleted)");
        return;
    }

    status = RegSetValueExW(key, kRunValueName, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(command.c_str()),
                            static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    if (status != ERROR_SUCCESS) {
        LogLine("Launch at login sync failed: RegSetValueExW hr=" + std::to_string(status));
        throw std::runtime_error("failed to set launch-at-login run value");
    }
    LogLine("Launch at login enabled (HKCU Run value set)");
}

void Win32App::SaveInputOptions() {
    try {
        config_.SavePreservingDiskCredentials();
        SyncLaunchAtLogin();
        SyncSelectionHotword();
        ApplyUpdatedConfig();
        if (global_hotkey_) {
            global_hotkey_->Unregister();
            if (config_.global_hotkey_enabled) {
                if (global_hotkey_->Register(config_.global_hotkey)) {
                    LogLine("Global hotkey registered: " + config_.global_hotkey);
                    SetStatus("Global hotkey: " + config_.global_hotkey);
                } else {
                    LogLine("Global hotkey registration failed: " + config_.global_hotkey);
                    if (config_.debug_audio_cache) {
                        const auto language = EffectiveUiLanguage(config_.ui_language);
                        ShowNotification(Tr(StringId::kNotificationHotkeyConflictTitle, language),
                                         config_.global_hotkey + " " + Tr(StringId::kNotificationHotkeyConflictBody, language));
                    }
                    SetStatus("Hotkey registration failed: " + config_.global_hotkey + " (conflict)");
                }
            } else {
                SetStatus("Global hotkey disabled");
                LogLine("Global hotkey disabled");
            }
        }
        LogLine("Input options saved");
    } catch (const std::exception& error) {
        LogLine(std::string("Input options save failed: ") + error.what());
        SetStatus("Input save failed");
    }
}

void Win32App::SyncSelectionHotword() {
    if (!selection_hotword_manager_) return;
    selection_hotword_manager_->SetLanguage(EffectiveUiLanguage(config_.ui_language));
    selection_hotword_manager_->SetMaxLength(config_.hotword_process_enabled
                                                 ? SelectionHotwordManager::kMaxProcessLen
                                                 : SelectionHotwordManager::kMaxHotwordLen);
    selection_hotword_manager_->SetEnabled(config_.selection_hotword_enabled);
    if (correction_dialog_) {
        correction_dialog_->SetLanguage(EffectiveUiLanguage(config_.ui_language));
    }
}

void Win32App::ProcessHotwordWithLlm(const std::string& text) {
    const auto lang = EffectiveUiLanguage(config_.ui_language);
    // Trim 语义判空：纯空白 key 视为未配置。
    if (config_.llm_api_key.find_first_not_of(" \t\r\n") == std::string::npos) {
        const bool session_active = coordinator_ && coordinator_->HasActiveSession();
        if (session_active || !overlay_) {
            ShowNotification(Tr(StringId::kSettingsSectionHotwordProcess, lang),
                             Tr(StringId::kHotwordProcessNoKey, lang));
        } else {
            overlay_->ShowTimedMessage(Tr(StringId::kHotwordProcessNoKey, lang), 3000);
        }
        return;
    }
    // 会话活跃时浮窗被状态机占用（如确认倒计时），静默提炼，最终反馈走托盘气泡。
    const bool session_active = coordinator_ && coordinator_->HasActiveSession();
    if (!session_active && overlay_) {
        overlay_->ShowRefining(Tr(StringId::kHotwordProcessExtracting, lang));
    }
    // ChatAsync 内部拷贝配置并 detached 线程执行，栈上临时对象安全。
    HotwordExtractor(config_).Extract(text, config_.hotword_process_prompt,
        [this](bool ok, std::string result) {
            DispatchToUi([this, ok, result = std::move(result)]() mutable {
                OnHotwordExtracted(ok, result);
            });
        });
}

void Win32App::OnHotwordExtracted(bool ok, const std::string& result) {
    const auto lang = EffectiveUiLanguage(config_.ui_language);
    // 会话活跃时不碰 overlay（避免踩掉确认倒计时等状态机浮窗），反馈统一走托盘气泡。
    const bool session_active = coordinator_ && coordinator_->HasActiveSession();
    const auto feedback = [&](const std::string& message) {
        if (session_active || !overlay_) {
            ShowNotification(Tr(StringId::kSettingsSectionHotwordProcess, lang), message);
        } else {
            overlay_->ShowTimedMessage(message, 3000);
        }
    };
    if (!ok) {
        LogLine("Hotword extraction failed: " + result);
        feedback(Tr(StringId::kHotwordProcessFailed, lang));
        return;
    }
    const auto extracted = HotwordExtractor::ParseExtractResult(result);
    if (extracted.empty()) {
        LogLine("Hotword extraction: no words parsed");
        feedback(Tr(StringId::kHotwordProcessEmptyResult, lang));
        return;
    }
    const auto new_words = HotwordExtractor::DiffNewHotwords(extracted, config_.asr_hotwords);
    if (new_words.empty()) {
        LogLine("Hotword extraction: all duplicates");
        feedback(Tr(StringId::kHotwordProcessAllDuplicate, lang));
        return;
    }
    // 新词逐个加入活跃分类。智能热词管理开启时经协调器加词：满 25 自动逐出低
    // 活跃度词腾位（协调器已落盘并同步，返回值覆盖本地副本即可）；关闭时按
    // 原逻辑满 25 停止并自行保存应用。
    std::vector<std::string> added;
    const bool smart_path = config_.smart_hotword_enabled && coordinator_;
    for (const auto& word : new_words) {
        if (smart_path) {
            auto updated = coordinator_->AddHotwordWithEviction(word);
            if (!updated) break;
            config_ = std::move(*updated);
        } else if (!AddHotwordToActiveCategory(config_, word)) {
            break;
        }
        added.push_back(word);
    }
    if (added.empty()) {
        LogLine("Hotword extraction: active category full, nothing added");
        feedback(Tr(StringId::kSelectionHotwordCategoryFullTitle, lang) + " " +
                 Tr(StringId::kSelectionHotwordCategoryFullBody, lang));
        return;
    }
    if (!smart_path) {
        try {
            config_.SavePreservingDiskCredentials();
        } catch (const std::exception& e) {
            LogLine(std::string("Save config on hotword extract failed: ") + e.what());
        }
        ApplyUpdatedConfig();
    }
    // 顿号拼接实际加入的新词列表用于浮窗展示（重复词不展示）。
    std::string joined;
    for (std::size_t i = 0; i < added.size(); ++i) {
        if (i != 0) joined += "、";
        joined += added[i];
    }
    feedback(Tr(StringId::kHotwordProcessAdded, lang) + joined);
    LogLine("Hotwords extracted and added: " + joined);
}

void Win32App::ShowHotwordActivityDialog() {
    if (!coordinator_) return;
    // 每次重建（与 ShowSettings 同模式）：快照对话框只读，重建确保拿到最新接线和语言。
    hotword_activity_dialog_ = std::make_unique<HotwordActivityDialog>(
        instance_, hwnd_, EffectiveUiLanguage(config_.ui_language));
    hotword_activity_dialog_->take_snapshot = [this]() {
        return coordinator_ ? coordinator_->TakeHotwordActivitySnapshot()
                            : HotwordActivityDialog::SnapshotType{};
    };
    hotword_activity_dialog_->remove_evicted_words = [this](const std::vector<std::string>& words) {
        if (coordinator_) coordinator_->RemoveEvictedWords(words);
    };
    hotword_activity_dialog_->Show();
}

} // namespace voicestick
