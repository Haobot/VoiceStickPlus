#include "flash_tool_cli.h"

#include "cmd_line.h"
#include "flash_tool_dialog.h"

#include <Windows.h>
#include <shellapi.h>

#include <cstdio>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR cmd_line, int show_cmd) {
    // CLI 无头模式：出现 --file/--port/--mode/--baud 任一已知选项即走 CLI
    //（约定 Doc/Plan/voicestick-flash-cli.md）；无已知参数 → 原 GUI 流程。
    if (cmd_line && *cmd_line) {
        int argc = 0;
        if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
            const auto parsed = voicestick::ParseFlashCliArgs(argc, argv);
            LocalFree(argv);
            if (parsed.has_intent) {
                if (!parsed.valid) {
                    std::fprintf(stderr,
                                 "error: invalid arguments (expected --file <bin> "
                                 "[--port COMx] [--mode full|app|erase] [--baud N])\n");
                    return parsed.error_code;
                }
                return voicestick::RunFlashCli(parsed.request);
            }
        }
    }

    voicestick::FlashToolDialog dialog(instance, show_cmd);
    return dialog.Run();
}
