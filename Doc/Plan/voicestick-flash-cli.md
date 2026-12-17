# VoiceStickFlash CLI（无头烧录）设计

- 日期：2026-12-17
> 状态：已实施（CLI 无头模式随 v2.6.0 发布，单测与构建验证见提交 17e9adb2）
- 关联：`Doc/Plan/windows-com-flash-tool.md`（GUI 版原始设计，本为其 CLI 扩展）

## 1. 背景与目标

VoiceStickFlash 目前是纯 GUI（`wWinMain` 忽略 `cmd_line`），无法被程序无人值守调用。
目标：增加 CLI 无头模式，供未来程序（VoiceStick 主程序内嵌、E2E 脚本、运维批处理）以
子进程方式自动执行烧录，要求**可靠退出码 + 可解析的进度输出 + 不依赖任何交互弹窗**。

非目标：不做 GUI 改造；不做固件下载（沿用「本地文件直烧」安全边界）；不新增 JSON 输出
（前缀行已可解析，真有需要再加 `--json`，YAGNI）。

## 2. 方案选型

| 方案 | 结论 |
|---|---|
| **A. 直调 `FlashTool`（选定）** | `FlashTool` 本就回调驱动、零 GUI 依赖；CLI = 解析 argv → `FlashOptions` → `Run` + 事件打 stdout。改动最小。 |
| B. 包装 `scripts/idf_cli.py` | 依赖本机 ESP-IDF 环境，违背本工具「普通用户可用」定位（见 windows-com-flash-tool.md §2）。否决。 |
| C. 伪 GUI 自动点击 | MessageBox 无人值守必挂死；自动化脆弱。否决。 |

## 3. 命令行接口

```text
VoiceStickFlash.exe --file <bin路径> [--port COMx] [--mode full|app|erase] [--baud N]
```

| 参数 | 必填 | 缺省 | 说明 |
|---|---|---|---|
| `--file <path>` | ✅ | — | 固件 bin 路径；**出现该参数即触发 CLI 模式** |
| `--port <COMx>` | ❌ | 自动探测 | 缺省复用 GUI 同款串口评分逻辑（303A 加权取最佳）；显式传入则直接使用不探测 |
| `--mode` | ❌ | `full` | `full`=整包(0x0)、`app`=仅应用(0x10000)、`erase`=完全擦除后整包 |
| `--baud <N>` | ❌ | 921600 | 对齐 GUI 默认；注意 `FlashOptions` 结构体字段默认 460800 是历史值，CLI 路径显式传 921600 |

- 解析约定对齐 `cmd_line.cc` 既有三件套：`ParseFlashCliArgs(argc, argv)` 返回
  `std::optional<FlashCliRequest>`，`argv[0]` 为程序名；**无已知参数返回 nullopt → 走原
  GUI 路径**（现有行为零变化）；`--file` 缺路径/`--mode` 取值非法 → 返回错误码 2（见 §5，
  解析层区分「无 CLI 意图」与「CLI 参数写错」两种失败）。
- 与主程序 `--ota`/`--control` 的 `--flag value` 风格一致；参数顺序无关。

## 4. 无人值守语义（关键决策）

GUI 下的三处交互在 CLI 中的替代行为：

| GUI 交互 | CLI 行为 |
|---|---|
| VoiceStickApp 运行警告（Yes/No MessageBox） | **stderr 打警告行后继续**（烧录断 BLE 是调用方预期；MessageBox 会挂死无人值守） |
| 整包模式「烧后手动重启」确认框 | 跳过确认，stderr 打提示行（esptool `--after=no_reset`，本板 hard_reset 无效，烧后需人工短按重启——此为硬件限制，文档化即可） |
| esptool Python 运行时缺失（错误弹窗） | 直接退出码 3，不弹窗 |

CLI 模式全程**零窗口**（`CREATE_NO_WINDOW` 已在 runner 实现，复用）。

## 5. 输出与退出码

### stdout：结构化事件行

源自现成 `FlashEvent.kind`，逐行输出：

```text
[stage] 准备烧录…
[progress] 45% Writing at 0x...
[log] <esptool 原始输出行>
[error] <失败原因>
[done] ok
```

- 解析约定：行首正则 `^\[(stage|progress|log|error|done)\] `。
- **`[done]` 行必为 stdout 最后一行**（`ok` 或 `fail`）；程序侧以见到 `[done]` 为终止判据。
- esptool 原始行统一走 `[log]` 前缀，避免与事件行混淆。

### stderr：人读警告/提示

- `warning: VoiceStick is running, flashing will reset the device...`（中英随系统语言）
- `notice: full flash requires manual power-button restart after flashing`
- 参数/环境错误的诊断信息。

### 退出码

| 码 | 含义 |
|---|---|
| 0 | 烧录成功（`[done] ok`） |
| 1 | 烧录失败（esptool 非 0、连接失败、设备不在下载模式等） |
| 2 | 参数错误（缺 `--file`、文件不存在/非 .bin、`--mode` 非法、`--baud` 非法） |
| 3 | 环境错误（esptool Python 运行时缺失、串口自动探测无候选且未显式指定） |

## 6. 代码落点

| 文件 | 改动 |
|---|---|
| `cmd_line.h/cc` | 新增 `FlashCliRequest` 结构 + `ParseFlashCliArgs`（纯函数，对齐既有 `ParseOtaCliArgs` 模式）；解析层输出三态：nullopt（无 CLI 意图）/ request / 参数错误码 |
| `flash_tool_main.cc` | `wWinMain` 解析 `cmd_line`：有 CLI 意图 → `RunFlashCli(request)`；否则原 GUI 流程 |
| 新 `flash_tool_cli.cc`（+头文件） | 无头执行：参数校验（退出码 2）→ `FindPythonExe`（退出码 3）→ 串口解析（显式或探测，无候选退出码 3）→ VoiceStickApp 检测打 stderr 警告 → `FlashTool::Run` + 回调打 stdout → 退出码 0/1 |
| `flash_tool_dialog.cc` | `FindPythonExe`、`IsVoiceStickRunning`、串口评分探测**提升为共享**（挪至 cli 可见的公共位置，dialog 改 include 调用），GUI 行为不变 |
| `CMakeLists.txt` | 加入新源文件 |

共享函数落点实施时定：优先挪到 `voice_stick_flash_tool.h/cc`（已为工具核心、双方都依赖），
若职责不符则新建轻量 `flash_tool_common.h/cc`。

## 7. 测试（TDD）

1. 🔴 `core_tests` 新增 `ParseFlashCliArgs` 用例：正常解析全参数 / 仅 `--file`（缺省生效）/
   缺 `--file` 报 2 / `--mode` 非法报 2 / 参数乱序 / 无参数 nullopt（GUI 路径）/
   `--port` 缺值报 2。先红。
2. 🟢 最小实现转绿。
3. 重构：共享函数搬家，现有 CTest 全量回归（GUI 路径编译与行为不破坏）。
4. 真机 E2E（需人工配合一次进 Boot）：
   `VoiceStickFlash.exe --file firmware\build\voice_stick.bin --mode app` →
   验证 `[done] ok` + 退出码 0；拔线后重跑验退出码 1 + `[done] fail`。

## 8. 文档同步

- `Doc/Plan/windows-com-flash-tool.md`：增补「CLI 模式」章节（参数表/退出码/输出约定/
  无人值守语义），并在 §7 真机验收清单追加 CLI 两项。
- `CHANGELOG.md` `## Unreleased`：新增 CLI 支持条目。
- 若 AGENTS.md 提示节涉及 FlashTool 用法，同步一句 CLI 触发方式。

## 9. 边界与异常

| 场景 | 处理（退出码） |
|---|---|
| 无任何参数 | 走 GUI（nullopt），非错误 |
| `--file` 路径不存在 / 非 .bin | 2 |
| `--port COM99` 不存在 | 1（esptool 连接失败，`[error]`+`[done] fail`） |
| 自动探测无 303A 候选且未传 `--port` | 3 |
| 设备不在下载模式 | 1（esptool `Failed to connect` 归入烧录失败） |
| 烧录中设备拔线 | 1（esptool 非 0，runner 已有 EOF 处理） |
| payload python 缺失 | 3 |
| CLI 与 GUI 同时运行 | 不互斥（无单例锁需求；esptool 端口占用由 esptool 报错兜底 → 1） |
