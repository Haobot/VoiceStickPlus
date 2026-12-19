# Hy-ASR 评估结果（2026-12-15）

腾讯实时 ASR 三档引擎的横向评估：现网默认 `16k_zh`（通用引擎）、`16k_zh_en`（大模型 1.0）、
`Hy-ASR`（大模型 2.0，即 Hy ASR 3.0 的流式接口）。要回答两个问题：现网用的是不是最新模型；
换 Hy-ASR 值不值、代价是什么。

本目录所有延迟与 CER 数字都能用 `summarize_logs.py` 从同目录日志重算（命令见 §8）；
门控数字来自 `gate_calibration.json`。语料音频与真机录音都不在仓库里，复测前先按
[../README.md](../README.md) 准备。

## 结论

1. **现网默认不是最新模型。** `16k_zh` 是通用引擎；腾讯当前最新的实时引擎是 `Hy-ASR`。
2. **识别率差距明显。** 51 条合成语料上，`16k_zh` 字错率 3.44%，`Hy-ASR` 0.73%；
   不带热词时 `16k_zh` 认不对的技术词（WebSocket、ASR、Opus、ESP32、BLE、覃海洋、疯四……）
   `Hy-ASR` 基本全对。`16k_zh_en` 只在 21 条通用语料上测过（0.87%），不及 Hy-ASR。
3. **代价是延迟和流量。** 松手到出字的尾延迟中位数从约 0.13 s 涨到约 0.34 s，16 s 以上的长句
   到 0.55–0.60 s；只收 16k 裸 PCM，上行流量是 Opus 直传的 8 倍；没有免费额度；
   单会话音频上限 5 分钟。另外英文或技术词开头的句子，首个中间结果要等约 1.75 s（中文开头约 0.52 s）。
4. **Hy-ASR 在数字静音上必幻听**（5 轮全出「那我呢？」一类的短句），真机最静的 12 条录音里
   11 条无人声、Hy-ASR 有 7/22 轮出单字语气词，现网引擎 0/11。桌面端把最终文本直接注入，
   所以切 Hy-ASR 必须配一道客户端能量门控（§4）。
5. **决定（已与项目所有者确认）：默认值不变。** Hy-ASR 做成可选引擎（配置
   `tencent_engine_model_type = "Hy-ASR"`），上行自动改 PCM，带能量门控、5 分钟会话滚动、
   握手失败回退 `16k_zh`；所有者自测 1–2 周后再决定是否改默认。

## 1. 测了什么

- **语料**：`scripts/e2e_test/corpus/` 的 edge-tts 合成语料，共 51 条、251.8 s——通用 21 条
  （`general21.txt`，97.7 s）、其它 10 条（`other10.txt`，68.3 s）、热词专项 20 条
  （`hw20.txt`，85.8 s）。不是真人录音，绝对字错率偏乐观，只适合做引擎间对比。
- **上行**：`16k_zh` / `16k_zh_en` 走 Opus 直传（`voice_format=10`，与桌面端现网一致）；
  `Hy-ASR` 走 16k 单声道 PCM（`voice_format=1`）。把 Opus 发给 `Hy-ASR` 不报错、但 3 条全空
  （`B_Hy-ASR_opus.txt`），所以引擎与上行格式必须成对切换，不能只改配置。
- **节奏**：按实时速率回放（Opus 每 40 ms 一包，PCM 每 100 ms 一片）。尾延迟 = 最后一包发出
  → 收到 `final=1`，对应「松手到出字」；首字延迟 = 第一包发出 → 收到首个中间结果。
- **每条只跑一轮**（A–D、G、H 组），没有方差估计。
- **字错率**：`asr_bench.metrics.cer`。比较前去掉标点、空白与大小写，并把中文数字短语转成
  阿拉伯数字（「百分之三十」≈「30%」）；但单个「十」和小数点的写法不归一（「十点」vs「10点」、
  「五点五」vs「5.5」），这些会计成错字，不是认错。

## 2. 识别准确率与延迟

`summarize_logs.py` 的输出，原样粘贴。「长句」指时长 ≥10 s 的语料。

| 日志 | 引擎 | 上行 | 热词 | 条数 | CER 均值 | 尾延迟 p50 | p95 | max | 首字 p50 | max | 长句尾延迟 max |
|---|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| A_16k_zh_ogg.txt | 16k_zh | ogg | 无 | 21 | 1.74% | 132 ms | 185 ms | 200 ms | 752 ms | 824 ms | 166 ms (n=1) |
| D_16k_zh_en_ogg.txt | 16k_zh_en | ogg | 无 | 21 | 0.87% | 146 ms | 186 ms | 199 ms | 771 ms | 846 ms | 135 ms (n=1) |
| B_Hy-ASR_opus.txt | Hy-ASR | ogg | 无 | 0（失败 3） | - | - | - | - | - | - | - |
| C_Hy-ASR_pcm.txt | Hy-ASR | pcm | 无 | 21 | 0.00% | 325 ms | 412 ms | 551 ms | 523 ms | 1766 ms | 551 ms (n=1) |
| H1_16kzh_other10.txt | 16k_zh | ogg | 无 | 10 | 0.91% | 105 ms | 139 ms | 139 ms | 737 ms | 826 ms | 139 ms (n=2) |
| H2_Hy_other10.txt | Hy-ASR | pcm | 无 | 10 | 0.00% | 342 ms | 600 ms | 600 ms | 519 ms | 524 ms | 600 ms (n=2) |
| G3_16kzh_hw_base.txt | 16k_zh | ogg | 无 | 20 | 6.49% | 136 ms | 161 ms | 186 ms | 755 ms | 818 ms | - |
| G4_16kzh_hw_direct.txt | 16k_zh | ogg | hotword_list | 20 | 4.71% | 125 ms | 169 ms | 188 ms | 735 ms | 783 ms | - |
| G1_Hy_hw_base.txt | Hy-ASR | pcm | 无 | 20 | 1.86% | 371 ms | 450 ms | 461 ms | 521 ms | 1869 ms | - |
| G2_Hy_hw_direct.txt | Hy-ASR | pcm | hotword_list | 20 | 0.59% | 359 ms | 516 ms | 528 ms | 522 ms | 1775 ms | - |
| 通用31（A+H1） | 16k_zh | ogg | 无 | 31 | 1.48% | 122 ms | 175 ms | 200 ms | 752 ms | 826 ms | 166 ms (n=3) |
| 通用31（C+H2） | Hy-ASR | pcm | 无 | 31 | 0.00% | 328 ms | 551 ms | 600 ms | 520 ms | 1766 ms | 600 ms (n=3) |
| 全部51 无热词（A+H1+G3） | 16k_zh | ogg | 无 | 51 | 3.44% | 129 ms | 185 ms | 200 ms | 755 ms | 826 ms | 166 ms (n=3) |
| 全部51 无热词（C+H2+G1） | Hy-ASR | pcm | 无 | 51 | 0.73% | 340 ms | 551 ms | 600 ms | 520 ms | 1869 ms | 600 ms (n=3) |
| 全部51 带热词（A+H1+G4） | 16k_zh | ogg | 仅热词条目带 | 51 | 2.74% | 123 ms | 185 ms | 200 ms | 743 ms | 826 ms | 166 ms (n=3) |
| 全部51 带热词（C+H2+G2） | Hy-ASR | pcm | 仅热词条目带 | 51 | 0.23% | 341 ms | 551 ms | 600 ms | 521 ms | 1775 ms | 600 ms (n=3) |

读数要点：

- **`16k_zh` 错在哪**（A + H1 + G3 共 51 条里 19 条有错）：技术词与专名——`WebSocket`→「web soet」、
  `ASR`→「AR」、`Ogg`→「OG」、`ESP32`→「ESP3，2」、`BLE`→「Le」、`BLE OTA`→「bota」、
  `CLAUDE.md`→「cloud.MD」、`ESP-IDF`→「ES、PDF」；同音字——`固件`→「顾剑」、`语音`→「雨音」、
  `男声`→「男生」、`覃海洋`→「秦海洋」、`疯四`→「封四/封祀」、`逐玉`→「竹玉」、`蜜制`→「秘制」；
  另有 1 条是数字写法（「十点」→「10点」）。
- **`Hy-ASR` 还错什么**（C + H2 + G1 共 51 条里 5 条，全在热词语料）：`BLE OTA`→「BOTA」、
  `覃海洋`→「秦海洋」、`逐玉`→「竹玉」（这三个加 `hotword_list` 后全对）；`蜜制`→「秘制」
  （同音，两引擎都错）；`五点五版本`→「5.5 版本」（数字写法）。
- **尾延迟随时长增长**：`Hy-ASR` 2 s 短句约 0.28–0.30 s，5 s 约 0.40–0.46 s，16–19 s 长句
  0.55–0.60 s；`16k_zh` 恒定 0.09–0.20 s。
- **首字延迟**：中文开头的句子两引擎都在 0.52 s 左右；`Hy-ASR` 遇到英文或技术词开头
  （`ESP32 …`、`Opus …`、`WebSocket …`、`VoiceStick …`、`Windows …`、两条纯英文句）要等约 1.75 s
  才出第一个中间结果，语料里这样的 8 条无一例外，其余 43 条都在 0.41–0.62 s（1 条 0.94 s）。
  只影响字幕的起步，不影响最终结果。
- `16k_zh_en` 的错误同样集中在技术词（`Opus`→「awg」、`BLE`→「blip」）。

## 3. 热词

两种通道：`hotword_list`（每次请求随 URL 下发「词|权重」，不用建表）与 `hotword_id`
（控制台热词表）。本轮只测了前者，每条热词权重 10。

| 引擎 | 热词语料 20 条，无热词 | 加 `hotword_list` |
|---|---:|---:|
| `16k_zh` | 6.49% | 4.71% |
| `Hy-ASR` | 1.86% | 0.59% |

- `16k_zh` 加热词救回 4 条（`ESP32`、`VoiceStick`，「覃海洋」「疯四」各一句）；`Ogg`、`BLE OTA`、
  `CLAUDE.md`、`ESP-IDF`、「覃海洋」和「疯四」的另外一句、`逐玉` 照旧错。`Hy-ASR` 不加热词就已经对了
  大半，加热词后只剩同音字和数字写法。
- `hotword_id` 表通道本轮没测：评估时发现桌面端的热词表自动同步自上线起就没生效
  （`X-TC-Action` 被转小写，API 回 `InvalidAction`，修复见 commit `7fe81375`），账号下没有表可引。
  修好并让桌面端自动建表后，用 `probe_hotword_table.py --vocab-name VoiceStick-Hotwords` 补测。

## 4. 幻听与能量门控

### 4.1 合成边界样本（`edge.txt`，每个样本 16k_zh ×3 轮、Hy-ASR ×3 轮）

| 样本 | 20ms 帧峰值 RMS | 16k_zh | Hy-ASR |
|---|---:|---|---|
| 数字静音 1 s | −100 dBFS | 空 ×3 | **「那我呢？」×3** |
| 白噪声 1 s | −64 dBFS | 空 ×3 | 空 ×3 |
| 白噪声 3 s | −38 dBFS | 空 ×3 | 空 ×3 |
| 棕噪声 3 s | −33 dBFS | 空 ×3 | 空 ×3 |
| 440 Hz 纯音 2 s | −21 dBFS | 空 ×3 | 空 ×3 |
| 「对。」0.43 s | −15 dBFS | 对 ×3 | 对 ×3（尾延迟 0.24–0.25 s） |
| 「好的。」0.59 s | −15 dBFS | 对 ×3 | 对 ×3 |
| 「对。」+ 首尾各 1 s 静音 | −15 dBFS | 对 ×3 | 对 ×3 |
| 语料 short_01 + 首尾各 1 s 静音 | −14 dBFS | 对 ×3 | 对 ×3 |

- `Hy-ASR` 的幻听只在**数字静音**上稳定出现（另一次运行 2 轮也全中，合计 5/5：4 次「那我呢？」、
  1 次「嗯。」）；加了哪怕 −64 dBFS 的白噪声就不出字。
- 首轮临时脚本曾在纯音上见到 `16k_zh` 出过一次「嗯。嗯。」，之后用同一样本和新样本共 9 轮都没复现，
  按「偶发、未复现」记。
- 极短句（0.43 s）和首尾带静音的句子两引擎都正常，且都能过门控（「对。」有声帧 240 ms ≥ 120 ms）。

### 4.2 真机无人声录音（`quiet.txt`）

取本机 DebugAudio 里 20ms 帧峰值 RMS 最低的 12 条真实按键录音（用户没说话或只碰到了按键），
16k_zh ×1 轮、Hy-ASR ×2 轮回放：

- 12 条全部被门控判「没人说话」（帧峰值 −68.4 ~ −51.1 dBFS，超门限帧 0 ms）。
- 其中 11 条确实无人声：`Hy-ASR` 22 轮里 7 轮出字，全是单字语气词（首轮带原文的运行里都是「嗯。」）；
  `16k_zh` 11 轮全空。
- 另 1 条（5.27 s，帧峰值 −52.7 dBFS）其实带着很轻的真人声，两个引擎都出了完整句子
  （字数 9 / 29 / 29）——说明门控也会拦掉这种「离麦克风很远」的轻声人声，这是有意的取舍：
  宁可不出字，也不把幻听打进文档。

### 4.3 门控标定（`gate_calibration.json`）

对本机 668 条真实按键录音（3125 s）按 20 ms 帧算 RMS：

| 帧峰值 RMS 所在区间 | < −50 | −50 ~ −45 | −45 ~ −40 | −40 ~ −35 | −35 ~ −30 | −30 ~ −25 | −25 ~ −20 | ≥ −20 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 录音数 | 13 | 3 | 1 | 22 | 31 | 23 | 36 | 539 |

静音的一簇 13 条全在 −50 dBFS 以下（最低的 12 条 ≤ −51），正常说话的录音几乎都 ≥ −40 dBFS
（八成以上 ≥ −20）。门限定在 **−50 dBFS、累计有声 ≥120 ms**：贴着静音簇上沿，离说话簇还有约 10 dB 余量。

敏感性——各门限 / 最短有声时长下会被判「没人说话」的录音数（共 668 条）：

| 门限 dBFS \ 最短有声 | 40 ms | 80 ms | 120 ms | 240 ms | 480 ms |
|---|---:|---:|---:|---:|---:|
| −60 | 7 | 7 | 7 | 7 | 19 |
| −55 | 8 | 9 | 9 | 10 | 32 |
| **−50** | 13 | 14 | **16** | 18 | 49 |
| −45 | 16 | 17 | 18 | 27 | 60 |
| −40 | 21 | 29 | 35 | 43 | 96 |
| −35 | 45 | 55 | 62 | 78 | 134 |

带侧车 json 的 17 条录音（现网引擎当时都出了字）在标准门控下 17 条放行、0 条被拦。
这批录音里 −50 ~ −40 dBFS 之间只有 4 条，没有标签，分不清是轻声还是噪声；门限再往上抬
（−45 以上）就会开始吃这一段，所以没有抬。

这不是 VAD：持续高于门限的环境噪声（风扇、空调量级）会被放行——好在 §4.1 显示这类输入
`Hy-ASR` 并不幻听。门控只对 Hy-ASR 启用，现网引擎行为不变。

## 5. 真机有声录音（`real_device_summary.json`）

14 条真实按键语音（52.1 s，没有标准答案，只比延迟和变体间是否一致）：

| 变体 | 成功 | 尾延迟 p50 | 尾延迟 max | 首个中间结果 p50 |
|---|---:|---:|---:|---:|
| 现网 16k_zh 无热词 | 14/14 | 116 ms | 142 ms | 779 ms |
| 16k_zh + 热词 | 14/14 | 112 ms | 210 ms | 762 ms |
| Hy-ASR 无热词 | 14/14 | 301 ms | 471 ms | 925 ms |
| Hy-ASR + 热词 | 14/14 | 339 ms | 421 ms | 900 ms |

归一化后文本相同的条数：现网 vs 16k_zh+热词 13/14；现网 vs Hy-ASR 无热词 7/14；
Hy-ASR 无热词 vs 有热词 11/14。延迟量级与合成语料一致（尾延迟多约 0.2 s）。

## 6. 引擎名与 needvad（`legacy_vad.txt`）

- 引擎名：`Hy-ASR-3.0-preview`（旧预览名）服务端仍接受（字错率 0、尾延迟 296 ms）；
  小写 `hy-asr` 被拒——握手后服务端直接断开（`Broken pipe`）；规范名 `Hy-ASR` 正常。
  客户端因此把大小写变体和旧预览名都归一成 `Hy-ASR` 再发。
- `needvad=0` 与 `1` 在 `Hy-ASR` 上两次运行都没有稳定差异：4 条语料的尾延迟互有高低
  （本次 455/312/363/420 ms 对 300/369/375/444 ms），首个中间结果两次都在 0.42–0.61 s。
  客户端沿用现网的 `needvad=1`。

## 7. 局限与未测项

- 语料是 TTS 合成，字错率只说明引擎间相对差距；真机录音样本小（一个用户的 14 条有声录音），
  且没有标准答案。
- 每条语料只跑一轮（边界样本除外），延迟与字错率都没有方差；不同时间复测数字会有出入。
- `16k_zh_en` 只测了 21 条通用语料；`hotword_id` 表通道、热词权重、热词条数上限都没测。
- Hy-ASR 的 5 分钟会话上限、并发与限流没在服务端探过；客户端按 270 s 滚动。
- 门控标定只来自一台设备的录音；换麦克风/增益链路后 −50 dBFS 这个绝对门限要重新标定
  （`scan_debug_energy.py`）。帧峰值落在 −50 ~ −40 dBFS 的录音只有 4 条、无标签。
- 刊例价与额度是评估当天查到的（Hy-ASR 约 1.0 元/小时、无免费额度），以腾讯云官网为准。

## 8. 文件清单与生成命令

在 `scripts/e2e_test/hy_asr_eval/` 下执行，`R=results/2026-12-15`。A–D、G、H 组日志来自评估当天
上午的首轮运行（当时是临时脚本，逻辑已收进 `probe_engine.py`，输出格式一致）。

| 文件 | 生成命令 |
|---|---|
| `general21.txt` / `other10.txt` / `hw20.txt` | 语料 id 清单（每行一个），供 `--clips-file` |
| `A_16k_zh_ogg.txt` | `python3 probe_engine.py --engine 16k_zh --clips-file $R/general21.txt --out $R/A_16k_zh_ogg.txt` |
| `B_Hy-ASR_opus.txt` | `python3 probe_engine.py --engine Hy-ASR --format ogg --clips short_01,tech_03,mix_01 --out $R/B_Hy-ASR_opus.txt` |
| `C_Hy-ASR_pcm.txt` | `python3 probe_engine.py --engine Hy-ASR --clips-file $R/general21.txt --out $R/C_Hy-ASR_pcm.txt` |
| `D_16k_zh_en_ogg.txt` | `python3 probe_engine.py --engine 16k_zh_en --clips-file $R/general21.txt --out $R/D_16k_zh_en_ogg.txt` |
| `G3_16kzh_hw_base.txt` | `python3 probe_engine.py --engine 16k_zh --clips-file $R/hw20.txt --out $R/G3_16kzh_hw_base.txt` |
| `G4_16kzh_hw_direct.txt` | 同上加 `--hw-mode direct_small` |
| `G1_Hy_hw_base.txt` | `python3 probe_engine.py --engine Hy-ASR --clips-file $R/hw20.txt --out $R/G1_Hy_hw_base.txt` |
| `G2_Hy_hw_direct.txt` | 同上加 `--hw-mode direct_small` |
| `H1_16kzh_other10.txt` | `python3 probe_engine.py --engine 16k_zh --clips-file $R/other10.txt --out $R/H1_16kzh_other10.txt` |
| `H2_Hy_other10.txt` | `python3 probe_engine.py --engine Hy-ASR --clips-file $R/other10.txt --out $R/H2_Hy_other10.txt` |
| `legacy_vad.txt` | `python3 probe_engine_opts.py --out $R/legacy_vad.txt` |
| `edge.txt` | `python3 probe_edge.py --legacy-rounds 3 --hy-rounds 3 --out $R/edge.txt` |
| `gate_calibration.json` | `python3 scan_debug_energy.py --out $R/gate_calibration.json` |
| `quiet.txt` | `python3 scan_debug_energy.py --quietest 12 --names-out /tmp/quiet_ids.txt` → `python3 probe_quiet.py --ids-file /tmp/quiet_ids.txt --hy-rounds 2 --out $R/quiet.txt` |
| `real_device_summary.json` | `python3 replay_debug.py --ids-file /tmp/debug_ids.txt` → `python3 analyze_debug.py --aggregate-json $R/real_device_summary.json` |
| §2 的表 | 见下 |

`/tmp/quiet_ids.txt`、`/tmp/debug_ids.txt` 是真机录音名单，只放本机。§2 的表：

```sh
python3 summarize_logs.py $R/A_16k_zh_ogg.txt $R/D_16k_zh_en_ogg.txt $R/B_Hy-ASR_opus.txt \
  $R/C_Hy-ASR_pcm.txt $R/H1_16kzh_other10.txt $R/H2_Hy_other10.txt $R/G3_16kzh_hw_base.txt \
  $R/G4_16kzh_hw_direct.txt $R/G1_Hy_hw_base.txt $R/G2_Hy_hw_direct.txt \
  --long-clip-seconds 10 \
  --merge "通用31（A+H1）" $R/A_16k_zh_ogg.txt $R/H1_16kzh_other10.txt \
  --merge "通用31（C+H2）" $R/C_Hy-ASR_pcm.txt $R/H2_Hy_other10.txt \
  --merge "全部51 无热词（A+H1+G3）" $R/A_16k_zh_ogg.txt $R/H1_16kzh_other10.txt $R/G3_16kzh_hw_base.txt \
  --merge "全部51 无热词（C+H2+G1）" $R/C_Hy-ASR_pcm.txt $R/H2_Hy_other10.txt $R/G1_Hy_hw_base.txt \
  --merge "全部51 带热词（A+H1+G4）" $R/A_16k_zh_ogg.txt $R/H1_16kzh_other10.txt $R/G4_16kzh_hw_direct.txt \
  --merge "全部51 带热词（C+H2+G2）" $R/C_Hy-ASR_pcm.txt $R/H2_Hy_other10.txt $R/G2_Hy_hw_direct.txt
```
