# 腾讯云 ASR 参考

Voice Stick 桌面端（Windows 与 macOS 同构）支持腾讯云实时语音识别（ASR）作为 `asr_provider = "tencent"`。

## API 端点

- **WebSocket 实时识别**: `wss://asr.cloud.tencent.com/asr/v2/<appid>?<签名参数>`
- **热词表管理 REST API**: `https://asr.tencentcloudapi.com/`

## 鉴权

| 场景 | 方式 |
|------|------|
| WebSocket ASR | URL 查询参数 HMAC-SHA1 签名 |
| 热词表管理 | HTTP Header `Authorization: TC3-HMAC-SHA256 ...` |

热词表管理 API（TC3）的大小写约定——2026-12-15 双端曾因踩错此项导致热词表自动同步自上线起从未生效：

- 签名原文里的头名与值必须小写：`x-tc-action:getasrvocablist`。
- 实际发送的请求头 `X-TC-Action` 必须保持 Action 的**原始大小写**（如 `GetAsrVocabList`），腾讯云对 Action 大小写敏感，发小写返回 `InvalidAction`（签名仍然正确，所以不是鉴权错，极易漏判）。
- 签名本身与 Action 大小写无关；两端各有固定向量回归（macOS `TencentTC3SignerTests`、Windows `TestTencentVocabTc3SignatureVectors`，同一组向量）。

### WebSocket 签名原文

对除 `signature` 外的所有 URL 参数按 key 字典序排序，拼接为：

```
asr.cloud.tencent.com/asr/v2/<appid>?engine_model_type=...&expired=...&needvad=...&nonce=...&secretid=...&timestamp=...&voice_format=...&voice_id=...
```

注意：
- 签名原文**不含** `wss://` 协议头。
- 参数值使用原始值（不对 value 做 URL encode）。
- 用 `SecretKey` 对原文做 HMAC-SHA1，结果 Base64 编码后再 URL encode 作为 `signature` 参数。

## 引擎模型

| 值 | 说明 | 上行格式 |
|----|------|---------|
| `Hy-ASR` | 混元大模型实时识别（**默认值**，2026-12-17 起；见下文专节） | 裸 PCM |
| `16k_zh` | 中文普通话通用模型（旧默认值；现为 Hy-ASR 被拒时的回退引擎） | Opus |
| `16k_zh_en` | **普方英大模型**。普通话 + 粤语 + 英语 + 多种方言 | Opus |
| `8k_zh` | 电话 8k 中文模型 | Opus |
| `16k_multi_lang` | 多语种（15 种语言自动识别） | Opus |

引擎名与上行格式成对（`engine_model_type` 决定 `voice_format`）：`Hy-ASR` 只收 PCM（`voice_format=1`），
给它发 Opus 会得到空结果且不报错（2026-12-15 实测）。大小写变体与旧预览名 `Hy-ASR-3.0-preview`
在加载配置时归一化为 `Hy-ASR`（服务端拒收小写 `hy-asr`）；其余引擎名原样透传。
双端在设置页选腾讯时都提供「腾讯引擎模型」下拉（Hy-ASR / 16k_zh / 16k_zh_en，对所有用户可见，
不限开发者模式；其他引擎名改 `config.toml` 的 `tencent_engine_model_type`）。Windows 设置页的
「资源 ID」行只对火山引擎保留（开发者模式可见），腾讯云下由「腾讯引擎模型」替代。

## WebSocket 协议

参考 [腾讯云实时语音识别（WebSocket）API](https://cloud.tencent.com/document/product/1093/48982)。

1. 客户端连接 WebSocket（URL 已包含 `voice_format`、`needvad`、`hotword_list` 等参数）
2. 服务端握手确认: `{"code": 0, "message": "success", "voice_id": "..."}`
3. 客户端发送二进制帧——通用引擎（`voice_format=10`）直传 Opus：`opus`(4B，全小写) + **小端**长度(2B) + Opus 一帧压缩数据；
   `Hy-ASR`（`voice_format=1`）发裸 PCM：16k / 单声道 / 16bit 小端，按 40ms（1280 字节）一片
4. 服务端发送文本帧: 识别结果 `{"code": 0, "result": {"slice_type": 0/1/2, "voice_text_str": "..."}}`
5. 音频发送完毕后，客户端发送文本帧: `{"type": "end"}`（小写，固定格式）
6. 服务端发送最终结果并关闭连接

注意：
- 腾讯云实时 ASR **没有 START 消息**，所有配置通过 URL 查询参数传递；结束消息必须是 `"end"` 小写。
- Opus 帧长度字段是**小端**。旧版本文档与 Windows 头注释误写「大端」；双端实现与单测
  （`TestTencentOpusEncapsulation`）一直是小端，对齐的是实现。
- 通用引擎沿用「不等握手确认、连上即发」；`Hy-ASR` 等到确认帧再发（见下文）。

### slice_type

| 值 | 含义 | Voice Stick 映射 |
|----|------|-----------------|
| 0 | 开始识别，无文本 | 忽略 |
| 1 | 中间结果（非稳态） | → `on_partial` |
| 2 | 单句稳态结果（VAD 切句，一句话结束，不是整段结束） | 累积到确定文本，词段 → `on_segment` |
| （顶层）`final=1` | 整段识别结束 | 累积全文 → `on_final` |

### 错误码

| 错误码 | 说明 |
|--------|------|
| 4000 | 音频数据发送过多 |
| 4001 | 参数不合法 |
| 4002 | 鉴权失败（检查 SecretId/SecretKey） |
| 4003 | AppID 未开通语音识别服务 |
| 4004 | 资源包耗尽 |
| 4005 | 账户欠费 |
| 4006 | 并发超限 |
| 4007 | 音频解码失败 |
| 4008 | 客户端超 15 秒未发送音频 |

`4001` 也会在引擎不可用时出现：`Not support [engine_model_type: Hy-ASR]`（账号未开通大模型实时识别）。
Hy-ASR 在握手确认之前收到任何 `code≠0` 都按「被拒」处理（见下文），不走整段失败。

## Hy-ASR（混元大模型实时识别，默认引擎）

腾讯混元大模型实时识别，对外引擎名 `Hy-ASR`。**2026-12-17 起为默认引擎**（此前默认 `16k_zh`；
用户真机自测确认识别效果优于通用引擎后切换），`16k_zh` 保留为可选项与回退引擎。
评估数据与结论（识别准确率、静音幻听、流量、延迟）：`scripts/e2e_test/hy_asr_eval/results/2026-12-15/SUMMARY.md`。
双端同构：Windows `asr_client_tencent.cc` + `tencent_asr_engine.*` + `speech_energy_gate.*`，
macOS `TencentASRClient.swift` + Core `TencentAsrEngine.swift` / `SpeechEnergyGate.swift`。

### 旧配置迁移（默认值切换）

两端的设置页保存都会把 `tencent_engine_model_type` 物化进 `config.toml`，所以光改代码默认值换不掉
存量用户文件里的 `"16k_zh"`。做法是 app 维护的配置版本键 `config_version`（当前 `1`，保存配置时写入）：

| 文件状态 | 加载结果 | 是否回写 |
|----------|---------|---------|
| 无 `config_version`（或 < 1）且引擎为 `"16k_zh"` | 视为旧默认值 → 换成 `"Hy-ASR"` | 回写整份配置并带上 `config_version = 1`（一次性） |
| `config_version ≥ 1` 且引擎为 `"16k_zh"` | 用户选择，保留 | 否 |
| 引擎为其他值（含键缺失、`Hy-ASR`） | 照常归一化/取默认 | 否 |
| `config_version` 高于当前 app（降级安装） | 不迁移 | 否 |

- 回写只发生在 TOML 解析成功的路径；逐行兜底解析（值没加引号的旧格式文件）是有损的，只在内存里迁移、不动文件。
- 归一化先于迁移判定（`hy-asr` → `Hy-ASR` 不会被当成需要迁移的对象），判定只认归一化后的 `16k_zh`。
- 判定函数：macOS `TencentAsrEngine.isLegacyDefault(_:fileConfigVersion:)`，Windows `IsLegacyTencentAsrDefault`。
- 想留在通用引擎：双端设置页「腾讯引擎模型」下拉选 `16k_zh`（经设置页保存会自动写入 `config_version = 1`）；手改 `tencent_engine_model_type = "16k_zh"` 时须确保文件带 `config_version = 1`。
- 账号未开通大模型实时识别时行为不变：握手确认之前被拒 → 回退 `16k_zh`（见下节），迁移后的用户无感降级、仍能出字。

### 上行

- 只收裸 PCM：桌面端把设备上报的 Opus 帧本地解码（`AudioOpusDecoder`），按 40ms / 1280 字节一片上行；
  不足一片的零头在发 `end` 之前补发（滚动会话时补给旧连接）。流量约为 Opus 直传的 8 倍。
- 设备每 40ms 出两帧 Opus（各 20ms），解码后恰好一片。通用引擎的封装函数 `ExtractTencentOpusFrame`
  与通用引擎（`16k_zh`）路径逐字节不变；PCM 上行另用 `ExtractTencentOpusPackets`（逐页逐 lacing 段拆包）。

### 握手与回退

| 情形 | 处理 |
|------|------|
| 收到确认帧 `{"code":0,…}` | 才开始发音频（之前到达的音频块缓冲，确认后一次性补发） |
| 确认之前被拒（`code≠0`） | 本会话回退 `16k_zh`；进程级冷却 10 分钟内不再试 Hy-ASR；经 `on_upgrade_url` 提示用户（至多 10 分钟一次） |
| 确认之前连接 / 传输失败 | 仅本会话回退 `16k_zh`，不进冷却 |
| 确认帧 3 秒没来 | 退回「连上即发」，照常发音频 |

回退发生在音频发出任何字节之前，无损。冷却期是进程级的：被拒一次后 10 分钟内的新会话直接用 `16k_zh`。

### 能量门控（防静音幻听）

Hy-ASR 对数字静音稳定输出「那我呢？」，对真机无人声的按键录音也会出「嗯。」；桌面端把最终文本
直接注入，所以整段还没听到人声时：中间结果不下发、稳态句不累积（之后开口了，之前被拦的句子不找回）。

- 判据：20ms 帧 RMS 严格高于 -50 dBFS 记为有声帧，累计有声 ≥120ms 判为有话；一旦成立保持到会话结束。
- 按 668 条真机录音标定：16 条判「没人说话」，现网引擎当时出过字的 17 条全部放行。
- 已知取舍：不是 VAD——持续高于门限的环境噪声（风扇/空调量级）会放行；帧峰值低于 -50 dBFS 的
  轻声人声会被拦掉（宁可不出字，也不把幻听打进文档）。
- 只对 Hy-ASR 启用，通用引擎行为不变。

### 滚动会话（单连接 270 秒）

Hy-ASR 单会话音频上限 300 秒，长按连续说话必须换连接：

| 线 | 触发 | 说明 |
|----|------|------|
| 软线 270s | `TencentAsrShouldRollOver` | 之后开始找切分点，音频照常在旧连接上发 |
| 切分点 ① | 本地句间停顿：末尾连续静音 ≥400ms（`TrailingQuietMilliseconds`） | 首选。服务端判句尾有 0.5~1s 延迟，那时下一句的音频已经发出去了 |
| 切分点 ② | 服务端稳态句结果（`slice_type=2`）到达 | 本地判不出停顿时的兜底，可能把下一句开头切掉约 0.5~1s（仅噪声环境下没有可判停顿时发生） |
| 硬线 290s | `TencentAsrMustRollOver` | 强制滚动，给「发 end → 收 final → 重连」留余量 |

滚动时：切片器零头补给旧连接 → 旧连接发 `{"type":"end"}` 退役、继续收它的尾段（至多 1.5 秒，
超时强制关闭）→ 新连接（新 `voice_id`）从切分点接着发，期间音频缓冲。文本跨连接拼接；`word_list`
时间戳加上滚动点偏移，整段时间轴保持单调。带 `end` 的最后一块（`is_last`）永远不触发滚动。

滚动之后新连接才失败：握手确认前失败 → 剩余音频换 `16k_zh`（Opus 上行）发完；之后失败（连接被断、
发送失败）→ 交付已累积的文本，不整段报错。

平台差异：Windows 的 worker 按连接串行推进，一次滚动约有 1~2 秒音频在缓冲里（每 270 秒一次）；
macOS 旧连接收尾与新连接并行。

### 排障日志

Windows 在 `%LOCALAPPDATA%\VoiceStick\VoiceStickApp.log`（`TASR`），macOS 在
`~/Library/Application Support/VoiceStick/VoiceStickApp.log`（`TencentAsr`）。两端共有的关键句：

| 日志片段 | 含义 |
|----------|------|
| `handshake confirmed` | 握手确认后才开始发音频 |
| `handshake ack timeout` | 确认帧 3 秒没来，退回连上即发 |
| `rejected before handshake ack` | 被服务端拒绝，回退 16k_zh 并进入 10 分钟冷却 |
| `connection failed before handshake ack` | 连接失败，仅本会话回退 |
| `rolling over at the next pause` | 到软线，开始找切分点 |
| `rolling over at a local pause` / `at a server sentence boundary` / `forced` | 滚动及原因（前缀 `connection audio reached Ns (quiet=Mms)`） |
| `emitting accumulated text` | 连接失败，交付已累积文本（`connection after rollover failed` 或 `send failed after a rollover`） |
| `gate suppressed output` | 门控拦下了稳态句（附句数、帧峰值、有声时长），整段判为没人说话 |
| `retired connection did not finish in time` / `end frame not delivered` | 旧连接收尾超时被强制关闭 / end 没发出去（尾句可能丢失） |

## 热词表管理

### 自动管理

当 `tencent_hotword_id` 为空且 `asr_hotwords` 不为空时，程序自动调用 REST API：

1. 查找名为 `VoiceStick-Hotwords` 的热词表
2. 如存在则更新，否则新建
3. 将返回的 VocabId 用于本次 ASR 会话

**标点名注入（2026-12-18，`punctuation_hotwords_enabled` 默认开）**：会话热词在用户 `asr_hotwords` 之后垫底追加全量标点名（分号/破折号/书名号等 31 个），经上述词表同步一并进 `VoiceStick-Hotwords`，提升低频标点名识别、治语言模型漂移（采样实证见 `Doc/Plan/user-feedback-backlog.md` F1 2026-12-18 块）。要点：注入走**词表同步**而非 URL `hotword_list` 临时表——腾讯 WS 同传 `hotword_id` 与 `hotword_list` 时只有 `hotword_list` 生效，叠参会把用户词表整个 shadow 掉；用户自管 `tencent_hotword_id` 时跳过注入（控制台词表不代改，需要的用户可自行把标点名加进控制台词表）；开关关闭后词表内容在下次启动的同步中移除。**引擎自动标点边界**：腾讯引擎自动产出的标点稳定为 ，。？！等常用类，分号/书名号/破折号不在其列（2026-12-18 TTS 全量采样），持续口述中需要这些符号时走标点独词路径（单独说标点名）。

### 手动管理

用户可在腾讯云控制台 [语音识别 > 热词表](https://console.cloud.tencent.com/asr/vocab) 创建热词表，
将 VocabId 填入配置 `tencent_hotword_id`。

### 限制

- 每账户最多 30 个热词表
- 每表最多 1000 词
- 每词 ≤10 汉字 / 30 英文字符
- 权重范围 [1, 11] 或 100

## 配置示例

```toml
asr_provider = "tencent"

tencent_secret_id = "AKID..."
tencent_secret_key = "..."
tencent_appid = "1234567890"
tencent_engine_model_type = "Hy-ASR"     # 默认：混元大模型实时识别（需在控制台开通；被拒自动回退 16k_zh）
# 其他可选："16k_zh"（通用引擎）、"16k_zh_en"（普方英大模型）——均上行 Opus
tencent_hotword_id = ""              # 可选，留空自动管理
asr_hotwords = "小智,VoiceStick,语音输入"
```

## 实现文件

| 文件 | 说明 |
|------|------|
| `desktop/windows/src/asr_client_tencent.cc` | WebSocket ASR 客户端 |
| `desktop/windows/src/asr_client_tencent.h` | 客户端类声明 |
| `desktop/windows/src/tencent_asr_engine.cc` / `.h` | 引擎能力表（归一化 / 上行格式 / 回退计划 / 冷却 / 滚动判据 / PCM 切片，纯逻辑） |
| `desktop/windows/src/speech_energy_gate.cc` / `.h` | 能量门控（纯逻辑，与 macOS Core 同向量） |
| `desktop/windows/src/tencent_asr_vocab_client.cc` | 热词表 REST API 客户端 |
| `desktop/windows/src/tencent_asr_vocab_client.h` | 热词表客户端声明（`Tc3Signature` / `BuildRequestHeaders` 纯函数） |
| `desktop/windows/src/app_config.h` | `AsrProvider::kTencent` + 配置字段 |
| `desktop/windows/tests/core_tests_tencent.cc` | `TestTencent*()` 单元测试（含 `TestTencentHy*` / `TestSpeechEnergyGate` / `TestTencentExtractOpusPackets`） |
| `desktop/macos/Sources/VoiceStickApp/TencentASRClient.swift` | macOS WebSocket ASR 客户端 |
| `desktop/macos/Sources/VoiceStickApp/TencentASRVocabClient.swift` | macOS 热词表 REST API 客户端 |
| `desktop/macos/Sources/VoiceStickCore/TencentTC3Signer.swift` | TC3 签名与请求头构造（Core 纯函数） |
| `desktop/macos/Sources/VoiceStickCore/TencentAsrEngine.swift` | 引擎能力表 + PCM 切片（Core 纯逻辑） |
| `desktop/macos/Sources/VoiceStickCore/SpeechEnergyGate.swift` | 能量门控（Core 纯逻辑） |
| `desktop/macos/Tests/VoiceStickTests/TencentTC3SignerTests.swift` | macOS 签名/请求头回归 |
| `desktop/macos/Tests/VoiceStickTests/TencentAsrEngineTests.swift` / `SpeechEnergyGateTests.swift` | macOS 引擎能力表 / 门控回归（与 Windows 同向量） |

## 参考资料

- [腾讯云实时语音识别（WebSocket）API](https://cloud.tencent.com/document/api/1093/48982)
- [创建热词表 API](https://cloud.tencent.com/document/product/1093/41111)
- [更新热词表 API](https://cloud.tencent.com/document/api/1093/41108)
- [API 概览](https://cloud.tencent.com/document/product/1093/35637)
