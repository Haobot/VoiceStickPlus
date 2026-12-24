# CHANGELOG.md

## v2.7.0

完整发布轮（固件 2.7.0 + macOS + Windows MSI，2026-12-24 发布；GitHub Release / COS 国内源 / 网页+AppCast 三渠道同步）。本版包含 Wi-Fi 配网与 Wi-Fi OTA 的 Windows 端对齐、语音编辑键盘平替、ToDesk 远控窗口探针双端同步、语音「我要反馈」与标点/字幕多项修复；建议 app 与固件一起升。

- 同步（Windows）：**ToDesk 等远控窗口的剪贴板异步同步 + 语音编辑字段探针**（对齐 macOS 2026-12-23）——前台为 ToDesk/AnyDesk/RustDesk/TeamViewer/Sunlogin/mstsc 等远控主控端时，`Paste` 写剪贴板后等 500ms 再 Ctrl+V、1000ms 后还原（此前立即粘贴会粘到旧剪贴板），成对符号左移延至 650ms；UIA 读不到被控端字段时，语音编辑指令轮改走 Ctrl+C（先选区）→ Ctrl+A→Ctrl+C 读全文→Ctrl+End 的剪贴板探针，支持「删除」、删选区、「把 X 改成 Y」整字段重写与终验；普通正文不调探针。新增 `remote_desktop_clipboard` / `remote_desktop_field_probe`，并补齐 Windows `selectionDeleteForms` 词表。验证：Windows CI build + CTest 2/2 全绿（新单测覆盖词表/延时/state、全字段/选区删除、0 probe、targeted 重写）；**Windows 真机 ToDesk 复测待做**。
- 新增（Windows，补齐 macOS 对齐）：**Wi-Fi 配网 + 通过 Wi-Fi 更新固件**——已连接 StickS3 的托盘设备子菜单新增两项，位于「从本地文件更新固件...」之后。配网为模态对话框（SSID/密码，密码框 `ES_PASSWORD`；SSID 1–32 字节、密码 ≤63 字节，凭据不落日志）→ `wifi_provision`；Wi-Fi OTA 先确认（提示经 Wi-Fi 拉取 COS 清单并重启），再发送 `wifi_ota`（默认 COS manifest）。`BleCentral` / coordinator 新增字段级 WiFi 出口（仅 ready StickS3），统一日志补 `wifi_status` / `wifi_ota_status`。
- 同步（Windows）：**短句/短语不再带尾随标点（≤12 grapheme）**——与 macOS `ShortUtterancePunctuation` 同口径：`上海。`→`上海`、`你好！`→`你好`、`hello.`→`hello`；长句、纯标点串/「句号」独词与末字非标点原样保留。在 `FinishWithFinalText` 入口先剥再走语音编辑/精修/翻译/粘贴，并打 `short utterance punctuation stripped` 日志。
- 同步（Windows）：**语音删除升级为键盘平替**——与 macOS 2026-12-23 批次对齐：`field_scope` 下不再依赖 lastInjection，可用字段全文+光标直接做字/句级删除（「删除100个字」「删除前面三句话」）；`deleteFirstSentences` 走全选→粘贴新字段→读回终验；「删除全部 / 清空全部 / 删除所有内容」改为挂起等下一句「确认」（20s、同前台、同代际），「取消」/其它话不删；新增 `VoiceEditFieldScopePlan` 纯逻辑与确认/取消词表，L10n 同步。
- 同步（Windows）：**搜狗 E1 遥控器 Mark/Stop 键（ATVV 0x0E）**——与 macOS 对齐：`0E <key> <pressed>` 的 Mark→`gateway_key=ok`、Stop→`gateway_key=back`（按下/抬起沿），未知键/短包忽略，不参与语音 tap/hold 状态机；既有按键映射与长按连发链路直接复用。
- 新增（固件）：**屏幕右下角常驻显示当前固件版本号**（如 `v2.6.0`，Montserrat 10px 小字）——取 `esp_app_get_description()->version`；`ui_status` 启动创建，随 `render_scene_locked` 配色（深色/自定义背景也可见）；底部提示上移 4px 避让。
- 新增（Windows）：**语音「我要反馈」关键词唤醒**——转写中按顺序出现「我、要、反、馈」四个字（字间允许空白、标点与少量语气词）即接管本轮，不再粘贴正文或写入语音注入记录，也不受 `[voice_edit].enabled`/输出目标限制。整段口述去掉四个唤醒字后交给现有 `llm_*` 配置梳理成简洁反馈摘要，摘要期间浮窗提示「正在梳理反馈…」，成功后预填到反馈窗口输入框等待用户确认提交；LLM 失败或返回空则回退去掉唤醒词后的原始口述，绝不丢内容。近形普通语句（「我要求反馈」「我想反馈」等）不误触发。验证：`build_win.bat` 通过 + Windows CTest 2/2 全绿；新增纯逻辑与协调器单测覆盖匹配/去唤醒词、摘要成功与回退、4000 码元裁剪以及命中后不粘贴。
- 改进（Windows）：**「我要反馈…」入口上移至托盘图标右键菜单一级目录，位于「退出」正上方**——不再藏在各设备子菜单中；一级入口不再绑定具体设备，诊断元数据取首个已连接设备（否则首个已配对设备），无设备时 `device_id` 留空也可提交。验证：`build_win.bat` 通过，Windows CTest 2/2 全绿（`voicestick_windows_tests` + `voicestick_integration_tests`）。
- 移除（固件 + macOS + Windows）：**网关目标主机切换器（P1 切换器）**——用户实测后认为没有使用场景：键盘 / 鼠标跨主机穿越与远控已有更成熟的替代方案（如 myKVM、ToDesk），不需要在 StickS3 这个板子上再做主机切换。删除固件 `gateway_switcher` 状态机、`gateway_targets` 目标表与主机名命名、侧键切换器（预览浮窗 / 轮换）、目标选择菜单及 `gateway_select_target` / `gateway_side_switch` / `gateway_target_info` 控制事件；桌面端移除主机名上报与 Windows `--gateway-target` 入口；网关模式（小米遥控器语音 / 按键中转、`gateway_keymap_*`、HOGP 直通）保留，侧键恢复普通 500ms 双击窗口语义。验证：固件 host 单测 7/7 目标全过；macOS `swift build` + `VoiceStickTests` 2742/2742 全绿；Windows MSVC 构建 / CTest 待 Windows 机验证。设计史见 `Doc/Plan/xiaomi-gateway-p1-switcher.md` §0。
- 修复（macOS）：**字幕未到屏幕 90% 宽就提前换行**——原宽度用 `NSAttributedString.size()` 量自然单行宽，但实际字幕 `NSTextField` 的文本容器自带左右内边距，字号 20~100 实测多出约 8pt；`textWidth` 恰好等于字形宽时 AppKit 会提前折行（例：18 字句量得 1058.9pt → textWidth=1059pt，而 label 需 1067pt 才保持一行）。改用与实际字幕 label 同配置的 `NSTextFieldCell.cellSize(forBounds:)` 测宽：宽度仍按文本自适应、上限 90% 屏宽，到上限才换行；高度自适应不变。验证：macOS `swift build` 通过 + `VoiceStickTests` 2752/2752 全绿；20/40/64/100 字号 × 5 组文本的 NSTextField 单行阈值对拍（ceil(natural cell width) 后均保持单行）。
- 新增（macOS + Windows）：**字幕字号可配置 `subtitle_font_size`**（默认 64，范围 20–120，越界钳位）：字幕输出时可调小字号——设置 → 输出（开发者模式下始终可见）新增「字幕字号」步进器（macOS）/ 下拉（Windows），也可手改 config.toml。字幕窗口宽度按文本自适应，最多为屏幕可用宽度 **90%**，达到上限才换行（行数不限），窗口高度随行数同步增长；字号保持配置值，不再自动缩小强压 ≤2 行。验证：macOS `swift build` + `VoiceStickTests` 2683/2683 全绿（含新增 subtitle_font_size 解析/钳位/往返与协调器热更断言）；Windows `subtitle_font_size.h` 纯逻辑 clang 对拍通过，MSVC 构建/CTest 待 Windows 机。
- 新增（macOS + Windows）：**语音「回车 / 换行」命令**（2026-12-22）——整句说「回车」「换行」或「发送」（含「回车键/回车一下/按回车/按一下回车/敲回车/换行键/换行一下/按换行/换一行/换个行/发送一下/回车换行」等少量等价说法，含「请/帮我/麻烦」礼貌前缀与「吧/啊/呀/哦/嘛」语气尾）→ 向当前前台输入环境注入一次不带修饰键的 Return；多行文本光标换到下一行，聊天/提示词输入框按目标应用既有约定触发发送执行（同一按键；2026-12-22 追加：单独说「发送」也走同一命令）。与 WIN 命令共用 `[voice_edit].enabled` 开关与 focused_app 闸，不进入精修/翻译/粘贴（命令文本不上屏）；含这些词的正常口述照常上屏；无辅助功能权限/前台提权明确提示。注入记录按 auto_enter 换行语义维护（后续删除连换行一并吃掉）。验证：macOS `swift build` + `VoiceStickTests` **2634/2634** 全绿（本轮 +6：解析白名单 35 组向量 + 协调器 22 条断言）、Windows 纯逻辑本机 clang 同向量通过；Windows MSVC/CTest 与双端真机验收待补。
- 新增（macOS + Windows）：**标点语音输入覆盖修复**（F1/F12 收官）——① 裸词成对符号：单独说「书名号/引号/双引号/单引号/括号」直接上屏整对符号（《》/“”/‘’/（））且粘贴后光标回移一格落到对中间（替代旧「方向歧义不映射、原样注入中文词」设计）；② 标点名进 ASR 热词（`punctuation_hotwords_enabled` 默认开，分层垫底：用户热词在前、31 个标点名吃剩余额度，火山 80-token 裁剪先丢标点、腾讯进自动词表）——双 Provider 采样实证热词纠正「破折号→或者好」「左引号→锁影号」「逗点→豆点」等全部语言模型漂移；③ 首字同音归一补 豆→逗、据→句（精确同音；非同音的「六点」明确不收）；④ Windows 边缘噪声空白集对齐 macOS（U+3000/NBSP 等）与 finalizing watchdog 回退粘原文前的幂等独词转换（macOS 同口径安全网）；⑤ macOS 火山 corpus 补 80-token 预算裁剪（对齐 Windows，此前未裁剪）。采样工具 `probe_spoken_punctuation.py` 扩为 31 词全量 + `--with-hotwords` 复测（基线/热词双轮数据回填 backlog F1）。验证：macOS `VoiceStickTests` 2535/2535 全绿、Windows 纯逻辑 clang 本地实跑同向量全绿（MSVC + CTest 待 Windows 机）、probe 终验双 Provider 全量 31 词 **31/31 全命中（0 ASR 失败）**；真人语音验收待做。
- 新增（macOS + Windows）：**标点独词补数学/技术符号名**（2026-12-18 晚真人首测反馈）——百分号→`%`、等号/等于号→`=`、圆括号→`（）`、方括号→`[]`、大括号→`{}`（方括号/大括号取 ASCII 形，与圆括号取全角 `（）` 的既有口径并存），并补同场景最小集 加号→`+`、减号→`-`、乘号→`×`、除号→`÷`、大于号→`>`、小于号→`<`；成对判据 `[]`/`{}` 纳入光标回移。首字同音归一补 **称→乘**（真人热词下仍「乘号→称号」声调漂移，同「做/左」类别）。采样工具修未映射哨兵与真实符号 `-` 撞车造成的假阴性（减号实为命中）。验证：macOS VoiceStickTests 2551/2551、Windows clang 向量全绿、probe 新名 13 词命中（乘号经归一）。
- 修复（macOS + Windows）：**「乘号」真人语音漂移整词别名兜底**（2026-12-18 晚真人复测 6 次全败）——Hy-ASR 把「乘号」听成人名 陈浩×3 / 程浩（完全同音）/ 陈宇浩（中间多字），「小于号」首试听成「小雨后」，「除号」丢尾字成「除」；首字归一兜不住（第二字也漂/多字插入）、词表热词（weight 10）也拦不住。新增整词近音别名表（仅独词精确命中、只收采样实证写法：陈浩/程浩/陈宇浩→乘号、小雨后→小于号、除→除号；带上下文与未实证写法一律直通，负例测试钉死）。另补腾讯词表同步成败日志（此前成功/失败都静默，热词整批失效无法排障）。验证：macOS VoiceStickTests 2560/2560、Windows clang 向量全绿、probe 别名 5/5 全链路命中。

## v2.6.0

完整发布轮（固件 2.6.0 + Windows MSI，2026-12-17 发布；GitHub Release / COS 国内源 / 网页+AppCast 三渠道同步；macOS 安装包未随本轮构建，macOS 侧代码改动见各条标注）。本版包含固件 2.6.0（运行时自定义主页图标），设备 OTA 自动提示升级，建议 app 与固件一起升。

- 新增（固件 + Windows）：**运行时自定义设备主页图标**——Windows 托盘新增「更换设备图标 / 恢复默认主页图标」（每设备一组）与「语料标记工具」入口，选任意 `.ico`（WIC 解码取最大帧、缩放至 112×112 并采样边框底色）生成 50192 字节图标 blob，经 BLE 分块下发（Control 事件 `home_icon_begin(size)` / `home_icon_end(crc32)` / `home_icon_reset`，State 事件 `home_icon_status(result)`；CRC32 校验、15s 超时、断连清理、与 OTA 互斥）：固件校验 `VSI1` 头部后写入 SPIFFS 并立即重绘，重启自动恢复；默认主页图切换为海晶灯单图（`sea_lantern`）。协议字段见 `Doc/Ref/protocol.md`（macOS 不实现图标替换，protocol-events 豁免表已登记）。
- 新增（macOS + Windows）：**语音编辑后续批次（整框域默认 + 结构化删除 + 批量替换/删除）**——`targeted` 语音编辑默认整框检索（`domain_mode=whole_field`，不依赖最近注入记录与时间窗；`recent_first` 保留可切回）；支持「全部 / 第 A 到第 B / 头 N 个 / 最后 N 个」批量替换与删除（上限 50 处，清空字段拒绝并提示）；新增按光标位置的结构化删除「删掉这句话 / 这一段 / 这一行」（删句规则覆盖数字小数点、英文缩写、省略号；删空处理与提示细化）。
- 新增（macOS + Windows）：**选区可删 + 去时限 + 不限字数**（F11）——焦点字段有选区时一次退格删除整段选区（任意长度，不依赖注入记录与时间窗；密码框/只读控件除外）；语音删除路径不再受时间窗限制，`unverified_seconds` 默认 8→0 改为禁止盲删（读不到字段一律拒绝，旧配置自动迁移）；`max_chars` 上限 50→1000；失败提示改为可执行指引（「已切换应用，未删除；删除手打内容请先选中」），日志补记记录侧/当前应用与注入记录长度。
- 新增（macOS + Windows）：**语音 WIN 命令「复制 / 粘贴 / 剪切」**（F13）——整句说「复制/拷贝」「粘贴」「剪切」直接触发系统快捷键（Windows Ctrl+C/V/X，macOS Cmd+C/V/X），与语音编辑共用 `[voice_edit].enabled` 开关；必须整句命中，含这些词的正常口述照常上屏。
- 新增（macOS + Windows）：**标点独词补「空格」与方向词同音归一**（F12）——单独说「空格」上屏半角空格；「左/右」同音字（做/佐/座/昨、又/佑/幼/柚）仅在整轮 final 恰为标点名时归一再匹配，句中同音不改写。
- 新增（macOS + Windows）：**本地离线识别新增模型选择与第二模型 Cohere Transcribe 2.0 Nano**——`[local_asr].model` 支持 `sense-voice`（默认）与 `cohere-transcribe`（Cohere Transcribe 2.0 Nano int4，约 0.66GB，四源回退下载，下载向导按所选模型族渲染条目）；sherpa-onnx 运行时升级 v1.13.7 → v2.0.4；流式 partial 节流 600→300ms 并可配 `[local_asr].partial_interval_ms`（默认 300，钳位 50~2000，实际周期 = max(该值, 单次推理耗时)）。
- 新增（Windows）：**蓝牙扫描失明自愈升级与故障指引**——配对对话框捕获蓝牙栈异常停止与连续多窗口零广播并给出可操作指引；扫描看门狗连续 3 轮重建仍零广告时升级为 radio reset（每失明期最多 3 次、600s 节流），穷尽后如实上报需用户干预。
- 改进（macOS）：**音质评价标准与可视化实验台 + 音频调试增强**——三层指标（传输完整性/信号质量/后处理对照）锚定阈值，A/B 双轨对比与左右分耳同步试听，macOS 音频会话自动标注来源（VS-/VG-/RC-）并带侧车 json 与 seq 缺口实测丢帧、增强前原件 `<名>.raw.ogg`；音频调试端口被占用时顺延并校验页面身份；安装包随 `spectrogram_server.py` 修复「找不到脚本」。
- 修复（Windows）：**BLE OTA 断连崩溃**——断连时 `CloseSession` 置空 `ota_rx_characteristic` 与在途 OTA 写协程并发解引用空指针（真机 dump 实锤 `0xc0000005`）；改为取局部句柄并判空，`FinishFirmwareUpdate` 统一置 `cancel_requested` 让写循环尽快停手。
- 修复（Windows）：**小米遥控器按键映射 F4/F5**——扩展键注入补 `KEYEVENTF_EXTENDEDKEY`（方向键不再产出小键盘数字）；恒等映射 keydown 放行与 OS 自动重复直通，恢复物理键盘长按连发并防止重复注入补偿。
- 修复（Windows + macOS）：**语音编辑多场景修复**——Windows 记事本（RichEditD2DPT）光标测量 `INT_MAX` 溢出与整框编辑后字符输入失效；Chromium 系目标 UIA 选区写入经 renderer 异步生效改为小步轮询读回；ZCode/Electron 输入框 UIA 写通道全线空转改走「Ctrl+A 全选粘贴」整框替换；微信 4.x MMUI 不暴露 UIA 的窗口新增剪贴板回读定点编辑与 a11y 冷态全文读重试，全选闪烁降至理论下限 2 次；前台高完整性窗口（微信）注入被 UIPI 丢弃时提示以管理员身份运行；删句定位回退与删空改 Backspace、数字小数点/英文缩写/省略号句界规则；caret 缺失不再拒绝整框 targeted。
- 修复（macOS）：**网关模式支持搜狗 E1 遥控器 Mark/Stop 键**——ATVV Control 0x0E 帧（key 1=Mark / 2=Stop）转 `gateway_key` 的 OK/Back（Mark→回车、Stop→退格，长按 Stop 沿用既有连发节拍，无需新增配置）。
- 修复（macOS）：**MLX 本地识别引擎复用与打包修复**——引擎跨会话复用消除每会话重建的 ~1.4s 首字延迟；`build-macos.sh` 补拷 SwiftPM 资源 bundle（含 `default.metallib`）修复 MLX 权重启动识别即闪退。
- 工程：`build_win.bat` 多 VS 共存时补 cmake/ninja PATH 探测与 exe 被锁（LNK1104）误报成功修复；`build-msi.bat` VS 探测钉回 MSVC 2022、cppwinrt 多路径探测；Windows 测试断言行尾归一化与集成测试不再写真实用户配置；新增 `install-macos-app` 技能文档、测试语料标记工具更新。
- 新增（Windows）：**VoiceStickFlash 烧录工具 CLI 无头模式**——`VoiceStickFlash.exe --file <bin> [--port COMx] [--mode full|app|erase] [--baud N]` 供程序子进程无人值守烧录：stdout 逐行结构化事件（`[stage]/[progress]/[log]/[error]/[done]`，`[done]` 必为末行）+ 退出码（0 成功 / 1 烧录失败 / 2 参数错误 / 3 环境错误）；无参数走原 GUI 行为不变；GUI 的 MessageBox 警告在 CLI 下改为 stderr 输出不阻断（VoiceStickApp 运行警告、烧后手动重启提示）。串口缺省自动探测（与 GUI 同款 `SelectBestComPort` 评分）。实现：`cmd_line.cc::ParseFlashCliArgs`（单测 `TestParseFlashCliArgs`）+ `flash_tool_cli.cc::RunFlashCli`；`FindPythonExe`/`IsVoiceStickRunning`/`FlashProcessRunner` 提升至 `voice_stick_flash_tool.h` 供双路径共用。设计见 `Doc/Plan/voicestick-flash-cli.md`，用法见 `Doc/Plan/windows-com-flash-tool.md` §12。
- 新增（macOS + Windows）：**腾讯 Hy-ASR（混元大模型实时识别）成为默认引擎**（2026-12-17；替代通用引擎 `16k_zh`，后者保留为可选项与回退引擎）——用户真机自测确认识别效果优于 `16k_zh` 后切换，评测数据见 `scripts/e2e_test/hy_asr_eval/results/2026-12-15/SUMMARY.md`（51 条合成语料字错率 3.44% → 0.73%）。需在腾讯云控制台开通大模型实时识别。Hy-ASR 只收裸 PCM（发 Opus 静默得空结果），桌面端把设备 Opus 帧本地解码后按 40ms 一片上行（流量约为 Opus 的 8 倍）；为能日常使用补了四件事：① 等握手确认再发音频，确认之前被拒（账号未开通，`4001`）→ 本会话回退 `16k_zh` 并进入 10 分钟冷却（界面提示至多 10 分钟一次），连接失败仅本会话回退——回退发生在发出任何音频字节之前，无损；② 能量门控压静音幻听（Hy-ASR 对数字静音稳定输出「那我呢？」）：整段未听到人声（20ms 帧 RMS 高于 -50 dBFS 累计 ≥120ms）前不下发中间结果，按 668 条真机录音标定、现网引擎出过字的 17 条全部放行；③ 单连接音频上限 300s → 270s 起在句间停顿滚动换连接（等不到停顿由服务端稳态句兜底，290s 强制），文本跨连接拼接、词段时间轴保持单调；④ 滚动后新连接才失败时交付已累积的文本，不整段报错。引擎名加载时归一化（大小写变体与旧预览名 `Hy-ASR-3.0-preview` → `Hy-ASR`；服务端拒收小写）。**旧配置自动迁移**：双端设置页保存都会把引擎键写进 `config.toml`，光改默认值换不掉存量文件，故新增 app 维护键 `config_version`（保存时写入，当前 `1`）——没有该键且引擎为旧默认值 `16k_zh` 的配置首次加载即换成 `Hy-ASR` 并回写（仅 TOML 解析成功的文件回写，逐行兜底解析只在内存迁移）；之后显式写的 `16k_zh` 视为用户选择、保留。双端设置页的腾讯引擎下拉（Hy-ASR / 16k_zh / 16k_zh_en）不再限开发者模式（Windows 设置页同时以「腾讯引擎模型」替代腾讯云下的「资源 ID」行，资源 ID 仅对火山引擎保留）。判据为双端同构纯逻辑并共用单测向量（macOS Core `TencentAsrEngine` / `SpeechEnergyGate`，Windows `tencent_asr_engine` / `speech_energy_gate`）；`swift run VoiceStickTests` PASSED 2500/2500，Windows 侧新增单测（含真实 `app_config.cc` 的旧配置迁移/回写用例）已在 macOS 上对真实源码跑通，MSVC 构建 + CTest 待 Windows 机执行。协议与迁移细则见 `Doc/Ref/tencent-asr.md`，配置见 `Doc/Ref/desktop-config.md`。
- 优化（macOS + Windows）：**设置页长说明文字改为标签旁 ⓘ 图标悬停提示**——不再直接铺陈在设置页面上（语音编辑、腾讯引擎模型、热词、热词碟/本地模型目录/候选热词等说明全部收进 ⓘ 的悬浮提示），页面更紧凑；Windows 用公共 Tooltip 控件（兼容未声明 comctl32 v6 清单时的 v5 `TOOLINFO` V1 大小），macOS 用 `info.circle` + `NSImageView.toolTip` 原生悬停提示。
- 修复（Windows）：腾讯 ASR 日志泄露签名——`BuildSignedUrl` 把 `sign_str`（含 secretid）与 `signature` 整串写进 `VoiceStickApp.log`，两者合起来即等效签名 URL；现不再入日志（`connecting to:` 行仍只打去掉 query 的地址，并带上引擎名）。
- 修正（文档）：`Doc/Ref/tencent-asr.md` 与 Windows `asr_client_tencent.h` 头注释把 Opus 帧长度字段写成「大端」——双端实现与单测（`TestTencentOpusEncapsulation`）一直是小端，文档对齐实现；同文纠正 `slice_type=2` 的含义（单句稳态结果，不是整段结束；整段结束以顶层 `final=1` 为准），并补 Hy-ASR 专节与双端排障日志对照。
- 修复（macOS + Windows）：**腾讯云热词表自动同步自上线起从未生效**——`X-TC-Action` 请求头被转成小写发送（小写只应出现在 TC3 签名串里），腾讯云回 `InvalidAction`，双端每次识别前都白白重试并静默放弃（`asr_hotwords` 对腾讯引擎一直无效，每次会话多花约 0.1s）。现请求头保持 Action 原始大小写；签名/请求头构造下沉为纯函数并加固定向量回归（macOS Core `TencentTC3Signer` + Windows `TencentAsrVocabClient::BuildRequestHeaders`，两端同一组向量），macOS 侧业务错误（`Response.Error`）落日志不再静默。配置了 `asr_hotwords` 的用户升级后首次识别会在腾讯云账号下自动创建/更新名为 `VoiceStick-Hotwords` 的热词表。
- 新增（E2E 工具）：**腾讯 Hy-ASR（大模型 2.0）评测套件** `scripts/e2e_test/hy_asr_eval/`——引擎对比（字错率/尾延迟/首字延迟）、热词通道、合成边界样本与真机无人声录音的幻听探测、能量门控标定、真机录音多变体回放；2026-12-15 的原始结果与结论入库（`results/2026-12-15/SUMMARY.md`：51 条合成语料 `16k_zh` 字错率 3.44% 对 `Hy-ASR` 0.73%，尾延迟中位数约 0.13s→0.34s；`Hy-ASR` 只收 PCM，把 Opus 发过去静默得空结果，数字静音上必幻听）。真机录音的转写与文件名不入库，只留聚合量。
- 新增（E2E 工具）：音频调试页新增**设备麦 vs 电脑麦同框对比**——勾「对比模式」后设备录音（A）与现场录制的电脑麦克风（B）上下双轨共享时间轴/缩放/播放游标，「录制电脑麦」按钮由服务端 ffmpeg（avfoundation/dshow）抓主机麦落盘为 B 路，并排给出客观指标（RMS/语音 RMS/峰值/起始静音；.ogg 另给 Opus 帧比例），用于把 ASR 错误率的「编码/丢帧」与「拾音前端」两类差异分开（方法论同 `compare_mic_ab.py`）。两轨统一重采样到 16 kHz 以共享时间轴；支持首语音自动对齐与 B 偏移手动微调。
- 改进（E2E 工具）：音频调试页对比模式指标表新增**跨轨「时基比 A/B」**——对齐后取两轨「同时有声」窗（64ms 窗/32ms 步），各用归一化自相关（NCC）+ 抛物线插值（亚样本）估基频 F0，取 `F0_A/F0_B` 中位数：≈1.000=两路时基一致（无速度差），k≠1 ⇒ A 相对 B 快 k 倍、滞后以 `(k−1)×1000 ms/s` 累积；同排给出「漂移 ms/s」与匹配窗数 n。据此把「速度/时基差」与「拾音前端/编码」两类差异分开判定，无需再听立体声样本（数值验证：自比对 A/A=1.0000 无偏、合成重采样 ±10% 复原为准、真实 pair 检出 0.9891）。对齐与偏移改动实时刷新该指标。
- 修复（macOS）：设置「启动音频调试」在安装包中恒弹「找不到脚本」——`spectrogram_server.py` 此前只在仓库树内能被解析，装到 `/Applications/VoiceStick.app` 后从 exe 向上逐级查找命中不了仓库根；现由 `build-macos.sh` 随包拷入 `Contents/Resources/`，脚本解析新增 bundle 资源探测（开发构建仍走 exe 同目录/仓库根回退）。
- 修复（Windows）：设置「打开频谱查看器」同一缺陷——MSI 此前未打包 `spectrogram_server.py`（脚本解析第一支「exe 同目录」注释里写着"预留 MSI 打包"却从未落地）；现由 CMake POST_BUILD 拷入构建目录、`VoiceStick.wxs` 随 MSI 装到 exe 同级，装包后按钮命中第一探测点。
- 新增（macOS）：**本地离线识别新增 MLX（Apple GPU）引擎选项（实验）**——`[local_asr].model` 新增 `cohere-transcribe-mlx`（Cohere Transcribe 2.0 Nano 的 MLX 权重，走 Apple Silicon GPU），设置「识别模型」下拉即引擎选择：选该族走 MLX、选其余走 sherpa-onnx（CPU）；仅 arm64 且 macOS 14+ 可用（Intel / 更旧系统下拉不列出该族，配置写入该值解析回退默认，缺失/失败回退 sherpa-onnx）。MLX 权重（HF 布局五件，约 539MB）已纳入下载向导（按所选模型出条目，多源回退 + SHA-256 校验；也可 `scripts/setup-mac-local-asr.sh --with-cohere-mlx` 安装）。
- 修复（macOS）：**MLX 本地识别 partial 先出英文/日语等外语言乱词后收敛中文**——Cohere Transcribe 2 默认 `auto` 会**逐次解码自行判定语言**，而滚动重解码伪流式的 partial 头几轮音频窗口极短（首轮仅几十~几百 ms），语言判定不稳定，先吐英文（“Yeah/What/Okay”）、西语（“Fantástico/Bueno”）、日语（“これは”）等乱词再随音频增长回到中文。现固定语言提示 `zh`（与 sherpa Cohere 路径占位语言同口径），消除 partial 语言漂移；回放验证外语言乱词消失、中英语料 final 基线不变、单测全绿。

## v2.5.0

完整发布轮（固件 2.5.0 + macOS + Windows MSI 双端，2026-11-04 发布；GitHub Release / COS 国内源 / 网页+AppCast 三渠道同步，终验 8 项全绿）。本版包含固件 2.5.0，设备 OTA 自动提示升级，建议 app 与固件一起升（固件含音频链路与功耗改进）。双端语音编辑默认开启；本地离线识别为实验特性、默认关，模型需在设置中手动下载。

- 新增（macOS + Windows）：**标点独词输入**——单独说「句号」「逗号」等标点名，直接上屏符号本身；配套修复句中「去句号」误删单独口述句号的交叉场景。
- 新增（macOS）：**本地离线识别（实验）**——`[local_asr]` SenseVoice 本地 ASR（默认关）：设备语音会话整体走本地识别，断网可用、零 API 成本、音频不出本机；修复引擎 weak 引用被过早释放致音频静默丢弃卡 Listening。配套设置页「服务提供方」本地虚项与应用内模型下载器（LLM GGUF 档位 pin Ollama registry blob——同名官方量化行为有实质差异，量化文件不可互换）；内嵌 llama.cpp（运行时 dylib 由 `scripts/fetch-llama-cpp.sh` 编译合成，无 dylib 如实降级）：精修 editform 与 targeted 目标词对齐可走本地小模型兜底（默认关；候选恒为最近注入的真实子串 + 代码复验，失败回退旧行为）。评测定案：SenseVoice+editform×qwen2.5:3b 为当前最优组合，整句重写判死（任务形态定律——换任务形态必须重跑 `scripts/local_align_bench` 选型）。
- 新增（Windows）：**热词体系升级**——热词分区管理；智能热词管理（上下文自动切换领域分类、冷词自动清理进回收池、池内词回升自动恢复、活跃度随使用频率动态更新）；热词碟（设置页托盘组件自动聚合各分类高活跃热词优先匹配）+ 领域语境自动推理；热词设置页外部配置变更同步。macOS 端新增热词候选挖掘管道（精修 diff 挖掘 + 设置页候选确认入库）。
- 新增（macOS + Windows）：**纠错学习闭环（用户数据飞轮 P0→P3）**——纠错对资产化（精修 diff 提取替换对 + 精修 prompt few-shot 注入）；编辑追踪（注入后 AX 读窗捕获用户手动修改，edited 对入纠错对库）；会话历史数据底座（SQLite history 表同 schema 双端，Windows vendored SQLite）；纠错对 App 场景分域（采集打桶 + 当前桶∪全局桶查询）；拼音同音/近音入表闸门（same_pronunciation 标注 + few-shot 优先）；改写对全句精确命中直接替换跳过精修；负信号采集（确认/取消/重录/停留时长全埋点 JSONL 事件流）+ recall_count 保留信号与低精确率降权；Windows 纠错后原地替换选中文本；火山 dialog_ctx（最近精修文本随 ASR 直传）。
- 新增（macOS）：**小米遥控器长按连发**——方向/删除/音量 inject 键按住重复，节拍可调；直连 HID 与网关 `gateway_key` 双路径。
- 新增（Windows）：**电池监测**——托盘实时电量指示 + 实时电压曲线；开发者模式快速采集；断连重连逻辑优化与全链路诊断日志。
- 新增（Windows）：**虚拟麦克风增强**——直通输出模式；虚拟麦克风设备重命名；设备级麦克风模式。
- 新增（macOS）：**悬浮窗液态玻璃**——原生 `NSGlassEffectView` `.clear` 控件级玻璃定稿（菜单化对齐；透明度滑杆改「霜化」语义，同明暗族基底修「调透明度像调亮度」）。三轮迭代经验沉淀 `Doc/Expe/`。
- 新增（macOS）：设置底部按钮行「启动音频调试」——启动 `spectrogram_server.py` 回放页供开发者回听。
- 新增（固件）：BLE 断连自动记录诊断数据（断连原因可追溯）；设备息屏进入动态电源管理 + LVGL tick 调整降待机功耗。
- 改进（macOS）：**精修链路延迟**——预算回退 + 打点 + 短文本跳过，长尾从 29s 压到按文本长度封顶；DeepSeek 模型名命中自动注入 `thinking:{type:disabled}` + reasoning 活动喂活首 token 预算（修思考链拖垮精修）。
- 改进（macOS + Windows + 固件）：**耳语电平 AGC v2/v2.1**——自适应噪声预算门 + 增益上限 +12→+36dB（四端同步）；v2.1 click guard 移到 AGC 之前（真机根因：咔哒污染本底导致耳语整场不放大）。真机验收：耳语语音帧 RMS -22.1dBFS、增益 +26.6→+35dB；近场大声峰值 -5.8dBFS 零削波。
- 修复（固件 + macOS）：**遥控器网关链路录音卡顿/变快发闷**（三缺陷叠加）——① I2S DMA 环 30ms 小于单次读请求 40ms 零余量致丢样 13%~50%（环加深 80ms + audio_task 优先级 7）；② 遥控器采集均匀压缩 ~9%（基频 108.1 vs Stick 98.8Hz、帧数比 0.909 互证），Stick 侧做时间基自适应伸缩修正；③ 修正插值必须三次（Catmull-Rom）——线性插值 4kHz 即 -3dB（听感发闷）。判据：设备串口 `source=`/`frame=`（应 =40000us）/`stretch=`。详见 `Doc/Expe/remote-gateway-audio-speed-timbre-2026-10-16.md`。
- 修复（Windows + 固件）：BLE 连接参数协商与音频卡顿。
- 修复（macOS）：**targeted 编辑在 Chromium 系目标必败**——AX 选区/光标写（kAXSelectedTextRange 等）经 renderer 异步生效，写后立即读回必拿旧值；读回与终验改小步轮询确认。验收纪律：注入/AX 类功能必须覆盖一个 Electron/浏览器文本目标（原生 TextEdit 通过≠Chromium 可用）。详见 `Doc/Expe/targeted-replace-chromium-ax-async-write-2026-10-29.md`。
- 修复（macOS）：设置窗口内容装 NSScrollView 支持滚动——开发者模式全展开超屏可滚到底。
- 修复（macOS）：编辑追踪纯追加编辑崩溃——`extractReplacementPairs` 空侧入参返回空对。
- 工程：RNNoise vendored 源码 MSVC 编译兼容（5 处 C99 VLA 改头文件定长上限 + M_PI 走 `_USE_MATH_DEFINES`，源码零改动，双侧 `CRnnoise` 同步）；`scripts/e2e_test/run_audio_regression.py` 语料合成音频回归闭环（`--watch` 监听 / `--install-hook` commit 触发）；build-msi.bat VS 探测钉回 MSVC 2022（vswhere -latest 随新装主版本漂移致工具链混用）；语音编辑 Windows 平台代码 MSVC 首验编译修复并在本轮发布构建 MSVC/CTest 全量通过；`probe_refine_latency.py` 精修延迟基准；固件关闭编解码器 I2C 向后兼容配置。
- 新增（macOS + Windows）：**语音编辑指令（基础版）**——说完话后直接说"删掉最后两个字"/"删除最后一句"/"删除刚才的/撤销"/单独"删除"（默认删 1 字），桌面端在 ASR final 后本地整句白名单解析（零额外延迟、不依赖云端），删除最近一次语音注入到 focused_app 的文本尾部；支持字/句/整段，仅对最近一次注入且光标仍在该文本末尾时生效（字段+光标校验，失败安全拒绝并提示），字幕/微信输入法模式不支持。配置 `[voice_edit]` 默认开启，设置页「语音编辑」区块可关闭或调整单独"删除"的默认字数；设计见 `Doc/Plan/voice-edit-commands.md`，字段见 `Doc/Ref/desktop-config.md`。
- 工程：macOS 新增 VoiceEditParser/VoiceEditPlanner 纯逻辑（解析 52 正例/34 负例 + 计划向量）与协调器级命令轮集成测试，`swift run VoiceStickTests` PASSED 1336/1336（基线 1053）；Windows 侧纯逻辑与 macOS 同向量（本机 clang 对拍 + CTest 套件 `RunVoiceEditTests` 已注册，Windows 环境待执行）；AX 读取含 macOS 27 system-wide 失效时的前台应用级 fallback。真机验收矩阵见方案 §11.3。

- 新增（macOS + Windows）：**语音编辑批次 2——追问「第几个」+ 整个输入框可编辑 + 上下文撤销 + 尾删光标降级**（`[voice_edit].field_scope` 默认 true，false 完全回到批次 1 行为）。「替换/删除X」升级为**整框搜索域**：最近一次语音输入唯一命中时优先改它（末尾追加+唯一匹配与批次 1 完全一致——回归底线），否则扩展到整个输入框（手改过的注入、更早口述、手打文字都可改；批次 1 验收 C2「注入被手改后替换被拒」修复；显式「刚才的」在注入不可定位时退回整框；整框 >200,000 UTF-16 新失败码 `field_too_long` 拒绝）。目标多处时**追问「第几个」**（20 秒有效）：弹「找到 N 处X，请说第几个」，紧接着说「第二个/倒数第一个/最后一个/裸数字」直接执行（执行前同域重算出现次数，变化拒绝重说；越界提示「只有 N 处」并保留等待；取消词退出；非应答一律放行正常链路，绝不吞正常说话）；位置词扩展第 N 个/倒数第 N 个（中文一…九十九+阿拉伯 1–99），越界新失败码 `position_out_of_range`。**上下文撤销**：「撤销/撤回(刚才的)」30 秒内、同应用、字段与编辑后状态严格一致时还原上一次语音修改（targeted 替换/删除与尾删都记录锚点；一级撤销；不满足条件走原「删掉刚才整句」语义，行为不变）。**尾删光标降级**：定位失败且光标折叠时「删掉最后N个字/句」降级为删光标前 N 字/句（deleteAll 不降级；开关关不降级）；`voiceEditFieldMismatch` 文案改「刚才的输入已被修改，未删除」。**有意变化**：targeted 光标恢复统一「原位置+平移」（段首/段中不再跳到段末；末尾追加情形不变）；设置页语音编辑提示更新为整框语义。纯逻辑双端同向量（macOS `VoiceTargetedDomain.swift`/`VoiceEditOrdinalReply.swift`；Windows `voice_targeted_domain.{h,cc}` 单文件承载），`swift run VoiceStickTests` PASSED 2116/2116（批次 1 基线 1850）；Windows 纯逻辑本机 clang 链接运行全绿（-Wall 零警告），协调器/UIA 全文读取与绝对选区路径待 Windows 机 MSVC/CTest 补验。实施记录见 `Doc/Plan/voice-edit-commands.md` §17.9。

- 新增（macOS + Windows）：**语音编辑「字段内定位」批次 1**——句中插入/Chromium 系目标（ZCode/Electron）下「替换/删除刚说的内容」不再恒失败。定位从「字段末尾后缀」升级为四级多级锚定（零容错，双端同构纯逻辑 `VoiceEditAnchor.swift`/`voice_edit_anchor.{h,cc}`）：光标前缀锚（段紧贴光标之前）→ 光标后缀锚（段紧贴光标之后）→ 字段末尾锚（含现行已记录换行优先/裸回落语义，**P1c 路径与旧行为逐字节等价**）→ 唯一出现锚（段在字段中恰好出现一次）；段出现 ≥2 次且前三级全 miss 时新失败码 `anchor_ambiguous` 提示「出现多次，请把光标移到它旁边再试」，全 miss 保持 `field_mismatch`。**尾部删除行为变化（有意）**：「删掉最后几个字」不再要求光标在文本末尾——计划产出锚点终点，光标不在该点时先经平台选区写移过去并轮询确认（macOS AX / Windows UIA `MoveCaretTo`），移动失败零退格、记录保留（新失败码 `caret_move_failed`）；同时移除旧「最长前缀」容错（用户手删段内尾部后按 `field_mismatch` 拒绝，宁拒勿错）。unverified 盲退格窗口语义不变；targeted 恒 verified 红线不变。
- 新增（macOS + Windows）：**句中插入去句末句号**——新配置 `[output].midline_strip_period`（bool，默认 true，双端同名同默认）：注入前读一次焦点字段，光标后同一逻辑行还有非空白字符（句中插入）时去掉注入文本末尾一个句号（。/．/. 且前字符非 ASCII 字母数字——保「3.」「v1.」；！？不去；翻译产物同样适用）。读不到字段原样注入零变化；粘贴文本/会话历史/编辑追踪/语音编辑记录保持一致（处理后文本）。设置页语音编辑提示文案同步更新（不再宣称「仍需光标在文本末尾」）。
- 新增（macOS）：**语音编辑可观测性与 Electron 无障碍兜底**——失败路径统一一行 `voice_edit fail_stage=<stage> bundle=<bundleID> code=<code>`（stage 对应读取链环节：focused_element/field_text/selected_range/selected_text/anchor/caret_move）；焦点字段两级 AX 读取都失败时，对前台 Electron/Chromium 应用设 `AXManualAccessibility=true` 后重试一次（每 bundle 至多一次，进程内存缓存），修复 Electron 应用「读不到字段=不可验证」导致语音编辑整体失效的问题。
- 工程：macOS 新增 `VoiceEditAnchorTests` 等向量与协调器级用例，`swift run VoiceStickTests` PASSED 1836/1836（本批前基线 1718，新增 118 项断言）；Windows 纯逻辑同向量（本机 clang 编译并运行通过），MSVC 构建/CTest 与双端真机验收待补。实施记录见 `Doc/Plan/voice-edit-commands.md` §17.8。

- 新增（macOS + Windows）：**targeted 语音编辑**——说完话后直接说「删除刚才的北京」/「把刚才的北京删掉」/「把刚才最后一个北京改成上海」（删除动词：删除/删掉/删去/去掉；替换分隔符：改成/改为/换成/替换为/替换成；支持「第一个/最后一个」消歧，无位置限定时仅 1 个精确匹配才执行，多处匹配安全拒绝并提示）。仅编辑最近一次语音注入且仍完整位于焦点字段尾部的文本：targeted 动作**无论 `verify_mode` 都必须 verified**（严禁盲删/盲改），用平台精确选区（macOS AX `kAXSelectedTextRange` / Windows UIA TextRange `Select()`）选中目标词、读回逐字确认后一次 Backspace 或 `paste(pressEnter=false)`，恢复光标到字段末尾并终验，通过才更新记录；选区读回不符/终验不符零重试，终验失败使注入记录失效防陈旧偏移。明确带「刚才的」作用域且完整命中语法的命令即使失败也绝不把命令文本粘贴上屏；不带作用域的「把A改成B/删除A」支持自然简写：最近注入确实存在 A 才执行，无匹配时按普通文本处理；旧字/句/整段删除指令行为不变（旧解析器优先）。目标词 ≤32、替换 ≤64 graphemes（双端一致硬上限，独立于 `max_chars`，无新配置项）。macOS 本机 `swift run VoiceStickTests` PASSED 1533/1533（新增解析/匹配/计划向量 + 协调器级调用顺序/安全闸/换行拆解/配置代际测试）；Windows 纯逻辑与 macOS 同向量（本机 clang 对拍 + ASan/UBSan 构建运行通过，含既有套件回归），MSVC 构建/CTest/双端真机验收待补。评审返修要点：把字句分隔符优先（`把刚才的删除按钮改成红色`→替换（删除按钮，红色）、`把刚才的北京改成删除`→替换（北京，删除））；C++ `LastTokenIndex` 越界修复；targeted 单行约束双端同拒 `\r`/`\n`；macOS remaining 换行结尾的后缀拆解对齐 Windows；Windows 长文档变长替换的终验改公共后缀比较；配置清理同步失效在途终验。设计见 `Doc/Plan/voice-edit-commands.md` targeted 章节。

- 修复（macOS + Windows）：**targeted 文字替换不再被「光标须在末尾」拦截**——此前用户点击/双击核对目标词后光标不在末尾/选区非空，替换必被拒（toast「请先将光标移回末尾」）。targeted planner 放宽光标/选区门槛（定位本就靠完整后缀校验 + 计划时刻现算偏移，与光标位置无关；双击核对目标词是常态动作）；finalize 终验成功判据改为**字段文本**，光标恢复末尾改 best-effort（未落地只记日志不判失败）。「删掉最后几个字」等尾部删除通道门槛不变（退格机制需要光标在末尾）。

- 修复（macOS + Windows）：**targeted 替换「首次成功却提示失败、二次命令变普通文本」**——终验窗（0.2s 首验 + 0.05/0.1/0.2 ≈0.6s）短于 Chromium 系目标的粘贴落地时延（2026-10-31 实测动作后 >0.6s 终验仍读到动作前旧文本，同长替换 expected/actual 同为 27B 判「结果未确认」）；误判随后连锁失效注入记录，自然简写命令（不带「刚才的」）失去作用域按普通文本上屏（显式作用域命令恒拦截弹提示，未漏拦）。修复：终验轮询窗加长到 ≈2.7s（0.1/0.2/0.4/0.8/1.0）；窗末按内容分类——文本仍是动作前原样＝动作未落地 → **记录保留**只提示（同命令可直接重试），文本变成第三种内容＝真不符 → 才失效记录；日志 `verify unconfirmed … still_old=0/1` 区分两类。macOS `swift run VoiceStickTests` PASSED 1764/1764（「终验失败吞记录」用例翻转为「未落地保留记录可重试」+ 新增「真不符才失效」用例）；Windows 同构（尾文件轮询重试 + 分类），本机无 Win32 未编译、新增 C++ 构造 scratch 预检通过，MSVC/CTest 待补。

- 新增（macOS）：**小米遥控器电源键自定义**（macOS 补齐 Windows `xiaomi.keys` 12 键全集；原按键分级定案「C 级不可配置」撤销，Windows 端此前已实际开放）。`RemoteButton` 增 `power`（HID usage 0x66），直连模式与其他 B 级键同路径（`[device.<id>.buttons]`，需 `intercept=true`）：映射/禁用后 IOHID 观察层注入/吞键，CGEvent tap 同步吞掉系统原生电源事件——macOS 上该键原生事件为 systemDefined 双形态（subtype 1 首事件 `NX_SUBTYPE_POWER_KEY` + aux-control subtype 8 的 `NX_POWER_KEY(6)` down/up 对，同音量 special-key 通道；常量实证 Apple `ev_keymap.h`/`IOLLEvent.h`，机制对齐 PowerKey 双形态吞除），单次按下多形态故吞除用 300ms 非消耗窗口 + down/up 闩锁（原一次性消费标记会漏吞后续形态）；未映射时保持系统原生电源语义。网关路由分派对齐 Windows `PushGatewayKeymapRoutesFor` has_mapping 口径：power 有映射（key/disabled）→ `software` 由 `gateway_key` 消费（inject/连发/吞键），native → `passthrough`；`naturalSpec(.power)`=nil（系统电源语义不可也不应合成）。「按键映射…」对话框电源键热区解锁（原置灰「由设备固件管理」），附原生电源行为提示文案。按键映射单测 12 项断言更新 + power 路由/解析新增。设计定案更新见 `Doc/Plan/xiaomi-remote-button-mapping.md`，协议/配置文档同步。**2026-10-19 真机验收通过**（用户实测：电源键映射自定义工作正常，日志确认 IOHID 层收到 `usage=0x66` 上报、系统原生电源事件被吞除）；经验沉淀见 `Doc/Expe/macos-power-key-dual-form-system-defined-2026-10-19.md`。遗留：网关模式 power 映射与未映射原生行为待实测。

## v2.4.10

录音音质与识别精度改进轮（2026-10-14 发布，固件 2.4.10 随版 OTA；Windows MSI 无功能变更、版本号随发布对齐）：

- 改进（macOS + Windows + 固件）：**录音音质与识别精度（本版核心）**——固件音频链路参数收紧：软件高通滤波 90→120Hz（喷麦爆破音能量实测集中在 100-150Hz）、AGC 目标 -6→-12dBFS、增益上限 +20→+12dB。爆点不再撞限幅产生削波失真，语音间隙底噪泵升直降约 8dB；近场说话、喷麦场景的语音识别准确率明显提升（真机 A/B 已验证）。
- 新增（macOS + Windows）：**桌面端人声增强/降噪（RNNoise，PoC）**——新增 `audio_noise_suppression` 配置项（默认关）。开启后 ASR 前对音频做 RNNoise 频域降噪（抑制风扇/空调/环境稳态底噪），macOS 与 Windows 双端可用（vendored 同源：macOS `Sources/CRnnoise`、Windows `desktop/windows/third_party/rnnoise`）；仅覆盖主输入路径，处理失败自动回退透传，增加约 10ms 时延。
- 改进（macOS）：**小米遥控器直连模式**——桌面端后处理链 HPF/AGC 与固件同步收紧，音质与网关模式拉齐。

## v2.4.9

macOS 端 OTA 与体验修复轮（Windows MSI 无功能变更；固件含连接参数兼容性修复，Windows 用户无需升级）：

- 修复（macOS）：**BLE OTA 不断链**——数据段改限深节拍发送（每 15ms ≤2 包，超窗 200ms 低节拍续发）。此前 while 猛灌最多 24KB 突发，撞上固件 flash 擦除卡顿（esp_ota_write 在 BLE 回调线程同步写）会灌满对端控制器致 ~21% 处断链。
- 修复（macOS）：**OTA 吞吐诊断三件套**——chunkSize 逐轮惰性重取（修复 OTA 开始早于 ATT MTU 协商完成时永久 20B/包的问题）、在途窗口流控对齐 Windows 定案参数（首确认 40KB/稳态 24KB）、`OTA data chunk_size=…` 诊断日志。
- 定案（macOS）：**BLE OTA 速度上限 ~0.6-1KB/s 是 macOS 平台硬限制**——与系统配对的 HID 设备共享的链路被 bluetoothd 强制 400ms 省电调度，外设参数请求被拒（status=571 实测）。更新窗口在速度 <3KB/s 时显示「macOS 蓝牙限速（系统 HID 调度）；可改用 USB 数据线串口烧录（约 10 秒）」提示（中英双语）。USB 串口烧录实测定案：1.5MB/10s @921600 baud。
- 修复（固件）：快连接间隔请求从固定 7.5ms 改为 7.5-30ms 范围——macOS 对固定值参数请求直接拒绝并单方面落回 400ms（Windows 仍取最小值 7.5ms，两端兼容；对音频链路在非 macOS 目标上同样有益）。
- 延续 v2.4.8：安装包内置全部 API 凭据（内部测试模式），开箱即用；v2.4.7/2.4.8 用户经 Sparkle 自动更新（注意 macOS 限速提示，耐心等或走 USB）。

## v2.4.8

- 新增（macOS）：**内置凭据内部测试模式**（对齐 Windows MSI 同款机制，方便测试人员开箱即用）——安装包预打包 7 项 API 凭据（火山 ASR key、腾讯 SecretId/SecretKey/AppId、DeepSeek LLM key/base_url/model）。`config.toml` 缺失时首启自动落一份默认配置（provider 指向内置凭据方，默认 tencent）并跳过 onboarding 向导；用户配置值始终优先（trim 非空即用），内置值仅作运行时回退、不写入 `config.toml`（`AppConfig.active*` 访问器，逻辑对齐 Windows `Active*()`）。构建机制：`build-macos.sh` 从本机 `~/Library/Application Support/VoiceStick/config.toml` 提取注入 `BuiltinSecrets.swift`（编译后 trap 恢复仓库占位，凭据不进 git），`VOICESTICK_EMBED_BUILTIN_KEYS=0` 显式构建无凭据公开包；门禁日志 "Injecting built-in credentials into VoiceStickApp"（对齐 build-msi.bat 措辞，发布扫描 `--allow-builtin`）。凭据可被逆向提取，仅用于内测分发。
- 说明（macOS）：本版面向测试人员升级——v2.4.7 用户经 Sparkle 自动更新到位；v2.3.x 旧自装包仍受密钥轮换断点影响需手动装一次（见 v2.4.7 勘误）。
- Windows MSI 与固件无功能变更（版本号随发布对齐）。

## v2.4.7

首个 2.x 线 macOS 发布轮（以最新 Windows 端为基准对齐，自签名证书，GitHub Release + COS 双渠道；Windows MSI 与固件无功能变更）：

- 新增（macOS）：体感鼠标全链路，自 Windows `air_mouse_kin` 逐行移植——`VoiceStickCore/AirMouseKin`（sigmoid 增益曲线/方向锁/亚像素累积/angle+rate 双控制模式，纯逻辑 24 项单测）、`state_tx` 0x11 motion 帧解析、CGEvent 相对位移与左键注入、协调器 60Hz tick 与体感态语义门控（主键=左键、侧键退出、tap/旋转忽略、断连/遗忘清理）、全局 `air_mouse_*` 配置键与 Windows 同名同默认值（配置文件跨端通用）。入口在托盘设备子菜单（Windows 侧入口自 a813cd4 隐藏，Mac 按平台习惯放出）；设备交互设置中的体感灵敏度滑杆自此实际生效。
- 新增（macOS）：LLM 精修流式输出（对齐 Windows `RefineStream`）——SSE `stream:true` token 级增量，悬浮窗 ~60ms 节流追加；SSE 失败自动回退非流式精修；热词守卫失败回退原文；取消令牌随会话取消/配置热更新生效。`refine_enabled` 默认值改为开（对齐 Windows 默认）。
- 新增（macOS）：热词高频优先裁剪（对齐 Windows `hotword_selector`）——LLM prompt 热词段取评分 top-50（`score = 1.0·log1p(count) + 0.5·exp(-age/30d) + 2.0·manual`，库外新词按 manual 加权防新词先裁），最终文本命中热词计数入 `~/Library/Application Support/VoiceStick/hotword_usage.json`（与 Windows JSON 形态兼容）；ASR 通道热词不受裁剪。
- 发布说明（macOS）：本版为自签名证书签名（未公证、无 Developer ID），首次打开需在 Finder 右键打开或系统设置放行；包体 arm64-only（Apple Silicon）。Sparkle EdDSA 公钥更换为新生成密钥对——旧公钥对应的私钥已不可恢复（fork 后自生成，非上游 0.3.x 签名钥；本机钥匙串/文件系统/快照均无）。**影响（勘误，2026-10-02）**：v2.3.x 及更早的自装 Mac 包无法经 Sparkle 自动升级到本版（旧公钥验新签名必失败，报「update is improperly signed」），需手动下载 dmg/zip 覆盖安装一次；自本版起自动更新链路恢复（COS zip × appcast EdDSA × 内嵌公钥三方已实测自洽）。
- 平台差异（macOS 暂缺，后续评估）：微信输入法模式（虚拟麦克风需 CoreAudio 驱动，macOS 无用户态注册路径）、划词加词/候选热词挖掘（AXUIElement 选区读取待做）、本地离线 ASR/LLM 与离线授权（Windows 产品线）、COM 口烧录工具（Mac 走浏览器烧录器 + BLE OTA）。
- 工程配套：`.github/workflows/publish-mac.yml` 无人值守发布轨道（Mac 侧仅 SSH push；CI 代理建 Release/传资产，COS 大文件走「CI 预签名 URL + Mac 国内直传」绕开跨境上行必死限制）。

macOS 侧补录（以下条目代码自 v2.4.1 入库，但 macOS 分发自本版开始——Mac 用户自本版实际获得）：

- macOS 端设计全面对齐 Windows（外观与功能同步，一次性补齐多年差距）：
  - 悬浮窗与字幕：`OverlayController` 重写对齐 Windows D2D 浮窗（贴边显示、主题色/尺寸/位置按设备自定义、主键发送/侧键取消双按钮提示），`SubtitleController` 字幕模式对齐 Windows 字幕窗。
  - 托盘菜单重构（`StatusController`）：按设备子菜单（主题/尺寸/悬浮窗位置/翻译目标/按设备输出覆盖）、交互模式与输出目标切换、设备电量后缀显示（`battery_status`）、固件更新入口、登录自启（macOS 13+ SMAppService）。
  - 全局热键（`GlobalHotkeyManager` + `HotkeyCaptureWindowController` + `KeySpec` 热键语法）：按下/松开经 `remote_button_down/up` 下发 StickS3 远程起停录音。
  - LLM 精修与翻译：`LLMRefinementClient`（非流式，prompt 与热词保留守卫逐字对齐 Windows `llm_refinement_client.cc`）、`LLMTranslationClient`；腾讯云 ASR 全链路（`TencentASRClient` + 热词表 `TencentASRVocabClient`）。
  - 设置窗扩展（`SettingsWindowController`）对齐 Windows 设置对话框分区与显隐规则（通用/ASR/LLM/热词/系统/音频文件，开发者模式门控）。
  - 设备级对话框四个：设备交互设置（IMU 唤醒灵敏度/敲击映射/敲击与体感灵敏度）、编码器设置（旋转注入/方向翻转/快慢分档/判定窗/LED 颜色/单双击动作共 13 项）、遥控器设置（`gain_db`/`double_click_ms`，200–600ms clamp 与 Windows 一致）、电池电压监测（power_log 锚定/探测/60 周期监测状态机，CSV/PNG 导出，`usb_auto_off` 勾选经 `power_mgmt` 回推落定）。
  - 编码器交互全链路：`encoder_rotate` 旋转注入（`EncoderRotateSpeedEstimator` EWMA 快慢分档逐注释对齐 `encoder_speed.h`、慢速 decide_window 延迟判定、快速手势停转锁定）、`tap` 敲击映射方向键（500ms 节流）、编码器单击/双击动作（自定义按键注入 / 录音门控 / 双击 `remote_button` 切换录音）；连接与配置更新时向已连接 StickS3 逐台单播 `tap_enabled`/`tap_sensitivity`/`imu_wake_sensitivity`/`encoder_led_color`/`encoder_recording_gate`。
  - 小米遥控器补齐：标准 Battery Service（0x180F/0x2A19，ATVV 会话建立后独立发现 pass，初始读 + notify 订阅）合成 `battery_status` 上报协调器，托盘设备子菜单显示电量。
  - UI 本地化（`Localization.swift`，243 键中英双表逐条对齐 Windows `localization.cc`）：新增 `ui_language` 配置（`system`/`en`/`zh-Hans`，加载兼容 `zh_CN`/`zh-CN`/`zh`，system 按系统首选语言 zh 前缀判定），设置窗「界面语言」下拉，保存后托盘菜单与窗口文案重建；悬浮窗 `Listening...`/`Processing...` 等状态提示与 Windows 一致保持英文。
  - 配置基座：`AppConfig` 新增设备交互/编码器全局默认 + `[device.<id>.interaction]`/`[device.<id>.encoder]` 按设备覆盖（解析、填平、序列化「不等才落盘」语义对齐 Windows `app_config.cc`）、`ui_language`、`show_imu_debug` 等键；`config.example.toml`、`Doc/Ref/desktop-config.md`、`Doc/Ref/protocol.md`、双 README 同步修订平台口径。未覆盖项：体感鼠标、流式精修、热词挖掘/划词加词、微信输入法模式仍为 Windows 独有。
- 新增小米蓝牙遥控器 2 Pro（ATVV）macOS 端移植（P5）：与 Windows 同链路的遥控器直连语音输入。
- 新增网关模式 macOS 端适配代码（P2 代码交付，真机验收待做）：`gateway_key` 软件路由键解析与注入（按下沿触发，映射取活跃配对 RC 的 `[device.<id>.buttons]` 配置，禁用键吞掉、KeySpec 非法忽略）、`gateway_target_info` 主机名上报（连接就绪即发，UTF-8 ≤23 字节按字符边界截断）、`gateway_keymap_set` 路由表下发（连接与配置热更时幂等重发：key/disabled → software、native → passthrough，显式覆盖全部 13 协议键避免继承上一目标残留路由）。核心纯逻辑（`GatewaySupport` 路由推导/主机名规整、`StateEvent` 网关字段、payload 构造器）下沉 VoiceStickCore 并新增 29 项单测。设计见 `Doc/Plan/xiaomi-gateway-p2-macos.md`；系统配对 spike 与语音/按键真机验收待设备在手执行。
- 修复 macOS 端构建自 2026-09-08 起损坏的问题：`bffa235` 把按键拦截重构的「使用方」提交到 main，「定义方」（约 15 个文件，含 Package.swift 的 VoiceStickCore/测试 target、Localization、各设置窗口控制器）只存在于未合并的 `feat/add-MiRemote` 分支。修复 = 合并该分支（merge-base 以来 main 侧 macos 仅 5 文件、双方共同修改仅 AppDelegate/Info.plist，AppDelegate 取 HEAD 其余取并集）+ 按既有测试断言重建全历史从未提交的类型（`RemoteButton`/`ButtonMapping`/`ButtonsSettings`、`ButtonMappingWindowController` 托盘对话框、`FrontmostAppProvider`、AppConfig `[device.<id>.buttons]` 读写族、A 级语音键双击按映射处置）。另适配新版 SwiftPM 显式模块构建：纯头文件的 CZlib target 补空翻译单元（修链接期 `CZlib.o cannot be found`）。验证 `swift build` + `swift run VoiceStickTests`（executable runner）438/438 → 467/467 全过。详见 `Doc/Plan/xiaomi-gateway-p2-macos.md` §8。
- 修复：macOS 注入类动作（粘贴/回车/组合键）在无辅助功能权限时静默失败。`InputInjector` 新增 `AXIsProcessTrusted` 前置拦截（媒体键除外），未授权时悬浮窗节流提示 + 每次启动一次 NSAlert 引导弹窗（一键打开系统设置辅助功能面板），`Localization` 新增三键中英双表。根因：裸二进制注入寄生终端的 TCC 授权，独立 `.app` 以自身 bundle id（`app.voicestick.mac`）单独授权。
- 修复：`scripts/build-macos.sh` ad-hoc 签名分支误带 `--options runtime`，hardened runtime 库校验拒载 Sparkle.framework（dyld `different Team IDs`）导致打包后启动即崩（「无法打开」弹窗）；ad-hoc 分支已去掉 runtime 选项。

## v2.4.6

Windows + 固件轮（2026-09-28 发布）：

- 新增（Windows）：升级安装时自动重置 StickS3 配对——安装新版后首次启动会解除设备在系统蓝牙里的旧配对记录并清理本地配对信息，直接进入配对引导，重新绑定更流畅；小米蓝牙遥控器的配对**不受影响**（其按键直通依赖系统配对，保持原样）。
- 修复（Windows）：延续 2.4.5 的内置凭据修复——安装/升级自动写入完整测试配置（火山/腾讯/LLM 开箱即用），无需手动输入 API Key。
- 固件无功能变更（版本号随发布对齐 2.4.6；包含 2.4.5/2.4.4/2.4.3 的全部固件特性）。

## v2.4.5

Windows + 固件轮（2026-09-27 发布）：

- 修复（Windows）：安装包恢复**内置 API Key 的内部测试模式**——v2.4.4 安装包因构建缺配置，安装后配置被清空、要求手动输入 API Key；本版起安装/升级自动写入完整测试配置（火山/腾讯/LLM 开箱即用），被 v2.4.4 清掉配置的设备升级本版后自动恢复可用。
- 改进（Windows）：构建流程默认嵌入内置凭据与测试配置，后续版本不再依赖手工步骤，杜绝同类问题复发。
- 固件无功能变更（版本号随发布对齐 2.4.5；包含 2.4.4 的「USB 供电屏幕常亮」与 2.4.3 的「恒定网关模式」）。

## v2.4.4

固件 + Windows 轮（2026-09-27 发布）：

- 新增（固件）：USB 供电（充电）时屏幕保持常亮——插电使用时设备不再自动变暗/熄屏，小米遥控器的语音与按键随时可用；拔掉 USB 线自动恢复电池省电策略（10 秒变暗 / 20 秒熄屏 / 5 分钟关机）。
- 改进（固件）：插拔 USB 线即时切换省电策略；插线开机直接亮屏，不再出现「先变暗几十秒才恢复常亮」的窗口。
- 包含 v2.4.3 固件特性（从更早版本直接升级的用户）：设备恒定工作在网关模式——小米遥控器连接状态（RC: OK）显示与侧键切换电脑不再丢失，升级后自动保持，无需手动重开。
- 说明（Windows）：程序代码与 2.4.2 相同（v2.4.3 未发安装包），本版将程序版本号与固件对齐；已装用户通过应用内自动更新升级即可。

## v2.4.3

固件轮（2026-09-27 发布）：

- 变更（固件）：设备恒定工作在网关模式——小米遥控器连接状态（RC: OK）显示与侧键切换电脑成为常驻能力，不再因「普通/网关」模式状态而丢失；升级后自动保持网关模式，无需手动重开。
- 说明：此前「冷启动按住主键翻转模式」的隐藏开关已移除；网关模式向下兼容原有全部用法（桌面端直连语音输入、OTA、状态上报均不受影响）。
- 本版未发布 Windows 安装包（程序无变更）；程序版本号在 v2.4.4 与固件对齐。

## v2.4.2

Windows 轮（2026-09-27 发布）：

- 修复（Windows）：MSI 补齐 `sherpa-onnx-c-api.dll` / `onnxruntime.dll`——v2.4.0 起全新安装启动即报「找不到 DLL」的问题（升级本版后即恢复）。
- 修复（Windows）：应用内「检查应用更新」自动更新链路（appcast 改挂 zh-CN 包，安装界面中文化）。
- 变更（Windows）：测试配置内置——安装后自动写入 `%APPDATA%\VoiceStick\config.toml`（含火山/腾讯/LLM 测试凭据，开箱即用）；设置对话框隐藏「授权」区块（离线激活功能暂不启用，本地识别不受影响）。
- 固件无功能变更（版本号随发布对齐 2.4.2）。

## v2.4.1

Windows + 固件轮（2026-09-26 发布，COS 国内源先行；GitHub Release 仅有 compare 链接，本段自 git 区间重构）：

- 修复（Windows）：**BLE OTA 兼容 v2.3.8 旧固件**——32KB 进度回传间隔致新 app × 旧固件互等死锁（首窗放宽 + 超窗降速续发；app×固件流控参数自此定为跨版本契约红线）。
- 发布基建：腾讯 COS 国内源直传移交签名机——CI 跨境上行 ~8KB/s + ~130s 断连、≥1MB 分块必死定案，桶切换 `voicestick-dl-1329978361`；本版为 COS 先行发布（GitHub Release 随后补齐）。
- macOS 侧代码入库（分发自 v2.4.7 起，条目见 v2.4.7 段补录）：小米遥控器 2 Pro ATVV macOS 移植（P5）、网关 P2 适配、全面对齐 Windows 设计、构建修复与 AX 注入权限引导。
- 已知缺陷（v2.4.2 修复）：MSI 缺 `sherpa-onnx` 两个 DLL，全新安装启动报「找不到 DLL」。

## v2.4.0

网关 Phase 2 + Windows 功能大轮（2026-09-24 发布；原「v2.3.8」未发布段并入本段——2.3.8 从未打 tag，其条目实随本版 MSI 分发）：

- 新增小米蓝牙遥控器 2 Pro 作为第二种输入设备（Windows）：配对（双模扫描 VS-* + 小米白名单，WinRT 应用内配对优先、失败引导系统蓝牙设置，需 OS Bond）、语音键按住说话/双击注入 Enter、标准 Battery Service（0x180F/0x2A19）电量显示、与 StickS3 同时连接按台切换（主录音会话全局单例，交互即切换）、按设备输出覆盖复用 `[device.<id>.*]` 框架、「遥控器设置…」对话框（`gain_db`/`double_click_ms`，热更对已连接会话不生效，重连后生效）、语音键附带 F5 抑制（`xiaomi_suppress_f5`，WH_KEYBOARD_LL 低级键盘钩子，默认开，按有无已配对 RC 设备门控装载；三层判定：80ms 近窗 + 首次 keydown 关联等待至多 80ms 收口 HID/ATT 栈到达序竞态 + 序列闩锁联动吞掉自动重复与 keyup）。固件零改动：ATVV 协议接入全部在桌面端——`voicestick_core` 新增 `xiaomi_atvv_protocol`/`xiaomi_atvv_session`/`ima_adpcm_decoder`/`pcm_postprocessor`/`audio_opus_encoder` 五个纯逻辑模块（含 RC003 无 SYNC 硬重置、150ms 尾包宽限、300ms 重开拒绝、双击时序检测），归一化为标准 StateEvent/AudioFrame 复用现有协调器，下游 ASR/字幕/wechat 零改动；`ble_protocol` 新增 `DeviceClass` 设备类与 `RC-XXXX` 设备 ID（蓝牙地址低 16 位），`PairedDeviceEntry.hardware` 派生能力集驱动 `Send*` 跳过与托盘菜单显隐。真机订正：2 Pro 按下语音键直发 `0x04 <interaction> <codec> <sid>`（按下+开流一体帧，无 `0x08`、主机不写 `0x0C` ACK），松开发 `0x00`（可带尾字节），会话 FSM 支持 `0x08`（RC003，回 ACK）/`0x04`（2 Pro，直开）双入径；设计文档与 `Doc/Ref/protocol.md` 已按真机实测修正。设计见 `Doc/Plan/xiaomi-remote-2-pro-support.md`。macOS 端支持待后续版本。
- 新增小米遥控器「增强按键识别」（Windows，返回/音量键）：RC003 的 back/volume_up/volume_down 走厂商页 0xFF00 HID 报告，被 Windows HidOverGatt 蓝牙栈在翻译层丢弃，系统输入链路全静默。本功能经「特权注入只读探针」在丢弃点之前截获报文：主程序按注册表定位 WUDFHost 宿主 PID → runas 启动注入器（四重校验：管理员身份/PID 匹配/进程名 wudfhost/DLL SHA-256 一致，DLL 部署至 `%PROGRAMDATA%` 并以 SID ACL 锁权限）→ 探针 DLL（Microsoft Detours hook `NtDeviceIoControlFile`，只读过滤 READ_CHARACTERISTIC IOCTL 成功返回的 9 字节输出）经命名管道回传原始报文 → 桌面端会话 diff 产按键沿。三键直触发（单击松手注入、长按 back 280/40ms 与音量 400/120ms 连发）；其余 10 键 tap 沿仅作 BREAK 兜底佐证（优先于物理键盘保守补偿）；系统可见固件（RC001 类）LL keydown 到达即取消直触发（含 150ms 乱序抑制窗）防双触发；断连/管道 EOF 活跃集合全释放。配置 `[device.<id>.xiaomi] hid_tap_enabled`（默认关，涉及 UAC 提权），「按键映射…」对话框开关即时生效 + 链路状态行（等待连接/等待授权/工作正常/连接异常）。GPL/Frida 双规避：仅参考 MiVibe-Remote 协议事实（IOCTL 号/报文格式/usage 表/注册表路径），实现全部自写；hook 引擎用 Detours v4.0.1（MIT）。设计、交付清单与真机冒烟验收清单见 `Doc/Plan/xiaomi-remote-usage-tap.md`（§7 冒烟未执行，发行前须完成）。
- 新增离线授权激活（Windows，本地语音识别）：本地离线 ASR 启用「30 天试用 + 串码激活」。串码为自包含离线凭证（payload 15 字节：版本/绑定键哈希/到期日/流水号 + monocypher EdDSA 签名 64 字节，Crockford Base32 分组显示），客户端只内嵌公钥验签，支付/发卡是一次性在线交易，之后永久离线可用。绑定键 = 设备 ID（`RC-XXXX`/`VS-XXXX`）+ Windows MachineGuid，激活/验签均要求绑定设备在场（任一在场即放行，多设备友好）；已绑定他机/他设备的串码验签通过但绑定不匹配，落到试用/过期态。防时钟回拨：持久化 `last_seen_days`，回拨时按上次所见时间计 + 7 天宽限封顶。`config.toml` 新增 `[license]`（serial/trial_anchor_days/last_seen_days，字段说明见 `Doc/Ref/desktop-config.md`）。协调器新增 `SetLicenseGate` 闸口，试用/授权过期时本地引擎会话不启动并提示（云端 ASR 不受影响）；设置页新增「授权」分组（状态行 + 激活对话框，区分格式错/签名无效/绑定不匹配/已过期）。配套 `scripts/gen_serial.py`（零依赖纯 Python EdDSA-BLAKE2b 发卡器 + 测试向量，私钥不进仓库）。修复事故：协调器持有的 config 副本早于试用锚点写入，`SavePairedDeviceInfo` 全量落盘会把锚点抹掉——落盘前先 `ReloadLicenseFromDisk`（新增回归测试）。`license: status` 日志在启动与设备连接变化时记录状态。设计与实施见 `Doc/Plan/offline-license-activation.md`；发行前需用正式密钥对重生成 `license_public_key.h` 与测试向量。
- 新增本地模型下载向导（Windows）：本地语音识别（SenseVoice int8 约 240MB）与本地文本精修（Qwen3-1.7B Q4_K_M 约 1.1GB）改为按需下载，安装包保持瘦体。设置页选中「本地语音识别」时出现「下载模型…」入口，向导支持必选识别 + 可选精修勾选、磁盘空间提示、聚合进度、取消（`.part` 保留断点续传）与错误汇总，完成后自动回填模型目录并刷新就绪状态；已在位（字节数相符）的文件自动跳过。下载核心 `model_manifest` 内置清单 + `model_downloader`（WinHTTP 流式、Range 断点续传、BCrypt SHA-256 校验、`.part` 原子改名、磁盘预检），分发源四重回退：腾讯 COS 正式域名直出 → COS myqcloud 直出 → ModelScope 免费分流 → GitHub Release（渠道约定见 `Doc/Ref/cos-distribution.md`），下载链路带 MDL 观测日志（换源/校验/跳过/汇总）。配套 `scripts/pack_local_models.py` 打包全量离线 zip（`voicestick-models-full-v1.zip`，源文件硬校验后 STORED 打包，含 NOTICE/MANIFEST，供内网分发）。真机验证：COS 实下 1.34GB 三文件 SHA-256 与清单一致。设计见 `Doc/Plan/local-model-distribution.md`。
- 热词高频优先裁剪（Windows）：热词库超出单次会话直传预算（火山 80 tokens）时，按「频率 × 新近度 × 手动加权」评分优先保留（`hotword_selector`，与 `scripts/e2e_test/asr_bench/hotword_select.py` 同一评分模型），替代原按插入顺序贪心截断——新加的词排在列表尾部、旧逻辑最先被裁。使用统计（命中次数 + 最近使用时间，从最终文本大小写不敏感匹配，不记录文本）存 `%APPDATA%\VoiceStick\hotword_usage.json`；超预算时每次运行提示一次（浮窗/托盘，明细见日志）。精修/翻译 LLM prompt 的热词段改为评分 top-50（`kHotwordPromptMaxWords`），防大库稀释小模型注意力。新增 `TestHotwordSelector` 单测（镜像 hotword_select.py 自测断言）。
- 新增热词识别自动化验收测试工具（`scripts/e2e_test/run_hotword_acceptance.py`）：按桌面端同款发送逻辑（腾讯=词表通道 / 火山=评分裁剪直传）回放真实 ASR，报告每个热词的命中率与识别原文，并诊断「不可入表词（含空格/'.'，只能靠 LLM 精修）」；音频可自动生成（edge-tts 造句）或经 `--manifest` 标注清单使用已有录音。
- 新增小米遥控器 ATVV E2E 工具链（`scripts/e2e_test/`）：`atvv_capture.py`（bleak 真机 golden 采集，落盘 events.jsonl + 每会话 adpcm/sidecar/双 WAV 四件套，供 C++ golden 对拍）、`atvv_bench.py`（按 sidecar 复现解码 + 桌面端同参数后处理，裸 PCM 直送真实 ASR 离线评测，`--gain-db`/`--no-smooth` 调参闭环）、`atvv_probe.py`（会话建立/首帧延迟、STOP 尾包时延分布、长连接静置稳定性探针）。golden fixtures 回归接入单测（`TestImaAdpcmDecoderGoldenFixtures`）与集成测试（重放经 XiaomiAtvvSession → 真实火山 ASR）：`fixtures/xiaomi/demo_synthetic/` 入库作冒烟资产，真机采集目录 gitignore。用法见 `Doc/Ref/e2e-test-toolchain.md`。
- 修复：补回 f75af4f5 漏提交的 `power_log_monitor.*`/`battery_monitor_dialog.*` 源文件（`desktop/windows/` 整体被 .gitignore 忽略，新增文件须 `git add -f`），此前全新克隆因 CMakeLists 引用缺失文件无法构建。
- StickS3 网关模式（Release 要点）：小米遥控器语音键经 ATVV 语音输入端到端（ASR 全链路）；全部按键直通 + 按键自定义映射（网关模式对话框入口）；软件路由键长按连发（音量键同款节拍）+ 连发间隔可调滑块（30-300ms）。
- 桌面端 MSI 内置全部 AI 凭据，安装即用。
- （原 v2.3.8 段并入）合并 VoiceStick (gitee/main v2.3.3) 到 VoiceStickPlus (github/merge)：以 VoiceStickPlus 为主仓库保留全部已有功能，同时移植 VoiceStick 独有特性。
- 新增开发者模式（Windows）：设置对话框新增「开发者模式」开关，启用后显示高级设置区域与系统分区。移植自 VoiceStick，替换原硬编码的 `kShowAdvancedSettings=false` / `kShowSystemSection=false` 为运行时可见性谓词，支持中英双语（`localization` 新增 `kSettingsDeveloperMode`）。
- DeepSeek 模型禁用思维链（Windows）：`llm_chat_client` 大小写不敏感检测模型名含 "deepseek" 时自动注入 `thinking:{type:disabled}`，避免 DeepSeek-R1 等推理模型在语音交互场景中产生不必要的长思维链。与已有的 `llm_disable_thinking` 配置（Qwen 风格 `enable_thinking:false`）互补，两者可同时生效。新增 `TestDeepSeekThinkingDisabled` 单测（含大小写变体）。
- 补全烧录工具源文件（Windows）：v2.3.7 的 `CMakeLists.txt` 引用了 `com_port_selector`、`esptool_flash_command`、`esptool_progress`、`voice_stick_flash_tool`、`flash_tool_dialog`、`flash_tool_main`、`encoder_settings_dialog` 等源文件，但因 `desktop/windows/` 在 `.gitignore` 中而从未提交。本次用 `git add -f` 补全全部源文件并修复编译错误（类名/成员名/接口对齐），`FlashProcessRunner` 实现使用 `CreateProcessW` + 匿名管道捕获 stdout/stderr。
- 构建脚本增强：`build_win.bat` 扩展 VS 2022/18 预览版路径搜索（支持 D: 盘）；自动生成 C++/WinRT 投影头文件（SDK 自带的 `winrt/base.h` 缺失时用 `cppwinrt.exe` 从 Union Metadata 生成）；`scripts/build-msi-unsigned.bat` 前置 C++/WinRT 头文件路径。

## v2.3.7

- 安装程序支持英文（Windows）：`desktop/windows/installer/` 新增 `en-US.wxl` 与 `license-en.rtf`（`zh-CN.wxl` 补 `FlashToolName`、`LicensePath`，license 拆分为 `license-zh-CN.rtf` / `license-en.rtf` 两版）；`VoiceStick.wxs` 的 license 与开始菜单「固件烧录工具」快捷方式名改为按 culture 本地化（`!(loc.LicensePath)` / `!(loc.FlashToolName)`）。WiX 4.0 一次构建只产一个 culture（多语言 MSI 支持尚未落地，`-culture` 为单值过滤），故 `build-msi.bat` / `build-msi-unsigned.bat` 改为循环产出 `VoiceStick_<版本>_zh-CN.msi`（语言码 2052）与 `VoiceStick_<版本>_en-US.msi`（语言码 1033）两个安装包，各自签名。`deploy-website.yml` 的 appcast 只收录 en-US 版（WinSparkle 0.9.2 不支持按语言选 enclosure，`sparkle:language` 未实现）；zh-CN 版仅供中文用户手动下载。已实测：两个 MSI 语言码、license、快捷方式名均按 culture 正确嵌入。
- 新增 COM 口固件烧录工具 VoiceStickFlash（Windows）：独立 Win32 GUI 小工具，随 MSI 安装（`INSTALLFOLDER\VoiceStickFlash.exe` + `FlashTool\` 自包含 python-embed + esptool 运行时，免系统 Python），作为 BLE OTA 之外的用户级兜底链路（救砖 / 分区表变更 / bootloader 更新 / 恢复出厂）。支持三种模式：整包烧录（merged bin @ 0x0）、仅应用分区（@ 0x10000）、先完全擦除再整包；COM 口自动枚举 + 评分选中（ESP32-S3 原生 USB VID 303A 优先，规则与 `scripts/idf_cli.yaml` 一致）；子进程方式跑 `python -m esptool`（`--after no_reset`，烧完提示手动短按电源键重启），stdout 解析阶段/进度/错误；开始前检测 VoiceStickApp 运行并警告。入口：托盘菜单「固件烧录工具…」+ 固件更新对话框「高级… COM 口烧录」按钮。可测试逻辑下沉 `voicestick_core`（`com_port_selector` / `esptool_flash_command` / `esptool_progress` / `voice_stick_flash_tool`，4 组新单测）；`scripts/prepare_flash_payload.ps1` 幂等准备 payload（`VOICESTICK_PYTHON_EMBED_URL` 可覆盖下载源），`build-msi.bat` / `build-msi-unsigned.bat` 自动调用并打进 MSI。设计见 `Doc/Plan/windows-com-flash-tool.md`。
- 修复编码器慢速旋转配置失效（Windows）：设备级编码器设置（`[device.<id>.encoder]` 的 `rotate_cw_key`/`rotate_ccw_key`）对慢速旋转无效，输出锁死全局默认 Up/Down，快速档正常。根因：`FlushEncoderRotatePending` 参数为 `const std::string&`，`EncoderRotateTick()` 传入的正是成员 `encoder_pending_device_id_` 本身，函数体 `clear()` 清空该成员使参数引用的对象变为空串，`EncoderSettingsForDevice("")` 查不到设备覆盖、回落全局默认（v2.3.0 引入 `encoder_pending_device_id_` 时遗留的引用别名问题）。修复：参数改按值传递消除引用别名；新增回归测试 `TestEncoderRotateCustomKeysPendingPathDeviceOverride`（设备覆盖 + pending → Tick 冲刷路径，此前测试全用全局默认键掩盖了回落路径）。

## v2.3.6

- 烧录进度解析兼容 esptool 5.x（Windows）：VoiceStickFlash 内嵌 esptool 5.2.0，管道非 TTY 时实际输出 `Writing at 0x00010000 [=====>                    ]  45.7% 1077248/2359296 bytes... ` 形式的进度行，`EsptoolProgressParser` 补充识别该格式（`(X %)` 形式继续兼容），新增对应单测；注释同步说明两种 esptool 版本的进度格式。
- 便携版包含固件烧录工具（Windows）：`scripts/package-portable.ps1` 新增收集 `VoiceStickFlash.exe` 与 `FlashTool\` 自包含 esptool 运行时（优先复用 `build-msi-x64\flash_payload`，否则现场调用 `prepare_flash_payload.ps1` 生成；布局与 `LocatePythonExe()` 候选 1 一致），使便携版同样具备 COM 口固件烧录能力，与 MSI 布局一致。

## v2.3.5

- MSI 打包密钥来源对齐本机配置（Windows）：`build-msi.bat` 的 `VOICESTICK_MSI_CONFIG_SOURCE` 默认值从 `dist/VoiceStick_Portable_v2.0.0/config.toml` 改为 `%APPDATA%\VoiceStick\config.toml`，与 `extract_builtin_key.ps1`（exe 内置凭据）同源，本机更新密钥后打包即生效；`build-msi-unsigned.bat` 补上相同的 `generate_msi_config.ps1` 生成步骤（此前未签名构建只支持 `VOICESTICK_CONFIG_TEMPLATE` 手动覆盖，默认打占位符模板）。

## v2.3.4

- MSI 安装时写入含测试密钥的 config.toml（Windows）：新增 `scripts/generate_msi_config.ps1` 从 `dist/VoiceStick_Portable_v2.0.0/config.toml` 提取火山/腾讯/LLM 七项密钥，注入 `config.template.toml` 生成含 key 的构建产物（gitignored，密钥不进仓库）；`build-msi.bat` Step 3 前默认调用（`VOICESTICK_MSI_CONFIG_SOURCE` 可覆盖来源，保留 `VOICESTICK_CONFIG_TEMPLATE` 手动回退）；`VoiceStick.wxs` 新增 `SeedMsiConfigExec` 安装时自定义动作，把 `INSTALLFOLDER\config.template.toml` 整份复制覆盖到 `%APPDATA%\VoiceStick\config.toml`（deferred + Impersonate + `NOT Installed` 条件，覆盖已有配置）。运行时 `Active*()` 本就优先读 config.toml，config 有 key 即读它，开箱即用不再提示缺 key。真机验证：安装后 `%APPDATA%` config 被覆盖为含 7 项测试 key，启动日志 `make_asr: provider=tencent appid=…` 确认读到 key，Onboarding 自动完成。

- 修复 BLE 配对失败（Windows）：固件广播名与 MAC 低位推断的设备 ID 不一致时（如广播名 D63C / MAC 低位 D63E），同一物理地址会同时产生命名候选与临时候选，后者可能覆盖前者，配对对话框点到临时候选命中 "waiting for name" 不发起连接，设备停在 pairing 屏。修复 `MergePairingCandidate`：同地址合并时命名候选优先，后到的临时包不覆盖；`PairSelectedDevice` 改用与列表显示一致的 `VisiblePairingCandidates` 过滤后候选取数，消除索引错位；新增直接连接与临时候选点击诊断日志；补回归测试。

## 2026-08-05 v2.3.3

- 修复首启 volcengine ASR 缺 resource_id 致需切换供应商才可用（Windows）：`config.template.toml` 的 `resource_id=""` 覆盖成员默认值 `volc.seedasr.sauc.duration`，内置 key 跳过 kAsr 的 onboarding 不填 `resource_id`，致 `AsrClientWin` 发空 `X-Api-Resource-Id`、volcengine ASR 失败；进设置切换一次供应商保存时 `resource_combo_` 默认选第一项填入有效值才修复。新增 `AppConfig::ActiveResourceId()`：`resource_id` 空时回退 `SupportedResourceIds().front()`（`volc.seedasr.sauc.duration`）；`asr_client_win.cc`（`X-Api-Resource-Id` 请求头）与 `asr_protocol.cc`（`MakeStartSessionFrame` JSON）改用 `ActiveResourceId()`；`config.template.toml` 填默认值 `volc.seedasr.sauc.duration`；加 `TestActiveResourceId` 单测。

## 2026-08-05 v2.3.2

- 内置腾讯云 ASR 与 DeepSeek LLM 凭据（Windows）：在 v2.3.1 内置火山 key 基础上扩展，`builtin_secrets.h.in` 新增腾讯云 `SecretId`/`SecretKey`/`AppId` 与 DeepSeek `llm_api_key`/`llm_base_url`/`llm_model` 六个编译期常量；`AppConfig` 新增 `ActiveTencentSecretId/SecretKey/Appid` 与 `ActiveLlmApiKey/BaseUrl/Model` 六个回退访问器，复用通用纯函数 `ResolveActiveString`（配置值优先，空则回退内置，不落盘）；`ResolveActiveApiKey` 签名扩展 `builtin_tencent_id` 参数，tencent 模式也回退内置 `secret_id`，onboarding 在 tencent 模式同样跳过 kAsr。`asr_client_tencent.cc`（Start 空检查 + BuildSignedUrl 签名）与 `llm_chat_client.cc`（api_key/model/base_url 读取点）改用 `Active*()` 访问器，确保内置回退在 ASR/LLM 调用链路生效。
- build-msi 注入全套内置凭据（Windows）：`extract_builtin_key.ps1` 改为输出 7 行 `VOICESTICK_BUILTIN_<NAME>=<value>`（火山 + 腾讯云 3 + DeepSeek 3）；`build-msi.bat` 用 `for /f` 循环 set 每行为环境变量，cmake configure 带 7 个 `-D`，使 MSI 内置全套凭据，新用户首启 tencent/DeepSeek 模式开箱即用。
- 精修默认关闭（Windows）：`AppConfig::refine_enabled` 默认 `true`->`false`，`resources/config.template.toml` 同步；精修改为用户手动开启，避免新用户首启即触发额外 LLM 调用。

## 2026-08-04 v2.3.0

- 编码器旋转快慢分档（Windows）：窗口格速 = steps × 100（格/秒）≥ `encoder_rotate_fast_threshold`（默认 200）判为快速手势，改注快速档按键（默认 cw=`pagedown` / ccw=`pageup`，慢速逐行、快速翻页）；一次快速手势只注入一次并进入停转锁定，屏蔽减速段慢速输出与换向事件，静默 >250ms 判定停稳后恢复识别；快速档按键非法回退普通按键；设置对话框「编码器」一节新增快速档按键控件与阈值滑杆（范围 100–300）。
- 编码器慢速注入延迟判定（Windows）：慢速事件先挂起 `encoder_rotate_decide_window_ms`（默认 80ms，0 关闭），窗内判快整段丢弃（消除快甩加速段的误逐行注入），到期成批补注（总量不变，慢转延迟 ≤80ms 无感）。
- 编码器设置迁移为设备级按设备覆盖（Windows）：从全局「设置」对话框移出，改为托盘设备子菜单「编码器设置…」打开设备级对话框（仅 `encoder_present` 设备显示），可针对每台设备单独配置 MiniEncoderC。
  - 配置结构：`app_config` 新增 `EncoderSettings` 结构体 + 全局 `default_encoder_settings` + `device_encoder_settings` 映射；`EncoderSettingsForDevice(device_id)` 按设备回落默认。旧顶层 `encoder_*` 扁平键仍兼容加载；按设备覆盖写入 `[device.<id>.encoder]` 表（键名去 `encoder_` 前缀，结构镜像 `[device.<id>.output]`），与全局默认相同的覆盖不落盘。
  - 设置对话框移除「编码器」整节（13 控件）；新增 `EncoderSettingsDialog`（13 项 + 恢复默认，恢复默认即清除该设备覆盖回落全局）；托盘设备子菜单新增入口（菜单 6000-6199）。
  - 协调器：连接/配置更新/各编码器事件均按 `device_id` 取 `EncoderSettingsForDevice` 单播下发 `led_color` 与录音门控；修复 R1（pending flush 丢失设备上下文，新增 `encoder_pending_device_id_`）与 R2（跨设备共享速度估计，新增 `last_encoder_rotate_device_id_` 在设备切换时复位）。
  - 单测：`TestCoordinatorSyncsEncoderSettingsOnConnectionAndConfigUpdate` 改为断言按设备单播；新增 `TestCoordinatorSyncsEncoderSettingsPerDeviceOverride`；`core_tests` 全量迁移到 `default_encoder_settings.*`。
  - 文档：`Doc/Ref/desktop-config.md` 编码器章重写为「全局默认 + 按设备覆盖」并附 TOML 示例；`CLAUDE.md`/`AGENTS.md`/`CODEBUDDY.md` 配置节同步。

- 设备交互设置迁移为设备级按设备覆盖（Windows）：IMU 唤醒灵敏度 / 敲击映射方向键 / 敲击灵敏度 / 体感鼠标左右·上下灵敏度，从全局「设置」对话框移出，改为托盘设备子菜单「设备交互设置…」打开设备级对话框（所有设备显示）；体感鼠标灵敏度按设备覆盖，其余进阶 `air_mouse_*` 参数（tau/invert_y/curve/control_mode/rate/neutral_deadzone）保持全局唯一。
  - 配置结构：`app_config` 新增 `InteractionSettings` 结构体 + 全局 `default_interaction_settings` + `device_interaction_settings` 映射；`InteractionSettingsForDevice(device_id)` 按设备回落默认。旧顶层 `imu_wake_sensitivity`/`tap_to_arrow`/`tap_sensitivity`/`air_mouse_sensitivity_x/y` 扁平键仍兼容加载；按设备覆盖写入 `[device.<id>.interaction]` 表（键名一致），与全局默认相同的覆盖不落盘。
  - 设置对话框移除「设备交互」整节（5 控件）；新增 `InteractionSettingsDialog`（5 项 + 恢复默认，恢复默认即清除该设备覆盖回落全局）；托盘设备子菜单新增入口（菜单 6200-6399）。
  - 协调器：连接/配置更新/敲击事件均按 `device_id` 取 `InteractionSettingsForDevice` 单播下发 `tap_enabled`/`tap_sensitivity`/`imu_wake_sensitivity`；`AirMouseParamsForDevice(device_id)` 按设备取灵敏度（gain = 灵敏度 × 48，与 `air_mouse_tuning_window` 增益倍率对齐修正 ×16 旧偏差），多设备体感态下运行期参数改为 `std::map<device_id, AirMouseParams>` 分别保存；体感鼠标热调参窗口标题带设备 ID、按激活设备调参，灵敏度写入该设备 `InteractionSettings`、其余进阶参数写全局。
  - 单测：`TestCoordinatorSyncsImuWakeSensitivityOnConnectionAndConfigUpdate` / `TestCoordinatorSyncsTapSensitivityOnConnectionAndConfigUpdate` 改为断言按设备单播；新增 `TestCoordinatorSyncsInteractionSettingsPerDeviceOverride`；涉及旧字段的测试全量迁移到 `default_interaction_settings.*`。
  - 文档：`Doc/Ref/desktop-config.md` 新增「设备交互配置」章（全局默认 + `[device.<id>.interaction]` + TOML 示例 + 托盘入口 + 体感热调参说明）；`CLAUDE.md`/`AGENTS.md`/`CODEBUDDY.md` 配置节同步。

- MSI 内置 key 内测分发（Windows）：`OnboardingDialog` 配对设备后按 `NeedsAsrStep`（下沉 `voicestick_core`）判断，内置 key（`ActiveApiKey` 非空）跳过 `kAsr` 步直达 `kReady`，公开版仍走三步。新增 `SavePreservingDiskCredentials`：运行时 Save 先重读磁盘凭据再写回，避免内存过期 key 覆盖用户手改或内置 key，修复"替换 config 后 ASR 不工作"。`build-msi.bat` 经 `VOICESTICK_CONFIG_TEMPLATE` 注入真实密钥到 `config.template.toml`（首启复制到 `%APPDATA%`，不覆盖已有）。`build_win.bat` 修复 C++/WinRT 步骤 if 块内 `%ProgramFiles(x86)%` 括号解析错误（延迟扩展 + `PF_X86` 中转）。`build-msi.bat` 签名时间戳服务器 DigiCert 不可达换 Sectigo。

## 2026-07-29 v2.2.0

编码器设置与热词处理。

- 新增热词处理（Windows）：划词加词可选 LLM 提炼，长选文自动提取热词去重入表，浮窗展示结果 3 秒；设置对话框新增「热词处理」配置栏（启用开关 + 提示词，复用文本精修 LLM 配置）。
- 新增编码器设置项（Windows + 固件）：MiniEncoderC 旋转/单击/双击动作可配置。
  - 旋转 cw/ccw 自定义按键注入（key_spec 热键语法：方向键/enter/tab/pageup/pagedown/f1-f24/单字符/ctrl/alt/shift/win 组合），非法配置回退方向键。
  - 单击动作可选 recording（同主键录音语义，默认）或 key（注入自定义按键）；配 key 时桌面端派生下发固件录音门控关闭（编码器按压只发 click/double_click 按键事件）。
  - 双击动作可选 key（默认 enter，沿用取消当前会话结构）或 recording（经 remote_button 通道切换录音起停）。
  - 编码器录音灯颜色 8 预设（red/.../off）经 BLE 下发固件并 NVS 持久化，重启保持。
  - 固件按键事件新增 `source:"encoder"` 标签，桌面端按 source 路由编码器事件，物理键路径行为不变。
  - 设置对话框新增「编码器」一节（9 个控件，按键字段保存前 ParseKeySpec 校验）。

## 2026-07-25 v2.1.2

性能修复与录音稳定性。

- **perf(desktop/windows)**: 快速重启回连两轮提速（~10.8s → 中位 5.4s，7 样本全部一次成功）。
  - 一轮：僵尸链路安定窗（4.5s），根因定性为 Windows 僵尸链路（OS 持有已消失对端的旧链路，首次连接空挂 ~3.5-4s + 5s 退避）。
  - 二轮：安定窗缩至 1.5s（判出僵尸时已主动 Close，栈立即发 LL_TERMINATE，无需等被动监督超时）+ state 订阅 2.5s 应用层超时（撞未死僵尸提前取消，不再空挂 3.5-4s）+ zombie_suspect 免退避重试（15s 窗内最多 3 次，覆盖连按重启产生的多重僵尸）。
- **perf(desktop/windows)**: 深睡唤醒回连提速（连接编排 1.4s + boot 到广播 0.9s）。
- **fix(desktop/windows)**: 录音稳定性——finalizing/停滞 watchdog 兜底与 drain 尾帧保留，修复松开按钮后偶发卡 listening 与尾字丢失。
- **feat(firmware)**: 软件 AGC 电平归一与按键音抑制——HPF 后、Opus 前自研 AGC（target -6dBFS、max +20dB、噪声门、0.8FS 瞬时限幅），关闭硬件 ALC；开头 60ms 静音+淡入、drain 尾帧淡出消除按键音。轻声均值电平 -31~-39dB → -17~-25dB。
- **feat(scripts)**: 腾讯 ASR 回放工具与调试音频频谱分析页（`scripts/e2e_test/spectrogram_server.py`）。
- 文档：回连压缩设计与实测记录、BLE 僵尸链路经验、项目记忆蒸馏增补。

## 2026-07-21 v2.1.1

- **fix(windows)**: 设置保存闪退根治--`SaveSettings` 的 `config.Save()` 增加异常安全（try-catch），并修复路径含非 ASCII 字符时按 ACP(GBK) 解析抛 `system_error` 致 `std::terminate` 闪退（改用 UTF-8/UTF-16 显式转换）。
- **fix(windows)**: BLE 僵尸会话心跳探活与拆除重连，修复 deep sleep 唤醒后卡 pairing 死锁、无法回连录音。
- **feat(firmware)**: 点动模式主键双击直接注入回车，不触发录音。
- **feat(desktop/windows)**: 第三方输入法按触发模式（长按/点按）分别记忆触发热键。
- **fix(desktop/windows)**: 第三方输入法触发方式与全局 `interaction_mode` 解耦，修复切回 focused_app 长按失效。
- **fix(desktop/windows)**: 点动模式快速点动错位修复（`session_id` 校验）。
- 文档：新增 MSI 代码签名证书配置指南、蒸馏项目记忆为长期经验参考、CLAUDE.md/AGENTS.md 增量同步。

## 2026-07-06 v1.9.0

- **feat(wechat_input_method)**: 新增微信输入法语音输出模式——将识别语音经 Opus 解码为 PCM 后渲染到系统虚拟麦克风（如 VB-CABLE Output），供微信输入法等应用作为音频输入源。
  - Windows 端新增 Opus 解码器（vendored xiph/opus v1.5.2）、PCM 环形缓冲、WASAPI 虚拟麦克风渲染器（shared mode + AUTOCONVERTPCM）。
  - 配置模型、协调器状态机、设置对话框 UI 扩展支持 `wechat_input_method` 输出模式。
  - 修复虚拟麦 16kHz 格式被 WASAPI 拒绝导致渲染启动失败（需 AUTOCONVERTPCM）。
  - 接入调试音频缓存并修复 BLE 闪断后录音卡死（漏接 `CancelActiveCycleIfDeviceDisconnected` 断连清理分支）。
- **fix(audio)**: 改善近场 ASR 识别效果。
  - 根因：ES8311 PGA 固定 36 dB（最大档，63 倍）致近场 ADC 硬削波，谐波失真破坏语音频谱。固定增益不改变 SNR，问题是增益超出 ADC 线性区导致削波。
  - 方案一：PGA 36→24 dB + Opus 码率 20→32 kbps。
  - 方案二：启用 ES8311 硬件 ADC ALC（target -18dBFS + winsize=2 + automute off）自适应不同说话距离。
- **fix(windows)**: 去除管理员启动要求回退为 asInvoker，不再弹 UAC；开机自启从任务计划程序改回 `HKCU\...\Run`。
  - 权衡：`focused_app` 粘贴注入模式无法再向微信 4.0 等高完整性窗口发送 SendInput（UIPI）；微信输入法模式走虚拟麦克风渲染，不受影响。

## 2026-07-05 v1.8.2

- 版本号从 `v1.8.0` 更新到 `v1.8.2`。
- fix(windows): 修复腾讯 ASR 配置字段映射错误导致的 4002 "密钥不存在"。
  - 根因：`settings_dialog.cc` / `onboarding_dialog.cc` 中 ASR 提供商下拉框切换时只区分了 VoiceStick Cloud 与其他，切换到 Tencent 时错误地从 `volcengine_api_key` 加载密钥，用户保存后可能把正确的 Tencent SecretId 写入错误字段。
  - 修复：用显式 switch 把三个提供商各自映射到正确的配置字段。
  - `desktop/windows/src/app_config.cc`：加载配置时自动迁移——若当前提供商为 Tencent，且 `volcengine_api_key` 是 `AKID...` 形式的 Tencent SecretId，而 `tencent_secret_id` 为空或不以 `AKID` 开头，则自动回迁并落盘。
  - `desktop/windows/src/app_config.cc`：TOML 解析时对 `tencent_secret_id`、`tencent_secret_key`、`tencent_appid`、`volcengine_api_key`、`voicestick_api_key`、`llm_api_key` 等凭据字段自动 Trim，避免前后空格导致鉴权失败。
  - `desktop/windows/tests/core_tests.cc`：新增 `TestTencentSecretIdRecoveryFromVolcengineField()` 与 `TestTencentCredentialsTrimmedOnLoad()`。

## 2026-07-01 v1.8.0

- **breaking**: 移除 Wi-Fi STA 配网与局域网 HTTP(S) OTA pull 全链路，固件升级改走 BLE OTA（与 USB COM 口烧录，后者未来实现）。
  - 固件：删除 `components/voice_net/` 整个组件、`VOICE_NET_DISABLE` 宏与 `main.c` 全部 `voice_net_*` 调用点；`ota_commit` 改为直接 `esp_ota_mark_app_valid_cancel_rollback`；boot 兜底签到改为无条件；清理 `sdkconfig.defaults` 中 Wi-Fi/mDNS/TLS 相关项；`ui_status` 移除 Wi-Fi 信息行。
  - Windows：删除 `wifi_settings_dialog`/`wifi_credentials_win`/`ota_command`/`voice_stick_ctl` 四个源文件与 `VoiceStickCtl` 目标；清理 `ble_protocol`/`app_config`/`coordinator`/`ble_central_win`/`win32_app`/`settings_dialog`/`localization` 中 Wi-Fi/LAN-OTA 符号与 10 个 `core_tests`；保留 BLE OTA、固件清单、WinSparkle。
  - 文档：`Doc/Ref/protocol.md` 删 Wi-Fi 章节、`show_wifi_info`/`wifi_status` 帧；删除 5 个 `Doc/Plan` 方案文件与 `scripts/probe_wifi_provisioning.py`；`CLAUDE.md`/`AGENTS.md` 逐行清理。
  - macOS 端零改动（从未实现 Wi-Fi/LAN-OTA）。

## 2026-06-30 v1.7.2

- 版本号从 `v1.7.1` 更新到 `v1.7.2`。
- fix(windows): 修复开启精修后悬浮窗持续闪动、程序卡死。
  - 根因：`OverlayWindow::OnTimer` 在 `kListening` 模式下每 16ms 无条件 `InvalidateStaticLayer`，导致 `BuildStaticLayer`/`PaintText` 每 16ms 全量重建 D2D 文本布局（`CreateTextLayout` 不缓存），UI 线程渲染过载卡死；流式精修 token 每 ~60ms 重置 140ms 文字滚动过渡动画，`scroll_offset` 中途反复跳动闪动。
  - `desktop/windows/src/overlay_window.cc/.h`：`OnTimer` 在 kListening 静态文本时不重建 static layer，仅重绘动态指示器（音浪条），复用缓存文本布局；新增 `AppendPartial` 流式追加入口，跳过文字滚动过渡动画；`Show` 增加 `skip_text_transition` 参数。
  - `desktop/windows/src/voice_stick_coordinator.cc/.h`：`UiDelegate` 增加 `AppendPartial` 纯虚；`TransformText` 精修分支恢复 `refiner_.RefineStream`，`on_token` 节流式调 `AppendPartial` 逐字流式显示。
  - `desktop/windows/src/win32_app.cc/.h`：`AppendPartial` 转发至 `overlay_->AppendPartial`。
  - `desktop/windows/tests/core_tests.cc`：`FakeUi` 补 `AppendPartial` 实现。
  - 新增 `Doc/Plan/overlay-render-streaming-refine.md`。
  - 实测精修耗时 2.5~12.8s 随文本长度增长，LLM 延迟不可压缩；"压缩总时间"方向（definite 分段并行 / 倒计时并行）经查证否决，优化重心为"让精修等待可感知"。

## 2026-06-30 v1.7.1

- 版本号从 `v1.6.8` 更新到 `v1.7.1`。
- fix(固件): hold_to_talk 连接就绪过渡期录音启动增加重试。
  - 设备重连后 Windows 需重新做 GATT 服务发现 + 特征值订阅才能让 `ble_ready` 置位（约 1.5–2s）。在此过渡期内按住按钮触发 hold threshold，`start_recording` 会因 `ble_ready=0` 被拒，且只调一次不再重试，用户必须松开重按。
  - `firmware/main/main.c`：hold threshold 到点因 `ble_ready=0` 被拒时，只要按钮仍按下就按 100ms 间隔重试，覆盖订阅过渡期；超时（2s）或松开则干净放弃。只对 `ble_ready=0` 这一可恢复原因重试，ota/ui_state 等不可恢复原因走原放弃逻辑。复用 `s_double_click_timer`，新增 `s_recording_retry_pending` 状态，`handle_primary_up` 与断连清理同步处理。
  - 新增 `Doc/Plan/hold-to-talk-recording-start-retry.md`。
- fix(固件): 扩大 NimBLE mbuf 池并节流告警，消除音频通知瞬时耗尽。
  - 长录音中 central 处理慢 / conn interval 偏大时，NimBLE host 队列堆积未发送 notification，MSYS_1 池（100 块 ×256B）瞬时耗尽，出现 `tx seq=N mbuf alloc failed` 刷屏并丢帧。
  - `firmware/sdkconfig` / `sdkconfig.defaults`：`CONFIG_BT_NIMBLE_MSYS_1_BLOCK_COUNT` 100→200（多占约 25KB 内部 RAM，Wi-Fi 已禁用空间充裕）。真机长录音验证再无 alloc failed。
  - `firmware/components/voice_ble/voice_ble.c`：`voice_ble_send_audio` 的 alloc failed 告警节流（`s_mbuf_fail_streak`，每 10 次打印一条，恢复时打印恢复计数），断连清零。
- docs: 修正 `CLAUDE.md`/`AGENTS.md` 中 `Doc`/`docs` 措辞与 `run_build.bat` 悬空引用。

## 2026-06-26 v1.6.8

- 版本号从 `v1.6.7` 更新到 `v1.6.8`。
- feat(desktop, firmware): 在主设置中显示设备已连接 Wi-Fi 信息。
  - `desktop/windows/src/app_config.h/.cc`：新增 `DeviceWifiInfo` 结构、`show_device_wifi_info` 开关与 `device_wifi_infos` 映射；在 `[device.<id>.wifi_info]` 段持久化存储每个配对设备的 SSID 与 IP；解绑设备时同步清理；新增 `Load(path)`/`Save(path)` 重载便于测试。
  - `desktop/windows/src/ble_protocol.h/.cc`：新增 `ShowWifiInfoPayload()`，生成 `{"event":"show_wifi_info","enabled":...}` 控制帧。
  - `desktop/windows/src/ble_central_win.h/.cc`：新增 `SendShowWifiInfo()`，向指定或全部已连接设备下发 `show_wifi_info`。
  - `desktop/windows/src/voice_stick_coordinator.h/.cc`：连接成功后与配置变更时均发送 `show_wifi_info`；连接建立后向所有设备请求 `wifi_status_request`，确保状态及时同步。
  - `desktop/windows/src/settings_dialog.h/.cc`：新增"显示已连接 Wi-Fi 信息"复选框与只读的 SSID/IP 编辑框；打开设置时请求 Wi-Fi 状态，收到状态后刷新显示；窗口客户区高度由 720 增至 840。
  - `desktop/windows/src/win32_app.cc`：收到固件 `wifi_status` 后将 SSID/IP 写入 `config_.device_wifi_infos` 并持久化，同时触发设置界面刷新。
  - `desktop/windows/src/localization.h/.cc`：补充中英文"显示已连接 Wi-Fi 信息"、"Wi-Fi SSID"、"IP 地址"、"WIFI Idle"等文案。
  - `firmware/components/voice_net/include/voice_net.h` / `voice_net.c`：新增 `voice_net_set_status_changed_callback()` 与 `voice_net_get_status()`，在 STA 状态变化时回调 SSID/IP/状态字符串。
  - `firmware/main/main.c`：解析 `show_wifi_info` 控制事件；新增 `update_wifi_info_ui()` 与 `on_voice_net_status_changed()`；注册 Wi-Fi 状态变化回调，实现开关与网络变化的实时 UI 刷新。
  - `firmware/components/ui_status/include/ui_status.h` / `ui_status.c`：新增 `ui_status_set_wifi_text()` 与 `s_wifi_label`，在 IMU 调试行下方居中显示 SSID/IP 或 "WIFI Idle"，由桌面端开关控制显隐。
  - `desktop/windows/tests/core_tests.cc`：新增 `TestAppConfigWifiInfoRoundTrip()`，验证 `show_device_wifi_info` 与 `[device.<id>.wifi_info]` 的读写持久化。
  - 同步更新 `Doc/Ref/protocol.md`，补充 `show_wifi_info` 事件说明；新增 `Doc/Plan/...` 实施计划与 `Doc/...` 设计文档；删除过时的 `run_build.bat`。
- feat(firmware/ui): 放大设备号、电量与 Wi-Fi 信息字号，并将电量百分比移至电池图标下方。
  - `firmware/components/ui_status/ui_status.c`：
    - 顶部设备号 `s_top_label` 字体由 `lv_font_montserrat_10` 提升至 `lv_font_montserrat_16`，宽度由 66 增至 72，垂直位置略微下移至 y=2，提升可读性。
    - 电池图标 `s_battery_shell` 水平位置由 `-31` 右移至 `-8`，与右侧边界对齐。
    - 电量百分比 `s_battery_label` 字体由 10 提升至 16，宽度由 28 增至 46，并使用 `lv_obj_align_to` 对齐到电池图标底部右侧，避免与设备号/IMU 行重叠。
    - IMU 调试行 `s_imu_label` 垂直位置由 y=14 下移至 y=38，为大号设备号与电池图标留出空间。
    - Wi-Fi 信息行 `s_wifi_label` 字体由 10 提升至 14，垂直位置由 y=80 下移至 y=104，保持与 IMU 行的新布局间距。
