#include "voice_stick_flash_tool.h"

#include <Windows.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <string>

namespace voicestick {

namespace {

// 大小写不敏感比较扩展名。
bool HasBinExtension(const std::filesystem::path& path) {
    std::wstring ext = path.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return ext == L".bin";
}

void EmitFinished(std::function<void(const FlashEvent&)> on_event,
                  bool success, bool cancelled) {
    FlashEvent e;
    e.kind = FlashEvent::kFinished;
    e.text = success ? L"烧录完成" : (cancelled ? L"已取消" : L"烧录失败");
    e.success = success;
    e.cancelled = cancelled;
    if (on_event) on_event(e);
}

} // namespace

FlashTool::FlashTool(FlashOptions options,
                     std::filesystem::path python_exe,
                     IFlashProcessRunner* runner,
                     std::function<void(const FlashEvent&)> on_event)
    : options_(std::move(options)),
      python_exe_(std::move(python_exe)),
      runner_(runner),
      on_event_(std::move(on_event)) {}

bool FlashTool::Run() {
    // 校验：串口非空。
    if (options_.serial_port.empty()) {
        EmitFinished(on_event_, false, false);
        return false;
    }
    // 校验：固件后缀 .bin。
    if (!HasBinExtension(options_.firmware_path)) {
        EmitFinished(on_event_, false, false);
        return false;
    }
    // 校验：固件文件存在。
    std::error_code ec;
    if (!std::filesystem::exists(options_.firmware_path, ec)) {
        EmitFinished(on_event_, false, false);
        return false;
    }

    // 构造命令序列。
    const auto commands = BuildEsptoolCommandSequence(options_, python_exe_);

    // 逐条运行。
    for (const auto& argv : commands) {
        EsptoolProgressParser parser(on_event_);
        const int exit_code = runner_->Run(argv, [&](const std::string& line) {
            parser.FeedLine(line);
        });

        if (exit_code == 0) continue;  // 成功，继续下一条

        if (exit_code == kFlashCancelledExitCode) {
            // 用户取消。
            EmitFinished(on_event_, false, true);
            return false;
        }

        // 失败：发错误事件 + 结束事件。
        FlashEvent err;
        err.kind = FlashEvent::kError;
        err.text = L"esptool 退出码 " + std::to_wstring(exit_code);
        if (on_event_) on_event_(err);
        EmitFinished(on_event_, false, false);
        return false;
    }

    // 全部命令成功。
    EmitFinished(on_event_, true, false);
    return true;
}

void FlashTool::Cancel() {
    if (runner_) runner_->Cancel();
}

std::filesystem::path FindPythonExe() {
    wchar_t exe_path[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exe_path, MAX_PATH) == 0) return {};
    const auto exe_dir = std::filesystem::path(exe_path).parent_path();
    const auto dev_path = exe_dir / L"flash_payload" / L"python" / L"python.exe";
    if (std::filesystem::exists(dev_path)) return dev_path;
    const auto msi_path = exe_dir / L"FlashTool" / L"python" / L"python.exe";
    if (std::filesystem::exists(msi_path)) return msi_path;
    return dev_path;  // 回退到开发路径，调用方 exists 校验后报错
}

bool IsVoiceStickRunning() {
    return FindWindowW(L"VoiceStickWindow", nullptr) != nullptr;
}

FlashProcessRunner::~FlashProcessRunner() { Cancel(); }

int FlashProcessRunner::Run(const std::vector<std::wstring>& argv,
                            const std::function<void(const std::string& line)>& on_line) {
    if (argv.empty()) return -1;

    std::wstring cmd_line = JoinCommandLine(argv);

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE pipe_read = nullptr, pipe_write = nullptr;
    if (!CreatePipe(&pipe_read, &pipe_write, &sa, 0)) return -1;
    SetHandleInformation(pipe_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = pipe_write;
    si.hStdError = pipe_write;

    PROCESS_INFORMATION pi{};

    std::vector<wchar_t> cmd_buf(cmd_line.begin(), cmd_line.end());
    cmd_buf.push_back(L'\0');

    if (!CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pipe_read);
        CloseHandle(pipe_write);
        return -1;
    }

    CloseHandle(pipe_write);
    process_handle_.store(pi.hProcess);
    const HANDLE thread_handle = pi.hThread;

    // 逐行读取 stdout/stderr
    std::string accumulated;
    char buffer[4096];
    DWORD bytes_read = 0;
    while (ReadFile(pipe_read, buffer, sizeof(buffer),
                    &bytes_read, nullptr) &&
           bytes_read > 0) {
        accumulated.append(buffer, bytes_read);
        std::size_t pos = 0;
        while (true) {
            auto newline = accumulated.find('\n', pos);
            if (newline == std::string::npos) break;
            std::string line = accumulated.substr(pos, newline - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (on_line) on_line(line);
            pos = newline + 1;
        }
        accumulated = accumulated.substr(pos);
    }

    CloseHandle(pipe_read);
    WaitForSingleObject(pi.hProcess, INFINITE);

    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);

    // 先清空原子句柄再 CloseHandle，避免 Cancel() 对已关闭句柄调用 TerminateProcess。
    process_handle_.store(nullptr);
    CloseHandle(pi.hProcess);
    CloseHandle(thread_handle);

    // 处理最后无换行符的残留输出
    if (!accumulated.empty() && on_line) {
        on_line(accumulated);
    }

    return static_cast<int>(exit_code);
}

void FlashProcessRunner::Cancel() {
    HANDLE h = static_cast<HANDLE>(process_handle_.load());
    if (h) {
        TerminateProcess(h, static_cast<UINT>(kFlashCancelledExitCode));
    }
}

} // namespace voicestick
