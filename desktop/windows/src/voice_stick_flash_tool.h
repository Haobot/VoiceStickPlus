#pragma once

#include "esptool_flash_command.h"
#include "esptool_progress.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace voicestick {

// esptool 子进程运行器接口（真实实现用 CreateProcess；测试注入 FakeFlashRunner）。
class IFlashProcessRunner {
public:
    virtual ~IFlashProcessRunner() = default;
    // 运行子进程，逐行回调 stdout/stderr。返回退出码。
    virtual int Run(const std::vector<std::wstring>& argv,
                    const std::function<void(const std::string& line)>& on_line) = 0;
    // 取消正在运行的子进程（TerminateProcess）。
    virtual void Cancel() = 0;
};

// 子进程被取消时返回的特殊退出码。
inline constexpr int kFlashCancelledExitCode = 0x1000;

// esptool 子进程运行器（CreateProcess + 管道读取，CREATE_NO_WINDOW）。
// GUI 与 CLI 共用；成员用 void* 存进程句柄（HANDLE 即 void*），避免头文件引入 Windows.h。
class FlashProcessRunner : public IFlashProcessRunner {
public:
    ~FlashProcessRunner() override;
    int Run(const std::vector<std::wstring>& argv,
            const std::function<void(const std::string& line)>& on_line) override;
    void Cancel() override;

private:
    std::atomic<void*> process_handle_{nullptr};
};

// 烧录编排器：构造命令 → 运行子进程 → 解析进度 → 事件回调。
class FlashTool {
public:
    FlashTool(FlashOptions options,
              std::filesystem::path python_exe,
              IFlashProcessRunner* runner,
              std::function<void(const FlashEvent&)> on_event);

    // 运行烧录流程。成功返回 true，失败/取消返回 false。
    bool Run();
    // 取消正在进行的烧录。
    void Cancel();

private:
    FlashOptions options_;
    std::filesystem::path python_exe_;
    IFlashProcessRunner* runner_;
    std::function<void(const FlashEvent&)> on_event_;
};

// 查找 esptool 自包含 Python 运行时路径。
// 开发构建：exe 同级 flash_payload\python\python.exe
// MSI 安装：exe 同级 FlashTool\python\python.exe
// 找不到时返回开发路径（调用方用 exists 校验并报错）。GUI 与 CLI 共用。
std::filesystem::path FindPythonExe();

// 检测 VoiceStickApp 是否在运行（烧录会复位设备断开 BLE，调用方据此警告）。GUI 与 CLI 共用。
bool IsVoiceStickRunning();

} // namespace voicestick
