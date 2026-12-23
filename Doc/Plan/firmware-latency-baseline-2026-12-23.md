# 固件性能基线（2026-12-23）

> 状态：**已建立基线（引用既有真机值）；2026-12-23 补 N=5 的 -O2/-Og 初测；P50/P95 大样本仍待补**。
> 用途：后续优化/重构的对照基准。**下表多为已有真机文档值，不是本轮重测**；标注「待补」的才是缺口。
> 相关：`Doc/Plan/firmware-optimization-2026-12-23.md`。

## 1. 已实测基线（引用既有真机证据）

| 指标 | 基线 | 来源 |
|---|---|---|
| 松键→浮窗 | **18–62 ms** | `Doc/Expe/voice-input-latency-root-cause-chain-2026-10-12.md:57` |
| 松键→粘贴 | **0.44–0.48 s**（含 0.4 s 确认倒计时） | 同上:59 |
| 音频送达速率 | **26 fps 实时**（span≈说话时长） | 同上:56 |
| boot 内部堆 | **94.5 KB**（NimBLE host 堆搬 PSRAM 后；原 46.6 KB） | `Doc/Plan/wifi-provisioning-cos-ota.md:183` |
| OTA 吞吐 | 19–30 kB/s（42–66 s 波动）；最终实测 55.8 s / 22 kB/s @ 1,304,016 B | 同上:176/212 |
| boot→广播 | **996 ms**（-O2，N=5 P50，992–1004；-Og 1029） | 本轮 §2.9 / `firmware-optimization-2026-12-23.md` |
| audio 首帧 enqueued | **67.4 ms**（-O2，N=5 P50，62.9–68.5；-Og 67.9） | 同上 |
| audio init（-O2，N=5 P50） | i2s 1164µs / codec 28444µs / opus 854µs | 同上 |
| app bin | 1,890,247 B（app 分区 3 MB，约 40% 余量） | `idf.py size` / `firmware/size-budget.json` |
| flash_code / flash_rodata | 1,316,720 / 412,304 B | 同上 |
| used_diram | 177,455 B（51.92%） | 同上 |
| host 单测 | 9 个目标全过，`app_logic` 为 2026-12-23 新增 | `firmware/components/gateway/test/run_tests.py` |

**N=10 复测（2026-12-23 app_ota 构建，-O2；`scripts/e2e_test/firmware_latency_bench.py --boot-samples 10 --sessions 10`）**

| 指标 | mean | p50 | p95 | min–max |
|---|---:|---:|---:|---:|
| boot→广播 (ms) | 998 | 998 | 1006 | 992–1006 |
| init_i2s (µs) | 1134.2 | 1132 | 1153 | 1131–1153 |
| init_codec (µs) | 29106.9 | 28908 | 29702 | 28797–29702 |
| init_opus (µs) | 926.3 | 843 | 1760 | 755–1760 |
| first frame enqueued (µs) | 67438 | 68447 | 69265 | 63038–69265 |
| host remote_down→first audio_tx (ms) | 117.6 | 94.5 | 309.2 | 85.8–309.2（首条冷 309.2；其余 85.8–117.8） |

采集方法：脚本通过 pyserial 开串口复位读设备 `advertising as VS-…` 毫秒戳 10 次；再用 bleak 订阅 state_tx/audio_tx，
做 10 次 `remote_button_down` 1s→up 的 remote 录音，从串口解析 `latency:` 行（脚本 `--self-test` 覆盖解析/百分位）。
N=10 只够初版 P50/P95，仍不是长期分布；采集前需退出 VoiceStick.app（避免它占用 state_tx 订阅）。
host 端 `remote_button_down` → 首个 audio_tx 通知的 10 条样本：首条冷 309.2ms，其余 85.8–117.8ms；
所以不能只看 p95=309.2 当稳态（应看暖机后或标注首条）。

**N=20 复测（当前 app_power 拆分完成后的 1982 行 main.c 构建，-O2；`--boot-samples 5 --sessions 20`）**

| 指标 | mean | p50 | p95 | min–max |
|---|---:|---:|---:|---:|
| boot→广播 (ms，n=5) | 1000.6 | 1002 | 1005 | 995–1005 |
| init_i2s (µs) | 1247.2 | 1186 | 1334 | 1158–2188 |
| init_codec (µs) | 28548.5 | 28424 | 29442 | 28305–29772 |
| init_opus (µs) | 773.9 | 763 | 815 | 746–832 |
| first frame enqueued (µs) | 66986.5 | 67967 | 68650 | 62960–68795 |
| host remote_down→first audio_tx (ms) | 102.6 | 103.6 | 117.2 | 82.9–139.8 |

N=20 的 host 分布较 N=10 更稳（首条 115.1ms，无 309ms 冷尖峰）；boot 只采 5 条。仍非长期分布。

**N=50 大样本补测（当前 1,879 行 main.c 构建，-O2；`--boot-samples 0 --sessions 50`）**

| 指标 | mean | p50 | p95 | min–max |
|---|---:|---:|---:|---:|
| init_i2s (µs) | 1184.9 | 1148 | 1277 | 1141–1887 |
| init_codec (µs) | 28735.4 | 28468 | 29836 | 28309–29967 |
| init_opus (µs) | 891.0 | 853 | 960 | 798–1739 |
| first frame enqueued (µs) | 66522.1 | 67037 | 69647 | 62713–69867 |
| host remote_down→first audio_tx (ms) | 107.1 | 90.4 | 113.6 | 81.7–656.8 |

N=50 的 p50/p95 更可信；host 仍有 2 个长尾（311.0、656.8ms），p95 规则未覆盖它们。boot 本轮未采。
同批样本补算 p99：init_i2s 1887µs、init_codec 29967µs、init_opus 1739µs、first_frame 69867µs、host 656.8ms
（n=50 时 p99 取到最大值，只能提示突发长尾，不能估计长期发生率）。`firmware_latency_bench.py` 的 summary 已加 p99 字段。

**最终 380 行 `main.c` 构建 post-flash smoke（2026-12-23 08:27，-O2，bin 0x1cd4b0）**

- boot→广播 996ms
- init_i2s 1312µs / init_codec 28448µs / init_opus 1590µs / first_frame 63179µs
- host remote_button_down→first audio_tx 89.8ms
- 1 个 boot 样本 + 1 个 remote audio session，smoke 通过（非统计基线）

## 2. 可重复采集的设备端/主机端日志点

| 指标 | 日志特征（举例） | 代码 |
|---|---|---|
| 首帧就绪 | `latency: first frame enqueued <us> after pipeline start` | `audio_pipeline.c:807` |
| 会话初始化分项 | `latency: init_i2s <us>` / `init_codec <us>` / `init_opus <us>` | `audio_pipeline.c:1033/1041/1061` |
| 松键→会话停止 | `stop_recording session=<n> down_age_ms=<ms>` | `main.c:355` |
| boot 堆水位 | `heap after ui_status_init: free=… largest=…` / `heap after voice_net_init: …` / `Voice Stick booted …` | `main.c:1862/1873/1960` |

> 行号为 2026-12-23 main.c 1,982 行时的位置；main.c 继续拆分后请用日志字面量/符号名检索。
| OTA | `ota download done: bytes=… time=… ms throughput=… kB/s` | `voice_net_ota.c:473` |
| BLE 连接参数背景 | `conn updated: status=… interval=… latency=… timeout=…` | `voice_ble.c:1328` |
| 桌面端音频 | `Audio stream summary frames=N span=Xs recording=Ys`、`Button up duration_ms` | macOS `AppFileLog` / Windows 日志 |

采集方式：设备侧 `idf.py -p PORT monitor`（或 `python3 scripts/idf_cli.py -s`），主机侧读 `VoiceStickApp.log` / Windows 日志；
同一次会话要同时保留两端的锚点（`first frame enqueued` + `Audio stream summary` + `stop_recording`）。

## 3. 建议阈值（暂定回归红线，尚非 CI 硬门禁）

- 松键→浮窗 **P95 ≤ 200 ms**（基线 18–62 ms）。
- 松键→粘贴 **P95 ≤ 0.6 s**（0.4 s 产品确认倒计时 + 0.2 s 余量）。
- 音频送达 **≥ 25 fps**，`span ≤ 1.05 × recording`。
- boot 内部堆 **≥ 80 KB**，OTA start 内部堆 **≥ 70 KB**（当前 94.5 KB / 84.9 KB）。
- 体积门禁：以 `firmware/size-budget.json` 为准（total 2.2 MB / flash_code 1.6 MB / rodata 0.5 MB / DIRAM ratio 0.60）。

## 4. 待补（尚无数据，不可写成已验证）

- 上述延迟的 **P50/P95 大样本**（已补 boot/音频 init 的 N=5 A/B 与 N=10 初版，仍非长期分布）；
- **CPU 占用**（`vTaskGetRunTimeStats` 等）；
- **-O2 vs -Og** 的 CPU/功耗对比（已补 boot/init 的 N=5 初测，§2.9）。
