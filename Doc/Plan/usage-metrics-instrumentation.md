# 核心功能埋点方案：使用时长 / 热词操作 / 修改率

> 状态：**RFC（待实施）**。前置：`user-data-flywheel-wetype-benchmark.md` §4 P1-1（负信号事件流水，双端已实施）、`typeless-lessons-and-user-data-flywheel.md` §5 P0（会话历史 + 编辑追踪）。
> 目标读者：推进实施的 AI / 开发者。本文自包含，不依赖原对话上下文。

## 0. 一句话目标

在现有 `usage_events.jsonl` + `session_history.db` 之上补齐三类核心指标的事件，并在**本地**聚合成可读的统计，回答三个问题：用户用了多久、热词库有没有价值、识别结果是不是老被改。

**范围界定**：本方案的「埋点」= 本地事件采集 + 本地聚合展示，**不含任何上报**。仓库红线是用户数据默认仅本地、无遥测（wetype 方案 §8.2），本方案不新增网络出口。

## 1. 现状盘点（代码实证，2026-12-05）

| 维度 | 已有 | 缺口 |
|---|---|---|
| 使用时长 | 录音时长 `history.duration`（双端落库，`created_at` 可数会话） | 无进程在线时长事件；无聚合 |
| 热词操作 | 文本命中热词名单（确认/取消事件 `hotwords` 字段，双端）；`hotword_usage.json` 正/负计数（双端，`recordNegative` / `RecordHotwordNegativeFromText` 已接） | 热词增删、候选确认/忽略、自动逐出均无事件；无聚合 |
| 修改率 | 确认前否决：4 类 `paste_*` / `recognition_canceled` 事件双端已埋；精修前后全文 `history.raw_asr/refined_text` 双端落库；上屏后编辑追踪仅 macOS 接线 | Windows `UpdateEditedText` 无调用方（编辑追踪未接）；上屏编辑无事件；无聚合 |
| 载体 | `usage_events.jsonl` 双端同构（`UsageEvents.swift` ↔ `usage_events.{h,cc}`） | **无保留策略（无限追加）**；`text_length` 口径漂移：Windows 记字节数（`text.size()`），macOS 记字符数（`.count`） |
| 消费 | 仅测试读回 | `LoadUsageEvents` / `UsageEventLog.load` 零生产消费方——事件只写不读 |

> 文档勘误：`user-data-flywheel-wetype-benchmark.md` §4 状态注记写着「热词评分负项未做、Windows 端事件接线同批待补」，实际双端均已落地，实施本方案时顺手更正该注记。

## 2. 指标口径

全部按**本地日**聚合（日键由平台注入闭包生成，避免双端时区实现漂移），展示近 7 天 / 近 30 天两档。

### 2.1 使用时长

| 指标 | 公式 | 数据源 |
|---|---|---|
| 在线时长 | `Σ app_exit.detail.uptime_s` | 新增 `app_launch` / `app_exit` 事件 |
| 语音时长 | `Σ history.duration` | `session_history.db` |
| 会话数 / 活跃天数 | history 行数 / 有会话的日数 | `session_history.db` |
| 使用强度 | 语音时长 ÷ 在线时长 | 上两者 |

- 托盘常驻应用的「使用时长」不等于进程在线时长（挂机一整天也算），所以两者都出，使用强度才是真实指标。
- **悬挂会话**（崩溃/断电：有 `app_launch` 无 `app_exit`）：按 `min(下次 launch.ts − 本次 launch.ts, 24h)` 估算，且标记为 `crash suspected`。

### 2.2 热词操作

| 指标 | 公式 | 数据源 |
|---|---|---|
| 热词增删次数 | 按 `detail.source` 分组计数（manual / selection / extractor / auto_evict） | 新增 `hotword_added` / `hotword_removed` |
| 候选确认率 | `confirmed ÷ (confirmed + dismissed)` | 新增候选两事件 |
| 热词命中率 | `hotwords` 非空的确认事件 ÷ 全部确认事件 | 既有确认事件 |
| 从未命中的热词 | 加入后 30 天内未在任何确认事件 `hotwords` 名单中出现 | `hotword_added.detail.word` join 确认事件名单 |

- 命中率是**近似值**：既有口径是「结果文本子串包含热词」，不等于 ASR 偏置归因；够用，不追求精确归因。
- 「从未命中的热词」是热词库瘦身依据，可直接喂给 P1-4（热词负反馈防线）作为设置页提示素材。

### 2.3 修改率

| 指标 | 公式 | 数据源 |
|---|---|---|
| 确认否决率 M1 | `paste_canceled ÷ (auto_confirmed + manually_confirmed + paste_canceled)` | 既有事件 |
| 疑惑度 | 手动确认占比 + `dwell_s` 中位数 | 既有事件 |
| 精修改动率 M2 | `refined_text ≠ raw_asr` 的行 ÷ history 总行数 | `session_history.db` |
| 上屏编辑率 M3 | `paste_edited ÷ (auto_confirmed + manually_confirmed)` | 新增 `paste_edited` 事件 |

- M1 衡量「第一稿能不能用」，M2 衡量「精修动了多少」，M3 衡量「最终上屏后用户还改了多少」——M3 是最接近用户真实满意度的指标。
- M3 是**下界**：编辑追踪无法归因的编辑（焦点切走/整体重写）漏计，属已知口径。
- M2 在精修关闭时恒为 0，无副作用。

## 3. 方案设计

### 3.1 事件 schema 扩展（双端 1:1）

在既有字段（`kind/ts/device/text_length/hotwords/dwell_s`）后追加两个可选字段，读取端对缺失/未知键一律容忍：

```json
{"kind":"hotword_added","ts":1764883200,"device":"","text_length":0,"hotwords":[],"dwell_s":null,
 "app":"com.tencent.xinWeChat","detail":{"word":"语气词","source":"manual"}}
```

| 字段 | 类型 | 说明 |
|---|---|---|
| `app` | string | 前台应用标识（macOS bundle id / Windows 前台进程 exe 名），与纠错对 `app` 桶同口径；取不到为空串 |
| `detail` | object | 动作专属载荷，见下表；无载荷时省略 |

新增事件（`UsageEventKind` / `usage_event_kind` 常量集双端同步）：

| kind | 触发点 | detail |
|---|---|---|
| `app_launch` | 进程入口（`applicationDidFinishLaunching` / `Win32App` 初始化完成） | `{}` |
| `app_exit` | 正常退出（新增 `applicationWillTerminate` / `ShutdownAndQuit`） | `{uptime_s}` |
| `hotword_added` | 热词表保存时的新旧集合差分；划词加词；LLM 提炼入表 | `{word, source}` |
| `hotword_removed` | 同上差分（删除侧）；智能热词自动逐出 | `{word, source}` |
| `hotword_candidate_confirmed` | 设置页候选「加入」点击 | `{word}` |
| `hotword_candidate_dismissed` | 设置页候选「忽略」点击 | `{word}` |
| `paste_edited` | 编辑追踪提取到改动区间 | `{before_len, after_len}` |

要点：

- **手动增删以保存时差分为准**，不在文本框编辑过程中记：`SaveSettings` / macOS 保存回调里比对保存前后 `asr_hotwords` 集合。Windows 该字段是活跃分类的投影，差分即用户对活跃分类的增删。
- **候选来源归因**：候选「加入」只把词追加进文本框、保存才入表，所以点击时记 `hotword_candidate_confirmed`；设置页记下「待保存的候选词」集合，保存差分时这些词的 `source` 记为 `manual`（词本身已由候选事件归因）。
- `word` 是用户自己的热词，本就明文存在于 `config.toml`，落本地事件文件不扩大隐私面。
- **Windows `text_length` 改为 UTF-8 码点数**，与 macOS 对齐；存量数据不迁移。

### 3.2 使用时长

- `app_launch` 在进程入口尽早写（先于 BLE/网络初始化，保证崩溃也能留下 launch）。
- `app_exit` 仅正常退出路径写；强杀不写，由聚合器的悬挂会话规则兜底。

### 3.3 热词操作

接线点见 §4 清单。自动逐出（Windows 智能热词管理 `PickEvictionWord` 路径）记 `hotword_removed{source: auto_evict}`——逐出策略好坏从此可量化。

### 3.4 修改率

- M1 / M2 零新增采集，纯聚合。
- M3：macOS `finishEditTracking` 提取到改动区间时发 `paste_edited`；Windows 需先接编辑追踪（§5 P2）。

### 3.5 聚合器 `UsageStats`（双端 1:1 纯逻辑）

- macOS `Sources/VoiceStickCore/UsageStats.swift`，Windows `desktop/windows/src/usage_stats.{h,cc}`。
- 输入：事件数组 + history 统计行（`SessionHistoryStore` 各加一个只读查询 `StatsRowsSince(since)`：`created_at/duration/raw_asr/refined_text/edited_*`，只取聚合所需列）+ `now` + 日键闭包。
- 输出结构体 `UsageStatsSummary`：各指标按日桶 + 7/30 天合计。
- 无 I/O、无平台依赖，双端共享同一组测试向量（同向量单测是双端不漂移的唯一保障）。

### 3.6 展示入口

- 设置页新增只读「使用统计」块：近 7 天 / 近 30 天切换，列出在线时长、语音时长、会话数、热词增删、候选确认率、命中率、从未命中热词数、M1/M2/M3。
- 双端 i18n：macOS `L10nKey` 枚举 + en/zh 双表；Windows `StringId` + 双语资源；过 `check_desktop_i18n` 守护。
- 指标不可用显示 `—`（如 Windows 未接编辑追踪时的 M3）。

### 3.7 保留与轮转

- `usage_events.jsonl` 现状无限追加，本方案加轮转：**启动时**（`app_launch` 写完后）扫描一遍，删除 `ts < now − 180d` 的行；无可删行则不重写文件。
- 常量写死（180 天），不加配置项。遵循 B13 单写入口纪律：轮转与追加同走一个串行点（macOS 串行队列 / Windows 进程级互斥）。

### 3.8 线程与性能

- 事件追加沿现状（每次开文件句柄 append 一行，best-effort）。
- 聚合在设置页打开时**后台线程**计算一次并缓存，不在主线程读全量 JSONL。

Windows 侧新增源文件提交时须 `git add -f` 并用 `git ls-files` 逐个验证跟踪。

## 4. 接线清单

| 端 | 位置 | 改动 |
|---|---|---|
| 双端 | `UsageEvents.swift` / `usage_events.{h,cc}` | 结构体加 `app` / `detail`；新增 7 个 kind 常量；读写容忍 |
| macOS | `AppDelegate.swift` | `applicationDidFinishLaunching` 写 `app_launch`；新增 `applicationWillTerminate` 写 `app_exit` |
| Windows | `win32_app.cc`（初始化完成处、`ShutdownAndQuit`） | 同上 |
| macOS | `SettingsWindowController.swift`（`addHotwordCandidate` / `dismissHotwordCandidate` / 热词保存回调） | 候选两事件；保存差分 |
| Windows | `settings_dialog.cc`（`OnHotwordCandidateAdd` / `OnHotwordCandidateDismiss` / `SaveSettings`）、`win32_app.cc`（`AddHotwordAndNotify`） | 同上 + 划词加词 |
| Windows | `voice_stick_coordinator.cc`（自动逐出三处 `PickEvictionWord`） | `hotword_removed{auto_evict}` |
| macOS | `VoiceStickCoordinator.finishEditTracking` | `paste_edited` |
| 双端 | `UsageStats.swift` / `usage_stats.{h,cc}`（新） | 聚合器 |
| 双端 | `SessionHistory.swift` / `session_history.{h,cc}` | 加 `StatsRowsSince` 只读查询 |
| 双端 | 设置页 | 「使用统计」块 + i18n |
| 文档 | `Doc/Ref/desktop-config.md` 第 31 行附近 | 事件清单与保留策略 |
| 文档 | `user-data-flywheel-wetype-benchmark.md` §4 | 更正过期状态注记 |

## 5. 实施顺序

| 阶段 | 内容 | 验收 |
|---|---|---|
| **P0 采集补全** | schema 扩展 + 7 个新事件接线 + 轮转 + Windows `text_length` 修正 | 双端单测：新事件往返、旧格式行兼容读取、差分逻辑、轮转只删过期行、Windows `text_length` 对中文按码点计数 |
| **P1 聚合展示** | `UsageStats` + `StatsRowsSince` + 设置页块 | 双端同向量单测逐指标钉死（含悬挂会话估算、除零返回 0）；i18n 守护通过 |
| **P2 Windows 编辑追踪** | 复用 `focus_text_reader.cc` 的 UIA 读取接 `UpdateEditedText`，对齐 macOS 读窗时序（8s 首读 + 每 10s 一读、最多 5 读） | 真机：注入后手动改字，history `edited_*` 回填且发 `paste_edited` |

P0 与 P1 可合批；P2 独立，Windows M3 在其落地前显示 `—`。

## 6. 红线与风险

1. **不上报**：全部本地。将来若要做用户研究/内测数据回收，必须单独立项、显式开关、文档声明，不在本方案内。
2. **事件不记文本**：沿用既有红线，新增事件的 `detail` 只含热词、来源、长度，不含识别文本。
3. **不阻塞主链路**：写事件失败静默；聚合失败显示 `—`。
4. **双端漂移**：kind 常量集、指标公式、日键语义必须双端同源，靠共享测试向量钉死。`text_length` 字节/字符漂移即前车之鉴。
5. **指标被误读**：命中率是子串近似、M3 是下界、在线时长含挂机——展示文案需如实标注，避免拿去做对外宣传数字。

## 7. 明确不做

- 不做遥测上报、崩溃上报、匿名设备 ID。
- 不新增配置项（保留期 180 天写死）。
- 不做按应用（`app`）分维度的统计 UI——`app` 字段先落盘，分维度展示待有需要再做。
- 不做热词库瘦身动作本身（「从未命中的热词」只展示不自动删除；自动降权属 P1-4 负反馈防线范畴）。
- 不迁移 `usage_events.jsonl` 到 SQLite（随 G6/P2-1 存储资产化一并处理）。
