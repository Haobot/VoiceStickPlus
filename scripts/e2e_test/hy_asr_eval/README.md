# Hy-ASR 评测套件

腾讯实时 ASR 新引擎 `Hy-ASR`（控制台标「大模型 2.0」，即 Hy ASR 3.0 的流式接口）的评估工具，
2026-12-15 首次使用。当时要回答的是「现网 `16k_zh` 是不是最新模型、换 Hy-ASR 值不值」；
结论、原始日志与生成命令见 [results/2026-12-15/SUMMARY.md](results/2026-12-15/SUMMARY.md)。
后续复测（换引擎版本、调门控阈值、热词表通道）沿用这套脚本，结果按日期另开目录。

2026-12-17 后记：用户真机自测确认 Hy-ASR 识别优于 `16k_zh`，已改为默认引擎（`16k_zh` 保留为可选项与
回退引擎；旧配置经 `config_version` 自动迁移，见 `Doc/Ref/tencent-asr.md`）。本套件的对照口径不变：
`16k_zh` 仍是「通用引擎」基线。

## 脚本

| 脚本 | 做什么 | 消耗额度 | 输出能否入库 |
|---|---|---|---|
| `probe_engine.py` | 把 TTS 语料回放到指定引擎，逐条 CER / 首字延迟 / 尾延迟 | 是 | 能（语料是合成的） |
| `probe_engine_opts.py` | 引擎名别名（旧预览名、小写）与 `needvad` 的服务端行为 | 是 | 能 |
| `probe_hotword_table.py` | 控制台热词表通道（`hotword_id`）对 CER 的影响，只读引用已有表 | 是 | 能 |
| `probe_edge.py` | 合成边界样本（静音 / 噪声 / 纯音 / 极短句 / 首尾静音）看各引擎会不会幻听 | 是 | 能 |
| `probe_quiet.py` | 真机「没人说话」录音的双引擎回放，附能量门控判定 | 是 | **默认输出能**；`--show-text` 不能 |
| `scan_debug_energy.py` | 真机录音的逐帧能量分布、门控敏感性表 | 否 | `--out` 能；`--names-out` 不能 |
| `replay_debug.py` | 真机有声录音四变体对拍（现网 / 16k_zh+热词 / Hy-ASR 无热词 / Hy-ASR+热词） | 是 | **不能**（转写只落临时目录） |
| `analyze_debug.py` | 分析 `replay_debug.py` 的结果 | 否 | 仅 `--aggregate-json` 导出的能 |
| `summarize_logs.py` | 把探测日志汇成 Markdown 表（`results/*/SUMMARY.md` 的数字来源） | 否 | 能 |
| `vocab_inspect.py` | 只读列出账号下的热词表，核对桌面端自动同步是否生效 | 否 | 能（VocabId 不是凭据） |
| `common.py` | 公共件：凭据、路径、语料清单、ogg↔pcm、能量统计 | — | — |

## 环境

- Python ≥ 3.9 + `numpy`（能量扫描、样本电平）；`ffmpeg` 在 PATH 里，或用 `--ffmpeg` 指定。
  命令里的 `python3` 在 Windows 上是 `python`。
- 语料（音频产物不入库，只有清单在仓库里；在仓库根目录执行）：
  `python3 scripts/e2e_test/gen_corpus.py` 与
  `python3 scripts/e2e_test/gen_corpus.py --manifest scripts/e2e_test/corpus/hotword_corpus.json`。
- 边界样本里的两条极短句（「对。」「好的。」）用 macOS `say` 合成，非 macOS 自动跳过，
  其余样本由 ffmpeg 合成，跨平台。
- 凭据只从桌面端 `config.toml` 读（macOS `~/Library/Application Support/VoiceStick/config.toml`，
  Windows `%APPDATA%\VoiceStick\config.toml`）的 `tencent_secret_id` / `tencent_secret_key` /
  `tencent_appid`。缺字段直接退出——不做任何 mock。脚本从不打印凭据，可能回显服务端报错的
  输出都过一遍 `Creds.scrub()`。

## 入库规则

- 真机录音（DebugAudio）是用户的真实语音：**转写、文件名、设备号一律不入库**，只提交聚合量
  （条数、时长、电平、CER、延迟、字数）。涉及真机录音的三个脚本都按这个规矩设计：
  - `probe_quiet.py` 默认输出编号 + 时长 + 电平 + 文本字数；`--show-text` 才打原文，且拒绝写进仓库树。
  - `scan_debug_energy.py` 的 `--out` 只有分布和计数；`--names-out` 的名单放本机临时目录。
  - `replay_debug.py` 的完整转写默认落系统临时目录并拒绝写进仓库树；要提交的是
    `analyze_debug.py --aggregate-json` 的导出。
- `bench_results/` 是常规 ASR 回归的产物目录，整体不入库；本目录的 `results/<日期>/` 是
  一次评估的原始证据，体量小（纯文本），按日期整目录入库，数字必须能被
  `summarize_logs.py` 从同目录日志重算出来。
- Hy-ASR 没有免费额度（约 1.0 元/小时）；按 SUMMARY.md §8 的命令全量复测一遍，合计约 20 分钟音频。
