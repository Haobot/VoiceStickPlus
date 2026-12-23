import Foundation
import SQLite3
import VoiceStickCore

// N1 闸9：协调器状态机只读快照——整类迁 Core 后（类型依赖清零）由 runner 直接构造，
// 全协议假物吸收副作用；快照初态断言 + updateConfig 往返。状态枚举保持 private，
// 快照以字符串外泄最小面（构造即验证 9 参注入链全通）。

private final class FakeStatusSink: VoiceStickStatusSink {
    var receivedStatuses: [String] = []
    var receivedConnected: [[ConnectedVoiceStickDevice]] = []
    func setStatus(_ text: String) { receivedStatuses.append(text) }
    func setPairedDeviceIDs(_ deviceIDs: [String]) {}
    func setConnectedDevices(_ devices: [ConnectedVoiceStickDevice]) { receivedConnected.append(devices) }
    var receivedFirmwareInfo: [[String: DeviceFirmwareInfo]] = []
    func setFirmwareInfo(_ infoByDeviceID: [String: DeviceFirmwareInfo]) {
        receivedFirmwareInfo.append(infoByDeviceID)
    }
    func setDeviceEncoderPresent(_ deviceID: String, present: Bool) {}
    func setDeviceBattery(_ deviceID: String, level: Int, charging: Bool, usbPowered: Bool) {}
    func setAirMouseActive(_ active: Bool, deviceID: String) {}
    func setHasRecoverableInput(_ hasRecoverableInput: Bool) {}
    func showListening(deviceID: String?) {}
    func showPartial(_ text: String, deviceID: String?) {}
    func showRefining(_ text: String, deviceID: String?) {}
    func appendPartial(_ text: String, deviceID: String?) {}
    func showPausedFinal(_ text: String, deviceID: String?) {}
    var shownFinalTexts: [String] = []
    func showFinal(_ text: String, deviceID: String?, onHidden: (() -> Void)?) {
        shownFinalTexts.append(text)
        // 模拟真机浮窗确认倒计时结束（OverlayController 延时回调 onHidden → 提交粘贴）。
        DispatchQueue.main.async { onHidden?() }
    }
    /// 语音编辑 toast 断言用：记录 timed message 文案。
    var timedMessages: [String] = []
    func showTimedMessage(_ text: String, duration: TimeInterval, deviceID: String?,
                          onHidden: (() -> Void)?) {
        timedMessages.append(text)
    }
    func showError(_ text: String, deviceID: String?, onHidden: (() -> Void)?) {}
    func hideOverlay(onHidden: (() -> Void)?) {}
    func hideOverlay(deviceID: String?, onHidden: (() -> Void)?) {}
}

private final class FakeBleServing: VoiceStickBleServing {
    var onConnectionChange: (([ConnectedVoiceStickDevice]) -> Void)?
    var onControlChannelReady: ((String) -> Void)?
    var onStateEvent: ((UUID, StateEvent) -> Void)?
    var onAudioFrame: ((UUID, AudioFrame) -> Void)?
    var onMotionFrame: ((UUID, MotionFrame) -> Void)?
    var onPowerLogFragment: ((UUID, PowerLogFragment) -> Void)?
    var onPowerMgmtEvent: ((UUID, PowerMgmtEvent) -> Void)?
    var pairedDevicesProvider: (() -> [PairedDeviceEntry])?
    var xiaomiOptionsResolver: ((String) -> XiaomiAtvvSession.Options)?
    let micOpenAnchor = XiaomiMicOpenAnchor()

    func start() {}
    func updatePairedDeviceIDs(_ deviceIDs: [String]) {}
    /// 网关推送链测试用：置位后 updateConfig 的逐台单播循环视为有已连接 StickS3。
    var stickDeviceIDs: [String] = []
    func connectedStickDeviceIDs() -> [String] { stickDeviceIDs }
    /// 控制通道下发记录（label, deviceID）——就绪补推/热更下发断言用。
    var sentControlLabels: [(label: String, deviceID: String)] = []
    func deviceClass(for peripheralID: UUID) -> DeviceClass { .stickS3 }
    var stubDeviceID: String? = "TEST"
    func deviceID(for peripheralID: UUID) -> String? { stubDeviceID }
    func peripheralID(forDeviceID deviceID: String) -> UUID? { nil }
    func isConnected(_ peripheralID: UUID) -> Bool { false }
    func isConnected(deviceID: String) -> Bool { false }
    var sentInteractionModes: [InteractionMode] = []
    func sendInteractionMode(_ mode: InteractionMode, to peripheralID: UUID?) {
        sentInteractionModes.append(mode)
    }
    func sendPowerLogCommand(_ data: Data, to deviceID: String) {}
    func sendRemoteButton(action: String, deviceID: String, requestID: UInt32) {}
    func sendShowIMUDebug(_ enabled: Bool, to peripheralID: UUID?) {}
    func sendStickControlPayload(_ data: Data, label: String, deviceID: String) {
        sentControlLabels.append((label: label, deviceID: deviceID))
    }
    func sendUIState(_ state: String, text: String, to peripheralID: UUID?) {}
    func cancelFirmwareUpdate() {}
    func updateFirmware(image: Data, for deviceID: String,
                        progress: @escaping (FirmwareUpdateProgress) -> Void,
                        completion: @escaping (Result<Void, Error>) -> Void) {}
}

private final class FakeInput: VoiceStickInputServing {
    var onAccessibilityPermissionMissing: (() -> Void)?
    /// 已粘贴文本记录（B6 精修预算断言用；真机由 OverlayController 倒计时结束驱动注入）。
    var pastedTexts: [String] = []
    /// 每次 paste 的 pressEnter 值（targeted 替换断言必须 false）。
    var pastedEnterFlags: [Bool] = []
    /// targeted 协调器测试 hook：注入副作用落到模拟焦点字段。
    var onPaste: ((String, Bool) -> Void)?
    var onSendKeyCombo: ((KeySpec) -> Void)?
    func paste(text: String, pressEnter: Bool) {
        pastedTexts.append(text)
        pastedEnterFlags.append(pressEnter)
        onPaste?(text, pressEnter)
    }
    func clickLeftButton() {}
    func moveMouse(dx: Int, dy: Int) {}
    func sendArrowDown() {}
    func sendArrowUp() {}
    func sendEnter() {}
    /// gateway_key 注入断言用：记录收到的组合键。
    var sentKeyCombos: [KeySpec] = []
    func sendKeyCombo(_ spec: KeySpec) {
        sentKeyCombos.append(spec)
        onSendKeyCombo?(spec)
    }
}

private final class FakeSubtitle: VoiceStickSubtitleServing {
    var fontSizes: [Int] = []
    func show(text: String, deviceID: String, color: OverlayThemeColor) {}
    func hideAll() {}
    func setFontSize(_ size: Int) { fontSizes.append(size) }
}

private final class FakeRecorder: VoiceStickDebugRecordServing {
    func start(deviceID: String?, sessionID: UInt32?, devicePrefix: String) {}
    func append(_ data: Data) {}
    func finish() {}
    func discard() {}
}

private final class FakeASR: ASRClient {
    var onPartial: ((String) -> Void)?
    var onSegment: ((ASRSegment) -> Void)?
    var onFinal: ((String) -> Void)?
    var onError: ((String) -> Void)?
    var onUpgradeURL: ((URL, String) -> Void)?
    func start(options: ASRSessionOptions) -> Bool { true }
    func sendOggOpusChunk(_ data: Data, isLast: Bool) {}
    func finish() {}
    func cancel() {}
}

private final class FakeTranslator: TranslatorServing {
    func translate(_ text: String, targetLanguage: String, hotwords: [String],
                   completion: @escaping (Result<String, Error>) -> Void) {
        completion(.success(text))
    }
}

private final class FakeRefiner: RefinerServing {
    enum Behavior {
        /// 同步完成（ok=true，fallback=none）。
        case completeImmediately(String)
        /// 延迟完成：故意不检查 cancel.isCancelled，迟到 complete 由协调器侧
        /// RefineCancelToken 守卫丢弃（B2 预算回退路径的回归点）。
        case completeAfter(TimeInterval, String)
        /// 永不回调（预算超时路径）。
        case neverComplete
        /// 立即发一次端点活动信号（模拟推理型模型思考链增量），随后永不 complete
        ///（P1 reasoning 活动喂活路径：首 token 预算不误杀，总预算仍兜底）。
        case activityThenNeverComplete
    }
    var behavior: Behavior = .completeImmediately("精修结果")
    private(set) var callCount = 0
    private(set) var lastText: String?

    func refineStream(_ text: String, promptOverride: String, hotwords: [String]?,
                      corrections: [CorrectionPair],
                      cancel: RefineCancelToken,
                      onToken: @escaping (String) -> Void,
                      onActivity: @escaping () -> Void,
                      onComplete: @escaping (Bool, String, RefineFallback) -> Void) {
        callCount += 1
        lastText = text
        switch behavior {
        case .completeImmediately(let result):
            onComplete(true, result, .none)
        case .completeAfter(let delay, let result):
            DispatchQueue.global().asyncAfter(deadline: .now() + delay) {
                onComplete(true, result, .none)
            }
        case .neverComplete:
            break
        case .activityThenNeverComplete:
            onActivity()
        }
    }
}

func runCoordinatorFsmTests() {
    let sink = FakeStatusSink()
    let fakeBle = FakeBleServing()
    let fakeInput = FakeInput()
    let fakeSubtitle = FakeSubtitle()
    let coordinator = VoiceStickCoordinator(
        config: .defaults,
        statusController: sink,
        ble: fakeBle,
        makeAsr: { _ in FakeASR() },
        makeTranslator: { _ in FakeTranslator() },
        makeRefiner: { _ in FakeRefiner() },
        inputInjector: fakeInput,
        subtitleController: fakeSubtitle,
        makeDebugRecorder: { _ in FakeRecorder() }
    )
    checkEqual(fakeSubtitle.fontSizes.last, 64, "N1fsm: 初始 subtitle 字号配置抵达字幕出口")
    // 测试隔离：用户数据文件（纠错对/热词候选）写入会话级临时目录。
    coordinator.userDataDirectoryOverride = FileManager.default.temporaryDirectory
        .appendingPathComponent("voicestick_fsm_userdata_1")
    let snap = coordinator.fsmSnapshot
    check(snap.contains("main=ready"), "N1fsm: 初态 main=ready")
    check(snap.contains("pendingPaste=idle"), "N1fsm: 初态 pendingPaste=idle")
    check(snap.contains("subtitleCycles=0"), "N1fsm: 初态无字幕周期")
    coordinator.updateConfig(.defaults)
    let snap2 = coordinator.fsmSnapshot
    check(snap2.contains("main=ready"), "N1fsm: updateConfig 往返仍 ready")
    check(snap2.contains("subtitleCycles=0"), "N1fsm: 往返后仍无字幕周期")
    var subtitleFontConfig = AppConfig.defaults
    subtitleFontConfig.subtitleFontSize = 40
    coordinator.updateConfig(subtitleFontConfig)
    checkEqual(fakeSubtitle.fontSizes.last, 40, "N1fsm: updateConfig 热更 subtitle 字号")
    coordinator.updateConfig(.defaults)

    // 事件链：start() 才装配 ble 闭包（公共注册 API；副作用=fake ble + 异步 manifest 尝试
    // + 刷新定时器 deinit 复位，测试进程即退不等异步）——随后直调捕获的连接闭包。
    coordinator.start()
    fakeBle.onConnectionChange?([ConnectedVoiceStickDevice(
        name: "VS-TEST", deviceID: "TEST", deviceClass: .stickS3)])
    check(sink.receivedConnected.count == 1, "N1fsm: 连接回调抵达 sink 一次")
    check(sink.receivedStatuses.contains("Ready"), "N1fsm: 有设备连接即置 Ready")
    check(!fakeBle.sentInteractionModes.isEmpty, "N1fsm: 连接即下发交互模式")
    check(coordinator.fsmSnapshot.contains("main=ready"), "N1fsm: 事件链后状态机仍一致")
    // 状态事件链：device_info 经 JSON 解码（StateEvent 为 Decodable，跨模块免成员构造）
    // → handleStateEvent → updateDeviceFirmwareInfo → refresh（manifest 为空亦必经末行）
    // → sink.setFirmwareInfo 可观察。
    let jsonData = #"{"event":"device_info","hardware":"stick_s3","firmware_version":"9.9.9"}"#.data(using: .utf8)!
    let deviceInfo = try! JSONDecoder().decode(StateEvent.self, from: jsonData)
    fakeBle.onStateEvent?(UUID(), deviceInfo)
    let fw = sink.receivedFirmwareInfo.last ?? [:]
    check(fw["TEST"]?.currentVersion == "9.9.9", "N1fsm: device_info 事件落固件字典")
    check(fw["TEST"]?.hardware == "stick_s3", "N1fsm: 硬件字段随事件更新")
    check(coordinator.fsmSnapshot.contains("main=ready"), "N1fsm: 状态事件链后状态机仍一致")
    // 电量透传链：fake-ble 片段 → start() 装配的内部闭包 → deviceID 映射（TEST 桩）
    // → 协调器公共出口 onPowerLogFragment（App 端同款接法）。
    var gotFragment: (String, PowerLogFragment)?
    coordinator.onPowerLogFragment = { dev, frag in gotFragment = (dev, frag) }
    let fragJSON = #"{"seq":1,"offset":0,"total":10,"eof":false,"data":"AQID"}"#.data(using: .utf8)!
    let frag = try! JSONDecoder().decode(PowerLogFragment.self, from: fragJSON)
    fakeBle.onPowerLogFragment?(UUID(), frag)
    check(gotFragment?.0 == "TEST", "N1fsm: 片段经 deviceID 映射到出口")
    check(gotFragment?.1.data == Data([1, 2, 3]), "N1fsm: 片段负载 base64 保真")
    check(gotFragment?.1.total == 10, "N1fsm: 片段元数据保真")
    // 电源管理链：PowerMgmtEvent 直造（r119 public init）→ 同款映射 → 公共出口。
    var gotPower: (String, Bool)?
    coordinator.onPowerMgmtEvent = { dev, ev in gotPower = (dev, ev.usbAutoOff) }
    fakeBle.onPowerMgmtEvent?(UUID(), PowerMgmtEvent(usbAutoOff: true))
    check(gotPower?.0 == "TEST", "N1fsm: 电源事件经映射到出口")
    check(gotPower?.1 == true, "N1fsm: usbAutoOff 负载保真")
    check(coordinator.fsmSnapshot.contains("main=ready"), "N1fsm: 电源链后状态机仍一致")

    // ---- 网关按键自定义恢复链（P1 macOS 补口）----
    // 1) 控制通道就绪补推：真机缺口=didConnect 时刻下发 182/182 被 "(not connected)"
    //    丢弃、特征发现后无人补推（固件永远收不到本机路由表与目标名）。
    fakeBle.sentControlLabels.removeAll()
    fakeBle.onControlChannelReady?("TEST")
    let readyPushes = fakeBle.sentControlLabels.map(\.label)
    check(readyPushes.filter { $0.hasPrefix("gateway_keymap_set") }.count
          == GatewaySupport.routableKeys.count,
          "gwPush: 就绪补推 13 键路由全量")
    check(readyPushes.contains { $0.hasPrefix("gateway_target_info") },
          "gwPush: 就绪补推目标机名")
    check(readyPushes.contains("tap_enabled"),
          "gwPush: 就绪补推按设备交互设置")

    // 2) 全局 [buttons] 映射 → updateConfig 热更逐键重发（软件路由/直通分流）。
    fakeBle.stickDeviceIDs = ["TEST"]
    fakeBle.sentControlLabels.removeAll()
    var gwConfig = AppConfig.defaults
    var gwButtons = ButtonsSettings.default
    gwButtons.setMapping(ButtonMapping(action: .key, key: "backspace"), for: .back)
    gwButtons.setMapping(ButtonMapping(action: .disabled, key: ""), for: .volUp)
    gwConfig.globalButtonsSettings = gwButtons
    coordinator.updateConfig(gwConfig)
    let hotPushes = fakeBle.sentControlLabels.map(\.label)
    check(hotPushes.contains("gateway_keymap_set back=software"),
          "gwPush: 映射键热更下发软件路由")
    check(hotPushes.contains("gateway_keymap_set volume_up=software"),
          "gwPush: 禁用键热更下发软件路由（吞在桌面侧）")
    check(hotPushes.contains("gateway_keymap_set up=software"),
          "gwPush: 未映射键（原生）热更下发软件路由（桌面自然键注入）")

    // 3) gateway_key 回流 → 按全局映射注入 / 禁用键吞掉。
    let gwDown = try! JSONDecoder().decode(
        StateEvent.self,
        from: #"{"event":"gateway_key","key":"back","pressed":true}"#.data(using: .utf8)!)
    fakeBle.onStateEvent?(UUID(), gwDown)
    check(fakeInput.sentKeyCombos.last == KeySpec.parse("backspace"),
          "gwConsume: gateway_key 按全局映射注入")
    let gwVolDown = try! JSONDecoder().decode(
        StateEvent.self,
        from: #"{"event":"gateway_key","key":"volume_up","pressed":true}"#.data(using: .utf8)!)
    let combosBefore = fakeInput.sentKeyCombos.count
    fakeBle.onStateEvent?(UUID(), gwVolDown)
    check(fakeInput.sentKeyCombos.count == combosBefore,
          "gwConsume: 禁用键吞掉不注入")
    // 原生键（未映射）→ naturalSpec 自然键注入（macOS 系统 HID 不可用的原生语义实现）。
    let gwUp = try! JSONDecoder().decode(
        StateEvent.self,
        from: #"{"event":"gateway_key","key":"up","pressed":true}"#.data(using: .utf8)!)
    fakeBle.onStateEvent?(UUID(), gwUp)
    check(fakeInput.sentKeyCombos.last == KeySpec.parse("up"),
          "gwConsume: 原生键按自然映射注入（up→方向上）")
    check(coordinator.fsmSnapshot.contains("main=ready"), "gw: 消费链后状态机仍一致")
}

// ---- B6 精修预算回退 + 短文本跳过（refine-latency-optimization 方案）----

private func makeRefineHarness() -> (coordinator: VoiceStickCoordinator, sink: FakeStatusSink,
                                     ble: FakeBleServing, input: FakeInput,
                                     asr: FakeASR, refiner: FakeRefiner) {
    let sink = FakeStatusSink()
    let fakeBle = FakeBleServing()
    let fakeInput = FakeInput()
    let asr = FakeASR()
    let refiner = FakeRefiner()
    let coordinator = VoiceStickCoordinator(
        config: .defaults,
        statusController: sink,
        ble: fakeBle,
        makeAsr: { _ in asr },
        makeTranslator: { _ in FakeTranslator() },
        makeRefiner: { _ in refiner },
        inputInjector: fakeInput,
        subtitleController: FakeSubtitle(),
        makeDebugRecorder: { _ in FakeRecorder() }
    )
    // 测试隔离：用户数据文件（纠错对/热词候选）写入会话级临时目录。
    coordinator.userDataDirectoryOverride = FileManager.default.temporaryDirectory
        .appendingPathComponent("voicestick_fsm_userdata_2")
    // updateConfig 经 make* 闭包重建 asr/refiner（同实例）并装配 ASR 回调（init 不装配）。
    coordinator.updateConfig(.defaults)
    return (coordinator, sink, fakeBle, fakeInput, asr, refiner)
}

/// 推进主线程 RunLoop：服务 GCD 主队列块与 Timer——预算断言全靠真实定时器触发。
private func pumpMainRunLoop(_ seconds: TimeInterval) {
    RunLoop.current.run(until: Date().addingTimeInterval(seconds))
}

func runRefineBudgetTests() {
    // 与 VoiceStickCoordinator 的 kRefineFirstTokenBudget（2.5s，private）保持一致：
    // 推进 2.9s 必越首 token 预算，且短于任何总预算地板（5s）。
    let budgetProbe: TimeInterval = 2.9

    // 1) 预算超时（fake 永不 complete）→ 首 token 预算触发 → 粘贴原文。
    var h = makeRefineHarness()
    let original = "这段文本足够长用来触发精修预算超时回退路径"
    h.refiner.behavior = .neverComplete
    h.asr.onFinal?(original)
    pumpMainRunLoop(0.05)
    checkEqual(h.refiner.callCount, 1, "refineBudget: 长文本进入精修")
    check(h.input.pastedTexts.isEmpty, "refineBudget: 预算未到期不粘贴")
    pumpMainRunLoop(budgetProbe)
    checkEqual(h.input.pastedTexts.last, original, "refineBudget: 预算超时粘贴原文")
    checkEqual(h.input.pastedTexts.count, 1, "refineBudget: 超时路径仅粘贴一次")

    // 2) 预算内完成（同步 complete）→ 粘贴精修结果（现行为回归）。
    h = makeRefineHarness()
    h.refiner.behavior = .completeImmediately("精修后的结果文本")
    h.asr.onFinal?(original)
    pumpMainRunLoop(0.2)
    checkEqual(h.input.pastedTexts.last, "精修后的结果文本", "refineBudget: 预算内完成粘贴精修结果")
    checkEqual(h.input.pastedTexts.count, 1, "refineBudget: 正常路径仅粘贴一次")

    // 3) 短文本跳过精修：11 字符不调用 refiner，12 字符边界进入精修。
    h = makeRefineHarness()
    h.refiner.behavior = .neverComplete
    h.asr.onFinal?(String(repeating: "短", count: 11))
    pumpMainRunLoop(0.1)
    checkEqual(h.refiner.callCount, 0, "refineBudget: 11 字符跳过精修")
    checkEqual(h.input.pastedTexts.last, String(repeating: "短", count: 11),
               "refineBudget: 短文本直接粘贴原文")

    h = makeRefineHarness()
    h.asr.onFinal?(String(repeating: "长", count: 12))
    pumpMainRunLoop(0.1)
    checkEqual(h.refiner.callCount, 1, "refineBudget: 12 字符边界进入精修")

    // 4) 预算超时后迟到的 complete 被 RefineCancelToken 守卫丢弃（不二次粘贴）。
    h = makeRefineHarness()
    h.refiner.behavior = .completeAfter(3.0, "迟到的精修结果")
    let original2 = "这段文本用来验证预算超时后迟到的精修结果会被守卫丢弃"
    h.asr.onFinal?(original2)
    pumpMainRunLoop(0.05)
    pumpMainRunLoop(budgetProbe) // ≈2.95s：首 token 预算（2.5s）已触发，迟到 complete（3.0s）未到期
    checkEqual(h.input.pastedTexts.last, original2, "refineBudget: 超时先粘贴原文")
    checkEqual(h.input.pastedTexts.count, 1, "refineBudget: 超时后仅一次粘贴")
    pumpMainRunLoop(0.6) // 越过 3.0s 迟到 complete
    checkEqual(h.input.pastedTexts.count, 1, "refineBudget: 迟到 complete 被守卫丢弃")

    // 5) P1 reasoning 活动喂活：思考链增量到达即失效首 token 预算——越过 2.5s
    // 不回退原文；总预算（5s 地板）仍 armed，最终兜底粘贴原文。
    h = makeRefineHarness()
    h.refiner.behavior = .activityThenNeverComplete
    h.asr.onFinal?(original)
    pumpMainRunLoop(0.05)
    pumpMainRunLoop(budgetProbe)
    check(h.input.pastedTexts.isEmpty,
          "refineBudget: 思考活动喂活后首 token 预算不误杀（2.9s 仍无粘贴）")
    pumpMainRunLoop(2.6) // ≈5.55s：越过总预算地板 5s
    checkEqual(h.input.pastedTexts.last, original,
               "refineBudget: 思考活动不豁免总预算（5.5s 兜底粘贴原文）")
    checkEqual(h.input.pastedTexts.count, 1, "refineBudget: 总预算路径仅粘贴一次")
}

// ---- 语音编辑指令：协调器接线（LastInjection / L0-L1 / 异步退格 / toast）----
// 方案 §5.6/§6/§8.1：命令轮不粘贴、不写历史；L0/L1 失败零注入；成功按计划发退格。
// 纯逻辑向量见 VoiceEditCommandTests；本组只验证接线与安全闸行为。

/// 可变焦点字段状态容器（闭包按引用读取，模拟 AX 读取结果变化）。
private final class FieldStateBox {
    var state: FocusedFieldState?
}

private func makeVoiceEditHarness() -> (coordinator: VoiceStickCoordinator, sink: FakeStatusSink,
                                        ble: FakeBleServing, input: FakeInput, asr: FakeASR,
                                        field: FieldStateBox) {
    let sink = FakeStatusSink()
    let fakeBle = FakeBleServing()
    let fakeInput = FakeInput()
    let asr = FakeASR()
    let coordinator = VoiceStickCoordinator(
        config: .defaults,
        statusController: sink,
        ble: fakeBle,
        makeAsr: { _ in asr },
        makeTranslator: { _ in FakeTranslator() },
        makeRefiner: { _ in FakeRefiner() },
        inputInjector: fakeInput,
        subtitleController: FakeSubtitle(),
        makeDebugRecorder: { _ in FakeRecorder() }
    )
    coordinator.userDataDirectoryOverride = FileManager.default.temporaryDirectory
        .appendingPathComponent("voicestick_voice_edit_userdata")
    coordinator.updateConfig(.defaults)
    coordinator.isProcessTrusted = { true }
    coordinator.frontmostAppBundleID = { "com.test.app" }
    // 恒等 trText：toast 文案 = L10nKey 名（String(format:) 对无 %d 的串原样返回），
    // 便于断言走到的文案 key，不依赖 App 模块的 Localization 表。
    coordinator.trText = { $0 }
    let field = FieldStateBox()
    coordinator.readFocusedFieldState = { field.state }
    // 批次 1（尾删光标移动）：Fake 选区写——把 box 的光标/选区更新为目标值。
    coordinator.writeTargetedSelection = { [weak field] location, length in
        guard let field, let state = field.state else { return false }
        field.state = FocusedFieldState(
            text: state.text, caretUTF16: location + length, selectionLength: length)
        return true
    }
    return (coordinator, sink, fakeBle, fakeInput, asr, field)
}

private func voiceEditBackspaces(_ count: Int) -> [KeySpec] {
    Array(repeating: KeySpec.parse("backspace")!, count: count)
}

func runVoiceEditCoordinatorTests() {
    var h = makeVoiceEditHarness()
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    checkEqual(h.input.pastedTexts.count, 1, "voiceEdit: 普通输入注入一次")
    checkEqual(h.input.sentKeyCombos.count, 0, "voiceEdit: 普通输入不注入退格")

    // U1：field "你好世界\n" + 光标末尾 → 2 字 + 1 换行 = 3 次退格；命令轮不粘贴。
    h.field.state = FocusedFieldState(text: "你好世界\n", caretUTF16: 5, selectionLength: 0)
    h.asr.onFinal?("删掉最后两个字。")
    pumpMainRunLoop(0.5)
    checkEqual(h.input.pastedTexts.count, 1, "voiceEdit: 命令轮不产生粘贴")
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(3),
               "voiceEdit: U1 退格 3 次（2 字 + 换行）")
    check(h.sink.timedMessages.contains("voiceEditDeletedChars"), "voiceEdit: 成功 toast key")
    check(h.coordinator.fsmSnapshot.contains("main=ready"), "voiceEdit: 命令后回 ready")

    // 记录更新：remainingText 变为 "你好"、pressedEnter=false；再删 1 字 → 1 次退格。
    h.field.state = FocusedFieldState(text: "你好", caretUTF16: 2, selectionLength: 0)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.5)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(1),
               "voiceEdit: 删除后 remainingText 更新 → 1 次退格")

    // 无注入记录：命令轮吞掉不粘贴、零注入，toast no_injection。
    h = makeVoiceEditHarness()
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.pastedTexts.count, 0, "voiceEdit: 无目标命令不粘贴")
    checkEqual(h.input.sentKeyCombos.count, 0, "voiceEdit: 无目标零注入")
    checkEqual(h.sink.timedMessages.last, "voiceEditNoInjection", "voiceEdit: 无目标 toast key")

    // 前台应用变化 → app_changed，零注入。
    h = makeVoiceEditHarness()
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.coordinator.frontmostAppBundleID = { "com.other.app" }
    h.field.state = FocusedFieldState(text: "你好世界\n", caretUTF16: 5, selectionLength: 0)
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.count, 0, "voiceEdit: 切应用零注入")
    checkEqual(h.sink.timedMessages.last, "voiceEditAppChanged", "voiceEdit: 切应用 toast key")

    // auto + 不可验证 + 窗口关闭（unverified_seconds=0）→ verify_unavailable，不盲删。
    h = makeVoiceEditHarness()
    var closedWindowConfig = AppConfig.defaults
    closedWindowConfig.voiceEdit.unverifiedSeconds = 0
    h.coordinator.updateConfig(closedWindowConfig)
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.state = nil
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.count, 0, "voiceEdit: 不可验证且窗口关闭零注入")
    checkEqual(h.sink.timedMessages.last, "voiceEditVerifyUnavailable",
               "voiceEdit: 不可验证 toast key")
    // 2026-12-23：远控窗口（ToDesk）AX 读不到被控端字段 → 双向剪贴板探针给出
    // 「文末光标」state → 删除命令照常出 verified 计划并退格，不再 verify_unavailable。
    h = makeVoiceEditHarness()
    h.coordinator.frontmostAppBundleID = { "com.youqu.todesk.mac" }
    h.asr.onFinal?("你好世界。")
    pumpMainRunLoop(0.1)
    h.field.state = nil   // AX 读不到被控端字段（ToDesk 窗口的真实表现）
    h.coordinator.probeRemoteFocusedFieldState = {
        RemoteDesktopClipboard.probedFieldState(text: "你好世界。")
    }
    h.input.sentKeyCombos.removeAll()
    h.sink.timedMessages.removeAll()
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.4)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(1),
               "voiceEdit 远控：探针 state 后删 1 字退格 1 次")
    check(h.sink.timedMessages.contains("voiceEditDeletedChars"),
          "voiceEdit 远控：删除成功 toast")
    check(!h.sink.timedMessages.contains("voiceEditVerifyUnavailable"),
          "voiceEdit 远控：不再 verify_unavailable")

    // auto + 不可验证 + 显式开窗（unverified_seconds=8，2026-12-10 起默认 0，
    // 8 是兼容逃生舱）→ 盲删（1 字 + 换行 = 2 次退格）。
    h = makeVoiceEditHarness()
    var escapeHatchConfig = AppConfig.defaults
    escapeHatchConfig.voiceEdit.unverifiedSeconds = 8
    h.coordinator.updateConfig(escapeHatchConfig)
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.state = nil
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.5)
    checkEqual(h.input.sentKeyCombos.count, 2, "voiceEdit: auto 窗口内盲删 2 次退格")
    check(h.sink.timedMessages.last?.contains("voiceEditDeletedChars") == true,
          "voiceEdit: 盲删成功 toast key")
    check(h.sink.timedMessages.last?.contains("voiceEditUnverifiedSuffix") == true,
          "voiceEdit: 盲删标注未校验")

    // 用户追加手打内容（批次 1：多级锚定命中，不再是 field_mismatch）——注入
    // 「你好世界」+auto_enter 换行、段后手打「吗」、光标在「吗」后 → P2 唯一出现
    // 锚命中（anchorEnd=5），needsCaretMove=true → writer 先移光标到 5 再退格 3 次
    //（2 字 + 换行）。
    h = makeVoiceEditHarness()
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.state = FocusedFieldState(text: "你好世界\n吗", caretUTF16: 6, selectionLength: 0)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除最后两个字")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(3),
               "voiceEdit: 段后手打 P2 命中先移后删 3 次退格")
    check(h.sink.timedMessages.contains("voiceEditDeletedChars"),
          "voiceEdit: 段后手打成功 toast key")

    // 光标在中间（批次 1：P1b/P1c + needsCaretMove，协调器先移光标再退格）。
    // 全新 harness：注入「你好世界」（无换行），光标移到 0 → P1b 光标后缀锚命中，
    // anchorEnd=4；harness 的 writer 把 box 光标移到 4 → 退格 1 次删「界」。
    h = makeVoiceEditHarness()
    var noEnterConfig = AppConfig.defaults
    noEnterConfig.autoEnter = false
    h.coordinator.updateConfig(noEnterConfig)
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.state = FocusedFieldState(text: "你好世界", caretUTF16: 0, selectionLength: 0)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(1),
               "voiceEdit: 光标中间先移后删 1 次退格")
    checkEqual(h.field.state?.caretUTF16, 4, "voiceEdit: 光标已移到 anchorEnd")

    // 光标移动失败（Fake writer 拒绝）→ caret_move_failed，零退格、记录保留。
    h.field.state = FocusedFieldState(text: "你好世界", caretUTF16: 0, selectionLength: 0)
    h.coordinator.writeTargetedSelection = { _, _ in false }
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除")
    pumpMainRunLoop(1.2)  // 轮询耗尽（0.03+0.06+0.12+0.2s）
    checkEqual(h.input.sentKeyCombos.count, 0, "voiceEdit: 光标移动失败零退格")
    checkEqual(h.sink.timedMessages.last, "voiceEditCaretMoveFailed",
               "voiceEdit: 光标移动失败 toast key")

    // 选区非空 → 选区删除（2026-12-10「鼠标选中的内容可以删除」：不再拒绝，
    // 一次退格删掉整段选区，长度任意 = 不限字数）。
    h = makeVoiceEditHarness()
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.state = FocusedFieldState(text: "你好世界", caretUTF16: 0, selectionLength: 4)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(1),
               "voiceEdit: 选区删除一次退格")
    checkEqual(h.sink.timedMessages.last, "voiceEditDeletedSelection",
               "voiceEdit: 选区删除 toast key")

    // 手打文本 + 鼠标选中（无任何注入记录）→ 照样能删（旧版 no_injection 拒绝）。
    h = makeVoiceEditHarness()
    h.field.state = FocusedFieldState(
        text: "这是我手打的一段话", caretUTF16: 10, selectionLength: 10)
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(1),
               "voiceEdit: 无注入记录的选区删除一次退格")
    checkEqual(h.input.pastedTexts.count, 0, "voiceEdit: 选区删除命令轮不粘贴")
    checkEqual(h.sink.timedMessages.last, "voiceEditDeletedSelection",
               "voiceEdit: 无记录选区删除 toast key")

    // 「删除不要时限」：scopeSeconds=0（加载钳位下限 10 都不允许的白盒值）且注入
    // 已过 1 秒——若旧 L0 时间闸还在，elapsed > scope 必拒；现在只要字段可验证就删。
    h = makeVoiceEditHarness()
    var noScopeConfig = AppConfig.defaults
    noScopeConfig.voiceEdit.scopeSeconds = 0
    h.coordinator.updateConfig(noScopeConfig)
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.state = FocusedFieldState(text: "你好世界", caretUTF16: 4, selectionLength: 0)
    pumpMainRunLoop(1.1)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(1),
               "voiceEdit: 无时限——scopeSeconds=0 仍可验证删除")

    // WIN命令（2026-12-10 F13）：整句「复制/粘贴/剪切」→ Cmd+C/V/X；命令轮不粘贴
    // 正文；含这些词的普通句子照常上屏（白名单整句命中才吞轮）。
    h = makeVoiceEditHarness()
    h.asr.onFinal?("开始复制")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.pastedTexts.last, "开始复制", "winCommand: 普通文本含「复制」不被吞")
    checkEqual(h.input.sentKeyCombos.count, 0, "winCommand: 普通文本零组合键")
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("复制")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.count, 1, "winCommand: 复制注入 1 个组合键")
    checkEqual(h.input.sentKeyCombos.last?.displayText, "Win+C", "winCommand: Cmd+C")
    checkEqual(h.sink.timedMessages.last, "voiceWinCommandCopy", "winCommand: 复制 toast key")
    check(h.coordinator.fsmSnapshot.contains("main=ready"), "winCommand: 命令后回 ready")

    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("粘贴")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.last?.displayText, "Win+V", "winCommand: Cmd+V")
    checkEqual(h.sink.timedMessages.last, "voiceWinCommandPaste", "winCommand: 粘贴 toast key")

    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("剪切")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.last?.displayText, "Win+X", "winCommand: Cmd+X")
    checkEqual(h.sink.timedMessages.last, "voiceWinCommandCut", "winCommand: 剪切 toast key")

    // 含关键词但非整句 → 不吞轮，照常粘贴。
    h.asr.onFinal?("请复制这段话")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.pastedTexts.last, "请复制这段话", "winCommand: 长句照常上屏")

    // 字幕模式不拦截：命令按普通文本走字幕链路（不粘贴、不注入退格）。
    h = makeVoiceEditHarness()
    var subtitleConfig = AppConfig.defaults
    subtitleConfig.defaultOutputProfile.target = .subtitle
    h.coordinator.updateConfig(subtitleConfig)
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.pastedTexts.count, 0, "voiceEdit: 字幕模式不粘贴")
    checkEqual(h.input.sentKeyCombos.count, 0, "voiceEdit: 字幕模式零退格")

    // 功能关闭：命令文本按普通文本正常上屏（完全回到现状）。
    h = makeVoiceEditHarness()
    var disabledConfig = AppConfig.defaults
    disabledConfig.voiceEdit.enabled = false
    h.coordinator.updateConfig(disabledConfig)
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.pastedTexts.last, "删除", "voiceEdit: 关闭后命令文本正常上屏")

    // 普通文本回归（含「删除」字样但不构成指令）→ 正常粘贴、不注入退格。
    h = makeVoiceEditHarness()
    h.asr.onFinal?("请把删除按钮改成红色")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.pastedTexts.last, "请把删除按钮改成红色", "voiceEdit: 普通文本回归")
    checkEqual(h.input.sentKeyCombos.count, 0, "voiceEdit: 普通文本零退格")

    // 辅助功能权限缺失 → accessibility_denied，零注入。
    h = makeVoiceEditHarness()
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.coordinator.isProcessTrusted = { false }
    h.field.state = FocusedFieldState(text: "你好世界\n", caretUTF16: 5, selectionLength: 0)
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.count, 0, "voiceEdit: 无辅助功能权限零注入")
    checkEqual(h.sink.timedMessages.last, "voiceEditAccessibilityDenied",
               "voiceEdit: 无权限 toast key")
}

// ---- 回车命令（2026-12-22）：「回车 / 换行」→ 前台输入一次 Return ----

func runVoiceEnterCommandCoordinatorTests() {
    // 「回车」→ 注入一次 Enter（无修饰键）；命令轮不粘贴正文、回 ready、toast。
    var h = makeVoiceEditHarness()
    h.asr.onFinal?("回车")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.pastedTexts.count, 0, "enterCommand: 命令轮不粘贴")
    checkEqual(h.input.sentKeyCombos.count, 1, "enterCommand: 回车注入 1 个按键")
    checkEqual(h.input.sentKeyCombos.last?.displayText, "Enter", "enterCommand: 注入 Enter")
    checkEqual(h.input.sentKeyCombos.last?.keyCode, KeySpec.parse("enter")?.keyCode,
               "enterCommand: Enter 键码与 KeySpec 一致")
    checkEqual(h.input.sentKeyCombos.last, KeySpec.parse("enter"),
               "enterCommand: 不带修饰键（整 spec 与 KeySpec.parse(enter) 一致）")
    checkEqual(h.sink.timedMessages.last, "voiceEnterCommandSent", "enterCommand: toast key")
    check(h.coordinator.fsmSnapshot.contains("main=ready"), "enterCommand: 命令后回 ready")

    // 「换行」走同一按键（目标应用决定：多行文本换到下一行，聊天输入触发发送）。
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("换行")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.last?.displayText, "Enter",
               "enterCommand: 换行同样注入 Enter")
    checkEqual(h.input.sentKeyCombos.count, 1, "enterCommand: 换行只注入一次")
    checkEqual(h.input.pastedTexts.count, 0, "enterCommand: 换行命令不粘贴")

    // 「发送」也是同一命令：单独说「发送」→ 一次 Enter（2026-12-22 用户追加）。
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("发送")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.count, 1, "enterCommand: 发送注入 1 个按键")
    checkEqual(h.input.sentKeyCombos.last?.displayText, "Enter",
               "enterCommand: 发送同样注入 Enter")

    // 含关键词的长句不吞轮，照常上屏。
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("请把回车键改成红色")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.pastedTexts.last, "请把回车键改成红色",
               "enterCommand: 含关键词长句照常上屏")
    checkEqual(h.input.sentKeyCombos.count, 0, "enterCommand: 长句零按键注入")

    // 字幕模式不拦截（仅 focused_app 生效），命令文本按普通文本走字幕链路。
    h = makeVoiceEditHarness()
    var subtitleConfig = AppConfig.defaults
    subtitleConfig.defaultOutputProfile.target = .subtitle
    h.coordinator.updateConfig(subtitleConfig)
    h.asr.onFinal?("回车")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.sentKeyCombos.count, 0, "enterCommand: 字幕模式零按键注入")
    checkEqual(h.input.pastedTexts.count, 0, "enterCommand: 字幕模式不粘贴")

    // 功能关闭：命令文本按普通文本正常上屏（完全回到现状）。
    h = makeVoiceEditHarness()
    var disabledConfig = AppConfig.defaults
    disabledConfig.voiceEdit.enabled = false
    h.coordinator.updateConfig(disabledConfig)
    h.asr.onFinal?("回车")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.pastedTexts.last, "回车", "enterCommand: 关闭后命令文本正常上屏")
    checkEqual(h.input.sentKeyCombos.count, 0, "enterCommand: 关闭后零按键注入")

    // 辅助功能权限缺失 → accessibility_denied，零注入。
    h = makeVoiceEditHarness()
    h.coordinator.isProcessTrusted = { false }
    h.asr.onFinal?("回车")
    pumpMainRunLoop(0.2)
    checkEqual(h.input.sentKeyCombos.count, 0, "enterCommand: 无辅助功能权限零注入")
    checkEqual(h.sink.timedMessages.last, "voiceEditAccessibilityDenied",
               "enterCommand: 无权限 toast key")

    // 回车后注入记录按 auto_enter 口径记入换行：后续「删除最后两个字」
    // 连换行一并删（2 字 + 换行 = 3 次退格），不留空行。
    h = makeVoiceEditHarness()
    var noEnterConfig = AppConfig.defaults
    noEnterConfig.autoEnter = false
    h.coordinator.updateConfig(noEnterConfig)
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.state = FocusedFieldState(text: "你好世界", caretUTF16: 4, selectionLength: 0)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("回车")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.last?.displayText, "Enter", "enterCommand: 注入记录的 Enter")
    h.field.state = FocusedFieldState(text: "你好世界\n", caretUTF16: 5, selectionLength: 0)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除最后两个字")
    pumpMainRunLoop(0.5)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(3),
               "enterCommand: 回车换行随尾删一并吃掉")
}

// ---- 语音编辑批次 2 交付 D：尾删定位失败降级为删光标前 N 字/句 ----

func runVoiceEditCaretFallbackCoordinatorTests() {
    // 场景：注入「你好世界」后用户删掉「界」→ 剩余段锚定全 miss。
    // 降级：删光标前 2 字（Fake 不推进字段，只断言退格数/toast/日志/零选区写）。
    var h = makeVoiceEditHarness()
    var noEnter = AppConfig.defaults
    noEnter.autoEnter = false
    h.coordinator.updateConfig(noEnter)
    var logLines: [String] = []
    h.coordinator.voiceEditLog = { logLines.append($0) }
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.state = FocusedFieldState(text: "你好世", caretUTF16: 3, selectionLength: 0)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除最后两个字")
    pumpMainRunLoop(0.5)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(2),
               "fallback: 光标前删 2 字（2 次退格，无需选区写）")
    check(h.sink.timedMessages.contains("voiceEditDeletedChars"),
          "fallback: 成功 toast key")
    check(logLines.isEmpty, "fallback: 成功路径无 fail 日志")
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.5)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(1),
               "fallback: 默认删 1 字继续降级（光标前 1 字）")

    // deleteAll 不降级：仍按定位失败拒绝（新文案 key voiceEditFieldMismatch）。
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除刚才的")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.count, 0, "fallback: deleteAll 不降级零退格")
    checkEqual(h.sink.timedMessages.last, "voiceEditFieldMismatch",
               "fallback: deleteAll 拒绝 toast key")

    // field_scope=false：不降级，保持批次 1 fieldMismatch 拒绝。
    h = makeVoiceEditHarness()
    var scopeOff = noEnter
    scopeOff.voiceEdit.fieldScope = false
    h.coordinator.updateConfig(scopeOff)
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.state = FocusedFieldState(text: "你好世", caretUTF16: 3, selectionLength: 0)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("删除最后两个字")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.sentKeyCombos.count, 0, "fallback: 开关关零退格")
    checkEqual(h.sink.timedMessages.last, "voiceEditFieldMismatch",
               "fallback: 开关关拒绝 toast key")
}

// ---- targeted 语音编辑：协调器接线（选区执行/读回确认/终验/代际防 stale）----
// Doc/Plan/voice-edit-commands.md targeted 章节：完整调用顺序 select → selected-text
// verify → 一次 delete 或 paste(false) → restore end → final verify → update；
// 命令轮不粘贴指令本身、不 refine、不写历史；任何 verify_mode 下都必须 verified。

/// 模拟焦点应用字段（含选区/光标）：AX/注入副作用都落在 box 上，供终验读回。
private final class TargetedFieldBox {
    var text: String = ""
    /// 当前选区（UTF-16 偏移；caret = location+length 折叠语义由 reader 给出）。
    var selectionLocation: Int = 0
    var selectionLength: Int = 0

    var state: FocusedFieldState? {
        FocusedFieldState(
            text: text,
            caretUTF16: selectionLocation + selectionLength,
            selectionLength: selectionLength
        )
    }

    var selectedText: String {
        guard selectionLength > 0 else { return "" }
        let units = Array(text.utf16)
        guard selectionLocation + selectionLength <= units.count else { return "" }
        return String(
            decoding: units[selectionLocation..<(selectionLocation + selectionLength)],
            as: UTF16.self
        )
    }

    /// 模拟退格：选区非空删选区，否则删最后一个 grapheme。
    func applyBackspace() {
        if selectionLength > 0 {
            text = Self.replaceUtf16(text, selectionLocation, selectionLength, with: "")
        } else {
            text = String(text.dropLast())
        }
        selectionLength = 0
    }

    /// 模拟粘贴：替换选区并移动光标到插入文本之后（pressEnter 另起一行）。
    func applyPaste(_ pasted: String, pressEnter: Bool) {
        text = Self.replaceUtf16(text, selectionLocation, selectionLength, with: pasted)
        selectionLocation += pasted.utf16.count
        selectionLength = 0
        if pressEnter {
            text += "\n"
            selectionLocation += 1
        }
    }

    static func replaceUtf16(_ text: String, _ location: Int, _ length: Int,
                             with replacement: String) -> String {
        var units = Array(text.utf16)
        guard location >= 0, length >= 0, location + length <= units.count else { return text }
        units.replaceSubrange(location..<(location + length), with: Array(replacement.utf16))
        return String(decoding: units, as: UTF16.self)
    }
}

private func makeTargetedHarness() -> (coordinator: VoiceStickCoordinator, sink: FakeStatusSink,
                                       ble: FakeBleServing, input: FakeInput, asr: FakeASR,
                                       refiner: FakeRefiner, field: TargetedFieldBox,
                                       ops: TargetedOps) {
    let sink = FakeStatusSink()
    let fakeBle = FakeBleServing()
    let fakeInput = FakeInput()
    let asr = FakeASR()
    let refiner = FakeRefiner()
    let coordinator = VoiceStickCoordinator(
        config: .defaults,
        statusController: sink,
        ble: fakeBle,
        makeAsr: { _ in asr },
        makeTranslator: { _ in FakeTranslator() },
        makeRefiner: { _ in refiner },
        inputInjector: fakeInput,
        subtitleController: FakeSubtitle(),
        makeDebugRecorder: { _ in FakeRecorder() }
    )
    coordinator.userDataDirectoryOverride = FileManager.default.temporaryDirectory
        .appendingPathComponent("voicestick_targeted_userdata")
    coordinator.updateConfig(.defaults)
    coordinator.isProcessTrusted = { true }
    coordinator.frontmostAppBundleID = { "com.test.app" }
    coordinator.trText = { $0 }
    let field = TargetedFieldBox()
    let ops = TargetedOps()
    coordinator.readFocusedFieldState = { [weak field] in
        ops.record("state")
        return field?.state
    }
    coordinator.writeTargetedSelection = { [weak field] location, length in
        ops.record("select(\(location),\(length))")
        field?.selectionLocation = location
        field?.selectionLength = length
        return true
    }
    coordinator.readTargetedSelectedText = { [weak field] in
        ops.record("selected")
        return field?.selectedText
    }
    fakeInput.onPaste = { [weak field] text, pressEnter in
        ops.record("paste")
        field?.applyPaste(text, pressEnter: pressEnter)
    }
    fakeInput.onSendKeyCombo = { spec in
        ops.record("key:\(spec.displayText)")
        if spec.displayText == "Backspace" || spec.displayText == "backspace" {
            field.applyBackspace()
        }
    }
    return (coordinator, sink, fakeBle, fakeInput, asr, refiner, field, ops)
}

/// 平台调用顺序记录（select/selected/paste/key/state）。
private final class TargetedOps {
    private(set) var list: [String] = []
    func record(_ op: String) { list.append(op) }
    func clear() { list.removeAll() }
}

func runVoiceTargetedCoordinatorTests() {
    // 基本删除：注入「我去北京上班」→ 「删除刚才的北京」→ 选区(2,2) → 读回=目标
    // → 一次 Backspace → 恢复末尾(4,0) → 终验 → remainingText 更新。
    var h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    checkEqual(h.input.pastedTexts.count, 1, "targeted: 普通输入注入一次")
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.6)
    checkEqual(h.input.pastedTexts.count, 1, "targeted: 命令轮不粘贴指令本身")
    checkEqual(h.ops.list,
               ["paste", "state", "select(2,2)", "selected", "key:Backspace", "select(4,0)", "state"],
               "targeted: 删除完整调用顺序")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedDeleted", "targeted: 删除成功 toast key")
    check(h.coordinator.fsmSnapshot.contains("main=ready"), "targeted: 命令后回 ready")

    // 记录更新 → 连续第二次编辑可用：删「上班」→ 字段「我去」。
    h.field.text = "我去上班"
    h.field.selectionLocation = 4
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("删除刚才的上班")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list,
               ["state", "select(2,2)", "selected", "key:Backspace", "select(2,0)", "state"],
               "targeted: 连续编辑调用顺序（remainingText 已更新）")
    checkEqual(h.field.text, "我去", "targeted: 连续编辑后字段内容")

    // 替换：paste(pressEnter=false) + 终验新文本。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把刚才的北京改成上海")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list,
               ["state", "select(2,2)", "selected", "paste", "select(6,0)", "state"],
               "targeted: 替换完整调用顺序")
    checkEqual(h.input.pastedTexts.last, "上海", "targeted: 替换粘贴内容")
    checkEqual(h.input.pastedEnterFlags.last, false, "targeted: 替换 pressEnter=false")
    checkEqual(h.field.text, "我去上海上班", "targeted: 替换后字段内容")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedReplaced", "targeted: 替换成功 toast key")

    // 用户实报场景：两轮独立语音，第二轮是不带「刚才的」且带句号的自然简写。
    h = makeTargetedHarness()
    h.asr.onFinal?("我今天去北京上班。")
    pumpMainRunLoop(0.1)
    h.field.text = "我今天去北京上班。"
    h.field.selectionLocation = 9
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把北京改成上海。")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list,
               ["state", "select(4,2)", "selected", "paste", "select(9,0)", "state"],
               "targeted: 自然简写完整调用顺序")
    checkEqual(h.field.text, "我今天去上海上班。", "targeted: 用户实报自然简写替换")
    checkEqual(h.input.pastedTexts.last, "上海", "targeted: 自然简写不粘贴指令")
    // 同一简写若目标不在最近注入与整框中，仍按普通文本，不吞正常口述（整框门控
    // 的存在性读 = 首个 state；句中句号预检读 = 第二个 state）。
    h.ops.clear()
    h.asr.onFinal?("把广州改成杭州")
    pumpMainRunLoop(0.3)
    checkEqual(h.ops.list, ["state", "paste"], "targeted: 简写无目标匹配走普通文本（state=整框门控读）")
    checkEqual(h.field.text, "我今天去上海上班。把广州改成杭州\n",
               "targeted: 简写无匹配时原文作为新正文（普通输入保留 auto_enter）")

    // auto_enter 换行保留：字段「你好世界\n」，删「世界」→ 终验「你好\n」，
    // pressedEnter 保持（记录仍含换行语义）。
    h = makeTargetedHarness()
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.text = "你好世界\n"
    h.field.selectionLocation = 5   // 末尾换行之后（auto_enter 光标位；"你好世界\n" = 5 UTF-16）
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("删除刚才的世界")
    pumpMainRunLoop(0.6)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedDeleted", "targeted: 换行场景成功 toast")
    checkEqual(h.field.text, "你好\n", "targeted: auto_enter 换行保留")
    checkEqual(h.ops.list,
               ["state", "select(2,2)", "selected", "key:Backspace", "select(3,0)", "state"],
               "targeted: 换行场景调用顺序")

    // remaining 自身以换行结尾（口述「你好\n」+ auto_enter → 字段「你好\n\n」）：
    // 删「你好」→ 终验字段「\n\n」、remaining 为「\n」、原 auto_enter 换行保留。
    h = makeTargetedHarness()
    h.asr.onFinal?("你好\n")
    pumpMainRunLoop(0.1)
    h.field.text = "你好\n\n"
    h.field.selectionLocation = 4
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("删除刚才的你好")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "\n\n", "targeted: remaining 换行结尾 → 终验字段 \n\n")
    checkEqual(h.ops.list,
               ["state", "select(0,2)", "selected", "key:Backspace", "select(2,0)", "state"],
               "targeted: remaining 换行结尾调用顺序")
    // 注：remaining 更新为「\n」后，targeted 无法再以换行为目标（P0 单行约束），
    // 原 auto_enter 换行语义由记录中的 pressedEnter=true 保留。

    // updateConfig 关闭 voiceEdit 清记录：在途 0.2s 终验（旧 generation）不得弹
    // 旧成功 toast、不得更新已被清掉的记录。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.1)   // backspace 已发出，终验（0.2s）未触发
    var disabledConfig = AppConfig.defaults
    disabledConfig.voiceEdit.enabled = false
    h.coordinator.updateConfig(disabledConfig)
    pumpMainRunLoop(0.6)
    check(!h.sink.timedMessages.contains("voiceTargetedDeleted"),
          "targeted: disable 后无旧成功 toast")

    // 选区读回不符：零删除/零粘贴 + 恢复末尾光标 + fieldMismatch + 记录保留。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    // 模拟平台读回漂移：读回内容 ≠ target。
    let opsRef = h.ops
    let fieldBox = h.field
    var drifted = false
    h.coordinator.readTargetedSelectedText = { [weak fieldBox] in
        opsRef.record("selected")
        return drifted ? "北" : fieldBox?.selectedText
    }
    drifted = true
    h.ops.clear()
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list,
               ["state", "select(2,2)", "selected", "selected", "selected", "selected",
                "selected", "select(6,0)"],
               "targeted: 读回不符（重试耗尽）→恢复末尾光标，无 delete/paste")
    checkEqual(h.field.text, "我去北京上班", "targeted: 读回不符零文本修改")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedTextChanged",
               "targeted: 读回不符 toast key")
    // 记录保留：字段未变时同命令可再执行（drift 关闭后成功）。
    drifted = false
    h.ops.clear()
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list,
               ["state", "select(2,2)", "selected", "key:Backspace", "select(4,0)", "state"],
               "targeted: 修改前失败后记录仍有效")

    // 终验未落地（模拟应用吞掉退格）：窗末文本仍是动作前原样 → 提示未确认但
    // **记录保留**（2026-10-31 语义：仅文本真不符才失效），同命令可直接重试。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    let fieldRef = h.field
    h.input.onSendKeyCombo = { spec in
        h.ops.record("key:\(spec.displayText)")
        if spec.displayText == "Backspace" || spec.displayText == "backspace" {
            fieldRef.selectionLength = 0  // 吞掉注入：字段保持原样（=动作前文本）
        }
    }
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(3.0)   // 覆盖 0.2s 首验 + [0.1, 0.2, 0.4, 0.8, 1.0] 轮询窗
    checkEqual(h.sink.timedMessages.last, "voiceTargetedUnconfirmed",
               "targeted: 终验未落地 toast key")
    // 记录保留：恢复正常注入后同命令直接重试成功。
    h.input.onSendKeyCombo = { spec in
        h.ops.record("key:\(spec.displayText)")
        if spec.displayText == "Backspace" || spec.displayText == "backspace" {
            fieldRef.applyBackspace()
        }
    }
    h.ops.clear()
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.6)
    // 光标恢复批次 2 语义（原位置+平移）：吞退格后光标停在 2（编辑区间起点前）
    // → 恢复 2（批次 1 会移到段末 4——有意变化）。
    checkEqual(h.ops.list,
               ["state", "select(2,2)", "selected", "key:Backspace", "select(2,0)", "state"],
               "targeted: 未落地后记录保留可重试")
    checkEqual(h.field.text, "我去上班", "targeted: 重试后字段内容")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedDeleted",
               "targeted: 未落地后重试成功 toast key")

    // 终验真不符（字段被第三方改成第三种文本）：窗末失效记录，防陈旧偏移继续编辑。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    let mismatchField = h.field
    h.input.onSendKeyCombo = { spec in
        h.ops.record("key:\(spec.displayText)")
        if spec.displayText == "Backspace" || spec.displayText == "backspace" {
            mismatchField.text = "完全无关的新文本"   // 既非动作前也非预期 → 真不符
        }
    }
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(3.0)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedUnconfirmed",
               "targeted: 真不符 toast key")
    // 记录已失效：再发 targeted 命令 → 域解析落整框（批次 2）→ 目标不在字段 →
    // notFound（批次 1 为 no_injection——field_scope 下的有意变化）。
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedNotFound",
               "targeted: 真不符后记录失效（整框 notFound）")

    // stale generation：命令执行后、终验前发生新注入 → 旧回调不得覆盖新记录。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.1)   // 已执行 backspace（0.2s 终验未到）
    h.field.text = "全新输入"
    h.field.selectionLocation = 4
    h.field.selectionLength = 0
    h.asr.onFinal?("全新输入")
    pumpMainRunLoop(0.6)
    checkEqual(h.input.pastedTexts.last, "全新输入", "targeted: stale 期间新注入正常粘贴")
    check(!h.sink.timedMessages.contains("voiceTargetedDeleted"),
          "targeted: stale 回调不弹旧成功 toast")
    // 新记录未被旧 newRemainingText 覆盖：基于「全新输入」再编辑可用。
    h.field.text = "全新输入"
    h.field.selectionLocation = 4
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("删除刚才的全新")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list,
               ["state", "select(0,2)", "selected", "key:Backspace", "select(2,0)", "state"],
               "targeted: 新注入记录未被旧回调污染")

    // verify_mode=off 且字段不可读：targeted 恒 verified → 拒绝（严禁盲改）。
    h = makeTargetedHarness()
    var offConfig = AppConfig.defaults
    offConfig.voiceEdit.verifyMode = .off
    h.coordinator.updateConfig(offConfig)
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.coordinator.readFocusedFieldState = { nil }   // 模拟不可读应用
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    checkEqual(h.ops.list.filter { $0.hasPrefix("key:") }.count, 0, "targeted: off 模式仍零盲改")
    checkEqual(h.sink.timedMessages.last, "voiceEditVerifyUnavailable",
               "targeted: off 模式不可验证 toast key")

    // L0/L1 拒绝路径：notFound / ambiguous / 字段被改（caret/selection 已不拦截，
    // 2026-10-31 放宽，专项用例见下）。
    // 歧义需要 remainingText 本身多处匹配：注入「北京和北京」。
    h = makeTargetedHarness()
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的上海")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedNotFound", "targeted: 未找到 toast key")
    checkEqual(h.input.sentKeyCombos.count, 0, "targeted: 未找到零注入")
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    // 批次 2 交付 B（field_scope 默认开）：歧义从旧 ambiguous toast 升级为追问
    // 「第几个」（pending 等应答）；零注入不变。
    checkEqual(h.sink.timedMessages.last, "voiceTargetedClarifyPrompt",
               "targeted: 歧义弹追问（批次 2 有意变化）")
    checkEqual(h.input.sentKeyCombos.count, 0, "targeted: 歧义零注入")
    // 指定「最后一个」→ 执行成功（消歧路径）。
    h.ops.clear()
    h.asr.onFinal?("删除刚才最后一个北京")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "北京和", "targeted: 最后一个消歧执行")

    // 光标在中间不再拦截（2026-10-31 放宽）：新 harness 重新注入，删除照常执行。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 3   // 光标在中间（如双击核对后未回末尾）
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.6)
    check(h.ops.list.contains("key:Backspace"), "targeted: 光标在中间仍执行删除")
    checkEqual(h.field.text, "我去上班", "targeted: 光标在中间删除后字段")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedDeleted",
               "targeted: 光标在中间成功 toast key")

    // 选区非空不再拦截（2026-10-31 放宽）：双击核对目标词是常态动作。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 2   // 已选中「北京」
    h.field.selectionLength = 2
    h.ops.clear()
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.6)
    check(h.ops.list.contains("key:Backspace"), "targeted: 选区非空仍执行删除")
    checkEqual(h.field.text, "我去上班", "targeted: 选区非空删除后字段")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedDeleted",
               "targeted: 选区非空成功 toast key")

    // 文本终验通过但光标恢复写未落地：仍判成功（恢复是 best-effort，不判未确认）。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    let swallowField = h.field
    let swallowOps = h.ops
    h.coordinator.writeTargetedSelection = { location, length in
        swallowOps.record("select(\(location),\(length))")
        if length == 0 { return true }   // 恢复写被目标应用吞掉：字段不移动
        swallowField.selectionLocation = location
        swallowField.selectionLength = length
        return true
    }
    h.ops.clear()
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(3.0)   // 覆盖 0.2s 首验 + [0.1, 0.2, 0.4, 0.8, 1.0] 轮询窗
    checkEqual(h.field.text, "我去上班", "targeted: 光标恢复未落地字段仍正确")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedDeleted",
               "targeted: 光标恢复未落地仍成功")

    // 手工改变 remaining（旧最长前缀容错不得生效）：批次 2 域解析——锚定失败退整框，
    // 目标也不在字段 → notFound（批次 1 为 fieldMismatch——field_scope 下有意变化；
    // field_scope=false 的 fieldMismatch 回归见批次 2 C 组用例）。
    h = makeTargetedHarness()
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北上班"   // 用户手工删过
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedNotFound",
               "targeted: 手工改动后整框亦无目标 notFound")

    // 无最近注入时自然简写按普通文本；显式作用域 invalid 结构吞掉提示不粘贴。
    h = makeTargetedHarness()
    h.asr.onFinal?("把北京改成上海")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.pastedTexts.last, "把北京改成上海", "targeted: 无作用域按普通文本")
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.asr.onFinal?("把刚才的改成上海")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.pastedTexts.last, "我去北京上班", "targeted: invalid 不粘贴指令")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedInvalid", "targeted: invalid toast key")

    // 旧解析器优先：「删除刚才的」仍走旧整段删除（退格×N，非 targeted 选区）。
    h = makeTargetedHarness()
    h.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    h.field.text = "你好世界\n"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("删除刚才的")
    pumpMainRunLoop(0.5)
    checkEqual(h.input.sentKeyCombos.count, 5, "targeted: 旧整段删除退格 5 次（4 字+换行）")
    check(!h.ops.list.contains("selected"), "targeted: 旧路径不走 targeted 选区")

    // 命令轮不 refine、不写历史（refiner 零调用）。
    checkEqual(h.refiner.callCount, 0, "targeted: 命令轮不进入精修")
}

// ---- 语音编辑批次 2 交付 B：追问「第几个」全流程 ----
// 歧义 → 提示含计数 → 「第二个」吞轮执行第 2 处；越界保留 pending；取消；超时；
// 非应答放行粘贴；重算（锚定/域）变化拒绝；新注入清 pending；field_scope=false
// 保持批次 1 旧 ambiguous toast（回归开关红线）。

func runVoiceTargetedClarifyCoordinatorTests() {
    // 1) 歧义 → 提示（含计数与目标词，恒等 trText 下格式串原样）→ 无执行。
    var h = makeTargetedHarness()
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedClarifyPrompt",
               "clarify: 歧义弹追问提示")
    check(!h.ops.list.contains("selected"), "clarify: 歧义轮零执行")
    check(!h.ops.list.contains { $0.hasPrefix("key:") }, "clarify: 歧义轮零退格")
    checkEqual(h.input.pastedTexts.count, 1, "clarify: 歧义轮不粘贴指令")

    // 2)「第二个」吞轮执行第 2 处（select(3,2) → Backspace → 字段「北京和」）。
    h.ops.clear()
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.6)
    checkEqual(h.input.pastedTexts.count, 1, "clarify: 应答句不上屏")
    checkEqual(h.field.text, "北京和", "clarify: 第二个执行第 2 处")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedDeleted", "clarify: 执行成功 toast")
    checkEqual(h.ops.list,
               ["state", "select(3,2)", "selected", "key:Backspace", "select(3,0)", "state"],
               "clarify: 执行调用顺序（第 2 处绝对选区）")

    // 3) 越界保留 pending：「第五个」（只有 2 处）→ ordinalRange 提示后「第一个」仍执行。
    h = makeTargetedHarness()
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    h.asr.onFinal?("第五个")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedOrdinalRange",
               "clarify: 越界提示 ordinalRange")
    check(!h.ops.list.contains("selected"), "clarify: 越界零执行")
    h.asr.onFinal?("第一个")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "和北京", "clarify: 越界后保留 pending，第一个执行")

    // 4) 取消：「算了」→ 已取消提示；随后「第二个」按普通文本上屏（pending 已清）。
    h = makeTargetedHarness()
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    h.asr.onFinal?("算了")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedClarifyCancelled",
               "clarify: 取消提示")
    checkEqual(h.input.pastedTexts.count, 1, "clarify: 取消句不上屏")
    let pastedBefore = h.input.pastedTexts.count
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.pastedTexts.count, pastedBefore + 1, "clarify: 取消后应答句按普通文本上屏")
    checkEqual(h.input.pastedTexts.last, "第二个", "clarify: 取消后 pending 已清")

    // 5) 超时（测试注入窗口 0.1s）：过期后「第二个」按普通文本上屏。
    h = makeTargetedHarness()
    h.coordinator.clarificationTimeoutOverride = 0.1
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    pumpMainRunLoop(0.2)   // 越过 0.1s 窗
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.3)
    checkEqual(h.input.pastedTexts.last, "第二个", "clarify: 超时后应答句按普通文本上屏")
    check(!h.ops.list.contains("selected"), "clarify: 超时后零执行")

    // 6) 非应答放行：pending 下说正常句子 → 按普通文本上屏且 pending 清除。
    h = makeTargetedHarness()
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    h.asr.onFinal?("今天天气不错")
    pumpMainRunLoop(0.3)
    check(h.input.pastedTexts.contains("今天天气不错"), "clarify: 非应答放行上屏")
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.3)
    check(h.input.pastedTexts.contains("第二个"), "clarify: 非应答后 pending 已清（第二句也上屏）")

    // 7) 域变化拒绝：pending 后字段被改（锚定失败）→「第二个」提示文本已变化、零执行。
    h = makeTargetedHarness()
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    h.field.text = "北京和别的"   // remaining 不再可锚定
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedClarifyChanged",
               "clarify: 域变化拒绝提示")
    check(!h.ops.list.contains("selected"), "clarify: 域变化零执行")
    checkEqual(h.input.pastedTexts.count, 1, "clarify: 域变化应答句不上屏")

    // 8) 新注入清 pending：追问后口述新句 → 记录与 pending 都换新，「第二个」上屏。
    h = makeTargetedHarness()
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    h.field.text = "北京和北京新句子"
    h.field.selectionLocation = 9
    h.field.selectionLength = 0
    h.asr.onFinal?("新句子")
    pumpMainRunLoop(0.3)
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.3)
    check(h.input.pastedTexts.contains("第二个"), "clarify: 新注入后应答句按普通文本上屏")

    // 9) 前台应用变化清 pending：应答句按普通文本放行（不吞正常说话）、零执行。
    h = makeTargetedHarness()
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    h.coordinator.frontmostAppBundleID = { "com.other.app" }
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.3)
    check(!h.ops.list.contains("selected"), "clarify: 换应用零执行")
    check(h.input.pastedTexts.contains("第二个"), "clarify: 换应用后应答句按普通文本放行")

    // 10) field_scope=false：歧义走批次 1 旧 ambiguous toast（无 pending）。
    h = makeTargetedHarness()
    var scopeOff = AppConfig.defaults
    scopeOff.voiceEdit.fieldScope = false
    h.coordinator.updateConfig(scopeOff)
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedAmbiguous",
               "clarify: field_scope=false 保持批次 1 歧义 toast")
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.3)
    check(h.input.pastedTexts.contains("第二个"), "clarify: field_scope=false 无 pending（应答句上屏）")

    // 11) 倒数应答：「倒数第一个」= 最后一个。
    h = makeTargetedHarness()
    h.asr.onFinal?("北京和北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.3)
    h.asr.onFinal?("倒数第一个")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "北京和", "clarify: 倒数第一个执行最后处")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedDeleted", "clarify: 倒数应答成功 toast")
}

// ---- 语音编辑批次 2 交付 E：上下文撤销（「撤销」优先还原上一次语音修改）----

func runVoiceEditUndoCoordinatorTests() {
    var noEnter = AppConfig.defaults
    noEnter.autoEnter = false

    // 1) targeted 替换后撤销：还原区间粘贴原词 + remainingText 恢复 + 后续编辑可用。
    var h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.asr.onFinal?("把刚才的北京改成上海")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "我去上海上班", "undo 前置：替换完成")
    h.ops.clear()
    h.asr.onFinal?("撤销")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "我去北京上班", "undo: 撤销还原字段全文")
    checkEqual(h.input.pastedTexts.last, "北京", "undo: 粘贴原目标词")
    checkEqual(h.input.pastedEnterFlags.last, false, "undo: pressEnter=false")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedUndoOk", "undo: 成功 toast")
    checkEqual(h.ops.list,
               ["state", "select(2,2)", "selected", "paste", "select(4,0)", "state"],
               "undo: 还原调用顺序（选中编辑后区间→读回→粘贴原文本→终验）")
    // remainingText 已恢复：显式作用域删除「北京」可用（该删除成功又记新撤销锚点）。
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "我去上班", "undo: 记录恢复后续编辑可用")
    // 删除本身可被撤销（一级撤销链条：最近一次成功编辑）。
    h.asr.onFinal?("撤销")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "我去北京上班", "undo: 撤销上一次删除")
    // 撤销本身不可再撤销：第三次「撤销」无记录 → 走原 deleteAll 语义（删刚才整句）。
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("撤销")
    pumpMainRunLoop(0.6)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(6),
               "undo: 无记录时走原 deleteAll 语义（6 字退格）")

    // 2) 尾删后撤销：退格完成回调读字段记 postEdit；撤销重插被删文本 + 记录恢复。
    var he = makeVoiceEditHarness()
    he.coordinator.updateConfig(noEnter)
    he.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    let tailField = he.field
    he.field.state = FocusedFieldState(text: "你好世界", caretUTF16: 4, selectionLength: 0)
    // 模拟退格副作用：字段实际删掉尾部 2 字。
    he.input.onSendKeyCombo = { spec in
        if spec.displayText == "Backspace" || spec.displayText == "backspace" {
            if let state = tailField.state {
                tailField.state = FocusedFieldState(
                    text: String(state.text.dropLast()),
                    caretUTF16: max(0, (state.caretUTF16 ?? 0) - 1),
                    selectionLength: 0)
            }
        }
    }
    he.input.sentKeyCombos.removeAll()
    he.asr.onFinal?("删除最后两个字")
    pumpMainRunLoop(0.5)
    checkEqual(he.input.sentKeyCombos, voiceEditBackspaces(2), "undo 前置：尾删 2 字")
    checkEqual(he.field.state?.text, "你好", "undo 前置：字段已删 2 字")
    // 撤销：折叠光标(2,0) → 无读回 → 粘贴「世界」→ 终验「你好世界」。
    he.input.onPaste = { text, _ in
        if let state = tailField.state, let caret = state.caretUTF16 {
            let units = Array(state.text.utf16)
            let head = String(decoding: units[0..<min(caret, units.count)], as: UTF16.self)
            let rest = String(decoding: units[min(caret, units.count)...], as: UTF16.self)
            tailField.state = FocusedFieldState(
                text: head + text + rest,
                caretUTF16: caret + text.utf16.count,
                selectionLength: 0)
        }
    }
    he.input.pastedTexts.removeAll()
    he.asr.onFinal?("撤销")
    pumpMainRunLoop(0.6)
    checkEqual(he.input.pastedTexts.last, "世界", "undo: 尾删撤销重插被删文本")
    checkEqual(he.field.state?.text, "你好世界", "undo: 尾删撤销字段还原")
    checkEqual(he.sink.timedMessages.last, "voiceTargetedUndoOk", "undo: 尾删撤销成功 toast")
    // 记录已恢复（remaining=你好世界）：尾删 1 字可用。
    he.input.sentKeyCombos.removeAll()
    he.asr.onFinal?("删除")
    pumpMainRunLoop(0.5)
    checkEqual(he.input.sentKeyCombos, voiceEditBackspaces(1), "undo: 尾删后记录恢复可续删")

    // 3) 字段已变化：提示无法撤销、零执行、记录作废（再「撤销」走原语义）。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.asr.onFinal?("把刚才的北京改成上海")
    pumpMainRunLoop(0.6)
    h.field.text = "我去上海上班！"   // 用户手动追加了标点
    h.ops.clear()
    h.asr.onFinal?("撤销")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedUndoChanged",
               "undo: 字段变化 toast")
    checkEqual(h.ops.list, ["state"], "undo: 字段变化零执行（仅判定读）")
    checkEqual(h.field.text, "我去上海上班！", "undo: 字段变化零修改")

    // 4) 超时（测试注入 0.05s 窗）：撤销走原 deleteAll 语义（删掉刚才整句）。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.coordinator.undoWindowOverride = 0.05
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.asr.onFinal?("把刚才的北京改成上海")
    pumpMainRunLoop(0.6)
    h.input.sentKeyCombos.removeAll()
    h.asr.onFinal?("撤销")
    pumpMainRunLoop(0.6)
    checkEqual(h.input.sentKeyCombos, voiceEditBackspaces(6),
               "undo: 超时走原 deleteAll 语义（删刚才整句 6 字）")

    // 5) 整框域编辑撤销：字段还原、lastInjection 不动（preEditRemaining nil）。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "手打开头我去背景上班"
    h.field.selectionLocation = 10
    h.field.selectionLength = 0
    h.asr.onFinal?("把背景改成北京")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "手打开头我去北京上班", "undo 前置：整框替换完成")
    h.ops.clear()
    h.asr.onFinal?("撤销")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "手打开头我去背景上班", "undo: 整框撤销字段还原")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedUndoOk", "undo: 整框撤销成功 toast")
    // lastInjection 未被撤销路径触碰：remaining 仍为原始注入（记录未恢复语义，保持不变）。
    h.input.sentKeyCombos.removeAll()
    h.field.text = "手打开头我去背景上班"
    h.field.selectionLocation = 10
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的上班")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "手打开头我去背景", "undo: 整框撤销后原记录仍可用")
}

// ---- 语音编辑批次 2 交付 C：整框搜索域 + 记录维护三情形 + 光标平移 ----
// 批次 1 验收 C2（注入被手改后替换失败）修复、手打文字可编辑、注入记录
// update/keep/invalidate 三情形、整框追问应答、field_too_long、光标原位平移。

func runVoiceTargetedFieldScopeCoordinatorTests() {
    var noEnter = AppConfig.defaults
    noEnter.autoEnter = false

    // 1) C2 修复：注入被手改（北京→背景 + 前后手打），简写替换落整框成功；
    //    计划时刻锚定不可定位 → 记录不变；其后显式作用域命令按新字段工作。
    var h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "手打开头我去背景上班"
    h.field.selectionLocation = 10
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把背景改成北京")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "手打开头我去北京上班", "fieldScope: C2 手改后整框替换成功")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedReplaced", "fieldScope: C2 成功 toast")
    checkEqual(h.ops.list.first, "state", "fieldScope: 门控读字段（state）")
    check(h.ops.list.contains("select(6,2)"), "fieldScope: C2 选区=整框绝对偏移(6,2)")
    // 记录未更新（不可定位 → 不变）：remaining 仍「我去北京上班」，字段已含该段
    //（P2 唯一出现）→ 显式作用域删除「上班」仍可用。
    h.ops.clear()
    h.asr.onFinal?("删除刚才的上班")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "手打开头我去北京", "fieldScope: 记录不变后续编辑可用")

    // 2) 手打文字（无注入记录）整框删除：无记录 → 整框唯一匹配执行。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.field.text = "手打北京内容"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("删除北京")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "手打内容", "fieldScope: 无记录手打文字整框删除")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedDeleted", "fieldScope: 手打删除成功 toast")

    // 3) 记录维护 update：整框编辑完全落在 remaining 内 → 记录同步映射。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "北京我去北京上班"
    h.field.selectionLocation = 8
    h.field.selectionLength = 0
    h.asr.onFinal?("把第二个北京改成上海")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "北京我去上海上班", "fieldScope: 整框第 2 个替换（域内那个）")
    // remaining 已同步为「我去上海上班」：显式作用域删「上班」工作。
    h.asr.onFinal?("删除刚才的上班")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "北京我去上海", "fieldScope: update 后记录可续编辑")

    // 4) 记录维护 keep：整框编辑完全在锚段外 → 记录不变。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    h.field.text = "北京我去北京上班"
    h.field.selectionLocation = 8
    h.field.selectionLength = 0
    h.asr.onFinal?("把第一个北京改成上海")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "上海我去北京上班", "fieldScope: 整框第 1 个替换（锚段外）")
    h.asr.onFinal?("删除刚才的上班")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "上海我去北京", "fieldScope: keep 后记录不变可续编辑")

    // 5) 记录维护 invalidate：整框编辑跨越锚段边界 → 记录作废。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("上班")
    pumpMainRunLoop(0.1)
    h.field.text = "我去上班了"
    h.field.selectionLocation = 6
    h.field.selectionLength = 0
    h.asr.onFinal?("把上班了改成完毕")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "我去完毕", "fieldScope: 跨界整框替换执行")
    // 记录已作废：2026-12-23 起 field_scope 字段级删除兜底（「删除」= 删光标前 1 字），
    // 不再报 no_injection（键盘平替需求）。
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceEditDeletedChars",
               "fieldScope: invalidate 后字段级尾删兜底")

    // 6) 整框追问应答：无记录、字段 2 处 → 追问（wholeField）→「第二个」执行第 2 处；
    //    应答前字段变化（计数 3）→ 拒绝重说。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除北京")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedClarifyPrompt",
               "fieldScope: 无记录整框多处追问")
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "北京和", "fieldScope: 整框追问应答执行第 2 处")
    check(!h.input.pastedTexts.contains("第二个"), "fieldScope: 整框应答句不上屏")

    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.field.text = "北京和北京"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除北京")
    pumpMainRunLoop(0.3)
    h.field.text = "北京和北京和北京"   // 用户又打了一段：计数 2 → 3
    h.field.selectionLocation = 8
    h.field.selectionLength = 0
    h.asr.onFinal?("第二个")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedClarifyChanged",
               "fieldScope: 整框计数变化拒绝")
    checkEqual(h.field.text, "北京和北京和北京", "fieldScope: 整框计数变化零执行")

    // 7) field_too_long：整框域 >200k → 拒绝（最近注入域不受限）。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.field.text = String(repeating: "字", count: 200_000) + "北京"
    h.field.selectionLocation = h.field.text.utf16.count
    h.field.selectionLength = 0
    h.asr.onFinal?("删除北京")
    pumpMainRunLoop(0.3)
    checkEqual(h.sink.timedMessages.last, "voiceEditFieldTooLong",
               "fieldScope: 超长字段整框拒绝")
    checkEqual(h.field.text.utf16.count, 200_002, "fieldScope: 超长零修改")

    // 8) 光标平移有意变化（P1b）：光标在段首 → 编辑后光标留在原位（批次 1 移到
    //    段末）；末尾追加情形与批次 1 一致已由既有用例覆盖（targeted: 删除完整
    //    调用顺序 select(4,0)）。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("北京")
    pumpMainRunLoop(0.1)
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 2
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把刚才的北京改成杭州")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list,
               ["state", "select(2,2)", "selected", "paste", "select(2,0)", "state"],
               "fieldScope: P1b 光标原位平移（select(2,0)，批次 1 为段末 4——有意变化）")
    checkEqual(h.field.text, "我去杭州上班", "fieldScope: P1b 替换后字段内容")
}

/// targeted 本地对齐兜底（方案 targeted 章）：门控未命中 → 拼音候选 → 本地模型挑选 →
/// 对齐接管或回退普通文本。Fake alignTarget 闭包注入；断言完整执行链与回退语义。
func runVoiceTargetedAlignCoordinatorTests() {
    func enableAlign(_ h: (coordinator: VoiceStickCoordinator, sink: FakeStatusSink,
                           ble: FakeBleServing, input: FakeInput, asr: FakeASR,
                           refiner: FakeRefiner, field: TargetedFieldBox, ops: TargetedOps)) {
        var cfg = AppConfig.defaults
        cfg.voiceEdit.localAlignEnabled = true
        cfg.voiceEdit.localAlignModel = "fake-align-model"
        h.coordinator.updateConfig(cfg)
    }

    // A. 对齐成功：注入「我要去北京看升旗。」→「把分析改成吃烤鸭」（分析不在注入中）
    //    → 模型对齐「升旗」→ 按 targeted 替换执行，字段=「我要去北京看吃烤鸭。」。
    var h = makeTargetedHarness()
    enableAlign(h)
    h.coordinator.alignTarget = { _, asrTarget, _, candidates in
        checkEqual(asrTarget, "分析", "align: 协调器传入 ASR 目标词")
        check(candidates.contains("升旗"), "align: 候选含升旗（真实候选生成）")
        return "升旗"
    }
    h.asr.onFinal?("我要去北京看升旗。")
    pumpMainRunLoop(0.1)
    h.field.text = "我要去北京看升旗。"
    h.field.selectionLocation = 9
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把分析改成吃烤鸭")
    pumpMainRunLoop(0.6)
    check(!h.input.pastedTexts.contains("把分析改成吃烤鸭"), "align: 对齐成功不粘贴指令文本")
    checkEqual(h.ops.list,
               ["state", "state", "select(6,2)", "selected", "paste", "select(10,0)", "state"],
               "align: 对齐接管完整调用顺序（目标=升旗；首个 state=整框存在性门控读）")
    checkEqual(h.field.text, "我要去北京看吃烤鸭。", "align: 对齐替换后字段内容")
    checkEqual(h.input.pastedEnterFlags.last, false, "align: 替换 pressEnter=false")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedReplaced", "align: 成功 toast key")

    // B. 模型答 NONE：回退普通文本（指令文本上屏并成为新注入记录）。
    h = makeTargetedHarness()
    enableAlign(h)
    h.coordinator.alignTarget = { _, _, _, _ in "NONE" }
    h.asr.onFinal?("我要去北京看升旗。")
    pumpMainRunLoop(0.1)
    h.field.text = "我要去北京看升旗。"
    h.field.selectionLocation = 9
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把分析改成吃烤鸭")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list, ["state", "state", "paste"],
               "align: NONE 回退普通文本（state=门控读+回退重入门控读+句号预检读）")
    check(h.input.pastedTexts.contains("把分析改成吃烤鸭"), "align: NONE 时指令按普通文本上屏")

    // C. 模型失败/超时（nil）：同样回退普通文本。
    h = makeTargetedHarness()
    enableAlign(h)
    h.coordinator.alignTarget = { _, _, _, _ in nil }
    h.asr.onFinal?("我要去北京看升旗。")
    pumpMainRunLoop(0.1)
    h.field.text = "我要去北京看升旗。"
    h.field.selectionLocation = 9
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把分析改成吃烤鸭")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list, ["state", "state", "paste"], "align: 失败回退普通文本")
    check(h.input.pastedTexts.contains("把分析改成吃烤鸭"), "align: 失败时指令按普通文本上屏")

    // D. 未启用（local_align_enabled=false）：闭包在场也不走对齐，直接回退。
    h = makeTargetedHarness()
    h.coordinator.alignTarget = { _, _, _, _ in "升旗" }
    h.asr.onFinal?("我要去北京看升旗。")
    pumpMainRunLoop(0.1)
    h.field.text = "我要去北京看升旗。"
    h.field.selectionLocation = 9
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把分析改成吃烤鸭")
    pumpMainRunLoop(0.3)
    checkEqual(h.ops.list, ["state", "paste"], "align: 未启用直接回退")
    check(h.input.pastedTexts.contains("把分析改成吃烤鸭"), "align: 未启用时普通文本上屏")

    // E. 对齐目标不在候选内（模型逃逸）：拒绝接管，回退普通文本。
    h = makeTargetedHarness()
    enableAlign(h)
    h.coordinator.alignTarget = { _, _, _, _ in "火星" }
    h.asr.onFinal?("我要去北京看升旗。")
    pumpMainRunLoop(0.1)
    h.field.text = "我要去北京看升旗。"
    h.field.selectionLocation = 9
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把分析改成吃烤鸭")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list, ["state", "state", "paste"], "align: 枚举外答案拒绝接管回退")
    checkEqual(h.field.text, "我要去北京看升旗。把分析改成吃烤鸭\n", "align: 逃逸时字段=原文+指令（auto_enter）")
}

// ---- 语音编辑批次 1：字段内定位（锚定）协调器级用例 ----
// T1 P1a 句中替换全链路 / T13 句号剥离注入点三处一致 / T14 Electron 三级回退 /
// T15 失败日志 fail_stage/bundle。纯逻辑向量见 VoiceEditAnchorTests。

/// 读取会话历史库最后一行的 injected_text（三处一致断言用；直连 SQLite 只读）。
private func lastInjectedTextFromHistory(dbURL: URL) -> String? {
    var handle: OpaquePointer?
    guard sqlite3_open_v2(dbURL.path, &handle, SQLITE_OPEN_READONLY, nil) == SQLITE_OK,
          let handle else { return nil }
    defer { sqlite3_close(handle) }
    var statement: OpaquePointer?
    guard sqlite3_prepare_v2(
        handle, "SELECT injected_text FROM history ORDER BY rowid DESC LIMIT 1",
        -1, &statement, nil
    ) == SQLITE_OK, let statement else { return nil }
    defer { sqlite3_finalize(statement) }
    guard sqlite3_step(statement) == SQLITE_ROW else { return nil }
    return sqlite3_column_text(statement, 0).map { String(cString: $0) }
}

func runVoiceEditAnchorCoordinatorTests() {
    // T1（P1a 光标前缀锚）句中替换全链路：字段「我去北京上班」，光标停在段尾 4
    // → 定位（P1a）→ 选区(2,2) → 读回 → 粘贴 → 恢复段末光标(4,0) → 终验 → 记录更新。
    var h = makeTargetedHarness()
    var noEnter = AppConfig.defaults
    noEnter.autoEnter = false
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("北京")
    pumpMainRunLoop(0.1)
    // 手工把注入段摆到句中：字段「我去北京上班」、光标在段尾（P1a 语义）。
    h.field.text = "我去北京上班"
    h.field.selectionLocation = 4
    h.field.selectionLength = 0
    h.ops.clear()
    h.asr.onFinal?("把刚才的北京改成杭州")
    pumpMainRunLoop(0.6)
    checkEqual(h.ops.list,
               ["state", "select(2,2)", "selected", "paste", "select(4,0)", "state"],
               "anchor T1: P1a 句中替换完整调用顺序")
    checkEqual(h.field.text, "我去杭州上班", "anchor T1: 句中替换后字段内容")
    checkEqual(h.sink.timedMessages.last, "voiceTargetedReplaced", "anchor T1: 成功 toast key")

    // T5 协调器级：段出现两次且 P1 全 miss → 批次 2 域解析退整框（字段内 2 处 →
    // 追问「第几个」，wholeField 域）；「第一个」应答执行第 1 处。
    // 全新 harness（T1 替换后 remaining=杭州，需注入新段重造双出现场景）。
    h = makeTargetedHarness()
    h.coordinator.updateConfig(noEnter)
    h.asr.onFinal?("北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京很好，我去北京出差"
    h.field.selectionLocation = 11
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.4)
    checkEqual(h.sink.timedMessages.last, "voiceTargetedClarifyPrompt",
               "anchor T5: 锚定歧义退整框追问（批次 2 有意变化）")
    h.asr.onFinal?("第一个")
    pumpMainRunLoop(0.6)
    checkEqual(h.field.text, "很好，我去北京出差", "anchor T5: 第一个应答执行第 1 处")

    // T5b field_scope=false：锚定歧义保持批次 1 anchor_ambiguous toast（回归开关）。
    h = makeTargetedHarness()
    var scopeOff = noEnter
    scopeOff.voiceEdit.fieldScope = false
    h.coordinator.updateConfig(scopeOff)
    h.asr.onFinal?("北京")
    pumpMainRunLoop(0.1)
    h.field.text = "北京很好，我去北京出差"
    h.field.selectionLocation = 11
    h.field.selectionLength = 0
    h.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.4)
    checkEqual(h.sink.timedMessages.last, "voiceEditAnchorAmbiguous",
               "anchor T5b: field_scope=false 保持 anchor_ambiguous toast")

    // T13 句中句号剥离注入点三处一致：注入「今天的天气真是好极了，我们出去玩吧。」到句中（光标后同一逻辑
    // 行还有「尾」）→ 剥成「今天的天气真是好极了，我们出去玩吧」；粘贴文本 / lastInjection / 历史库 injected
    // 三处一致；后续尾删按剥离后记录工作。
    var he = makeVoiceEditHarness()
    var noRefine = noEnter
    noRefine.refineEnabled = false  // 长文本会进精修；本轮只测 midline，关掉精修
    he.coordinator.updateConfig(noRefine)  // autoEnter=false：聚焦注入文本本身
    // 会话历史：装配指向临时文件的 store（不触真实用户库）。
    let historyURL = FileManager.default.temporaryDirectory
        .appendingPathComponent("voicestick_midline_history_\(UUID().uuidString).sqlite")
    let store = SessionHistoryStore(url: historyURL)
    he.coordinator.makeSessionHistoryStore = { _ in store }
    he.field.state = FocusedFieldState(text: "序尾", caretUTF16: 1, selectionLength: 0)
    he.asr.onFinal?("今天的天气真是好极了，我们出去玩吧。")
    pumpMainRunLoop(0.3)
    checkEqual(he.input.pastedTexts.last, "今天的天气真是好极了，我们出去玩吧", "midline: 句中注入剥掉句号")
    checkEqual(lastInjectedTextFromHistory(dbURL: historyURL), "今天的天气真是好极了，我们出去玩吧",
               "midline: 历史库 injected 为剥离后文本")
    // lastInjection 一致：尾删 2 字按剥离后记录工作（字段=序+今天的天气真是好极了，我们出去玩吧+尾，光标段尾）。
    he.field.state = FocusedFieldState(text: "序今天的天气真是好极了，我们出去玩吧尾", caretUTF16: 18, selectionLength: 0)
    he.input.sentKeyCombos.removeAll()
    he.asr.onFinal?("删除最后两个字")
    pumpMainRunLoop(0.3)
    checkEqual(he.input.sentKeyCombos, voiceEditBackspaces(2),
               "midline: 尾删按剥离后 remainingText 工作（P1a 命中）")

    // 非句中（光标在字段末尾）→ 不剥。
    he = makeVoiceEditHarness()
    he.coordinator.updateConfig(noRefine)
    he.field.state = FocusedFieldState(text: "序", caretUTF16: 1, selectionLength: 0)
    he.asr.onFinal?("今天的天气真是好极了，我们出去玩吧。")
    pumpMainRunLoop(0.3)
    checkEqual(he.input.pastedTexts.last, "今天的天气真是好极了，我们出去玩吧。", "midline: 非句中不剥句号")

    // 读不到字段（不可验证应用）→ 原样注入，不处理。
    he = makeVoiceEditHarness()
    he.coordinator.updateConfig(noRefine)
    he.field.state = nil
    he.asr.onFinal?("今天的天气真是好极了，我们出去玩吧。")
    pumpMainRunLoop(0.3)
    checkEqual(he.input.pastedTexts.last, "今天的天气真是好极了，我们出去玩吧。", "midline: 字段不可读原样注入")

    // 配置关闭（midline_strip_period=false）→ 原样注入。
    he = makeVoiceEditHarness()
    var stripOff = noRefine
    stripOff.midlineStripPeriod = false
    he.coordinator.updateConfig(stripOff)
    he.field.state = FocusedFieldState(text: "序尾", caretUTF16: 1, selectionLength: 0)
    he.asr.onFinal?("今天的天气真是好极了，我们出去玩吧。")
    pumpMainRunLoop(0.3)
    checkEqual(he.input.pastedTexts.last, "今天的天气真是好极了，我们出去玩吧。", "midline: 配置关闭不剥")

    // 裸句号句中注入不剥（与标点独词输入的交叉修复：单独说「句号」→ 注入文本恰为
    // 「。」）：句中位置（光标后同一逻辑行还有「尾」）、配置开，句号之前无实际内容
    // → 必然是刻意注入的标点，原样注入（旧行为剥成空串，什么都没插进去）。
    he = makeVoiceEditHarness()
    he.coordinator.updateConfig(noEnter)
    he.field.state = FocusedFieldState(text: "序尾", caretUTF16: 1, selectionLength: 0)
    he.asr.onFinal?("。")
    pumpMainRunLoop(0.3)
    checkEqual(he.input.pastedTexts.last, "。", "midline: 裸句号句中注入不剥（标点独词「句号」）")
    checkEqual(he.input.pastedTexts.count, 1, "midline: 裸句号恰注入一次")

    // T14 Electron 三级回退：首读 nil → 设置 AXManualAccessibility 后二次读成功 →
    // 功能恢复；同一 bundle 第二轮不再设置（缓存生效）。
    he = makeVoiceEditHarness()
    var axCfg = noEnter
    axCfg.voiceEdit.unverifiedSeconds = 0  // 第二轮读不到时不得盲删（auto 窗口关闭）
    he.coordinator.updateConfig(axCfg)
    var axEnabled = false
    let goodState = FocusedFieldState(text: "你好世界", caretUTF16: 4, selectionLength: 0)
    he.coordinator.readFocusedFieldState = { axEnabled ? goodState : nil }
    var enableCalls = 0
    he.coordinator.enableFocusedAppManualAccessibility = {
        enableCalls += 1
        axEnabled = true
        return true
    }
    he.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    he.input.sentKeyCombos.removeAll()
    he.asr.onFinal?("删除")  // 首读 nil → enable → 二次读成功 → P1c 计划 → 退格 1
    pumpMainRunLoop(0.3)
    checkEqual(he.input.sentKeyCombos, voiceEditBackspaces(1),
               "anchor T14: AX 回退后功能恢复（退格 1）")
    checkEqual(enableCalls, 1, "anchor T14: 设置成功路径 enable 恰一次")
    // 第二轮（同 bundle，模拟 AX 再次读不到）：缓存生效不重复设置 → 按不可验证拒绝。
    axEnabled = false
    he.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    he.input.sentKeyCombos.removeAll()
    he.asr.onFinal?("删除")
    pumpMainRunLoop(0.3)
    checkEqual(enableCalls, 1, "anchor T14: 同 bundle 第二轮不再设置（缓存）")
    checkEqual(he.input.sentKeyCombos.count, 0, "anchor T14: 缓存后读不到零退格")

    // T15 失败日志行：fail_stage/bundle/code 字段存在（Fake 日志收集）。field_scope
    // 关（批次 1 语义）：开时该场景会走交付 D 光标前降级而非 field_mismatch。
    he = makeVoiceEditHarness()
    var t15Config = noEnter
    t15Config.voiceEdit.fieldScope = false
    he.coordinator.updateConfig(t15Config)
    var failLines: [String] = []
    he.coordinator.voiceEditLog = { failLines.append($0) }
    he.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    he.field.state = FocusedFieldState(text: "背景世界", caretUTF16: 4, selectionLength: 0)
    he.input.sentKeyCombos.removeAll()
    he.asr.onFinal?("删除")  // 整段全 miss → field_mismatch（stage=anchor）
    pumpMainRunLoop(0.3)
    check(failLines.contains {
        $0.contains("fail_stage=anchor") && $0.contains("bundle=com.test.app")
            && $0.contains("code=field_mismatch")
    }, "anchor T15: 尾删失败日志含 fail_stage/bundle/code")
    // targeted 通道同样打日志（field_scope=false 下 anchor_ambiguous 样本——
    // field_scope 开时锚定歧义已被域解析吸收为整框追问，不再打该失败码）。
    var ht = makeTargetedHarness()
    var htScopeOff = noEnter
    htScopeOff.voiceEdit.fieldScope = false
    ht.coordinator.updateConfig(htScopeOff)
    var targetedLines: [String] = []
    ht.coordinator.voiceEditLog = { targetedLines.append($0) }
    ht.asr.onFinal?("北京")
    pumpMainRunLoop(0.1)
    ht.field.text = "北京很好，我去北京出差"
    ht.field.selectionLocation = 11
    ht.field.selectionLength = 0
    ht.asr.onFinal?("删除刚才的北京")
    pumpMainRunLoop(0.4)
    check(targetedLines.contains {
        $0.contains("fail_stage=anchor") && $0.contains("bundle=com.test.app")
            && $0.contains("code=anchor_ambiguous")
    }, "anchor T15: targeted anchor_ambiguous 失败日志（field_scope=false）")
}

func runRemoteVoiceEditCoordinatorTests() {
    // 2026-12-23 ToDesk 远控：AX 读不到被控端字段 → 剪贴板探针 state → 删除能出 verified 计划；
    // targeted 替换走整字段重写（全选 → 粘贴终态全文）。
    var h = makeTargetedHarness()
    h.coordinator.frontmostAppBundleID = { "com.youqu.todesk.mac" }
    h.asr.onFinal?("我去北京上班")
    pumpMainRunLoop(0.1)
    checkEqual(h.input.pastedTexts.count, 1, "远控 targeted: 普通输入注入一次")

    let field = h.field
    field.text = "我去北京上班"
    field.selectionLocation = 6
    field.selectionLength = 0
    // ToDesk 主控窗口的 AX 只暴露主控窗口本身，读不到被控端字段（voice_edit ax_manual=0）
    h.coordinator.readFocusedFieldState = { nil }
    h.coordinator.probeRemoteFocusedFieldState = {
        field.selectionLocation = field.text.utf16.count
        field.selectionLength = 0
        return FocusedFieldState(text: field.text, caretUTF16: field.text.utf16.count,
                                 selectionLength: 0)
    }
    h.coordinator.selectAllRemoteFocusedField = {
        field.selectionLocation = 0
        field.selectionLength = field.text.utf16.count
    }
    h.input.sentKeyCombos.removeAll()
    h.input.pastedTexts.removeAll()
    h.sink.timedMessages.removeAll()
    h.ops.clear()

    h.asr.onFinal?("把刚才的北京改成上海")
    pumpMainRunLoop(3.0)
    checkEqual(field.text, "我去上海上班", "远控 targeted: 替换后字段全文")
    checkEqual(h.input.pastedTexts.last, "我去上海上班",
               "远控 targeted: 全字段重写粘贴终态文本")
    check(h.sink.timedMessages.contains("voiceTargetedReplaced"),
          "远控 targeted: 替换成功 toast")
    check(!h.sink.timedMessages.contains("voiceTargetedVerifyUnavailable"),
          "远控 targeted: 不再 verify_unavailable")

    // 2026-12-23 三轮：远控选区 → 说「删除」→ 走 selectionDeleteEligible 的删选区
    // 分支（一次 Backspace；不是先 Cmd+A 探全字段把选区毁掉）。
    var hs = makeVoiceEditHarness()
    hs.coordinator.frontmostAppBundleID = { "com.youqu.todesk.mac" }
    hs.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    hs.field.state = nil
    var selectionProbeCalls = 0
    hs.coordinator.probeRemoteFocusedFieldState = {
        selectionProbeCalls += 1
        return RemoteDesktopClipboard.selectedFieldState(text: "世界")
    }
    hs.input.sentKeyCombos.removeAll()
    hs.sink.timedMessages.removeAll()
    hs.asr.onFinal?("删除")
    pumpMainRunLoop(0.4)
    checkEqual(hs.input.sentKeyCombos, voiceEditBackspaces(1),
               "远控选区：删除走删选区一次退格")
    check(hs.sink.timedMessages.contains("voiceEditDeletedSelection"),
          "远控选区：删选区成功 toast")
    checkEqual(selectionProbeCalls, 1, "远控选区：探针一次（选区快路径）")

    // 普通新文本：不调探针；选区保留给 Cmd+V 自然覆盖。
    var ht = makeVoiceEditHarness()
    ht.coordinator.frontmostAppBundleID = { "com.youqu.todesk.mac" }
    ht.asr.onFinal?("你好世界")
    pumpMainRunLoop(0.1)
    ht.field.state = nil
    var normalProbeCalls = 0
    ht.coordinator.probeRemoteFocusedFieldState = {
        normalProbeCalls += 1
        return RemoteDesktopClipboard.selectedFieldState(text: "世界")
    }
    ht.input.pastedTexts.removeAll()
    ht.asr.onFinal?("新的内容")
    pumpMainRunLoop(0.1)
    checkEqual(ht.input.pastedTexts.last, "新的内容",
               "远控选区：新文本照常粘贴（Cmd+V 自然覆盖选区）")
    checkEqual(normalProbeCalls, 0, "远控选区：普通文本输入不调探针，不毁选区")
}

func runVoiceEditFieldScopeKeyboardTests() {
    // ---- 2026-12-23 键盘平替：字数量放开、前面 N 句、整框删除确认 ----
    checkEqual(VoiceEditParser.parse("删除100个字", maxChars: 999)?.action,
               .deleteLastChars(100), "fieldScope: 100 字显式数量放开")
    check(VoiceEditParser.parse("删除100个字", maxChars: 20) == nil,
          "fieldScope: 普通 maxChars=20 仍拒绝")
    checkEqual(VoiceEditParser.parse("删除前面三句话")?.action,
               .deleteFirstSentences(3), "fieldScope: 删除前面三句话")
    checkEqual(VoiceEditParser.parse("把前面三句话删掉")?.action,
               .deleteFirstSentences(3), "fieldScope: 把前面三句话删掉")
    checkEqual(VoiceEditParser.parse("删除最后三句话")?.action,
               .deleteLastSentences(3), "fieldScope: 最后三句话不受影响")
    check(VoiceEditParser.isWholeFieldClearPhrase("删除全部"), "fieldScope: 删除全部是整框清除")
    checkEqual(VoiceEditParser.parse("清空全部")?.action, .deleteAll, "fieldScope: 清空全部也识别为 deleteAll")
    check(!VoiceEditParser.isWholeFieldClearPhrase("删除刚才的"), "fieldScope: 删除刚才的 不是整框清除")
    check(VoiceEditParser.isFieldClearConfirmPhrase("确认"), "fieldScope: 确认短语")
    check(VoiceEditParser.isFieldClearCancelPhrase("取消"), "fieldScope: 取消短语")
    checkEqual(VoiceEditParser.leadingSentenceGraphemeCount("你好。世界！再见", sentences: 2), 6,
               "fieldScope: 开头 2 句 grapheme 数")

    let four = "第一句。第二句。第三句。第四句。"
    let lead = VoiceEditFieldScopePlanner.plan(action: .deleteFirstSentences(3),
        fieldText: four, caretUTF16: four.utf16.count, maxChars: 999)
    checkEqual(lead?.charCount, 12, "fieldScope: 开头 3 句=12 grapheme")
    checkEqual(lead?.newFieldText, "第四句。", "fieldScope: 开头 3 句后剩第四句")
    checkEqual(lead?.backspaceCount, 0, "fieldScope: 开头句删除不走退格")
    let tail100 = VoiceEditFieldScopePlanner.plan(action: .deleteLastChars(100),
        fieldText: String(repeating: "字", count: 150), caretUTF16: 150, maxChars: 999)
    checkEqual(tail100?.backspaceCount, 100, "fieldScope: 100 字计划 100 退格")
    checkEqual(tail100?.newFieldText, String(repeating: "字", count: 50), "fieldScope: 100 字后余 50")
    let mid = VoiceEditFieldScopePlanner.plan(action: .deleteLastChars(2),
        fieldText: "abcde", caretUTF16: 3, maxChars: 999)
    checkEqual(mid?.newFieldText, "ade", "fieldScope: 光标前 2 字（不删光标后）")

    // 1) 无 lastInjection：字段级尾删（「删除两个字」），可连续「删除」不再 noInjection。
    var h = makeTargetedHarness()
    h.field.text = "一二三四五"
    h.field.selectionLocation = 5
    h.field.selectionLength = 0
    h.asr.onFinal?("删除两个字")
    pumpMainRunLoop(0.5)
    checkEqual(h.field.text, "一二三", "fieldScope: 无记录删两个字生效")
    checkEqual(h.sink.timedMessages.last, "voiceEditDeletedChars", "fieldScope: 字删成功 toast")
    h.asr.onFinal?("删除")
    pumpMainRunLoop(0.5)
    checkEqual(h.field.text, "一二", "fieldScope: 记录清空后再说删除仍删字段末字")

    // 2) 删除 100 个字（超过旧 max_chars=20）：field_scope 放开到字段。
    var h2 = makeTargetedHarness()
    h2.field.text = String(repeating: "字", count: 150)
    h2.field.selectionLocation = 150
    h2.field.selectionLength = 0
    h2.asr.onFinal?("删除100个字")
    pumpMainRunLoop(2.0)
    checkEqual(h2.field.text.count, 50, "fieldScope: 删除100个字后余 50")
    checkEqual(h2.input.sentKeyCombos.count, 100, "fieldScope: 100 个字发 100 退格")

    // 3) 删除前面三句话：全选 → 粘贴新字段文本 → 读回验证。
    var h3 = makeTargetedHarness()
    h3.field.text = four
    h3.field.selectionLocation = four.utf16.count
    h3.field.selectionLength = 0
    let f3 = h3.field
    h3.coordinator.selectAllRemoteFocusedField = {
        f3.selectionLocation = 0
        f3.selectionLength = f3.text.utf16.count
    }
    h3.asr.onFinal?("删除前面三句话")
    pumpMainRunLoop(1.0)
    checkEqual(h3.field.text, "第四句。", "fieldScope: 删除前面三句话执行")
    checkEqual(h3.sink.timedMessages.last, "voiceEditDeletedLeadingSentences",
               "fieldScope: 开头句删除 toast")

    // 4) 删除全部 → 只挂起确认，不删除；说「确认」→ 全选退格清空。
    var h4 = makeTargetedHarness()
    h4.field.text = "全部内容。"
    h4.field.selectionLocation = h4.field.text.utf16.count
    h4.field.selectionLength = 0
    let f4 = h4.field
    h4.coordinator.selectAllRemoteFocusedField = {
        f4.selectionLocation = 0
        f4.selectionLength = f4.text.utf16.count
    }
    h4.asr.onFinal?("删除全部")
    pumpMainRunLoop(0.2)
    checkEqual(h4.field.text, "全部内容。", "fieldScope: 删除全部先不删")
    checkEqual(h4.sink.timedMessages.last, "voiceEditFieldClearConfirm", "fieldScope: 删除全部要求确认")
    h4.asr.onFinal?("确认")
    pumpMainRunLoop(0.4)
    checkEqual(h4.field.text, "", "fieldScope: 确认后清空整框")
    checkEqual(h4.sink.timedMessages.last, "voiceEditFieldCleared", "fieldScope: 清空成功 toast")

    // 5) 删除全部 → 取消 → 不删。
    var h5 = makeTargetedHarness()
    h5.field.text = "ABC"
    h5.field.selectionLocation = 3
    h5.field.selectionLength = 0
    h5.asr.onFinal?("删除全部")
    pumpMainRunLoop(0.2)
    h5.asr.onFinal?("取消")
    pumpMainRunLoop(0.2)
    checkEqual(h5.field.text, "ABC", "fieldScope: 取消后不删")
    checkEqual(h5.sink.timedMessages.last, "voiceEditFieldClearCancelled", "fieldScope: 取消 toast")
}

func runShortUtterancePunctuationTests() {
    // 2026-12-23：短句/短语不带尾随标点（上海。→上海）。
    checkEqual(ShortUtterancePunctuation.strippingTrailingPunctuation("上海。"), "上海", "短句：去句号")
    checkEqual(ShortUtterancePunctuation.strippingTrailingPunctuation("上海"), "上海", "短句：无标点不变")
    checkEqual(ShortUtterancePunctuation.strippingTrailingPunctuation("你好！"), "你好", "短句：去叹号")
    checkEqual(ShortUtterancePunctuation.strippingTrailingPunctuation("hello."), "hello", "短句：英文句号")
    checkEqual(ShortUtterancePunctuation.strippingTrailingPunctuation("上海……"), "上海", "短句：去省略号")
    checkEqual(ShortUtterancePunctuation.strippingTrailingPunctuation("。"), "。", "单标点独词保留")
    checkEqual(ShortUtterancePunctuation.strippingTrailingPunctuation("？！"), "？！", "标点串保留")
    let long = "这是一句超过十二个字的长句子，末尾应该保留句号。"
    checkEqual(ShortUtterancePunctuation.strippingTrailingPunctuation(long), long, "长句不剥句号")
    checkEqual(ShortUtterancePunctuation.strippingTrailingPunctuation("上海。天气"), "上海。天气",
               "末尾不是标点 → 不动内部句号")

    var h = makeVoiceEditHarness()
    h.asr.onFinal?("上海。")
    pumpMainRunLoop(0.1)
    checkEqual(h.input.pastedTexts.last, "上海", "短句自动化：ASR final 上海。 注入 上海")
}
