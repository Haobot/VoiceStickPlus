#pragma once

#include "cmd_line.h"

namespace voicestick {

// 无头烧录执行（VoiceStickFlash CLI 模式）。
// 约定（Doc/Plan/voicestick-flash-cli.md）：
//   stdout 逐行输出结构化事件 [stage]/[progress]/[log]/[error]/[done]，
//   [done]（ok|fail）必为最后一行；警告/提示走 stderr。
// 返回进程退出码：0 成功 / 1 烧录失败 / 2 参数错误 / 3 环境错误。
int RunFlashCli(const FlashCliRequest& request);

} // namespace voicestick
