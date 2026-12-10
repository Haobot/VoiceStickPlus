# macOS 本地识别引擎 MLX 化评估与优化方案

- 日期：2026-12-10
- 状态：方案（评估完成，**未实现**；P0 起每阶段可独立验收、可回退）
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
- **待实测确认**：`CohereTranscribe2` 模型类是否可直接加载 **Nano**（450M）权重
  （其 README 引用的是 2.0 的 8bit 仓）；Swift 侧是否暴露 `clean` 模式开关。
  这两点必须 P2 spike 首日验证。

## 4. 可行性与成本（约束清单）

1. **架构/系统双门控**：MLX 仅 arm64；`mlx-audio-swift` 需 macOS 14+，本 app 为
   macOS 12。→ MLX 只能作为「按 `#available` + `arm64` 门控的可选引擎」，
   不满足时回退 sherpa-onnx。需评估现网 macOS 12/13 与 Intel 用户占比。
2. **GPU 争用**：MLX 走 Metal GPU；本 app 本地精修/对齐用内嵌 llama.cpp（同样吃
   Metal）。二者并发需实测；若冲突明显，CoreML/ANE 路线（FluidAudio）可避开。
3. **分发成本**：新增一套 MLX safetensors 权重 + SHA 条目。清单**四处同源**
   （Swift `ModelManifest` / `desktop/windows/src/model_manifest.cc` /
   `scripts/pack_local_models.py` / `scripts/setup-mac-local-asr.sh`，见
   [ModelManifest.swift 注释](file:///Users/hwp/Dev/DVG/VoiceStickPlus/desktop/macos/Sources/VoiceStickCore/ModelManifest.swift#L37-L44)）；
   权重上 COS 走 [cos-distribution](file:///Users/hwp/Dev/DVG/VoiceStickPlus/Doc/Ref/cos-distribution.md) 配方。
   Windows 侧不支持 MLX，**清单条目须按平台过滤**（不能像现 ASR 条目那样双端同名）。
4. **二进制体积**：mlx-swift 静态链入会增大 app；需在 P2 量一次增量。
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
- **P2 MLX Swift spike（决定性 go/no-go）**
  以 `OfflineAsrEngine` 协议实现一个 MLX 引擎（`mlx-audio-swift` 的
  `CohereTranscribe2` + `SenseVoice`），先用独立 CLI 或 app 内隐藏开关跑通；
  首日先验证 §3.2 两个待确认项。对拍口径 = P0 基线。
  **门槛**：CER ≤ 基线、稳态延迟 ≤ 基线、常驻内存可接受、clean 模式输出与现网一致。
- **P3 落地（仅 P2 达标才做）**
  下载向导新增 MLX 条目（`ModelManifest` + COS + 四处同源 + 平台过滤），
  设置新增「识别引擎」选择项，arm64 + macOS 14 双门控，缺失/失败回退 sherpa-onnx；
  Windows 不动。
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

1. `mlx-audio-swift` 的 `CohereTranscribe2` 能否直接加载 **Nano** 权重（**P2 首要验证**）。
2. Swift 侧 `clean` 模式 API 是否暴露、与现网 sherpa `use_itn/use_punct` 输出是否一致。
3. `mlx-audio-swift` 生态成熟度/活跃度（新库，需观察 issue 与维护节奏）。
4. macOS 14+ 门槛对现网用户覆盖比例——决定 MLX 是否为「大多数用户可得」还是「极客选项」。
5. MLX(Metal) 与内嵌 llama.cpp 的 GPU 争用。
6. 许可登记：模型 Apache-2.0、`mlx-audio-swift` MIT、`mlx-swift` MIT——新增依赖须登记
   `THIRD_PARTY_LICENSES.md`。

## 9. 参考资料

- [CohereLabs/cohere-transcribe-2.0-nano](https://huggingface.co/CohereLabs/cohere-transcribe-2.0-nano)
- [mlx-audio（Python）](https://github.com/Blaizzy/mlx-audio)
- [mlx-audio-swift（Swift, MIT, macOS 14+）](https://github.com/Blaizzy/mlx-audio-swift)
- [soniqo/speech-swift](https://github.com/soniqo/speech-swift) · [Cohere Transcribe 指南](https://soniqo.audio/guides/cohere-transcribe)
- [ontypehq/mlx-swift-asr](https://github.com/ontypehq/mlx-swift-asr)
- [FluidAudio（CoreML/ANE）](https://github.com/FluidInference/FluidAudio)
