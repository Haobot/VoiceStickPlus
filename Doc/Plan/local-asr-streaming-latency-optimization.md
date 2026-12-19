# 本地语音识别流式显示延迟评估与优化方案
> 状态：**头号根因（每会话重建引擎）已修复并真机验证；P0（节流 600→300ms）已实现并真机 A/B 验证（§4.7）；P1c（节流/推理解耦）已实现并真机 A/B 验证（§4.8：整体 gap 586.1→338.5ms，长句 ≥10s 910.5→583.6ms）；§6 其余优化项（P1b/P1a/P2）待评审排期**（2026-12-10；数据来源=真机录音回放埋点 + 真机端到端 timeline，见 §4/§5）

- 日期：2026-12-10
- 触发：用户反馈「可以识别，但流式显示过程中文字流动延迟大、整句出齐等待久」
- 相关文件：`desktop/macos/Sources/VoiceStickCore/LocalAsrClient.swift`、`desktop/macos/Sources/VoiceStickCore/LatencyTrace.swift`（新增）、`desktop/macos/Sources/VoiceStickCore/VoiceStickCoordinator.swift`、`desktop/macos/Tools/AsrReplayCli/main.swift`、`scripts/local_asr_latency_report.py`（新增）
- 关联：`Doc/Plan/local-asr-streaming-partial.md`（流式 partial 设计，600ms 节流与滚动全量重解码的来源）、`Doc/Expe/voice-input-latency-root-cause-chain-2026-10-12.md`（端到端延迟排查方法论：先量化分段再动手）

## 1. 背景与目标

本地离线 ASR（Cohere Transcribe 2.0 Nano int4，经 sherpa-onnx）已跑通、准确率达标，但**流式显示**体验差：文字「一顿一顿」地跳、间隔约 0.7–1s；一句长话要等很久才出齐。

目标：先用**运行时埋点 + 日志分析器**把语音输入全链路**每个环节的运行时长与等待时长**量化出来，定位延迟构成，再据此制定优化方案（本文即为交付物）。

## 2. 评估工具（可复现取数）

三段式，均已落地在仓库：

| 组件 | 位置 | 作用 |
|---|---|---|
| 埋点基座 | `desktop/macos/Sources/VoiceStickCore/LatencyTrace.swift` | 统一出口，`VOICESTICK_LATENCY_TRACE=1` 时输出 `LT <event> t=<uptime_ms> k=v …` 单行事件（单调时钟 `DispatchTime.now().uptimeNanoseconds`） |
| 真机埋点 | `LocalAsrClient.swift` + `VoiceStickCoordinator.swift` | ASR worker 每个解码环节、UI 回调→主线程执行、松键 timeline |
| 回放 CLI | `swift run AsrReplayCli <session.ogg> --pace` | 把 DebugAudio 会话 ogg 按 ~20ms 音频节奏分块喂给**真实 LocalAsrClient**（模拟 BLE 实时到达），可复现取数，无需真机重录 |
| 分析器 | `python3 scripts/local_asr_latency_report.py <log\|->` | 汇总 LT 行 → 逐环节 avg/p50/p95/max 报告（Markdown） |

**取数命令（本次报告所用，真机 4 段录音回放）**：

```bash
cd desktop/macos
for f in 20261210-075009-RC-E101-session-1 20261210-075028-RC-E101-session-2 \
         20261210-075152-RC-E101-session-3 20261209-225023-RC-E101-session-1; do
  VOICESTICK_LATENCY_TRACE=1 swift run AsrReplayCli \
    "$HOME/Library/Application Support/VoiceStick/DebugAudio/$f.ogg" --pace
done > /tmp/lt_run.log 2>&1
cd .. && python3 scripts/local_asr_latency_report.py /tmp/lt_run.log
```

真机（非回放）在 `VOICESTICK_LATENCY_TRACE=1 open VoiceStick.app` 后读
`~/Library/Application Support/VoiceStick/VoiceStickApp.log`（app 必须 `open` 启动，CLI 直启丢蓝牙）。

> 口径说明（本文所有数字为 **ASR 内部**耗时；回放不经协调器，故 §5「UI 侧」为空、也不含协调器的音频缓冲门控）：
> - **wait_ms** = 最新音频块到达 → worker 开始解码（被 600ms 节流压住的时长）
> - **opus_ms** = Ogg 解析 + 新增 packet 的 Opus 解码
> - **infer_ms** = `engine.decode(全量PCM)` 推理（**每轮对当前全部音频重解码**）
> - **lag_ms** = 最新音频块到达 → 本次结果产出（单次「字幕落后」）
> - **gap_ms** = 上次上屏 → 本次上屏（文字流动间隔，用户感知的节奏）
> - **since_start_ms** = 本会话首个音频块送达 ASR → 本次上屏（首字延迟，不含协调器 0.5s 门控）
> - **ui wait_ms** = 回调触发 → 主线程实际执行（主队列排空）

## 3. 全链路环节与归属

```text
BLE 音频 chunk ──► Coordinator.handleAudioFrame
                     │  ├─ 0.5s 门控：录音 <0.5s 不入 ASR（minimumRecordingDuration）→ 首字额外等待
                     │  └─ 攒 Ogg、每 ~20ms 一块 (VoiceStickCoordinator)
                     ▼
                  LocalAsrClient.sendOggOpusChunk  ── 首块即刻唤醒 worker
                     ▼
                  worker（LocalAsrClient.runWorker）
                     ├─ 等节流周期 nextDecodeTime = 本轮解码起点 + interval  ← wait_ms
                     │    （P1c：原为「上次推理完成 + 600ms」，周期 = infer + interval；现 period = max(interval, infer)）
                     ├─ Ogg demux + 增量 Opus 解码                         ← opus_ms
                     └─ engine.decode(全量 PCM) 滚动重解码                 ← infer_ms（随音频增长）
                     ▼
                  onPartial ──► DispatchQueue.main.async ──► Status/Overlay 渲染
                                  └────────────────────── ui wait_ms ──────┘
```

## 4. 实测数据（2026-12-10，4 段真机录音回放，63 decode / 59 partial / 4 final）

### 4.1 会话摘要

| sid | chunks | span_ms | decodes | infer_avg_ms | infer_max_ms |
|---|---|---|---|---|---|
| 1 | 270 | 5382 | 9 | 72.5 | 112.4 |
| 1 | 446 | 8903 | 13 | 107.5 | 183.4 |
| 1 | 964 | 19262 | 25 | 210.2 | 409.6 |
| 1 | 572 | 11424 | 16 | 137.2 | 236.6 |

### 4.2 逐环节耗时（partial，ms）

| 环节 | n | avg | p50 | p95 | max |
|---|---|---|---|---|---|
| 节流等待 wait_ms | 59 | 10.6 | 11.0 | 20.5 | 22.1 |
| Opus 解码 opus_ms | 59 | 3.9 | 3.8 | 6.1 | 7.0 |
| 推理 infer_ms | 59 | 145.2 | 116.1 | 350.8 | 409.6 |
| 流式时延 lag_ms | 59 | 159.8 | 137.2 | 370.2 | 419.8 |
| **上屏间隔 gap_ms** | 59 | **707.4** | **721.5** | **958.4** | **1015.7** |

### 4.3 推理耗时 / 上屏间隔 vs 音频长度（决定性证据）

| 音频长度 | n | infer avg_ms | infer max_ms | gap avg_ms | gap−infer |
|---|---|---|---|---|---|
| 0-2s | 12 | 44.6 | 66.5 | 655.3 | **610.7** |
| 2-4s | 12 | 82.8 | 103.2 | 687.7 | **604.9** |
| 4-6s | 8 | 112.5 | 125.1 | 718.3 | **605.8** |
| 6-8s | 9 | 153.3 | 168.6 | 759.3 | **606.0** |
| 8-10s | 6 | 195.0 | 214.7 | 800.0 | **605.0** |
| ≥10s | 12 | 299.0 | 409.6 | 905.4 | **606.4** |

（末列 `gap−infer` 由本次数据计算，非直接埋点）

### 4.4 final（松键后）

| 环节 | n | avg | p50 | p95 | max |
|---|---|---|---|---|---|
| final wait_ms | 4 | 35.2 | 0.0 | 119.8 | 140.9 |
| final infer_ms | 4 | 233.0 | 210.0 | 376.1 | 400.7 |
| final lag_ms | 4 | 270.9 | 214.4 | 497.2 | 542.5 |

### 4.5 关键指标

- **首字延迟**（since_start_ms，不含 0.5s 门控）≈ 632.6 ms
- **文字流动间隔** gap_ms p50 ≈ **729.5 ms**，p95 ≈ 962.5 ms
- partial 推理均值 145.2 ms，节流等待均值 **10.6 ms**（节流几乎不「等」）

### 4.6 真机端到端 timeline（修复前后对照）

真机 `VOICESTICK_LATENCY_TRACE=1 open` 后，协调器 timeline 埋点给出「不含协调器门控」的端到端分段（所有 LT 事件共享同一单调时钟 `t`，可跨线程切段）：

**修复前**（pid 19796，4 会话；`keydown→首音频帧` 即设备/BLE 音频起点）：

| # | keydown→首音频帧 | 首音频帧→ASR启动 | keydown→ASR启动(门控) | keydown→首个上屏 | 松键→final上屏 |
|---|---|---|---|---|---|
| 1 | 290.7 | 2037.6 | 2328.3 | 3353.1 | 318.2 |
| 2 | 261.4 | **1587.5** | 1848.9 | 2623.9 | 325.9 |
| 3 | 271.2 | **1636.0** | 1907.2 | 2681.5 | 391.0 |
| 4 | 262.1 | **1653.4** | 1915.5 | 2665.3 | 684.8 |

- 音频起点延迟（设备/BLE 侧）均值 ≈ 271.3 ms
- 门控（keydown→ASR 启动）均值 ≈ 2000.0 ms
- 完整首字延迟（keydown→首个上屏）均值 ≈ 2830.9 ms
- **关键**：`首音频帧→ASR启动` 在**每个会话**都稳定 1.59–1.65s（远超 0.5s 门控）——这是定位头号根因的决定性证据（见 §5-0）。

**修复后**（pid 23141，3 会话；已应用 §5-0 的引擎复用修复）：

| # | keydown→首音频帧 | 首音频帧→ASR启动 | keydown→ASR启动(门控) | keydown→首个上屏 | 松键→final上屏 |
|---|---|---|---|---|---|
| 1（进程首会话，引擎冷建） | 256.6 | 2048.3 | 2304.9 | 3373.0 | 739.9 |
| 2 | 325.7 | **240.4** | 566.1 | 1288.6 | 662.3 |
| 3 | 279.8 | **388.2** | 668.0 | 2779.9 | 686.8 |

- **`首音频帧→ASR启动` 从每会话 ~1.6s 降为第 2+ 会话的 240/388 ms**（≈0.5s 门控 − 已过音频起点）；进程首会话仍付一次引擎冷建（~1.8s）。
- `keydown→ASR启动(门控)` 第 2+ 会话 566/668 ms（此前 ~2000 ms）。
- `LocalAsr engine ready` 本轮**仅出现 1 次**（进程内引擎只建一次）——确认修复生效。
- 流式段（`infer` 110ms→531ms、`gap` 均值 777ms）**未变**：引擎复用只消除会话启动成本，不改变每轮全量重解码耗时，故 §6 P0/P1 仍适用。

### 4.7 P0 节流 600→300ms 真机 A/B（2026-12-10）

同一模型（Cohere Transcribe 2.0 Nano int4，`threads=2`）两次真机实跑，唯一变量为节流周期（`[local_asr].partial_interval_ms` 默认值 600 → 300）：

- **P0 前**：pid 23141，9 会话 / 168 partial（节流 600ms）
- **P0 后**：pid 38333，2 会话 / 69 partial（节流 300ms）

| 音频长度 | 节流600 infer / gap (ms) | 节流300 infer / gap (ms) | gap 降幅 |
|---|---|---|---|
| 0-2s | 98.1 / 720.9 | 115.7 / 421.3 | −299.6 |
| 2-4s | 184.0 / 787.6 | 180.8 / 484.1 | −303.5 |
| 4-6s | 275.1 / 879.5 | 281.2 / 583.9 | −295.6 |
| 6-8s | 365.4 / 969.4 | 373.6 / 676.9 | −292.5 |
| 8-10s | 448.2 / 1052.9 | 467.0 / 770.6 | −282.3 |
| ≥10s | 713.9 / 1318.1 | 606.6 / 910.5 | −407.6 |
| **整体** | 355.8 / **861.2** | 325.2 / **586.1** | **−275.1** |

**决定性证据**：`gap − infer`（节流周期的不变量）逐桶由 **≈604ms 降为 ≈303ms**（−301ms，与设计的 600→300 等量），说明节流已精确生效。绝对 gap 降幅（−275ms 整体）略小于 300 是因本轮 infer 恰略低（325 vs 356）；同音频长度下 gap 降幅即 −300ms 量级。

- 节流等待 `wait_ms` 两次均为 ≈34ms（该指标口径是「最新音频块到达→worker 开始解码」，稳定不变），节流贡献体现在 `gap` 而非 `wait`。
- `infer` 仍随音频长度线性增长（≥10s 单次 0.6–1.0s）——P0 只等量平移 gap，**长句绝对延迟仍受 P1 制约**（见 §6 P1）。
- 结论：**P0 达成预期，文字流动间隔整体缩短约 300ms**；用户主观反馈「流动更顺」待确认。

### 4.8 P1c 节流/推理解耦 —— 真机 A/B 验证（2026-12-10）

P1c 把节流基准从「上次推理完成」改为「本轮解码起点」，**周期由 `infer + interval` 变为 `max(interval, infer)`**。判据：

- **短句桶（infer < interval）**：`gap ≈ interval`（默认 300ms），与 P0 后一致，不应变差。
- **长句桶（infer ≥ interval）**：原 `gap ≈ infer + interval` → 现 `gap ≈ infer`，每轮省下约 interval。
- **`gap − infer` 不再恒为 interval**：短句桶 ≈ interval，长句桶 ≈ 0（背压追赶）。

**A/B 结果**（同一模型 Cohere Nano int4、`threads=2`、sherpa-onnx 路径；唯一变量为 P1c 是否生效）：

- **P0 后（300ms，节流基准=推理结束）**：pid 38333，2 会话 / 69 partial（§4.7）
- **P1c（300ms，节流基准=本轮解码起点）**：pid 89519，3 会话 / 92 partial（build `VoiceStick-2.5.0.app`，main @`504f9530`）

| 音频长度 | n | P0后 infer/gap (ms) | P1c infer/gap (ms) | gap 降幅 | P1c `gap−infer` |
|---|---|---|---|---|---|
| 0-2s | 26 | 115.7 / 421.3 | 105.5 / **309.4** | −111.9 | 203.9 |
| 2-4s | 21 | 180.8 / 484.1 | 149.5 / **308.7** | −175.4 | 159.2 |
| 4-6s | 12 | 281.2 / 583.9 | 236.0 / **312.2** | −271.7 | 76.2 |
| 6-8s | 10 | 373.6 / 676.9 | 318.9 / **325.4** | −351.5 | 6.5 |
| 8-10s | 8 | 467.0 / 770.6 | 417.5 / **417.9** | −352.7 | 0.4 |
| ≥10s | 15 | 606.6 / 910.5 | 583.0 / **583.6** | −326.9 | 0.6 |
| **整体** | 92 | 325.2 / **586.1** | 260.7 / **338.5** | **−247.6** | 77.8 |

**决定性证据**：`gap − infer` 由 P0 后的**恒定 ≈303ms** 变为**随音频长度单调收敛**——0-2s 203.9ms（=`interval − infer`，受节流约束）→ ≥10s 0.6ms（`gap ≡ infer`，受推理约束）。即 **gap = max(interval, infer)** 已被真机精确证实：

- 短句（infer < 300ms，0-4s）：gap 钉在 ~309ms（=interval），与 P0 后一致，未变差；
- 长句（infer > 300ms，≥6s）：gap 塌缩到 ≈infer，**相对 P0 后每轮省 0.27–0.35s**，且**越长省得越多**（≥10s −327ms）；
- 整体 gap **586.1 → 338.5ms（−247.6ms）**，超 P0 的 −275ms 之外再降。

结合 §4.7（P0）与本节（P1c）：节流周期已从最初 `infer + 600` 压到 `max(300, infer)`。剩余延迟进入「**长句单次推理本身**」区间（≥10s 单次 583ms）——要再降须走 §6 P1a（前缀封存 + 尾窗重解码）或 P1b（加线程）。

- 其他指标：节流等待 `wait_ms` 均值 37.5ms（口径不变）；UI 主队列 `partial` 上屏 total 均值 0.8ms（非瓶颈）。
- 端到端（3 会话）：`keydown→首个上屏` 均值 1731ms（含 0.5s 录音门控 + ~325ms 音频起点）。

## 5. 根因判定

0. **【头号根因，已修复】macOS 每会话重建 ASR 引擎、重载整份模型（~1.4s），直接计入每次会话的首字延迟。**
   `LocalAsrClient.start()` 生产路径下 `self.engine` 恒为 `nil`（`init` 只赋 `engineOverride`），于是**每个会话都 `SherpaOfflineAsrEngine(...)` 重建识别器**；其 `init` 内 `SherpaOnnxCreateOfflineRecognizer(&config)` 会真正加载模型（Cohere：encoder/decoder/tokens，~0.66GB），实测 +~1.4s。
   - **证据**：§4.6 修复前 `首音频帧→ASR启动` 每会话恒 1.59–1.65s，而设备/BLE 音频起点仅 ~0.27s、门控仅 0.5s，差出来的 ~1.2–1.4s 即引擎重建。
   - **日志为何不露**：`NSLog("LocalAsr engine ready …")` 的打印条件是 `ctx.engine == nil`（`engineNew`），而 `ctx` 跨会话持久，故只在进程首会话打印一次——**引擎却每会话都重建**，埋点判据与真实行为脱节。
   - **属 macOS 移植回归**：Windows `local_asr_client_win.cc` 的 `impl_->engine` 是持久 `unique_ptr`（`if (!engine)` 才创建），本就跨会话复用。
   - **修复**：`LocalAsrClient` 的 `engine` 改为 `var`，创建后缓存回 `self.engine`（对齐 Windows）。见 §4.6 修复后数据：第 2+ 会话 `首音频帧→ASR启动` 降至 240/388ms，引擎每进程只建一次。
   - **残留**：进程首个会话仍付一次引擎冷建（~1.8s）。可评估「app 启动/启用本地 ASR 时预建引擎」消除（见 §6 P2）。

1. **上屏间隔 gap ≈ 600ms（节流周期）+ infer_ms，逐字流动「慢」的主因是节流周期本身。**
   §4.3 末列 `gap−infer` 在六个长度桶中恒为 **605±3ms**——即 600ms 节流周期 + 约 5ms opus/wait 开销，证据极强。p50 口径同样吻合：721.5 ≈ 600 + 116.1。

2. **推理耗时随音频长度线性增长（infer_ms ∝ 录音时长）**：0-2s 44.6ms → ≥10s 299.0ms（max 409.6）。根因是 [local-asr-streaming-partial.md](file:///Users/hwp/Dev/DVG/VoiceStickPlus/Doc/Plan/local-asr-streaming-partial.md) 选定的「滚动全量重解码」：**每轮都对「到此为止的全部 PCM」重新推理**，音频越长单次越慢。离线模型无法真流式，这是设计取舍。

3. **二者叠加 ⇒ gap 随音频增长**（655→905ms），长句越说越卡；且 600ms 是硬性下限，短句也压不下来。

4. **节流等待 wait_ms 仅 10.6ms、Opus 3.9ms**：说明**瓶颈不在音频解析、也不在「没数据」**，而在「周期一到就必须重算全量」的调度形态。降低节流周期可直接、等量地缩短 gap（见 §6 P0）。

5. **真机已补测的端到端等待**（§4.6）：
   - **设备/BLE 音频起点**：`keydown→首音频帧` ≈ 271ms（两轮均值），设备侧上传起点，相对固定、不在本端可优化范围。
   - **协调器 0.5s 门控**：`minimumRecordingDuration=0.5`，录音不满 0.5s 不启动 ASR——**首字额外 +~500ms**（防误触取舍）。修复后第 2+ 会话 `首音频帧→ASR启动` 240/388ms，即「音频起点已过一部分后的 0.5s 门控残余」。
   - **UI 主线程排空（ui wait_ms）**：真机取数 ≈ 0（partial `wait avg 0.0ms`、`total 0.9ms`）——**主队列排空不是瓶颈**，无需处理。
   - **Overlay 文字滚动过渡动画**：仍属主观项，未量化。

## 6. 优化方案

> 收益按「gap ≈ 600 + infer」模型推演；P0 数据可直接由 §2 取数命令验证。

### P0 — 缩短节流周期（低风险、立竿见影）✅ 已实现（2026-12-10）
- **做法**：`LocalAsrClient.partialInterval` 600ms → **300ms**（提为配置项 `[local_asr].partial_interval_ms`，默认 300，双端 macOS/Windows 同步）。
- **实现**：
  - macOS：`LocalAsrClient.defaultPartialIntervalMs = 300`，构造参数 `partialIntervalMs`（来自 `config.localAsr.partialIntervalMs`）；`ConfigFileModels`/`ConfigDomain`（`LocalAsrSettings.partialIntervalMs`，钳位 `50...2000`）/`AppConfig` 双写、`TencentASRClient` 工厂接线、`config.example.toml` 注释、`LocalAsrTests` 断言（默认值 + 序列化）。
  - Windows：`app_config.h` 新增 `LocalAsrConfig.partial_interval_ms = 300`，`app_config.cc` 解析（钳位 50~2000）与序列化；`local_asr_client_win.cc` `kDefaultPartialIntervalMs = 300` + `Impl::partial_interval_ms` + 构造参数；`local_asr_client_win.h` 构造声明新增 `partial_interval_ms = 300`；`win32_app.cc` 调用点传 `config_.local_asr.partial_interval_ms` 并把该值并入本地 mic runtime 幂等键（改配置即重建运行件）。
- **验证**：macOS 编译通过、`swift run VoiceStickTests` 全绿（2221/2221）；真机同模型 A/B 已完成（§4.7）：`gap − infer` 由 ≈604ms 降为 ≈303ms，整体 `gap` 861→586ms（−275ms），达成「整体 −300ms」预期。
- **预期收益**：gap **整体 −300ms**（等量）。短句(0-4s) 从 ~660ms → **~350ms**；长句(≥10s) 从 ~905ms → **~600ms**。文字流动节奏约快一倍。
- **代价/风险**：单位时间推理次数翻倍（短句 44–83ms、长句 ~300ms 单次）。占空比：长句 300/300≈100% 需关注 CPU/发热与耗电；短句占空比 <30% 无压力。
- **验证口径**：改后重跑 §2 取数命令，确认 `gap avg ≈ 300 + infer`；真机主观确认流动更顺、无卡顿。

### P1 — 降低单次推理成本（根治 infer 线性增长，中风险）
- **P1a 前缀封存 + 尾窗重解码（推荐）**：按静音/标点把「已定稿前缀」封存，只对「当前活跃尾窗」重解码后与定稿前缀拼接——单次推理时长从 ∝ 总长 降为 ∝ 尾窗长（目标 <3s）。需引入轻量 VAD 或利用标点切句；跨段文本连贯性需实测。
- **P1b 提高推理线程数**：`numThreads` 2 → 4/6，实测 infer 变化。成本极低，可先做对照实验。
- **P1c 节流与推理解耦** ✅ 已实现并真机 A/B 验证（2026-12-10，双端）
  - **问题**：原调度 `nextDecodeTime = 上次推理完成 + interval`，使**周期 = infer + interval**——长句（infer 607ms > interval 300ms）时每轮都被推理二次拖长，且调小 interval 完全被长句推理吃掉、几乎无效（长句 gap 仍 ≈600+infer）。
  - **做法（零额外计算，仅改基准）**：`nextDecodeTime = 本轮解码起点 + interval`。推理超过 interval 时下轮立即追赶（背压退避），得到 **period = max(interval, infer)**，长句 gap 不再被推理二次放大；短句仍受 interval 约束。
  - **实现**：macOS `LocalAsrClient.swift`（`ctx.unlock()` 后取 `roundStartDate = Date()`，两处 `nextDecodeTime` 由 `jobStart` 改为 `roundStartDate`；`defaultPartialIntervalMs` 与类注释补「实际周期 = max(该值, 单次推理耗时)」）。Windows `local_asr_client_win.cc`（新增 `const auto round_start = std::chrono::steady_clock::now()`，两处 `next_decode_time` 同改）、`local_asr_client_win.h` 文件头注释。文档 `desktop-config.md`、`config.example.toml`、`app_config.h` 注释同步。
  - **验证**：macOS `swift build` 通过、`swift run VoiceStickTests` 全绿（**2223/2223**，新增 2 条 P1c 回归：`TimedSlowEngine` 模拟 200ms 慢推理 + interval 200ms，断言相邻解码间隔 < 380ms（=infer+interval 的 400ms 之下））。**真机 A/B 通过（§4.8）**：`gap−infer` 由恒定 ≈303ms 收敛到 0.6ms（≥10s），整体 gap **586.1→338.5ms（−247.6ms）**，长句 ≥10s **910.5→583.6ms（−326.9ms）**。
  - **预期收益**（按 period = max(interval, infer) 推演）：短句（infer<interval）不变（≈300ms）；长句 gap 由 `infer+interval` 降为 `infer`——0-2s 421→~300ms、2-4s 484→~300ms、≥10s 910→~607ms，**长句每轮省下约 300ms，且长句越说越顺**。
  - **代价/风险**：低频长句下占空比升至 ~100%（本就接近），无额外计算量；短句行为不变。属纯调度基准调整，回归面小。
  - **验证口径**：改后 `gap − infer` 不再恒为 interval，而是 `gap ≈ max(interval, infer) + 少量开销`；需按音频长度分桶核对——短句桶 gap≈interval、长句桶 gap≈infer。

### P2 — 首字与收尾等待
- **引擎预建（消除进程首会话冷建）**：§5-0 修复后引擎已跨会话复用，但**进程首个会话仍付一次 ~1.8s 模型加载**。可在 app 启动时或用户启用「本地 ASR」/下载模型完成后**后台预建引擎**（不阻塞 UI），使首个真实会话直接命中。
- **首字**：评估是否放宽/可配 `minimumRecordingDuration`（0.5s 门控）——注意它与「防误触短录音」的取舍。
- **final**：final infer avg 233ms（长句更久）。已有「无新样本复用上次结果」优化；可结合 P1 进一步降低长句 final 延迟。
- **UI**：真机 `ui wait_ms` 已实测 ≈0（非瓶颈），无需处理。

### 建议优先级
**§5-0 引擎复用（已完成并真机验证）→ P0（✅ 已实现并真机验证）→ P1c（✅ 已实现，零额外计算，待真机 A/B）→ P1b（对照实验，近乎零成本）→ P1a（架构改造，收益最大）→ P2**。P0+P1c+P1b 可在不引入架构风险的前提下先拿到可观体感提升。

## 7. 待补测项（工具已就绪）

- [x] 真机 `open` 启动 app，取 **UI 侧 ui wait_ms** —— 已取，≈0（非瓶颈，见 §5-5）。
- [x] 真机取 **协调器 0.5s 门控** 与 BLE 传输对首字的实际贡献（keydown→首 partial 明细）—— 已取（§4.6，新增 `first_audio` 锚点区分设备音频起点与门控），并据此定位头号根因（§5-0）。
- [x] P0/P1b/P1a 各做一轮 A/B，用同一取数命令出报告对比 —— **P0 已完成**（§4.7：gap−infer 604→303ms）；**P1c 已完成**（§4.8：`gap−infer` 由恒定 303ms 收敛到 0.6ms，整体 gap −247.6ms，长句 ≥10s −326.9ms）；P1b/P1a 待做。
- [ ] Windows 端 `local_asr_client_win.cc` 同构改造 + 同口径埋点（保持双端行为对拍）——注意 Windows 引擎本就跨会话复用，仅需补 timeline/UI 埋点对齐口径。
