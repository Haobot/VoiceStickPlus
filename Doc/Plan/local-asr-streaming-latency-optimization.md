# 本地语音识别流式显示延迟评估与优化方案
> 状态：**分析报告 + 优化方案已产出，待评审排期实施**（2026-12-10；数据来源=真机录音回放埋点，见 §3/§5）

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
                     ├─ 等节流周期 nextDecodeTime = 上次推理完成 + 600ms   ← wait_ms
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

## 5. 根因判定

1. **上屏间隔 gap ≈ 600ms（节流周期）+ infer_ms，逐字流动「慢」的主因是节流周期本身。**
   §4.3 末列 `gap−infer` 在六个长度桶中恒为 **605±3ms**——即 600ms 节流周期 + 约 5ms opus/wait 开销，证据极强。p50 口径同样吻合：721.5 ≈ 600 + 116.1。

2. **推理耗时随音频长度线性增长（infer_ms ∝ 录音时长）**：0-2s 44.6ms → ≥10s 299.0ms（max 409.6）。根因是 [local-asr-streaming-partial.md](file:///Users/hwp/Dev/DVG/VoiceStickPlus/Doc/Plan/local-asr-streaming-partial.md) 选定的「滚动全量重解码」：**每轮都对「到此为止的全部 PCM」重新推理**，音频越长单次越慢。离线模型无法真流式，这是设计取舍。

3. **二者叠加 ⇒ gap 随音频增长**（655→905ms），长句越说越卡；且 600ms 是硬性下限，短句也压不下来。

4. **节流等待 wait_ms 仅 10.6ms、Opus 3.9ms**：说明**瓶颈不在音频解析、也不在「没数据」**，而在「周期一到就必须重算全量」的调度形态。降低节流周期可直接、等量地缩短 gap（见 §6 P0）。

5. **未被本次回放覆盖、但已知存在的等待**（需真机取数）：
   - **协调器 0.5s 门控**：`minimumRecordingDuration=0.5`，录音不满 0.5s 不启动 ASR——**首字额外 +~500ms**（防误触的门控，属产品取舍）。
   - **UI 主线程排空（ui wait_ms）**：回放无 UI，真机需 `open` 启动取；预估为次要项。
   - **Overlay 文字滚动过渡动画**：浮窗上屏含过渡，可能加重视觉「顿挫」，需真机主观+客观评估。

## 6. 优化方案

> 收益按「gap ≈ 600 + infer」模型推演；P0 数据可直接由 §2 取数命令验证。

### P0 — 缩短节流周期（低风险、立竿见影）
- **做法**：`LocalAsrClient.partialInterval` 600ms → **300ms**（提为配置项 `[local_asr].partial_interval_ms`，默认 300，双端 macOS/Windows 同步）。
- **预期收益**：gap **整体 −300ms**（等量）。短句(0-4s) 从 ~660ms → **~350ms**；长句(≥10s) 从 ~905ms → **~600ms**。文字流动节奏约快一倍。
- **代价/风险**：单位时间推理次数翻倍（短句 44–83ms、长句 ~300ms 单次）。占空比：长句 300/300≈100% 需关注 CPU/发热与耗电；短句占空比 <30% 无压力。
- **验证**：改后重跑 §2 取数命令，确认 `gap avg ≈ 300 + infer`；真机主观确认流动更顺、无卡顿。

### P1 — 降低单次推理成本（根治 infer 线性增长，中风险）
- **P1a 前缀封存 + 尾窗重解码（推荐）**：按静音/标点把「已定稿前缀」封存，只对「当前活跃尾窗」重解码后与定稿前缀拼接——单次推理时长从 ∝ 总长 降为 ∝ 尾窗长（目标 <3s）。需引入轻量 VAD 或利用标点切句；跨段文本连贯性需实测。
- **P1b 提高推理线程数**：`numThreads` 2 → 4/6，实测 infer 变化。成本极低，可先做对照实验。
- **P1c 节流与推理解耦**：现在 `nextDecodeTime = 上次推理完成 + 600ms`，使**周期 = infer + 600**（长句被推理二次拖长）。可改为「推理**开始** + interval」并设定推理超过 interval 时按背压退避，避免长句 gap 被双重放大。

### P2 — 首字与收尾等待
- **首字**：评估是否放宽/可配 `minimumRecordingDuration`（0.5s 门控）——注意它与「防误触短录音」的取舍。
- **final**：final infer avg 233ms（长句更久）。已有「无新样本复用上次结果」优化；可结合 P1 进一步降低长句 final 延迟。
- **UI**：真机取 `ui wait_ms` 数据后评估 Overlay 过渡动画/主队列排空成本，必要时简化动画或预热渲染。

### 建议优先级
**P0（先做，1 个常量+配置项）→ P1b（对照实验，近乎零成本）→ P1a（架构改造，收益最大）→ P2**。P0+P1b 可在不引入架构风险的前提下先拿到可观体感提升。

## 7. 待补测项（工具已就绪）

- [ ] 真机 `open` 启动 app，取 **UI 侧 ui wait_ms**（本节 4.5/§5-5 尚缺）。
- [ ] 真机取 **协调器 0.5s 门控** 与 BLE 传输对首字的实际贡献（在 `VoiceStickCoordinator` 已有 timeline 打点基础上补 keydown→首 partial 明细）。
- [ ] P0/P1b/P1a 各做一轮 A/B，用同一取数命令出报告对比。
- [ ] Windows 端 `local_asr_client_win.cc` 同构改造 + 同口径埋点（保持双端行为对拍）。
