# 搜狗 E1 录音笔作为 ATVV 语音遥控器接入（宿主侧）

> 状态：已实施（macOS 宿主侧 Mark/Stop 键，commit 9b23a0e0；笔端方案见 e1-re 仓库）。
> 目标：搜狗 E1 录音笔经蓝牙被 VoiceStickPlus 识别为**语音遥控器**，**长按录音键即启动
> 语音输入**，音频在 macOS 上被识别并键入文字。本文件是**宿主侧**说明；笔端方案与实现见
> e1-re 仓库 `Firmware/analysis/atvv_voice_remote_plan.md`。

---

## 1. 结论：宿主侧最小改动

VoiceStickPlus 已经端到端支持**小米蓝牙语音遥控器 2 Pro**（会话状态机、ADPCM 解码、Opus
归一化、ASR、文字注入，见 [xiaomi-remote-2-pro-support.md](xiaomi-remote-2-pro-support.md)）。
E1 笔端被改造成**说同一套 Google ATVV 协议**的 BLE 外设（`e1atvv` 守护进程，源码在 e1ctl
仓库 `pen/e1atvv/`），因此**语音链路宿主侧零改动**——把它当作遥控器接收即可，不需要为 E1
增加任何识别或语音分支。

唯一的宿主侧新增是 Mark/Stop 键：笔在非录音时经 ATVV Control `0x0E`（`0E <key> <pressed>`）
发出，宿主把它合成为既有的 `gateway_key` 事件（Mark→`ok`/回车、Stop→`back`/退格，长按由既有
按键映射连发节拍驱动连续删除），复用协调器已有的注入与长按连发链路，不需要新的按键或配置。

---

## 2. E1 为何会被识别

设备分类只看广播名或服务 UUID（`BleProtocol.swift:562-580`）：

- 名称白名单（`isXiaomiRemoteName`）：`mi rc` / `xiaomi bluetooth remote 2 pro` /
  `小米蓝牙语音遥控器` / `rc001` / `rc003`；
- 或名称形如 `RC-` + 4 位 ASCII 十六进制（`deviceClass(forName:)`，如 `RC-E101`）；
- 或广播里带 ATVV 服务 UUID `AB5E0001-…`。

`e1atvv` 以 **`RC-E101`** 广播（取笔“E1”+序号，命中 `RC-`+4hex 规则），故被归为
`.xiaomiRemote2Pro`，走与真遥控器**完全相同**的连接与音频路径。

> 名称大小写不敏感；`RC-` 后仅取前 4 字符判定十六进制，且限定 ASCII（排除全角 `１２３４`）。

---

## 3. 配对流程

1. 笔端 `e1ctl programs install atvv`（经 USB/adb 部署并拉起，且随开机自启）→ 笔开始广播
   `RC-E101`。
2. macOS 托盘菜单 **Pair VoiceStick**（`StatusController.swift` →`AppDelegate.showPairDeviceWindow`
   →`PairDeviceWindowController.swift`），在列表中选中 **`RC-E101`** 完成配对。
3. 配对信息写入 `~/Library/Application Support/VoiceStick/config.toml` 的 `paired_device_ids`
   （4 位 hex，如 `E101`）与 `paired_device`（`hardware = xiaomi_remote_2_pro`）。此后宿主
   自动回连。

> **忘记设备**：托盘设备子菜单 **Forget Device**（`AppConfig.removePairedDevice`）。

---

## 4. 音频与文本链路

与真小米遥控器一致，宿主侧链路：

```
ATVV Control (0x04 流开始 / 0x00 松开)
  └ Audio 特征 notify：IMA/DVI ADPCM 帧（16 kHz，120 B = 240 采样 = 15 ms）
        └ ImaAdpcmDecoder 解码 → PCM
              ├ 归一化为标准 Opus 帧 → 协调器 → ASR → 文字注入
              └（微信输入法模式：解码 PCM 渲染到系统虚拟麦克风）
```

相关实现：`XiaomiAtvvProtocol.swift`（协议常量/编解码）、`XiaomiAtvvSession.swift`（会话
状态机）、`XiaomiMicOpenAnchor.swift`（开麦时序锚）、`ImaAdpcmDecoder.swift`（解码）。

---

## 5. 与真小米遥控器的差异

| 项 | 真小米遥控器 2 Pro | E1（e1atvv） |
|---|---|---|
| 广播名 | 白名单名 / `RC-XXXX` | `RC-E101`（`RC-`+4hex 规则） |
| deviceID | 读得到蓝牙地址 / 派生 | 笔端直接给定，宿主取后 4 位 `E101` |
| 语音键 | ATVV Control | 同，笔录音键去抖后映射 |
| 其它按键 | HID/HOGP 直通 | Mark/Stop 经 ATVV Control `0x0E` 转发（非录音时）：Mark→`ok`/回车、Stop→`back`/退格，长按 Stop 按宿主连发节拍连续删除；其余按键与 HID/HOGP 那一路仍**不实现** |
| 长按语义 | —— | 长按 >300 ms 才开麦（短按留给笔自带录音，避免抢同一支麦） |

---

## 6. 验证与排障

- **未见设备**：确认笔端 `pidof e1atvv` 有值、`e1atvv.log` 有 `advertising as "RC-E101"`；
  重开扫描或重启笔。
- **未自动回连**：`config.toml` 的 `paired_device_ids` 是否含 `E101`；不含则重新 **Pair
  VoiceStick**。
- **长按无文字/无音频**：确认每次长按笔端去抖后产生一对按下/松开（一次长按 ≠ 多次点按）；
  确认宿主已订阅 Audio 特征。短按不应触发宿主语音（属笔自带录音）。
- **短按笔自带录音失效**：多为长按窗口语义被破坏（e1atvv 抢麦），见笔端方案 §3。

---

## 7. 相关文档

| 主题 | 位置 |
|---|---|
| 小米遥控器 2 Pro 支持（ATVV 事实） | `Doc/Plan/xiaomi-remote-2-pro-support.md` |
| 遥控器按键映射 | `Doc/Plan/xiaomi-remote-button-mapping.md` |
| 笔端方案与实现 | e1-re 仓库 `Firmware/analysis/atvv_voice_remote_plan.md` |
| e1atvv 源码 | e1ctl 仓库 `pen/e1atvv/` |
