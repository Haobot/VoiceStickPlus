# macOS 本地识别引擎 MLX 化评估与优化方案

> 状态：方案（评估完成；**P0 基线已建、P1 已实验并否决、P2 spike 已跑通且达标**，见 §9；**P3 落地进行中——P3a 引擎接线、P3b 设置项、P3c 清单/COS 分发（四处同源 + 平台过滤）均已实现；真机验证待做**）

- 日期：2026-12-10
- 背景：外部专家建议「苹果 Mac 端采用 MLX 模型」。本文评估当前 macOS 本地识别栈，
  盘点 MLX 侧可行路径，给出分阶段优化方案与验收口径。

## 1. 结论（先行）

1. **专家方向可行，但落地形态是「新增可选 MLX 引擎」，不是替换默认栈。** 默认栈
   （sherpa-onnx + SenseVoice int8 / Cohere Transcribe 2.0 Nano int4）保持不变，
   Intel 与旧系统用户不受影响。
2. **Cohere Transcribe 2.0 Nano（含 clean 模式）确有 MLX 版本**，而且已不止 Python：
   Python 侧 `mlx-audio ≥0.6.10` 原生支持，Swift 侧 `mlx-audio-swift` 已有
   `CohereTranscribe2` 与 `SenseVoice` 模型类——**无需 Python 边车**即可接入。
3. **硬约束**：MLX 仅 Apple Silicon，且 Swift MLX 包门槛为 **macOS 14+**；本 app 当前
   最低 `.macOS(.v12)`（[Package.swift](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Package.swift#L7-L8)）。
   因此 MLX 引擎必须按 **架构 + 系统版本双门控**，命中才可用，否则回退 sherpa-onnx。
4. **先做成本最低的两件事再谈 MLX**：① 建立可比较基线（P0）；② sherpa-onnx
   `provider=coreml` 一行实验（P1）。MLX（P2）是决定性 spike，达标（不劣于现状）
   才进入落地（P3）。
   → **P0/P1 已于 2026-12-10 完成**：P0 基线复现；P1 的 CoreML EP 本机**全面变差**，
   否决（见 §9）。低成本苹果加速这条路走不通，收益只能来自 MLX（P2）或真流式（P4）。

## 2. 现状评估

### 2.1 栈与集成点

| 项 | 现状 | 位置 |
|---|---|---|
| 选路 | `[local_asr] enabled=true` 时设备会话整体走本地 | [ASRClientFactory](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickApp/TencentASRClient.swift#L559-L577) |
| 引擎 | 运行时 `dlopen` sherpa-onnx C API，**provider 硬编码 `cpu`**、`num_threads=2` | [SherpaOfflineAsrEngine.swift](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/SherpaOfflineAsrEngine.swift#L150-L206) |
| 模型族 | SenseVoice int8（默认）/ Cohere Transcribe 2.0 Nano int4 | [ModelManifest.swift](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/ModelManifest.swift#L210-L304)、[LocalAsrModel](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/ModelManifest.swift#L12-L32) |
| 调度 | 600ms 节流「全量滚动重解码」伪流式（非真流式） | [LocalAsrClient.swift](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/LocalAsrClient.swift#L24-L27) |
| 配置 | `[local_asr] enabled/model/models_dir/refine_num_threads` | [config.example.toml](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Config/config.example.toml#L199-L205) |
| 天然扩展点 | `OfflineAsrEngine` 协议：整段 16k PCM16 → 文本 | [SherpaOfflineAsrEngine.swift](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/SherpaOfflineAsrEngine.swift#L6-L10) |

### 2.2 既有实测基线（仓库数据，非本次新测）

- SenseVoice int8：**CER 2.22%**、**40ms/条**、抖动 0（
  [asr_local_20261028-111555.md](file:///Users/hwp/Dev/DVG/VoiceStickPlus/scripts/local_model_eval/results/asr_local_20261028-111555.md)）。
- 全本地栈端到端（SenseVoice + det + editform×3b）：**CER 1.67%、≈110ms**
  （[local-fullstack-eval §5](file:///Users/hwp/Dev/DVG/VoiceStickPlus/Doc/Test/local-fullstack-eval-2026-10-28.md#L130-L135)）。
- 已知局限：无真流式 partial（滚动重解码随音频增长变慢，见
  [local-asr-streaming-partial](file:///Users/hwp/Dev/DVG/VoiceStickPlus/Doc/Plan/local-asr-streaming-partial.md#L102-L106)）；
  评测轮次明确「mlx-whisper 运行时未测」
  （[local-fullstack-eval §7.5](file:///Users/hwp/Dev/DVG/VoiceStickPlus/Doc/Test/local-fullstack-eval-2026-10-28.md#L158-L159)）——本文补上。

## 3. MLX 侧盘点（2026-12-10）

| 运行形态 | 包 | 与本项目相关的 ASR | 平台/语言 | 许可 |
|---|---|---|---|---|
| Python | [mlx-audio](https://github.com/Blaizzy/mlx-audio) ≥0.6.10 | **Cohere Transcribe 2.0 / Nano 原生支持**（PR #1281，2026-12-07），`transcript_mode` clean/verbatim | Python 3.11+ | MIT |
| **Swift** | [mlx-audio-swift](https://github.com/Blaizzy/mlx-audio-swift) | **`CohereTranscribe2`**（→ `nativ-community/cohere-transcribe-2.0-8bit`）、`SenseVoice`、Qwen3-ASR、Parakeet、Whisper、Voxtral Realtime（流式）、VibeVoice ASR（流式）、Nemotron 等 | **macOS 14+ / iOS 17+**，Swift 5.9+ | MIT |
| Swift | [soniqo/speech-swift](https://github.com/soniqo/speech-swift) | `CohereTranscribeASR`（Cohere Transcribe **2B / 03-2026 版**，MLX，INT5 默认）、Qwen3ASR、CoreML 侧 SenseVoice/Paraformer（FluidAudio 系）、流式 dictation | 门槛更高 | 混合（各模型各异） |
| Swift | [ontypehq/mlx-swift-asr](https://github.com/ontypehq/mlx-swift-asr) | Qwen3-ASR（0.6B/1.7B，MLX） | macOS 15+，Swift 6.2+ | MIT |
| CoreML | [FluidAudio](https://github.com/FluidInference/FluidAudio) | SenseVoice / Paraformer（中文，ANE） | Swift/CoreML | Apache-2.0 |

### 3.1 Cohere Transcribe 2.0 Nano 的 MLX 权重

- 原始：`CohereLabs/cohere-transcribe-2.0-nano`（HF，非 gated，bf16 ≈0.91GB）。
- 社区量化：`mlx-community/cohere-transcribe-2.0-nano-{bf16,6bit,8bit}`、
  `nativ-community/cohere-transcribe-2.0-nano-{4bit,5bit,6bit}`、
  `orangepark/...-mlx-{4bit,8bit}`、`cguldogan/...-MLX-{6bit,8bit}`。
- 也支持本地 4bit 转换（对齐头保持 FP32）。

### 3.2 关键判断

- **Swift 原生 MLX 落地路径成立**：`mlx-audio-swift` 的 `CohereTranscribe2` 与
  `SenseVoice` 模型类意味着可以直接写一个纯 Swift 的 `OfflineAsrEngine`，
  **不需要引入 Python 运行时/边车**——这是相对「Python mlx-audio」方案的决定性优势。
- **两项待确认已由源码 + P2 实测确认**（2026-12-10）：
  1. `CohereTranscribe2` **可直接加载 Nano**：`fromPretrained("nativ-community/cohere-transcribe-2.0-nano-8bit")`
     实测跑通（`STT.loadModel(modelRepo:)` 按 checkpoint `model_type=cohere_asr_v2` 选型）。
  2. Swift 侧**已暴露 `clean` 模式**：`CohereTranscribe2Options(transcriptMode: .clean, wordTimestamps:)`；
     实测 clean 与 verbatim 在本项目 31 条语料上 CER 相同（见 §9.3）。

## 4. 可行性与成本（约束清单）

1. **架构/系统双门控**：MLX 运行时仅 arm64；`mlx-audio-swift` 的 SwiftPM 清单要求
   **macOS 14+**（`platforms: [.macOS(.v14)]`），而 SwiftPM 不允许把「最低 14」的包链入
   「最低 12」的 app——**接入 MLX 必须把 app 最低版本抬到 macOS 14**（已拍板）。
   抬到 14 后 Intel Mac 仍受支持（Sonoma 起 Intel 亦可跑），只是 MLX 引擎按
   `arm64` 门控、不满足时回退 sherpa-onnx；代价是**放弃 macOS 12/13 用户**。
   需评估现网 macOS 12/13 占比。
2. **GPU 争用**：MLX 走 Metal GPU；本 app 本地精修/对齐用内嵌 llama.cpp（同样吃
   Metal）。二者并发需实测；若冲突明显，CoreML/ANE 路线（FluidAudio）可避开。
3. **分发成本**：新增一套 MLX safetensors 权重 + SHA 条目。清单**四处同源**
   （Swift `ModelManifest` / `desktop/windows/src/model_manifest.cc` /
   `scripts/pack_local_models.py` / `scripts/setup-mac-local-asr.sh`，见
   [ModelManifest.swift 注释](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/ModelManifest.swift#L37-L44)）；
   权重上 COS 走 [cos-distribution](file:///Users/hwp/Dev/DVG/VoiceStickPlus/Doc/Ref/cos-distribution.md) 配方。
   Windows 侧不支持 MLX，**清单条目须按平台过滤**（不能像现 ASR 条目那样双端同名）。
4. **二进制体积**：mlx-swift 静态链入会增大 app；P2 量得 STT CLI 可执行
   **≈41MB**（含 MLX 运行时 + MLXAudioSTT，未含 app 其余部分），作增量上界参考。
5. **冷启动**：MLX Metal shader 预热（首次推理前，量级数秒）——需与现有
   「首次 ~35s 冷启」体验权衡，建议启动后后台预热。

## 5. 备选（非 MLX，成本更低，先做）

| 方案 | 改动量 | 预期 | 风险 |
|---|---|---|---|
| sherpa-onnx `provider=coreml` | 一行（[SherpaOfflineAsrEngine.swift:155](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/SherpaOfflineAsrEngine.swift#L150-L155) 的 `"cpu"`） | GPU/ANE 加速现状 ONNX 模型 | CoreML EP 对本项目 int8 模型的算子覆盖未知，可能不支持或反而变慢 |
| FluidAudio（Swift/CoreML/ANE） | 一个 `OfflineAsrEngine` 实现 + 依赖 | 中文用 SenseVoice/Paraformer，ANE 省电、不占 GPU | 与现有 int8 精度/口径需对拍 |

## 6. 优化方案（分阶段）

- **P0 建立可比较基线（先测后改）**
  跑 [run_asr_bench.py](file:///Users/hwp/Dev/DVG/VoiceStickPlus/scripts/local_model_eval/run_asr_bench.py)（31 条语料 CER）
  + [local_asr_latency_report.py](file:///Users/hwp/Dev/DVG/VoiceStickPlus/scripts/local_asr_latency_report.py)（逐环节延迟）。
  产出「现状基线表」（本机机型、CER、尾延迟、常驻内存）。后续每阶段用同一套 harness 复测。
- **P1 sherpa-onnx coreml provider 实验**（低成本）
  把 provider 改为 `coreml`，跑 P0 同一 harness。门槛：CER 不劣、延迟/能耗改善；
  不达标即记录并回退 `cpu`。
- **P2 MLX Swift spike（决定性 go/no-go）— 已完成，结论 GO（2026-12-10）**
  用 `mlx-audio-swift` 的 STT CLI（xcodebuild + `Config/MLX.xcconfig`）跑通
  `CohereTranscribe2`（Nano 8bit，clean）与 `SenseVoice`，在本项目 31 条语料上与
  P0 同 harness 对拍（详见 §9.3）。
  **门槛达成情况**：CER **1.11% ≤ 基线 2.22%**（误差减半）、最差 10.53% ≤ 21.74%、
  稳态推理 p50 87ms（基线 42ms，同量级且随音频增长更缓）、MLX 峰值内存 0.66GB、
  跨轮零抖动、clean 模式输出与现网标点口径一致。
  **结论**：MLX（Cohere Nano clean）是有效升级路径，**进入 P3**。
- **P3 落地（仅 P2 达标才做）**
  下载向导新增 MLX 条目（`ModelManifest` + COS + 四处同源 + 平台过滤），
  设置「识别模型」下拉新增 MLX 模型项（**模型族即引擎选择**——不新增独立「识别引擎」
  字段/控件；选 MLX 项走 MLX 引擎，选其余走 sherpa-onnx），arm64 + macOS 14 双门控，
  缺失/失败回退 sherpa-onnx；Windows 不动。
  - **P3a 引擎接线（已完成，2026-12-10）**：新增 `MLXOfflineAsrEngine`（`#if arch(arm64)`，
    `mlx-audio-swift` 的 `CohereTranscribe2` clean 模式，懒加载、失败降级空文本），
    `LocalAsrClient.start` 在 arm64 选 MLX、否则回退 sherpa-onnx；`Package.swift` 增 MLX 依赖
    （锁 revision）。`swift build --arch arm64` 通过、`swift run --arch arm64 VoiceStickTests`
    PASSED 2223/2223；真机验证待做。
  - **P3b 设置项（已完成，2026-12-10）**：`LocalAsrModel` 新增 `cohereTranscribeMLX`
    （rawValue `cohere-transcribe-mlx`，安装目录 `cohere-transcribe-2.0-nano-mlx`）；
    `availableCases`（arm64 全量 / Intel 过滤 MLX）驱动设置下拉与配置解析；`fromConfig` 对
    Intel 上写入的 mlx 值安全回退默认；引擎路由由 env 门控改为按 model（**删除
    `VOICESTICK_MLX_MODEL_DIR` 本地验证入口**）；`isManifestDistributed=false`（MLX 权重暂不进
    `entries`，下载向导不提供、需手动放置）；设置下拉/状态行（跳过 sherpa dylib 检查）/
    本地化/`AsrReplayCli` 适配。`swift build --arch arm64` 通过、
    `swift run --arch arm64 VoiceStickTests` PASSED 2237/2237（新增平台门控/解析/校验断言）；
    真机验证待做。
  - **P3c 清单/COS 分发（已完成，2026-12-10）**：`ModelManifest.swift` 新增 `cohereMlxAsrEntry`
    （HF 布局五件：`config.json` / `model.safetensors` / `tokenizer.json` / `tokenizer_config.json` /
    `processor_config.json`）与 `cohereMlxURLs`（COS 正式域名 → myqcloud 直连 → HF `nativ-community` →
    GitHub model-pack 四源）；**删除 `isManifestDistributed`**（三族 ASR 全部纳入分发，MLX 权重进
    `entries`，下载向导按所选模型过滤即可得条目）。四处同源：`scripts/pack_local_models.py` 加
    `COHERE_MLX_MODEL_FILES` + `--with-cohere-mlx`、`scripts/setup-mac-local-asr.sh` 加 MLX 下载块 +
    `--with-cohere-mlx`；**平台过滤**——`desktop/windows/src/model_manifest.cc` 不含 MLX 条目（Windows
    不编译 MLX），仅加说明注释。`Doc/Ref/cos-distribution.md` 补 MLX 对象（5 行）+ 桶内布局；
    `Doc/Ref/desktop-config.md` 与 `config.example.toml` 删「MLX 权重未纳入下载向导需手动放置」，改述
    已纳入。
- **P4（可选）补真流式 partial**
  当前栈最大体验缺口。若 MLX 流式模型（Voxtral Realtime / Nemotron streaming /
  Parakeet EOU）在本项目语料上 CER 可接受，可顺手补齐真流式 partial 输出
  （复用云端已有 partial 显示路径）。

**本次不做**：不改默认栈（保住 Intel/旧系统用户）、不动 Windows、不引入 Python 运行时。

## 7. 验收口径

- CER：复用 `scripts/e2e_test/asr_bench/metrics.py` 归一化，与历史基线直接可比。
- 延迟：`VOICESTICK_LATENCY_TRACE=1` + `local_asr_latency_report.py`。
- 损伤/回归：`swift run VoiceStickTests` 全绿 + 真机「说话→本地识别→上屏」验收。
- 硬门槛：新引擎不得劣化现状；未命中门控（Intel / macOS <14）走原栈，零感知。

## 8. 风险与未决

1. ~~`mlx-audio-swift` 的 `CohereTranscribe2` 能否直接加载 **Nano** 权重~~ **已确认可以**（P2，见 §9.3）。
2. ~~Swift 侧 `clean` 模式 API 是否暴露、输出口径是否一致~~ **已确认暴露且口径一致**
   （`CohereTranscribe2Options(transcriptMode:)`；31 条语料 clean=verbatim，见 §9.3）。
3. `mlx-audio-swift` 生态成熟度/活跃度（新库，需观察 issue 与维护节奏）。
4. macOS 14+ 门槛对现网用户覆盖比例——决定 MLX 是否为「大多数用户可得」还是「极客选项」。
5. MLX(Metal) 与内嵌 llama.cpp 的 GPU 争用。
6. 许可登记：模型 Apache-2.0、`mlx-audio-swift` MIT、`mlx-swift` MIT——新增依赖须登记
   `THIRD_PARTY_LICENSES.md`。

## 9. P0/P1/P2 实测结果（2026-12-10）

本机 Apple Silicon（arm64），sherpa-onnx 2.0.1；语料 `scripts/e2e_test/corpus` 31 条 × 3 轮，
CER 复用 `scripts/e2e_test/asr_bench/metrics.py`（与云端基线同口径）。

### 9.1 P0 基线（sensevoice int8，provider=cpu）

- 精度：**CER 均值 2.22%**、最差 21.74%（`tech_02` 的「ASR/Opus/Ogg」被同音乱码化）、跨轮抖动 0；
  分区间最差为 `tech` 10.79% 与 `noise` 3.51%。与 2026-10-28 基线一致，可作为后续对拍锚点。
- 热延迟：**p50 42ms / p95 142ms**，模型加载 380ms。
- 报告：`scripts/local_model_eval/results/asr_local_20261210-090808.{json,md}`。

逐环节延迟（真机日志 `VOICESTICK_LATENCY_TRACE=1`，9 个会话 / 84 次 partial 解码）：

| 音频长度 | n | infer avg | infer max | 上屏间隔 avg |
|---|---|---|---|---|
| 0-2s | 25 | 103.6ms | 301.6 | 740.7ms |
| 2-4s | 24 | 175.4 | 213.6 | 778.9 |
| 4-6s | 16 | 265.2 | 330.6 | 869.0 |
| 6-8s | 7 | 368.5 | 399.8 | 971.7 |
| 8-10s | 6 | 446.2 | 489.6 | 1050.0 |
| ≥10s | 6 | 606.7 | 709.9 | 1211.7 |

- partial 推理 avg 237.4 / p50 202.3 / p95 538.7 ms；节流等待 avg 37.2 ms；Opus 解码 1.0 ms。
- final（松键后）推理 avg 288.5 ms；UI 侧主队列等待 ≈0，上屏总耗时 partial 1.7 ms、final_paste 3.7 ms。
- **关键发现：推理耗时随音频长度近线性增长**（0-2s → ≥10s：103.6 → 606.7 ms），
  证实 §2.1「全量滚动重解码」伪流式的固有代价——这是体验缺口的根因，也是 P2/P4 的优化目标。

### 9.2 P1 sherpa-onnx coreml provider A/B（否决）

同一 harness，31 条 × 3 轮，仅切换 `provider`：

| provider | CER 均值 | 热延迟 p50 | 热延迟 p95 | 模型加载 |
|---|---|---|---|---|
| cpu（基线） | **0.0222** | 42.8~43.0 ms | 144.3~146.4 ms | **415~497 ms** |
| coreml | 0.0250 | 53.8~55.9 ms | 168.9~174.5 ms | 2312~2538 ms |

数值为两次独立运行的范围（抖动在噪声级），原始数据见
`scripts/local_model_eval/results/asr_local_p1_coreml_ab_20261210.json`。

- **coreml 全面变差**：CER 上升、热延迟与 p95 变慢、模型加载约 5~6×；首个冷推理 64~138 ms。
- **确认真实启用（非静默回退 CPU）**：控制实验——`provider=cuda` 打印
  「Please compile with -DSHERPA_ONNX_ENABLE_GPU=ON… Fallback to cpu!」、非法串 `xyz` 打印
  「Unsupported string: xyz. Fallback to cpu」，而 `coreml` 无任何回退提示 ⇒ provider 列表内含
  `CoreMLExecutionProvider` 且被真实使用。
- **结论**：对本项目的 int8 小模型，CoreML EP 的算子拆分/图优化收益为负。**保持 `cpu`，P1 关闭。**
  低成本「苹果加速」路线走不通，收益只能来自 MLX（P2）或真流式（P4）。

### 9.3 P2 MLX Swift spike（决定性 go/no-go，结论 GO）

用 `mlx-audio-swift`（无 tag，锁 revision `ea001a1087a813abd1d73d7267fb9f807bddb319`）的
STT CLI 作外部进程驱动（不链接进仓库），本机 Apple Silicon，同一 31 条语料 × 3 轮：

| 引擎 | 成功 | CER 均值 | CER 最差 | 推理 p50/p95 | 墙钟 p50/p95 | 峰值内存 | 抖动 |
|---|---|---|---|---|---|---|---|
| **mlx-cohere-nano**（clean） | 93/93 | **0.0111** | **0.1053** | 87 / 184 ms | 286 / 380 ms | 0.658 GB | 0.0000 |
| mlx-cohere-nano（verbatim） | 93/93 | 0.0111 | 0.1053 | 86 / 170 ms | 277 / 383 ms | 0.658 GB | 0.0000 |
| mlx-sensevoice | 93/93 | 0.0233 | 0.3043 | — | 159 / 205 ms | — | 0.0000 |
| （P0 基线）SenseVoice int8 + sherpa `cpu` | 93/93 | 0.0222 | 0.2174 | 42 / 142 ms | — | — | 0.0000 |

报告：`scripts/local_model_eval/results/asr_mlx_20261210-094546.{json,md}`（clean 主结果）、
`...-20261210-100103.{json,md}`（verbatim）、`...-20261210-100027.{json,md}`（SenseVoice）。

- **精度达标**：Cohere Nano **CER 1.11%**（基线 2.22%，误差减半）、最差 10.53%（基线 21.74%）；
  分区间 `tech` 3.36%（基线 10.79%）、`noise` 3.51%、`voice` 2.94%，其余 0。
  残余错误集中在同音科技词（`tech_02`「Ogg→AUG」、`voice_01`「男声→男生」）与噪声句。
- **clean = verbatim**：本项目 31 条语料两种模式输出等价（CER/最差/类别逐项相同）；
  模型自带标点已满足现网口径，取 clean 即可。
- **推理随音频增长明显更缓**（同一语料按音频时长分桶，Cohere Nano clean 推理 ms）：

  | 音频长度 | MLX 推理 avg | 基线 infer avg（真机 partial，§9.1） |
  |---|---|---|
  | 0-2s | 72.1 | 103.6 |
  | 2-4s | 88.1 | 175.4 |
  | 4-6s | 89.1 | 265.2 |
  | 6-8s | 114.8 | 368.5 |
  | ≥10s | 180.4 | 606.7 |

  基线近线性增长（103.6→606.7，≈5.9×），MLX 明显放缓（72.1→180.4，≈2.5×）——
  对「全量滚动重解码」伪流式（§2.1）的体验缺口是直接改善。**口径提示**：MLX 列为语料
  单次整段解码，基线列为真机会话滚动 partial，二者非严格同条件，仅作增长趋势对照。
- **MLX SenseVoice 不达标**：CER 2.33% > 2.22%，且字母被拆成单字、丢标点（`tech` 13.68%）——
  CTC 非自回归模型，JSON 无 `total_time`/内存字段。**P3 选 Cohere Nano**。
- 峰值内存 0.658 GB、跨轮零抖动；STT CLI 可执行 ≈41 MB（体积增量上界，见 §4.4）。

**构建/复现要点**（P2 踩坑，P3 需固化）：

- **`swift build` 可用（P3a 实测更正本条）**：SwiftPM 自带的 Metal 构建插件即可编译 MLX Metal
  kernel 并产出 `default.metallib`，**无需 xcodebuild/xcconfig**——`swift build --arch arm64`
  冷启 392s、增量 52s 全绿，`VoiceStickApp`/`VoiceStickTests` 等全部产品均链接成功。
  `Config/MLX.xcconfig`（`MTL_FAST_MATH=NO` / `MTL_MATH_MODE=SAFE` / `MTL_MATH_FP32_FUNCTIONS=PRECISE`）
  只控制 **Metal 数值精度开关**，不影响能否构建；SwiftPM 构建未应用该 xcconfig，其精度须以对拍
  确认（P3a 回放与 P2 xcodebuild 口径一致，见 §9.4）。P2 的「不生效」结论按此更正。
- Xcode 27.2 **缺 Metal Toolchain 组件**，`xcodebuild` 报
  `cannot execute tool 'metal' due to missing Metal Toolchain` → 先
  `xcodebuild -downloadComponent MetalToolchain`（约 839 MB）。
- 模型权重走 HF：`mlx-community/SenseVoiceSmall`（936 MB）会卡在 HF Xet CDN，
  实测需 curl 直拉 `…/resolve/main/model.safetensors` 到 HF 缓存后 CLI 复用；
  Cohere Nano 8bit（`nativ-community/cohere-transcribe-2.0-nano-8bit`）无此问题。
- 中国大陆网络：构建/下载须带 `https_proxy` / `http_proxy=127.0.0.1:5782`、
  `all_proxy=socks5://…`。
- 驱动脚本（只驱动外部 CLI 进程，不入 app，供后续对拍复用）：
  `scripts/local_model_eval/run_mlx_bench.py`。

**结论：GO。** 精度达标（CER 减半）、延迟增长更缓、内存可控、clean/verbatim 口径一致，
是有效升级路径。**进入 P3**（`ModelManifest` + COS + 四处同源 + 平台过滤 + 设置项 +
arm64 / macOS 14 双门控 + 回退 sherpa-onnx），并同步把 app 最低版本抬到 **macOS 14**。

### 9.4 P3a 引擎接线：本地验证（2026-12-10）

`LocalAsrClient.start` 已接 `MLXOfflineAsrEngine`（`#if arch(arm64)` + `VOICESTICK_MLX_MODEL_DIR`
env 门控；未命中则 sherpa-onnx，Intel/未配置者零感知）。该 env 门控为 P3a 临时本地验证入口，
**P3b 已删除**（改为按 `model` 路由，见 §6 P3b 条）。

- **构建**：`swift build --arch arm64` 全绿（冷启 392s / 增量 52s）；MLX Metal kernel 由 SwiftPM
  自身 Metal 插件编成 `mlx-swift_Cmlx.bundle/…/default.metallib`（见 §9.3 更正）。
- **单测**：**2223/2223**。**注意（仅 P3a 期间）**：必须 `env -u VOICESTICK_MLX_MODEL_DIR` 跑——
  设了该变量会命中 MLX 门控、绕过 sherpa 模型目录校验，导致 3 条 sherpa 路径断言失败（fail 文案：
  「模型未就位 start 返回 false」等）。**P3b 起该 env 门控已删，此坑不复存在**（P3b 单测 2237/2237）。
- **引擎回放**（`AsrReplayCli` + `VOICESTICK_MLX_MODEL_DIR` 指向 HF 缓存
  `nativ-community/cohere-transcribe-2.0-nano-8bit`；日志 `MLX ASR model loaded: …` 证明确走 MLX。
  **P3b 起**：env 入口已删，改传模型位置参数 `cohere-transcribe-mlx` + 模型目录）：

  | 语料 | MLX 输出 | 参考文本 |
  |---|---|---|
  | command_01 | 新建一个文件夹并命名为测试 | 新建一个文件夹并命名为测试。 |
  | tech_02 | 把ASR的Opus音频流封装成AUG格式再发送。 | 把 ASR 的 Opus 音频流封装成 Ogg 格式再发送。 |
  | voice_01 | 男生音色下的识别效果也需要单独验证。 | 男声音色下的识别效果也需要单独验证。 |
  | english_01 | The quick brown fox jumps over the lazy dog. | The quick brown fox jumps over the lazy dog. |
  | noise_01 | 在嘈杂环境下雨,阴时别的准确率会明显下降。 | 在嘈杂环境下语音识别的准确率会明显下降。 |

  残余错误分布（tech_02 `Ogg→AUG`、voice_01 `男声→男生`、noise 句）与 §9.3 P2（xcodebuild 口径）
  一致 ⇒ **SwiftPM 构建下精度未观察到劣化**（真机复测为准）。

- **未做（后续）**：依赖许可登记（`mlx-audio-swift` MIT / `mlx-swift` MIT）、真机「说话→本地识别→上屏」
  验收、冷启动 Metal 预热与内嵌 llama.cpp 的 GPU 争用实测。（`ModelManifest`/COS 分发与四处同源
  （平台过滤）已由 P3c 完成，见 §6；设置项已由 P3b 完成。）

## 10. 参考资料

- [CohereLabs/cohere-transcribe-2.0-nano](https://huggingface.co/CohereLabs/cohere-transcribe-2.0-nano)
- [mlx-audio（Python）](https://github.com/Blaizzy/mlx-audio)
- [mlx-audio-swift（Swift, MIT, macOS 14+）](https://github.com/Blaizzy/mlx-audio-swift)
- [soniqo/speech-swift](https://github.com/soniqo/speech-swift) · [Cohere Transcribe 指南](https://soniqo.audio/guides/cohere-transcribe)
- [ontypehq/mlx-swift-asr](https://github.com/ontypehq/mlx-swift-asr)
- [FluidAudio（CoreML/ANE）](https://github.com/FluidInference/FluidAudio)
