#include "flash_tool_cli.h"

#include "com_port_selector.h"
#include "voice_stick_flash_tool.h"

#include <Windows.h>

#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <string>

namespace voicestick {

namespace {

// 宽字符 → UTF-8（stdout/stderr 统一 UTF-8 字节流，供程序解析）。
std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int len =
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<std::size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), len, nullptr, nullptr);
    return out;
}

void Emit(const char* kind, const std::wstring& text) {
    std::printf("[%s] %s\n", kind, WideToUtf8(text).c_str());
    std::fflush(stdout);
}

// 扩展名大小写不敏感的 .bin 判定（与 GUI 过滤器同口径）。
bool HasBinExtension(const std::filesystem::path& path) {
    std::wstring ext = path.extension().wstring();
    for (auto& c : ext) c = static_cast<wchar_t>(std::towlower(c));
    return ext == L".bin";
}

} // namespace

int RunFlashCli(const FlashCliRequest& request) {
    // 1) 参数校验 → 2。
    std::error_code ec;
    const std::filesystem::path firmware(request.file_path);
    if (!std::filesystem::exists(firmware, ec)) {
        std::fprintf(stderr, "error: firmware file not found: %s\n",
                     request.file_path.c_str());
        return 2;
    }
    if (!HasBinExtension(firmware)) {
        std::fprintf(stderr, "error: firmware file must be .bin: %s\n",
                     request.file_path.c_str());
        return 2;
    }

    // 2) esptool 自包含 Python 运行时 → 3。
    const auto python_exe = FindPythonExe();
    if (python_exe.empty() || !std::filesystem::exists(python_exe, ec)) {
        std::fprintf(stderr,
                     "error: esptool Python runtime not found "
                     "(expected flash_payload/python or FlashTool/python next to exe)\n");
        return 3;
    }

    // 3) 串口：显式指定或自动探测 → 3（无候选）。
    std::wstring port;
    if (request.port) {
        port.assign(request.port->begin(), request.port->end());
    } else {
        const auto* best = SelectBestComPort(EnumerateComPorts());
        if (!best) {
            std::fprintf(stderr,
                         "error: no candidate serial port found; "
                         "connect the device or pass --port COMx\n");
            return 3;
        }
        port = best->device;
        Emit("stage", L"auto-selected port " + port);
    }

    // 4) 无人值守语义：警告/提示走 stderr，不弹窗不阻断（spec §4）。
    if (IsVoiceStickRunning()) {
        std::fprintf(stderr,
                     "warning: VoiceStick is running; flashing will reset the "
                     "device and disconnect Bluetooth.\n");
    }
    if (request.mode != "app") {
        std::fprintf(stderr,
                     "notice: flash finishes without reset; press the power "
                     "button manually to restart the device.\n");
    }

    // 5) 执行烧录：事件 → stdout 结构化行。
    FlashOptions opts;
    opts.serial_port = port;
    opts.firmware_path = firmware;
    opts.baud = request.baud;
    opts.mode = request.mode == "app"    ? FlashMode::kAppOnly
                : request.mode == "erase" ? FlashMode::kEraseThenFull
                                          : FlashMode::kFullMerged;

    FlashProcessRunner runner;
    bool done_emitted = false;
    FlashTool tool(opts, python_exe, &runner, [&](const FlashEvent& event) {
        switch (event.kind) {
            case FlashEvent::kStage:
                Emit("stage", event.text);
                break;
            case FlashEvent::kProgress: {
                const std::string line =
                    std::to_string(event.percent) + "% " + WideToUtf8(event.text);
                std::printf("[progress] %s\n", line.c_str());
                std::fflush(stdout);
                break;
            }
            case FlashEvent::kLogLine:
                Emit("log", event.text);
                break;
            case FlashEvent::kError:
                Emit("error", event.text);
                break;
            case FlashEvent::kFinished:
                Emit("done", (event.success && !event.cancelled) ? L"ok" : L"fail");
                done_emitted = true;
                break;
        }
    });

    const bool success = tool.Run();
    // 兜底：FlashTool::Run 正常必发 kFinished；万一没有，补 [done] 保证程序侧
    // 不死等（[done] 仍为最后一行）。
    if (!done_emitted) Emit("done", success ? L"ok" : L"fail");
    return success ? 0 : 1;
}

} // namespace voicestick
