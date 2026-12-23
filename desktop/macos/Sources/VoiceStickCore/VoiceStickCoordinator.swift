import Foundation

public final class VoiceStickCoordinator {
    private enum PendingPasteState {
        case idle
        case waitingToPaste(text: String)
        case paused(text: String)

        var isIdle: Bool {
            if case .idle = self {
                return true
            }
            return false
        }
    }

    private enum MainInputState {
        case ready
        case recording(sessionID: UInt32, peripheralID: UUID, startedAt: Date)
        case finalizing(sessionID: UInt32, peripheralID: UUID, startedAt: Date?)
        case pendingConfirmation(peripheralID: UUID)
        case pausedConfirmation(peripheralID: UUID)
        case error(peripheralID: UUID?)

        var sessionID: UInt32? {
            switch self {
            case .recording(let sessionID, _, _), .finalizing(let sessionID, _, _):
                return sessionID
            case .ready, .pendingConfirmation, .pausedConfirmation, .error:
                return nil
            }
        }

        var peripheralID: UUID? {
            switch self {
            case .recording(_, let peripheralID, _),
                 .finalizing(_, let peripheralID, _),
                 .pendingConfirmation(let peripheralID),
                 .pausedConfirmation(let peripheralID):
                return peripheralID
            case .error(let peripheralID):
                return peripheralID
            case .ready:
                return nil
            }
        }

        var startedAt: Date? {
            switch self {
            case .recording(_, _, let startedAt):
                return startedAt
            case .finalizing(_, _, let startedAt):
                return startedAt
            case .ready, .pendingConfirmation, .pausedConfirmation, .error:
                return nil
            }
        }

        var isRecording: Bool {
            if case .recording = self {
                return true
            }
            return false
        }

        var isFinalizing: Bool {
            if case .finalizing = self {
                return true
            }
            return false
        }

        var isBusy: Bool {
            if case .ready = self {
                return false
            }
            return true
        }
    }

    private final class SubtitleCycle {
        let peripheralID: UUID
        let deviceID: String?
        let sessionID: UInt32
        let startedAt: Date
        let oggMuxer = OggOpusMuxer(sampleRate: 16_000, channels: 1)
        let debugAudioRecorder: any VoiceStickDebugRecordServing
        var asr: any ASRClient
        var receivedAudioFrames = 0
        var bufferedOggChunks: [Data] = []
        var asrStarted = false
        var sentFinalAudioChunk = false
        var finishedFinalText = false
        var waitingForAudioEnd = false
        var audioEndTimeoutTimer: Timer?

        init(peripheralID: UUID, deviceID: String?, sessionID: UInt32,
             config: AppConfig, asr: any ASRClient,
             makeDebugRecorder: @escaping (AppConfig) -> any VoiceStickDebugRecordServing) {
            self.peripheralID = peripheralID
            self.deviceID = deviceID
            self.sessionID = sessionID
            self.startedAt = Date()
            self.asr = asr
            self.debugAudioRecorder = makeDebugRecorder(config)
        }

        var duration: TimeInterval {
            Date().timeIntervalSince(startedAt)
        }

        deinit {
            audioEndTimeoutTimer?.invalidate()
        }
    }

    private struct SubtitleCycleKey: Hashable {
        let peripheralID: UUID
        let sessionID: UInt32
    }

    private var config: AppConfig
    // N1 切5：成员类型换协议（VoiceStickCore/StatusSink.swift），类向 Core 迁移第一步。
    private let statusController: VoiceStickStatusSink
    // N1 切5 第二步：BLE 成员换协议（VoiceStickCore/BleServing.swift），具体类外置注入。
    private let ble: any VoiceStickBleServing
    // N1 切5：ASR 工厂外置注入（工厂构造 App 实现留 App）。
    private let makeAsr: (AppConfig) -> any ASRClient
    // N1 切5 闸3/4：精修与翻译同样闭包注入（具体客户端留 App 合规）。
    private let makeRefiner: (AppConfig) -> any RefinerServing
    private let makeDebugRecorder: (AppConfig) -> any VoiceStickDebugRecordServing
    private let makeTranslator: (AppConfig) -> any TranslatorServing
    private var asr: any ASRClient
    private var translator: any TranslatorServing
    private var refiner: any RefinerServing
    /// 前台应用追踪（三期按键映射按前台应用切换的注入点；AppDelegate 启动时装配，
    /// v1 协调器暂不消费，app 级覆盖落地后由按键映射 resolve 使用）。
    // N1 切5 闸5：AppKit 原语闭包注入——协调器入 Core 前置（Core 不得 import AppKit）。
    public var openExternalURL: ((URL) -> Void)?
    public var presentUpgradeAlertUI: ((URL, String) -> Void)?
    public var isProcessTrusted: (() -> Bool)?
    // N1 闸6b：单点本地化键闭包（L10nKey 为 App 枚举，原样键串入闭包）。
    public var trText: ((String) -> String)?
    // ---- 会话历史（用户数据飞轮 P0-3，Typeless 方案 P0-1）----
    /// 会话历史存储工厂：AppDelegate 装配（系统 SQLite 打开闭包）；nil（默认，
    /// 测试不落盘）= 关闭记录。打开/迁移失败由工厂返回 nil，记录降级停用，
    /// 绝不阻塞识别主链路。
    public var makeSessionHistoryStore: ((URL) -> SessionHistoryStore?)?
    /// 用户数据文件目录覆盖（纠错对/热词候选两个 JSON 的落盘位置）：生产为 nil
    ///（真实 config 目录），FSM/预算类真实协调器测试必须注入会话级临时目录——
    /// 否则测试挖掘会污染真实用户数据，甚至让后续测试被精确命中改写对误拦截
    ///（2026-10-15 教训：FSM 精修用例把「长长长…」→「精修结果」写进真实
    /// correction_pairs.json，预算边界用例随后被精确命中跳过精修而转红）。
    public var userDataDirectoryOverride: URL?
    /// 焦点字段文本读取闭包（编辑追踪用，App 侧 AX 实现；nil=编辑追踪停用）。
    /// 隐私约束：仅用于与本次注入文本做区间 diff，读取内容不落库、不打日志。
    public var readFocusedFieldText: (() -> String?)?
    /// 焦点字段状态读取闭包（语音编辑 L1 校验用：字段全文 + 光标 UTF-16 偏移 +
    /// 选区长度；App 侧 AX 实现，nil=不可验证）。隐私约束同 readFocusedFieldText：
    /// 字段全文只在内存参与校验，不落库、不上传、不写日志内容。
    public var readFocusedFieldState: (() -> FocusedFieldState?)?
    /// 2026-12-23 远控窗口字段探针（ToDesk 等）：macOS AX 只能看到主控窗口，
    /// 读不到被控端字段/光标。App 层用「Cmd+A → Cmd+C → 读本机剪贴板 → Cmd+End」
    /// 读出字段全文并把光标置于文末，返回合成 FocusedFieldState（caret=UTF-16 长度、
    /// selectionLength=0）；失败/非远控返回 nil。必须只在语音编辑指令轮调用。
    public var probeRemoteFocusedFieldState: (() -> FocusedFieldState?)?
    /// 远控窗口全选（targeted 整字段重写路径用）：App 层发带真实修饰键事件的 Cmd+A。
    public var selectAllRemoteFocusedField: (() -> Void)?
    /// targeted 编辑平台出口（App 侧 AX 实现）：设置焦点字段选区（UTF-16
    /// location+length，只写选区不写 Value），成功返回 true；nil/失败 = 平台能力
    /// 不可用时按不可验证拒绝（targeted 恒 verified，严禁盲改）。
    public var writeTargetedSelection: ((Int, Int) -> Bool)?
    /// targeted 本地对齐兜底（App 层注入；返回候选之一、"NONE" 或 nil=失败/超时）。
    /// 在后台队列调用，实现必须线程安全且自带超时；详见 attemptLocalAlignOrFallback。
    public var alignTarget: ((_ command: String, _ asrTarget: String,
                              _ remainingText: String, _ candidates: [String]) -> String?)?
    /// targeted 编辑平台出口（App 侧 AX 实现）：读回当前实际选中文本；nil = 不可验证。
    /// 隐私约束：读回内容只与目标词逐字比对，不落库、不写日志。
    public var readTargetedSelectedText: (() -> String?)?
    /// Electron/Chromium 手动无障碍兜底（App 侧 AX 实现，批次 1 交付 D）：对前台
    /// 应用设 AXManualAccessibility=true（读 attr → false/不可读才设，3 参
    /// AXUIElementSetAttributeValue 直调），成功返回 true。nil = 平台不支持。
    public var enableFocusedAppManualAccessibility: (() -> Bool)?
    /// 语音编辑失败日志钩子（默认 NSLog；测试注入收集断言 fail_stage/bundle 字段）。
    /// 内容纪律：只记长度/锚点种类/UTF-16 偏移/结果码，不记文本内容。
    public var voiceEditLog: ((String) -> Void)?
    /// 测试注入：追问有效窗覆盖（nil = 默认 20s；CoordinatorFsmTests 超时用例用）。
    public var clarificationTimeoutOverride: TimeInterval?
    /// 测试注入：上下文撤销时间窗覆盖（nil = 默认 30s；批次 2 交付 E 用例用）。
    public var undoWindowOverride: TimeInterval?
    /// 前台应用 bundle id 闭包（App 场景分域用，App 侧 NSWorkspace 实现；nil=不分工
    /// 桶，全部落全局桶）。只取 bundle id，不读窗口内容。
    public var frontmostAppBundleID: (() -> String?)?
    private var sessionHistoryStore: SessionHistoryStore?
    /// 最近一次落库的会话历史行 ID（编辑追踪回填锚点）。
    private var lastSessionHistoryID: String?
    /// 进行中会话的历史草稿（finishWithFinalText 建立、finishWithRefinedText 落库）。
    private struct PendingSessionHistory {
        let id: String
        let createdAt: Int64
        let deviceID: String?
        let asrProvider: String?
        let mode: String
        let rawAsr: String
        let duration: Double?
        let hotwordsSent: String?
    }
    private var pendingSessionHistory: PendingSessionHistory?
    /// 本会话精确命中应用的改写对（P3 反馈环锚点：确认保留 → recall+1，取消清空）。
    private var appliedCorrectionPair: CorrectionPair?
    /// 编辑追踪进行态（Typeless P0-2：注入后追踪用户修改；generation 防迟到回调）。
    private struct EditTrackingSession {
        let historyID: String
        let injectedText: String
        var attempts: Int
    }
    private var editTrackingSession: EditTrackingSession?
    private var editTrackingGeneration = 0
    /// 追踪窗口参数：8s 首读（给粘贴/应用切换留时间），之后每 10s 一读，最多 5 读（~48s）。
    private let kEditTrackingFirstDelay: TimeInterval = 8
    private let kEditTrackingRetryDelay: TimeInterval = 10
    private let kEditTrackingMaxAttempts = 5
    /// 语音编辑：最近一次文本注入记录（方案 §6.1）。只保留最近一次（新注入覆盖），
    /// 文本仅内存保存、不落库；remainingText 每成功删除一次后更新。
    private struct LastInjection {
        let text: String
        var remainingText: String
        let injectedAt: Date
        var pressedEnter: Bool
        let appID: String?
    }
    private var lastInjection: LastInjection?
    /// 语音编辑代际：新注入覆盖记录时 +1；targeted 异步收尾只认同代（防旧回调覆盖
    /// 新注入的记录）。
    private var voiceEditGeneration = 0
    /// 批次 2 交付 B：追问「第几个」的 pending——targeted 目标多处时存下命令与域，
    /// 下一句是序数应答（第N个/倒数/最后/裸数字）则吞轮直接执行；20 秒有效。
    /// 清除时机：执行完成、取消、超时、任何新注入（completePendingPaste）、任何
    /// 其他语音编辑指令、前台应用变化（应答时判定）、updateConfig。
    private struct PendingVoiceEditClarification {
        let command: VoiceTargetedCommand
        let domain: VoiceTargetedDomainKind
        let occurrenceCount: Int
        let appBundleID: String?
        let createdAt: Date
        /// 建立时的语音编辑代际（新注入即失效）。
        let generation: Int
    }
    private var pendingClarification: PendingVoiceEditClarification?
    /// 追问有效窗（秒）：用户看到提示后开口说「第二个」的余量。
    private let kVoiceEditClarificationTimeout: TimeInterval = 20

    /// 2026-12-23：「删除全部」→ 挂起等「确认」。只说删除全部绝不直接清框。
    private struct PendingFieldClear {
        let appBundleID: String?
        let createdAt: Date
        let generation: Int
    }
    private var pendingFieldClear: PendingFieldClear?
    private let kFieldClearConfirmTimeout: TimeInterval = 20
    /// 批次 2 交付 E：上下文撤销记录——最近一次成功语音编辑（targeted 替换/删除、
    /// 尾删）的编辑后字段快照与还原区间。「撤销/撤回(刚才的)」在 30 秒内、同前台
    /// 应用、且当前字段全文 == postEditFieldText（严格相等，宁拒勿错）时执行还原；
    /// 不满足则走原 deleteAll 语义。只支持一级撤销；撤销本身不可再撤销。
    private struct LastVoiceEdit {
        /// 编辑终验通过时的字段全文（严格相等比对基准）。
        let postEditFieldText: String
        /// 编辑后区间起点（UTF-16；删除类为折叠点）。
        let editStartUTF16: Int
        /// 编辑后区间长度（= 插入文本长度；删除类 0）。
        let editLengthUTF16: Int
        /// 编辑写入的文本（替换类=替换词；删除类=""——读回确认用）。
        let insertedText: String
        /// 还原时粘贴的原文本（targeted=目标词；尾删=被删文本）。
        let originalText: String
        /// 还原成功后恢复的 lastInjection.remainingText（nil=不恢复）。
        let preEditRemainingText: String?
        let appBundleID: String?
        let createdAt: Date
        let generation: Int
    }
    private var lastVoiceEdit: LastVoiceEdit?
    /// 上下文撤销时间窗（秒）。
    private let kVoiceEditUndoWindow: TimeInterval = 30
    /// targeted 编辑终验等待时长：给目标应用消化 一次 Backspace / 一次粘贴 的时间
    /// （InputInjector.paste 剪贴板恢复窗口同为 0.2s 量级）。
    private let kVoiceTargetedVerifyDelay: TimeInterval = 0.2
    /// targeted 选区读回与终验的重试节拍：Chromium 系目标（Electron/浏览器）的 AX
    /// 选区与光标写入经 renderer 异步生效，写入后立即读回会拿到写入前的旧值
    /// （2026-10-29 实测：粘贴填充的字段写选区后即刻读回恒为空串——targeted 必然
    /// 误判「读回不符」放弃；原生应用同步生效，首次读回即中、零重试）。轮询只追加
    /// 读操作，不改字段状态；耗尽才走拒绝路径。
    private let kVoiceTargetedReadbackPollDelays: [TimeInterval] = [0.03, 0.06, 0.12, 0.2]
    /// 终验轮询节拍（在 kVoiceTargetedVerifyDelay 之后）：动作本体（Cmd+V 粘贴/退格）
    /// 在 Chromium 系目标同样异步落地，2026-10-31 实测 0.6s 窗仍读到动作前旧文本
    /// （同长替换误判「结果未确认」并连锁失效记录）——总窗加长到 ≈2.7s 覆盖粘贴
    /// 落地时延；窗末按内容分类：仍是动作前文本（未落地）→ 记录保留只提示，
    /// 真不符才失效记录。
    private let kVoiceTargetedVerifyPollDelays: [TimeInterval] = [0.1, 0.2, 0.4, 0.8, 1.0]
    /// 语音编辑退格注入串行队列（方案 §7.1：后台注入 + 约 12ms 节拍，不阻塞主线程）。
    private let voiceEditInjectionQueue = DispatchQueue(label: "com.voicestick.voice-edit.backspace")
    // N1 闸9：FSM 只读快照（runner 断言用；状态枚举保持 private 不外泄）。
    public var fsmSnapshot: String {
        "main=\(mainInputState) pendingPaste=\(pendingPasteState) "
            + "subtitleCycles=\(subtitleCycles.count)"
    }
    private let subtitleController: any VoiceStickSubtitleServing
    private let oggMuxer = OggOpusMuxer(sampleRate: 16_000, channels: 1)
    /// ASR 前 RNNoise 人声增强（config.audio_noise_suppression 开启时按会话创建；
    /// 仅主输入路径，字幕路径 PoC 阶段不覆盖）。
    private var audioEnhancer: AudioEnhancer?
    /// 增强失败回退透传的节流日志标记（每会话最多打一条）。
    private var audioEnhancerFallbackLogged = false
    private let inputInjector: any VoiceStickInputServing
    private let firmwareManifestClient = FirmwareManifestClient()
    private var debugAudioRecorder: any VoiceStickDebugRecordServing
    /// 增强开启时的「增强前」配对记录器（落 `<名>.raw.ogg`，与主记录器共享
    /// 时间戳基名），供 audio_lab 前后对比；增强关闭时不启动、零开销。
    private var rawDebugAudioRecorder: any VoiceStickDebugRecordServing
    private let rawOggMuxer = OggOpusMuxer(sampleRate: 16_000, channels: 1)
    /// BLE 音频帧 seq 缺口实测（会话内累计，写侧车 droppedFrames）。
    private var audioSeqGapTracker = AudioSeqGapTracker()
    /// 当前会话音频来源（会话启动时按触发按键 source + 设备类解析，决定
    /// DebugAudio 前缀 VS-/VG-/RC- 与侧车 source 字段）。
    private var currentSessionSource: AudioSessionSource = .stickMic
    private let minimumRecordingDuration: TimeInterval = 0.5
    private let audioEndTimeout: TimeInterval = 1.0
    // ---- 精修预算与短文本跳过（B2/B3；常量先硬编码，是否提 config 字段留作后续）----
    /// 精修首 token 预算：到点仍无 token 判端点卡死，取消精修回退原文。
    private let kRefineFirstTokenBudget: TimeInterval = 2.5
    /// 精修总预算地板：短文本封顶 5s。
    private let kRefineTotalBudgetFloor: TimeInterval = 5.0
    /// 精修总预算按输入 utf8 字节伸缩的单价（25ms/字节，351B ≈ 8.8s）。
    private let kRefineTotalBudgetPerByte: TimeInterval = 0.025
    /// 短文本跳过精修的去空白字符阈值（字符数非字节；实测 12B 短句精修也要 1.2s+，
    /// 收益极低，直接粘贴原文）。
    private let kRefineMinChars = 12
    /// 录音中音频帧静默看门狗：录音态下超过该时长没有任何音频帧，视为设备侧
    /// 音频链路已死（2026-10-11 实证：tx 通道卡住后桌面端永远等不到 audio_end/
    /// button_up，会话悬挂 77s 直到 ASR 服务端报错）。到点即按 audio_end 收尾，
    /// 无帧时走 "No audio frames from device" 快速失败，不再无限等待。
    private let recordingInactivityTimeout: TimeInterval = 3.0
    private let firmwareManifestCacheDuration: TimeInterval = 24 * 60 * 60

    private var mainInputState = MainInputState.ready
    private var receivedAudioFrames = 0
    private var bufferedOggChunks: [Data] = []
    private var asrStarted = false
    private var sentFinalAudioChunk = false
    private var pastedFinalText = false
    private var waitingForAudioEnd = false
    private var audioEndTimeoutTimer: Timer?
    private var recordingInactivityTimer: Timer?
    private var firstAudioFrameAt: Date?
    private var lastAudioFrameAt: Date?
    private var pendingPasteState = PendingPasteState.idle
    private var lastRecoverableText: String?
    private var lastRecoverablePeripheralID: UUID?
    private var pairedDeviceIDs: [String]
    private var firmwareInfoByDeviceID: [String: DeviceFirmwareInfo] = [:]
    private var latestFirmwareManifest: FirmwareManifest?
    private var lastFirmwareManifestCheckAt: Date?
    private var firmwareManifestCheckInFlight = false
    private var firmwareManifestRefreshTimer: Timer?
    private var pendingFirmwareUpdatePromptDeviceIDs: Set<String> = []
    // A15：gateway_keymap 分片回执的未完成累计（seq0 起攒，more=false 收口）。
    private var keymapReportPending: [GatewayKeymapRoute] = []
    // 网关键长按连发（对齐 Windows gateway_repeater_）：gateway_key 按下沿首发 +
    // 登记，抬起沿清除，定时器 poll 到点按 ButtonsSettings 节拍重复注入。
    private var gatewayRepeater = RemoteButtonRepeater(timing: .init(
        delayMs: ButtonsSettings.defaultRepeatDelayMs,
        intervalMs: ButtonsSettings.defaultRepeatIntervalMs
    ))
    private var gatewayRepeatTimer: Timer?
    private var errorRecoveryToken = 0
    private var isShowingASRError = false
    private var subtitleCycles: [SubtitleCycleKey: SubtitleCycle] = [:]
    private var activeSubtitleSessions: [UUID: UInt32] = [:]

    // MARK: 编码器/敲击交互状态（对齐 Windows 协调器同名字段组）

    /// tap 注入节流锚点（两次方向键注入最短间隔 500ms）。
    private var lastTapInjectAt: Date?
    /// 编码器旋转快慢分档测速估计器（EWMA，全局单例；换设备时重置冷启动）。
    private var encoderSpeedEstimator = EncoderRotateSpeedEstimator()
    private var lastEncoderRotateDeviceID: String?
    /// 快速甩动注入一次后进入停转锁定，直到静默 250ms 停稳才恢复识别。
    private var encoderRotateLockout = false
    private var lastEncoderRotateEventAt: Date?
    /// 慢速旋转延迟判定挂起段（decide_window 内累计，到期/换向/加速冲刷）。
    private var encoderPendingActive = false
    private var encoderPendingCCW = false
    private var encoderPendingSteps: UInt32 = 0
    private var encoderPendingStartedAt = Date.distantPast
    private var encoderPendingPeripheralID: UUID?
    /// decide_window 到期冲刷定时器（pending 激活时 30ms 周期运行）。
    private var encoderRotateTimer: Timer?

    /// 进行中的流式精修取消令牌（finishWithFinalText 建立新流前先 cancel 旧的）。
    private var refinementCancelToken: RefineCancelToken?
    /// B2 精修预算定时器：首 token 预算（首个 onToken 到达即失效）+ 总预算（全程 armed）。
    /// 仅主线程创建/失效；触发回调二次校验令牌身份，悬挂定时器误触发为无害 no-op。
    private var refineFirstTokenTimer: Timer?
    private var refineTotalTimer: Timer?
    /// 热词使用统计（hotword_usage.json，懒加载；仅主线程读写）。
    private var hotwordUsageStore: HotwordUsageStore?

    // ---- 体感鼠标状态（对齐 Windows air_mouse_active_devices_/air_mouse_states_）----
    /// 每设备运动学状态（速度 v + 相对角度 theta + 最近 omega 采样与时间戳）。
    private struct AirMouseDeviceState {
        var kin = AirMouseKinState()
        var lastOmegaX: Double = 0
        var lastOmegaY: Double = 0
        var lastOmegaAt = Date()
        var thetaX: Double = 0
        var thetaY: Double = 0
    }
    private var airMouseActiveDevices: Set<String> = []
    private var airMouseStates: [String: AirMouseDeviceState] = [:]
    private var airMouseTimer: Timer?
    /// tick 周期 ~60Hz（对齐 Windows kAirMouseTickInterval=16ms，WM_TIMER 驱动）。
    private static let airMouseTickInterval: TimeInterval = 16.0 / 1000.0
    /// omega 超龄视为静止（固件 ~50Hz 上报；≥3× 帧周期容忍抖动与偶发丢帧，绝不误触发归零）。
    private static let airMouseOmegaStaleAge: TimeInterval = 0.080
    /// theta 积分上限（防异常累积）与 angle/omega 归零死区（对齐 Windows 常量）。
    private static let airMouseMaxTheta: Double = 100.0
    private static let airMouseAngleDeadzone: Double = 0.5
    private static let airMouseOmegaDeadzone: Double = 2.0

    public var onFirmwareUpdatePrompt: ((String, String, String, Bool) -> Void)?
    /// 注入路径发现无辅助功能权限（AppDelegate 接此回调弹引导窗；悬浮窗提示由协调器自带节流）。
    public var onAccessibilityPermissionMissing: (() -> Void)?
    /// power_log 分片 / power_mgmt 事件（deviceID 寻址；AppDelegate 转发到电量监测窗口）。
    public var onPowerLogFragment: ((String, PowerLogFragment) -> Void)?
    public var onPowerMgmtEvent: ((String, PowerMgmtEvent) -> Void)?

    public init(config: AppConfig, statusController: VoiceStickStatusSink,
         ble: any VoiceStickBleServing,
         makeAsr: @escaping (AppConfig) -> any ASRClient,
         makeTranslator: @escaping (AppConfig) -> any TranslatorServing,
         makeRefiner: @escaping (AppConfig) -> any RefinerServing,
         inputInjector: any VoiceStickInputServing,
         subtitleController: any VoiceStickSubtitleServing,
         makeDebugRecorder: @escaping (AppConfig) -> any VoiceStickDebugRecordServing) {
        self.config = config
        self.statusController = statusController
        self.pairedDeviceIDs = config.pairedDeviceIDs
        self.ble = ble
        self.makeAsr = makeAsr
        self.makeTranslator = makeTranslator
        self.makeRefiner = makeRefiner
        self.inputInjector = inputInjector
        self.subtitleController = subtitleController
        subtitleController.setFontSize(config.subtitleFontSize)
        self.makeDebugRecorder = makeDebugRecorder
        self.asr = makeAsr(config)
        self.translator = makeTranslator(config)
        self.refiner = makeRefiner(config)
        self.debugAudioRecorder = makeDebugRecorder(config)
        self.rawDebugAudioRecorder = makeDebugRecorder(config)
        // 小米遥控器接入：paired_device 条目表注入（实时读最新 config，配对/遗忘
        // 即时生效）；同款注入方式见 BleCentral.pairedDevicesProvider 注释。
        ble.pairedDevicesProvider = { [weak self] in self?.config.pairedDevices ?? [] }
        // 注入权限兜底：无辅助功能权限时 CGEvent 被静默丢弃，转悬浮窗提示 + 引导弹窗。
        inputInjector.onAccessibilityPermissionMissing = { [weak self] in
            self?.handleAccessibilityPermissionMissing()
        }
    }

    /// 透传：按 RC deviceID 解析 ATVV 会话参数（见 BleCentral.xiaomiOptionsResolver）。
    public func setXiaomiOptionsResolver(_ resolver: @escaping (String) -> XiaomiAtvvSession.Options) {
        ble.xiaomiOptionsResolver = resolver
    }

    /// 透传：F5 抑制锚点（AppDelegate 事件钩子读取；写入在 BleCentral 回调线程）。
    public var xiaomiMicOpenAnchor: XiaomiMicOpenAnchor {
        ble.micOpenAnchor
    }

    /// 透传：BLE 连接集变化（AppDelegate 的 F5 suppressor 门控挂在上面）。
    public var onConnectionChange: (([ConnectedVoiceStickDevice]) -> Void)?

    public func start() {
        ble.onConnectionChange = { [weak self] connectedDevices in
            guard let self else { return }
            self.statusController.setConnectedDevices(connectedDevices)
            self.cancelActiveCycleIfDeviceDisconnected()
            self.refreshFirmwareAvailability()
            if !connectedDevices.isEmpty {
                self.statusController.setStatus("Ready")
                self.ble.sendInteractionMode(self.config.interactionMode)
                self.ble.sendShowIMUDebug(self.config.showIMUDebug)
                // 设备交互/编码器设置按设备覆盖：逐台取其有效配置单播（无覆盖设备收到
                // 全局默认值，与旧广播行为等价）。小米遥控器无 IMU/敲击/编码器硬件，跳过
                // （对齐 Windows 连接回调；BLE 层另有按类门控兜底）。
                for device in connectedDevices where device.deviceClass == .stickS3 {
                    self.sendDeviceInteractionSettings(deviceID: device.deviceID)
                    // 网关模式（P2）：就绪即上报主机名（P1 目标表命名）+ 推送按键路由
                    //（幂等重发，配置漂移自愈；对齐 Windows PublishConnections 路径）。
                    self.pushGatewayConfig(deviceID: device.deviceID)
                }
            } else {
                self.statusController.setStatus(self.pairedDeviceIDs.isEmpty ? "Pair a VoiceStick" : "Ready")
            }
            self.onConnectionChange?(connectedDevices)
        }

        // 控制特征就绪补推（网关 P1 闭环的送达保证）：didConnect 时刻 onConnectionChange
        // 里的交互设置/网关下发会因 controlCharacteristics 未就绪全部被丢弃（真机日志
        // gateway_keymap_set 182/182 skipped、就绪后无重发 ⇒ 固件永远收不到本机路由表
        // 与目标名）。就绪回调只在 StickS3 控制特征分支触发，幂等重发交互设置 + 网关
        // 目标名/路由表；与 onConnectionChange 路径重叠时多发一轮亦无害。
        ble.onControlChannelReady = { [weak self] deviceID in
            guard let self else { return }
            self.sendDeviceInteractionSettings(deviceID: deviceID)
            self.pushGatewayConfig(deviceID: deviceID)
        }

        ble.onStateEvent = { [weak self] peripheralID, event in
            self?.handleStateEvent(event, peripheralID: peripheralID)
        }

        // power_log 分片与 power_mgmt 事件透传（电量监测窗口经 AppDelegate 消费；
        // 窗口未开时丢弃，对齐 Windows）。
        ble.onPowerLogFragment = { [weak self] peripheralID, fragment in
            guard let self, let deviceID = self.deviceID(for: peripheralID) else { return }
            self.onPowerLogFragment?(deviceID, fragment)
        }
        ble.onPowerMgmtEvent = { [weak self] peripheralID, event in
            guard let self, let deviceID = self.deviceID(for: peripheralID) else { return }
            self.onPowerMgmtEvent?(deviceID, event)
        }

        ble.onAudioFrame = { [weak self] peripheralID, frame in
            self?.handleAudioFrame(frame, peripheralID: peripheralID)
        }

        // 体感鼠标 motion 帧（state_tx 0x11，~50Hz）：仅更新 omega/积分 theta，
        // 光标位移由 airMouseTick 统一驱动（对齐 Windows HandleMotionEvent/AirMouseTick 分工）。
        ble.onMotionFrame = { [weak self] peripheralID, frame in
            self?.handleMotionFrame(frame, peripheralID: peripheralID)
        }

        configureASRCallbacks()
        ble.start()
        checkFirmwareUpdatesIfNeeded(force: false, showErrors: false)
        startFirmwareManifestRefreshTimer()
    }

    deinit {
        audioEndTimeoutTimer?.invalidate()
        firmwareManifestRefreshTimer?.invalidate()
        encoderRotateTimer?.invalidate()
        airMouseTimer?.invalidate()
        cancelRefineBudgetTimers()
    }

    public func updateConfig(_ config: AppConfig) {
        let wasRecognizing = asrStarted || mainInputState.isBusy || isWaitingForFinalText || !subtitleCycles.isEmpty
        if wasRecognizing {
            asr.onPartial = nil
            asr.onSegment = nil
            asr.onFinal = nil
            asr.onError = nil
            asr.onUpgradeURL = nil
            asr.cancel()
            cancelStreamingRefinement()
            for cycle in subtitleCycles.values {
                cycle.asr.cancel()
                cycle.debugAudioRecorder.discard()
            }
            subtitleCycles.removeAll()
            activeSubtitleSessions.removeAll()
            mainInputState = .ready
            pendingPasteState = .idle
            debugAudioRecorder.discard()
            rawDebugAudioRecorder.discard()
            statusController.hideOverlay()
            subtitleController.hideAll()
            sendUIStateForActiveDevice("ready")
            finishRecognitionCycle()
        }

        self.config = config
        subtitleController.setFontSize(config.subtitleFontSize)
        // 配置变化清追问 pending 与撤销锚点（批次 2 交付 B/E：任何 updateConfig 都
        // 使等待/撤销上下文失效）。
        pendingClarification = nil
        lastVoiceEdit = nil
        // 语音编辑记录清理（方案 §6.1）：关闭功能或当前输出目标不是 focused_app 时
        // 旧注入记录不再有安全作用域，清掉避免误删。清理同时递增代际：在途 targeted
        // 终验回调（0.2s 窗口）只认同代，避免对已被配置清掉的记录弹旧成功 toast。
        if !config.voiceEdit.enabled || outputProfile(for: activeDeviceID).target != .focusedApp {
            lastInjection = nil
            voiceEditGeneration += 1
        }
        // 网关键连发节拍热更（按键映射对话框保存路径）。
        gatewayRepeater.setTiming(.init(
            delayMs: config.buttonsSettings(for: activeXiaomiDeviceID).repeatDelayMs,
            intervalMs: config.buttonsSettings(for: activeXiaomiDeviceID).repeatIntervalMs
        ))
        ble.sendInteractionMode(config.interactionMode)
        ble.sendShowIMUDebug(config.showIMUDebug)
        // 编码器/交互设置按设备覆盖：对已连接 StickS3 逐台取其有效配置单播
        // （对齐 Windows UpdateConfig；小米遥控器跳过）。
        for deviceID in ble.connectedStickDeviceIDs() {
            sendDeviceInteractionSettings(deviceID: deviceID)
            // 按键映射配置变化 → 重发网关路由（主机名不变不重报；对齐 Windows
            // OnSettingsChanged 重发路径）。
            pushGatewayKeymapRoutes(deviceID: deviceID)
        }
        debugAudioRecorder = makeDebugRecorder(config)
        rawDebugAudioRecorder = makeDebugRecorder(config)
        asr = makeAsr(config)
        translator = makeTranslator(config)
        refiner = makeRefiner(config)
        configureASRCallbacks()

        if pairedDeviceIDs != config.pairedDeviceIDs {
            updatePairedDeviceIDs(config.pairedDeviceIDs)
        } else if isShowingASRError {
            recoverFromASRError()
        } else if wasRecognizing {
            statusController.setStatus("Ready")
        }
    }

    private func configureASRCallbacks() {
        asr.onPartial = { [weak self] text in
            let queued = LatencyTrace.now()
            DispatchQueue.main.async {
                guard let self else { return }
                let ran = LatencyTrace.now()
                self.statusController.showPartial(text, deviceID: self.activeDeviceID)
                if self.shouldSendPartialToDevice() {
                    self.sendUIStateForActiveDevice("thinking", text: text)
                }
                LatencyTrace.emit("ui",
                                  "stage=partial sid=\(LatencyTrace.currentSession) "
                                  + "wait_ms=\(LatencyTrace.f(LatencyTrace.delta(from: queued, to: ran))) "
                                  + "total_ms=\(LatencyTrace.f(LatencyTrace.delta(from: queued, to: LatencyTrace.now())))")
            }
        }

        asr.onSegment = { [weak self] segment in
            DispatchQueue.main.async {
                self?.handleDefiniteSegment(segment)
            }
        }

        asr.onFinal = { [weak self] text in
            let queued = LatencyTrace.now()
            DispatchQueue.main.async {
                let ran = LatencyTrace.now()
                LatencyTrace.emit("ui",
                                  "stage=final sid=\(LatencyTrace.currentSession) "
                                  + "wait_ms=\(LatencyTrace.f(LatencyTrace.delta(from: queued, to: ran)))")
                self?.finishWithFinalText(text)
                LatencyTrace.emit("ui",
                                  "stage=final_paste sid=\(LatencyTrace.currentSession) "
                                  + "total_ms=\(LatencyTrace.f(LatencyTrace.delta(from: queued, to: LatencyTrace.now())))")
            }
        }

        asr.onError = { [weak self] message in
            DispatchQueue.main.async {
                self?.finishWithASRError(message)
            }
        }

        asr.onUpgradeURL = { [weak self] url, message in
            DispatchQueue.main.async {
                self?.presentASRUpgradeAlert(url: url, message: message)
            }
        }
    }

    private func configureSubtitleASRCallbacks(for cycle: SubtitleCycle) {
        let peripheralID = cycle.peripheralID
        let sessionID = cycle.sessionID
        cycle.asr.onPartial = { [weak self] text in
            let queued = LatencyTrace.now()
            DispatchQueue.main.async {
                guard
                    let self,
                    let cycle = self.subtitleCycle(peripheralID: peripheralID, sessionID: sessionID),
                    self.canUpdateOverlayForSubtitleCycle(peripheralID: peripheralID, sessionID: sessionID)
                else { return }
                let ran = LatencyTrace.now()
                self.statusController.showPartial(text, deviceID: cycle.deviceID)
                if self.shouldSendSubtitlePartialToDevice(cycle) {
                    self.ble.sendUIState("thinking", text: text, to: peripheralID)
                }
                LatencyTrace.emit("ui",
                                  "stage=subtitle_partial sid=\(LatencyTrace.currentSession) "
                                  + "wait_ms=\(LatencyTrace.f(LatencyTrace.delta(from: queued, to: ran))) "
                                  + "total_ms=\(LatencyTrace.f(LatencyTrace.delta(from: queued, to: LatencyTrace.now())))")
            }
        }
        cycle.asr.onSegment = { [weak self] segment in
            DispatchQueue.main.async {
                guard self?.isActiveSubtitleCycle(peripheralID: peripheralID, sessionID: sessionID) == true else {
                    return
                }
                self?.handleSubtitleDefiniteSegment(segment, peripheralID: peripheralID)
            }
        }
        cycle.asr.onFinal = { [weak self] text in
            let queued = LatencyTrace.now()
            DispatchQueue.main.async {
                let ran = LatencyTrace.now()
                LatencyTrace.emit("ui",
                                  "stage=subtitle_final sid=\(LatencyTrace.currentSession) "
                                  + "wait_ms=\(LatencyTrace.f(LatencyTrace.delta(from: queued, to: ran)))")
                self?.finishSubtitleCycleWithFinalText(
                    peripheralID: peripheralID,
                    sessionID: sessionID,
                    text: text
                )
            }
        }
        cycle.asr.onError = { [weak self] message in
            DispatchQueue.main.async {
                self?.finishSubtitleCycleWithError(
                    peripheralID: peripheralID,
                    sessionID: sessionID,
                    message: message
                )
            }
        }
        cycle.asr.onUpgradeURL = { [weak self] url, _ in
            DispatchQueue.main.async {
                self?.openExternalURL?(url)
            }
        }
    }

    public func updatePairedDeviceIDs(_ deviceIDs: [String]) {
        pairedDeviceIDs = deviceIDs
        // 配对/遗忘由 AppDelegate 先落盘；此处从磁盘刷新配对条目，
        // 否则 ble.pairedDevicesProvider 读到的是启动时的旧快照，
        // RC 设备（靠 paired_device 条目反查 UUID 重连）在重启前永远连不上。
        config.pairedDevices = AppConfig.load().pairedDevices
        // forget 后设备会断开重连：清理残留体感态，避免拦截重连后的主键录音（对齐 Windows）。
        clearAirMouseForInactiveDevices(reason: "forget")
        statusController.setPairedDeviceIDs(deviceIDs)
        statusController.setConnectedDevices([])
        statusController.setStatus(deviceIDs.isEmpty ? "Pair a VoiceStick" : "Ready")
        ble.updatePairedDeviceIDs(deviceIDs)
    }

    public func updateFirmware(from url: URL, for deviceID: String,
                        progress: @escaping (FirmwareUpdateProgress) -> Void,
                        completion: @escaping (Result<Void, Error>) -> Void) {
        do {
            let image = try Data(contentsOf: url)
            ble.updateFirmware(image: image, for: deviceID, progress: progress) { result in
                DispatchQueue.main.async {
                    completion(result)
                }
            }
        } catch {
            completion(.failure(error))
        }
    }

    public func cancelFirmwareUpdate() {
        ble.cancelFirmwareUpdate()
    }

    /// power_log 命令下发（电量监测窗口；对齐 Windows VoiceStickCoordinator::SendPowerLogCommand）。
    public func sendPowerLogCommand(deviceID: String, payload: Data) {
        ble.sendPowerLogCommand(payload, to: deviceID)
    }

    public func checkFirmwareUpdatesNow() {
        checkFirmwareUpdatesIfNeeded(force: true, showErrors: true)
    }

    public func checkFirmwareAfterPairing(deviceID: String) {
        pendingFirmwareUpdatePromptDeviceIDs.insert(deviceID)
        checkFirmwareUpdatesIfNeeded(force: true, showErrors: false)
        refreshFirmwareAvailability()
    }

    // MARK: - Wi-Fi provisioning + COS OTA (protocol.md "Wi-Fi Provisioning & COS OTA")
    // 控制帧经既有 control_rx 写出；密码只在内存里拼一次 JSON，不进日志。
    public func provisionWifi(ssid: String, password: String, for deviceID: String) {
        let payload = BleProtocol.wifiProvisionPayload(ssid: ssid, password: password)
        ble.sendStickControlPayload(payload, label: "wifi_provision", deviceID: deviceID)
    }

    public func updateFirmwareViaWifi(for deviceID: String,
                                      manifestURL: String = BleProtocol.defaultWifiManifestURL) {
        let payload = BleProtocol.wifiOtaPayload(manifestURL: manifestURL)
        ble.sendStickControlPayload(payload, label: "wifi_ota", deviceID: deviceID)
    }

    public func requestWifiStatus(for deviceID: String) {
        ble.sendStickControlPayload(BleProtocol.wifiStatusRequestPayload(),
                                    label: "wifi_status_request", deviceID: deviceID)
    }

    public func clearWifiCredentials(for deviceID: String) {
        ble.sendStickControlPayload(BleProtocol.wifiClearPayload(),
                                    label: "wifi_clear", deviceID: deviceID)
    }

    public func updateFirmwareFromLatest(for deviceID: String,
                                  progress: @escaping (FirmwareUpdateProgress) -> Void,
                                  completion: @escaping (Result<Void, Error>) -> Void) {
        guard let manifest = latestFirmwareManifest else {
            completion(.failure(FirmwareManifestClient.FirmwareManifestError.invalidResponse))
            return
        }

        firmwareManifestClient.downloadOTA(from: manifest) { [weak self] result in
            DispatchQueue.main.async {
                guard let self else { return }
                switch result {
                case .success(let image):
                    self.ble.updateFirmware(image: image, for: deviceID, progress: progress) { result in
                        DispatchQueue.main.async {
                            completion(result)
                        }
                    }
                case .failure(let error):
                    completion(.failure(error))
                }
            }
        }
    }

    private func handleStateEvent(_ event: StateEvent, peripheralID: UUID) {
        switch event.event {
        case "device_info":
            if let hardware = event.hardware, let firmwareVersion = event.firmwareVersion {
                NSLog("Connected VoiceStick hardware=\(hardware) firmware=\(firmwareVersion)")
            }
            updateDeviceFirmwareInfo(event: event, peripheralID: peripheralID)
        case "encoder_status":
            if let present = event.encoderPresent, let deviceID = deviceID(for: peripheralID) {
                statusController.setDeviceEncoderPresent(deviceID, present: present)
            }
        case "battery_status":
            if let level = event.batteryLevel, let deviceID = deviceID(for: peripheralID) {
                statusController.setDeviceBattery(
                    deviceID,
                    level: level,
                    charging: event.batteryCharging ?? false,
                    usbPowered: event.batteryUsbPowered ?? false
                )
            }
        case "button_down":
            if event.button == "primary" && event.source == "encoder" {
                handleEncoderButtonDown(event, peripheralID: peripheralID)
            } else {
                handleButtonDown(event, peripheralID: peripheralID)
            }
        case "button_up":
            if event.button == "primary" && event.source == "encoder" {
                handleEncoderButtonUp(event, peripheralID: peripheralID)
            } else {
                handleButtonUp(event, peripheralID: peripheralID)
            }
        case "button_click":
            if event.button == "primary" && event.source == "encoder" {
                handleEncoderButtonClick(event, peripheralID: peripheralID)
            } else {
                handleButtonClick(event, peripheralID: peripheralID)
            }
        case "button_double_click":
            if event.button == "primary" && event.source == "encoder" {
                handleEncoderButtonDoubleClick(event, peripheralID: peripheralID)
            } else {
                handleButtonDoubleClick(event, peripheralID: peripheralID)
            }
        case "tap":
            handleTapEvent(event, peripheralID: peripheralID)
        case "encoder_rotate":
            handleEncoderRotate(event, peripheralID: peripheralID)
        case "gateway_status":
            // 网关模式小帧（信息性）。Windows 用它抑制「直连遥控器 ATVV」；macOS
            // 无直连 ATVV 路径，仅记日志。老固件不发此事件，缺席即未知。
            if let mode = event.gatewayMode {
                NSLog("gateway status dev=\(deviceID(for: peripheralID) ?? "unknown") mode=\(mode)")
            }
        case "gateway_key":
            handleGatewayKey(event)
        case "proto_info":
            // D9：设备协议版本——出界告警（把「未来升级静默不兼容」变成日志可见）。
            let proto = event.proto ?? -1
            let minProto = event.minProto ?? -1
            if proto < BleProtocol.kProtocolMinVersion || proto > BleProtocol.kProtocolVersion {
                NSLog("WARNING: device proto=\(proto) min=\(minProto) out of supported range [\(BleProtocol.kProtocolMinVersion),\(BleProtocol.kProtocolVersion)]")
            } else {
                NSLog("device proto=\(proto) min=\(minProto) (supported)")
            }
        case "gateway_keymap":
            // A15：分片回执（seq/more，protocol.md）——攒到 more=false 才当完整表。
            if event.accumulateKeymap(into: &keymapReportPending) {
                let routes = keymapReportPending.map { "\($0.key)=\($0.route)" }
                    .joined(separator: ", ")
                NSLog("gateway keymap report (\(keymapReportPending.count) keys): " + routes)
                keymapReportPending.removeAll()
            }
        case "wifi_status":
            // Wi-Fi 配网状态（protocol.md「Wi-Fi Provisioning & COS OTA」）。
            // 当前 macOS UI 尚无 Wi-Fi 面板；先把状态落到统一日志供验收/排障。
            NSLog("wifi status dev=\(deviceID(for: peripheralID) ?? "unknown") " +
                  "state=\(event.wifiState ?? "unknown") ssid=\(event.wifiSsid ?? "") " +
                  "ip=\(event.wifiIp ?? "") rssi=\(event.wifiRssi.map(String.init) ?? "-") " +
                  "last_error=\(event.wifiLastError ?? "") radio_on=\(event.wifiRadioOn.map(String.init) ?? "-") " +
                  "pending=\(event.wifiPending.map(String.init) ?? "-")")
        case "wifi_ota_status":
            NSLog("wifi ota status dev=\(deviceID(for: peripheralID) ?? "unknown") " +
                  "state=\(event.wifiOtaState ?? "unknown") pct=\(event.wifiOtaPct ?? -1) " +
                  "version=\(event.wifiOtaVersion ?? "") error=\(event.wifiOtaError ?? "")")
        default:
            break
        }
    }

    private func handleButtonDoubleClick(_ event: StateEvent, peripheralID: UUID) {
        guard event.button == "primary" else { return }
        NSLog("Double-click detected on VS-\(deviceID(for: peripheralID) ?? "unknown"), sending Enter")

        cancelActiveSessionsForDoubleClick(peripheralID: peripheralID)

        injectDoubleClickAction(peripheralID: peripheralID)

        // 回到就绪状态。
        ble.sendUIState("ready", to: peripheralID)
        mainInputState = .ready
        statusController.setStatus("Ready")
    }

    /// 双击注入动作：StickS3 主键双击恒为 Enter（核心交互）；小米语音键双击（A 级）
    /// 按按键映射处置——原生=Enter / 禁用=不注入 / 按键=KeySpec 注入，解析失败回落
    /// Enter（对齐 HID 拦截层语义）。
    private func injectDoubleClickAction(peripheralID: UUID) {
        guard ble.deviceClass(for: peripheralID) == .xiaomiRemote2Pro,
              let deviceID = deviceID(for: peripheralID) else {
            inputInjector.sendEnter()
            return
        }
        let mapping = config.buttonsSettings(for: deviceID).mapping(for: .voiceDoubleClick)
        switch mapping.action {
        case .native:
            inputInjector.sendEnter()
        case .disabled:
            NSLog("xiaomi voice double-click disabled by mapping on \(deviceID)")
        case .key:
            guard let spec = KeySpec.parse(mapping.key) else {
                NSLog("xiaomi voice double-click key invalid: \"\(mapping.key)\" on \(deviceID), fallback to Enter")
                inputInjector.sendEnter()
                return
            }
            inputInjector.sendKeyCombo(spec)
        }
    }

    // ---- 网关模式（P2，Doc/Plan/xiaomi-gateway-p2-macos.md）----

    /// 本机「电脑名称」（对齐 Windows ComputerName 语义）：localizedName 优先，
    /// 回退 hostname。规整与 23 字节截断在 GatewaySupport.targetInfoName。
    private static var localHostName: String {
        Host.current().localizedName ?? ProcessInfo.processInfo.hostName
    }

    /// 活跃小米遥控器（首个配对 RC 条目，对齐 Windows active_rc 取法）：路由下发与
    /// gateway_key 消费共用其按键映射；无配对 RC 时回落全局默认。
    private var activeXiaomiDeviceID: String? {
        config.pairedDevices.first {
            $0.hardware == PairedDeviceEntry.hardwareXiaomiRemote2Pro
        }?.deviceID
    }

    /// 连接就绪即上报主机名 + 推送按键路由（幂等）。
    private func pushGatewayConfig(deviceID: String) {
        if let name = GatewaySupport.targetInfoName(Self.localHostName) {
            ble.sendStickControlPayload(
                BleProtocol.gatewayTargetInfoPayload(name: name),
                label: "gateway_target_info '\(name)'", deviceID: deviceID
            )
        } else {
            NSLog("gateway target info skipped (empty host name) dev=VS-\(deviceID)")
        }
        pushGatewayKeymapRoutes(deviceID: deviceID)
    }

    /// 按本机按键映射逐键下发路由（macOS 语义见 GatewaySupport.routes：可映射键
    /// 一律 software——原生=桌面自然键注入；power native → passthrough、有映射 →
    /// software；volume_mute → passthrough。key_map 是固件 NVS 全局态，两端各自
    /// 连接时重发 = 当前活跃目标的配置生效）。
    private func pushGatewayKeymapRoutes(deviceID: String) {
        let settings = config.buttonsSettings(for: activeXiaomiDeviceID)
        for route in GatewaySupport.routes(for: settings) {
            ble.sendStickControlPayload(
                BleProtocol.gatewayKeymapSetPayload(key: route.key, route: route.route),
                label: "gateway_keymap_set \(route.key)=\(route.route)", deviceID: deviceID
            )
        }
    }

    /// 网关软件路由键消费（对齐 Windows OnGatewayKey）：按下沿首发注入 + 登记连发，
    /// 抬起沿清除连发；重复注入由连发定时器按 ButtonsSettings 节拍驱动（对齐 Windows
    /// gateway_repeater_）。映射取活跃 RC 的配置——与路由下发同源，保证「路由为
    /// software 的键必能在此被消费」。禁用键吞掉；native 按 naturalSpec 注入等价自然键
    /// （2026-10-12：macOS 系统级 HID 会话不可用，原生语义由桌面实现，见
    /// GatewaySupport.routes 语义修正）；power 已可映射（2026-10-19），native 的
    /// power 路由为 passthrough 不会到达这里；仅 volume_mute（桌面无映射面）忽略防误注入。
    private func handleGatewayKey(_ event: StateEvent) {
        guard let keyName = event.gatewayKey else { return }
        guard let button = RemoteButton(rawValue: keyName) else {
            NSLog("gateway key \(keyName) not mappable on macOS, ignored")
            return
        }
        if event.gatewayPressed == true {
            handleGatewayKeyDown(button)
        } else {
            if gatewayRepeater.release(button) {
                NSLog("gateway key \(keyName) repeat stop")
            }
            syncGatewayRepeatTimer()
        }
    }

    /// 网关键按下沿：解析映射（key=KeySpec / native=naturalSpec），首发注入并登记
    /// 连发 hold；禁用或解析失败不登记（无连发）。
    private func handleGatewayKeyDown(_ button: RemoteButton) {
        let mapping = config.buttonsSettings(for: activeXiaomiDeviceID).mapping(for: button)
        guard let spec = gatewaySpec(for: button, mapping: mapping) else {
            if mapping.action == .disabled {
                NSLog("gateway key \(button.rawValue) disabled by mapping, swallowed")
            } else {
                NSLog("gateway key \(button.rawValue) invalid key spec \"\(mapping.key)\", ignored")
            }
            return
        }
        NSLog("gateway key \(button.rawValue) -> inject \(spec.displayText)")
        inputInjector.sendKeyCombo(spec)
        if gatewayRepeater.press(button, atMs: XiaomiMicOpenAnchor.nowMs()) {
            NSLog("gateway key \(button.rawValue) repeat armed " +
                  "delay=\(config.buttonsSettings(for: activeXiaomiDeviceID).repeatDelayMs)ms " +
                  "interval=\(config.buttonsSettings(for: activeXiaomiDeviceID).repeatIntervalMs)ms")
            syncGatewayRepeatTimer()
        }
    }

    /// 映射 → 注入规格：key 动作解析 KeySpec（失败 nil），native 动作取桌面等价
    /// 自然键（无等价语义的键如 menu/tv/power 返回 nil），disabled 一律 nil。
    private func gatewaySpec(for button: RemoteButton, mapping: ButtonMapping) -> KeySpec? {
        switch mapping.action {
        case .key:
            return KeySpec.parse(mapping.key)
        case .native:
            return GatewaySupport.naturalSpec(for: button)
        case .disabled:
            return nil
        }
    }

    // MARK: - 网关键长按连发定时器

    /// hold 存在性 ↔ 连发定时器开关联动（30ms 粒度；到期判定走绝对 deadline）。
    private func syncGatewayRepeatTimer() {
        if gatewayRepeater.hasHolds {
            guard gatewayRepeatTimer == nil else { return }
            let timer = Timer(timeInterval: 0.03, repeats: true) { [weak self] _ in
                self?.fireGatewayRepeat()
            }
            RunLoop.main.add(timer, forMode: .common)
            gatewayRepeatTimer = timer
        } else if gatewayRepeatTimer != nil {
            gatewayRepeatTimer?.invalidate()
            gatewayRepeatTimer = nil
        }
    }

    /// 连发轮询：到期按钮按当前映射重新解析注入（热改映射即刻生效；改失配则
    /// 撤销该 hold 不再连发）。
    private func fireGatewayRepeat() {
        for button in gatewayRepeater.poll(atMs: XiaomiMicOpenAnchor.nowMs()) {
            let mapping = config.buttonsSettings(for: activeXiaomiDeviceID).mapping(for: button)
            guard let spec = gatewaySpec(for: button, mapping: mapping) else {
                NSLog("gateway key \(button.rawValue) repeat drop (mapping changed)")
                gatewayRepeater.release(button)
                continue
            }
            NSLog("gateway key \(button.rawValue) repeat fire -> \(spec.displayText)")
            inputInjector.sendKeyCombo(spec)
        }
        syncGatewayRepeatTimer()
    }

    /// 双击取消结构（对齐 Windows CancelActiveSessionsForDoubleClick）：取消当前活跃
    /// 录音 + 该设备的字幕会话。物理主键双击与编码器双击（key 动作）共用。
    private func cancelActiveSessionsForDoubleClick(peripheralID: UUID) {
        // 取消当前活跃录音（如果有）。
        if case .recording(_, let recordingPeripheralID, _) = mainInputState,
           recordingPeripheralID == peripheralID {
            cancelRecognitionInProgress()
        }
        // 取消字幕会话。
        cancelSubtitleCycles(peripheralID: peripheralID, reason: "double_click")
    }

    private func handleButtonDown(_ event: StateEvent, peripheralID: UUID) {
        NSLog("Button down button=\(event.button ?? "nil") dev=VS-\(deviceID(for: peripheralID) ?? "unknown") session=\(event.sessionID.map(String.init) ?? "nil") source=\(event.source ?? "nil")")
        switch event.button {
        case "primary":
            handlePrimaryButtonDown(
                sessionID: event.sessionID, peripheralID: peripheralID,
                triggerSource: event.source)
        case "secondary":
            break
        default:
            break
        }
    }

    private func handleButtonUp(_ event: StateEvent, peripheralID: UUID) {
        NSLog("Button up button=\(event.button ?? "nil") dev=VS-\(deviceID(for: peripheralID) ?? "unknown") session=\(event.sessionID.map(String.init) ?? "nil") duration_ms=\(event.durationMs.map(String.init) ?? "nil")")
        switch event.button {
        case "primary":
            handlePrimaryButtonUp(peripheralID: peripheralID)
        case "secondary":
            handleSecondaryButtonClick(peripheralID: peripheralID)
        default:
            break
        }
    }

    private func handleButtonClick(_ event: StateEvent, peripheralID: UUID) {
        NSLog("Button click button=\(event.button ?? "nil") dev=VS-\(deviceID(for: peripheralID) ?? "unknown") session=\(event.sessionID.map(String.init) ?? "nil") duration_ms=\(event.durationMs.map(String.init) ?? "nil")")
        switch event.button {
        case "primary":
            // 体感态：主键单击映射为鼠标左键，不走录音/字幕逻辑（对齐 Windows）。
            if isAirMouseActive(deviceID: deviceID(for: peripheralID)) {
                NSLog("air mouse primary click on VS-\(deviceID(for: peripheralID) ?? "unknown"), left button")
                inputInjector.clickLeftButton()
                return
            }
            if handleFrontButtonDuringPendingPaste(peripheralID: peripheralID) {
                return
            }
            guard config.interactionMode == .clickToTalk else {
                ble.sendUIState("ready", to: peripheralID)
                return
            }
            // click_to_talk 的启动 click 发 duration_ms=0、停止 click 发 >0（均带
            // session_id）。仅靠本地状态消歧会在失步后（识别中启动 click 被忽略、
            // 固件仍在录音）把停止 click 误判为启动，产生永远收不到音频的幽灵会话。
            // 缺失 duration_ms（旧固件）时回退原状态判定（对齐 Windows HandleButtonClick）。
            if let durationMs = event.durationMs {
                if durationMs > 0 {
                    // 停止 click：仅在匹配的活跃录音会话上生效，否则按失步残留忽略。
                    if case .recording(let sessionID, let recordingPeripheralID, _) = mainInputState,
                       recordingPeripheralID == peripheralID,
                       let eventSessionID = event.sessionID,
                       eventSessionID == sessionID {
                        handlePrimaryButtonUp(peripheralID: peripheralID)
                    } else {
                        NSLog("click_to_talk stale stop click ignored dev=VS-\(deviceID(for: peripheralID) ?? "unknown")")
                    }
                    return
                }
                // 启动 click（duration_ms==0）：finalizing 期间维持忽略，其余交
                // handlePrimaryButtonDown（含 recording 残留自愈）。
                if case .finalizing(_, let finalizingPeripheralID, _) = mainInputState,
                   finalizingPeripheralID == peripheralID {
                    NSLog("Ignoring primary button click while recording is finalizing")
                    ble.sendUIState("thinking", to: peripheralID)
                    return
                }
                handlePrimaryButtonDown(
                    sessionID: event.sessionID, peripheralID: peripheralID,
                    triggerSource: event.source)
                return
            }
            // 旧固件无 duration_ms：回退本地状态判定。
            if case .recording(_, let recordingPeripheralID, _) = mainInputState,
               recordingPeripheralID == peripheralID {
                handlePrimaryButtonUp(peripheralID: peripheralID)
            } else if case .finalizing(_, let finalizingPeripheralID, _) = mainInputState,
                      finalizingPeripheralID == peripheralID {
                NSLog("Ignoring primary button click while recording is finalizing")
                ble.sendUIState("thinking", to: peripheralID)
            } else {
                handlePrimaryButtonDown(
                    sessionID: event.sessionID, peripheralID: peripheralID,
                    triggerSource: event.source)
            }
        case "secondary":
            handleSecondaryButtonClick(peripheralID: peripheralID)
        default:
            break
        }
    }

    private func handleSecondaryButtonClick(peripheralID: UUID) {
        // 体感态已开：侧键单击退出体感（优先于其它语义，对齐 Windows）。
        if let deviceID = deviceID(for: peripheralID), isAirMouseActive(deviceID: deviceID) {
            _ = toggleAirMouse(deviceID: deviceID)
            return
        }
        if activeSubtitleSessions[peripheralID] != nil {
            cancelSubtitleCycle(peripheralID: peripheralID, reason: "secondary_cancel")
            return
        }
        if subtitleCycles.values.contains(where: { $0.peripheralID == peripheralID }) {
            cancelSubtitleCycles(peripheralID: peripheralID, reason: "secondary_cancel")
            return
        }
        cancelPendingPaste(peripheralID: peripheralID)
    }

    // MARK: - 设备交互/编码器设置下发（对齐 Windows 连接回调与 UpdateConfig 的逐台单播）

    /// 对单台 StickS3 下发交互 + 编码器设置（5 项）。调用方保证 deviceID 为 StickS3；
    /// BLE 层 sendStickControlPayload 另有按类门控兜底。
    private func sendDeviceInteractionSettings(deviceID: String) {
        let inter = config.interactionSettings(for: deviceID)
        ble.sendStickControlPayload(
            BleProtocol.tapEnabledPayload(enabled: inter.tapToArrow),
            label: "tap_enabled", deviceID: deviceID
        )
        ble.sendStickControlPayload(
            BleProtocol.tapSensitivityPayload(level: inter.tapSensitivity),
            label: "tap_sensitivity", deviceID: deviceID
        )
        ble.sendStickControlPayload(
            BleProtocol.imuWakeSensitivityPayload(thresholdLsb: inter.imuWakeSensitivity.thresholdLsb),
            label: "imu_wake_sensitivity", deviceID: deviceID
        )
        let enc = config.encoderSettings(for: deviceID)
        ble.sendStickControlPayload(
            BleProtocol.encoderLedColorPayload(color: enc.ledColor.rawValue),
            label: "encoder_led_color", deviceID: deviceID
        )
        ble.sendStickControlPayload(
            BleProtocol.encoderRecordingGatePayload(enabled: enc.pressAction == .recording),
            label: "encoder_recording_gate", deviceID: deviceID
        )
    }

    // MARK: - 体感鼠标（对齐 Windows ToggleAirMouse/HandleMotionEvent/AirMouseTick）

    public func isAirMouseActive(deviceID: String?) -> Bool {
        guard let deviceID else { return false }
        return airMouseActiveDevices.contains(deviceID)
    }

    /// 切换指定设备的体感态。进入：通知固件校准零偏并上报 motion + 设备显示体感态提示
    /// （主键变鼠标左键，避免不知情误判「按下没反应」）；退出：停表 + 恢复 ready。
    @discardableResult
    public func toggleAirMouse(deviceID: String) -> Bool {
        if isAirMouseActive(deviceID: deviceID) {
            airMouseActiveDevices.remove(deviceID)
            airMouseStates.removeValue(forKey: deviceID)
            ble.sendStickControlPayload(
                BleProtocol.airMouseEnabledPayload(enabled: false),
                label: "air_mouse_enabled(false)", deviceID: deviceID
            )
            if let peripheralID = ble.peripheralID(forDeviceID: deviceID) {
                ble.sendUIState("ready", to: peripheralID)
            }
            statusController.setAirMouseActive(false, deviceID: deviceID)
            NSLog("air mouse disabled on VS-\(deviceID)")
            stopAirMouseTimerIfIdle()
            return false
        }
        airMouseActiveDevices.insert(deviceID)
        // lastOmegaAt 初始化为当下，防止首次积分 dt 爆炸（对齐 Windows）。
        airMouseStates[deviceID] = AirMouseDeviceState(lastOmegaAt: Date())
        ble.sendStickControlPayload(
            BleProtocol.airMouseEnabledPayload(enabled: true),
            label: "air_mouse_enabled(true)", deviceID: deviceID
        )
        if let peripheralID = ble.peripheralID(forDeviceID: deviceID) {
            ble.sendUIState("air_mouse", to: peripheralID)
        }
        statusController.setAirMouseActive(true, deviceID: deviceID)
        NSLog("air mouse enabled on VS-\(deviceID)")
        startAirMouseTimerIfNeeded()
        return true
    }

    private func startAirMouseTimerIfNeeded() {
        guard airMouseTimer == nil else { return }
        airMouseTimer = Timer.scheduledTimer(
            withTimeInterval: Self.airMouseTickInterval, repeats: true
        ) { [weak self] _ in
            self?.airMouseTick()
        }
    }

    private func stopAirMouseTimerIfIdle() {
        if airMouseStates.isEmpty {
            airMouseTimer?.invalidate()
            airMouseTimer = nil
        }
    }

    /// 运行期参数组装（对齐 Windows AirMouseParamsForDevice）：灵敏度按设备取
    /// （gain = sensitivity × 48，P1 去双重缩放标定），其余进阶参数走全局配置。
    private func airMouseParams(forDevice deviceID: String) -> AirMouseParams {
        var params = AirMouseParams()
        let inter = config.interactionSettings(for: deviceID)
        params.gainX = Double(inter.airMouseSensitivityX) * 48.0
        params.gainY = Double(inter.airMouseSensitivityY) * 48.0
        params.tau = config.airMouse.tau
        params.invertY = config.airMouse.invertY
        params.curve = AirMouseKin.curveClamp(AirMouseCurveParams(
            lowThresh: config.airMouse.curveLowThresh,
            highThresh: config.airMouse.curveHighThresh,
            lowFactor: config.airMouse.curveLowFactor,
            highFactor: config.airMouse.curveHighFactor
        ))
        params.controlMode = AirMouseControlMode.fromName(config.airMouse.controlMode)
        params.neutralDeadzone = config.airMouse.neutralDeadzone
        params.rateGain = config.airMouse.rateGain
        params.rateFriction = config.airMouse.rateFriction
        params.rateMaxSpeed = config.airMouse.rateMaxSpeed
        return params
    }

    /// motion 帧入口：仅在该设备处于体感态时更新 omega 并积分 theta；光标位移由
    /// airMouseTick 统一驱动（~50Hz 固件上报与 60Hz 桌面 tick 分工，对齐 Windows）。
    private func handleMotionFrame(_ frame: MotionFrame, peripheralID: UUID) {
        guard let deviceID = deviceID(for: peripheralID),
              isAirMouseActive(deviceID: deviceID),
              var state = airMouseStates[deviceID] else { return }

        // theta = 对 omega 积分（dt 用 tick 周期估计，避免 BLE 帧率抖动致 dt≈0），
        // 供 rate 飞行摇杆模式；angle 模式用瞬时 omega，不依赖 theta。
        let dt = Self.airMouseTickInterval
        state.thetaX += Double(frame.dx) * dt
        state.thetaY += Double(frame.dy) * dt
        state.thetaX = min(max(state.thetaX, -Self.airMouseMaxTheta), Self.airMouseMaxTheta)
        state.thetaY = min(max(state.thetaY, -Self.airMouseMaxTheta), Self.airMouseMaxTheta)

        state.lastOmegaX = Double(frame.dx)
        state.lastOmegaY = Double(frame.dy)
        state.lastOmegaAt = Date()
        airMouseStates[deviceID] = state
    }

    /// 60Hz tick：速度环驱动光标（对齐 Windows AirMouseTick）。固定 dt = tick 周期；
    /// omega 超龄（stale）归零输入，速度环经 tau 滑行停止（防断帧仍持续移动）。
    private func airMouseTick() {
        guard !airMouseStates.isEmpty else { return }
        let now = Date()
        for (deviceID, state) in airMouseStates {
            var state = state
            let params = airMouseParams(forDevice: deviceID)
            let omegaAge = now.timeIntervalSince(state.lastOmegaAt)
            let stale = omegaAge > Self.airMouseOmegaStaleAge
            if stale {
                state.lastOmegaX = 0
                state.lastOmegaY = 0
            }
            // 回到中立区（theta/omega 都很小）或 stale 时归零 theta，实现「回正即停」。
            if stale ||
                (abs(state.thetaX) < Self.airMouseAngleDeadzone &&
                 abs(state.thetaY) < Self.airMouseAngleDeadzone &&
                 abs(state.lastOmegaX) < Self.airMouseOmegaDeadzone &&
                 abs(state.lastOmegaY) < Self.airMouseOmegaDeadzone) {
                state.thetaX = 0
                state.thetaY = 0
            }

            var input = AirMouseInput()
            if params.controlMode == .angle {
                // angle 模式速度命令用瞬时 omega（theta 无限增长会正反馈失控，P0 修复）。
                input.valueX = Int(state.lastOmegaX)
                input.valueY = Int(state.lastOmegaY)
            } else {
                // rate 模式 theta 控制光标速度变化率（回中后速度保持 + 摩擦衰减）。
                input.valueX = Int(state.thetaX)
                input.valueY = Int(state.thetaY)
                input.isAngle = true
            }

            let result = AirMouseKin.step(
                &state.kin,
                input: input,
                dtSeconds: Self.airMouseTickInterval,
                inputIsStale: stale,
                params: params
            )
            airMouseStates[deviceID] = state
            if result.dx != 0 || result.dy != 0 {
                inputInjector.moveMouse(dx: result.dx, dy: result.dy)
            }
        }
    }

    /// 断连/遗忘设备的体感态必须清理，否则残留激活会拦截重连后的主键录音（对齐 Windows）。
    private func clearAirMouseForInactiveDevices(reason: String) {
        for deviceID in airMouseActiveDevices where !ble.isConnected(deviceID: deviceID) {
            airMouseActiveDevices.remove(deviceID)
            airMouseStates.removeValue(forKey: deviceID)
            ble.sendStickControlPayload(
                BleProtocol.airMouseEnabledPayload(enabled: false),
                label: "air_mouse_enabled(false)", deviceID: deviceID
            )
            statusController.setAirMouseActive(false, deviceID: deviceID)
            NSLog("air mouse disabled on VS-\(deviceID) (\(reason))")
        }
        stopAirMouseTimerIfIdle()
    }

    // MARK: - 编码器按键事件（对齐 Windows HandleEncoderButton{Down,Up,Click,DoubleClick}）

    private func handleEncoderButtonDown(_ event: StateEvent, peripheralID: UUID) {
        let enc = config.encoderSettings(for: deviceID(for: peripheralID))
        if enc.pressAction == .recording {
            handleButtonDown(event, peripheralID: peripheralID)
            return
        }
        // key 动作：down/up 不注入（在 click 成对确认时注入一次），仅记日志。
        NSLog("encoder button down on VS-\(deviceID(for: peripheralID) ?? "unknown") (press_action=key, ignored)")
    }

    private func handleEncoderButtonUp(_ event: StateEvent, peripheralID: UUID) {
        let enc = config.encoderSettings(for: deviceID(for: peripheralID))
        if enc.pressAction == .recording {
            handleButtonUp(event, peripheralID: peripheralID)
            return
        }
        NSLog("encoder button up on VS-\(deviceID(for: peripheralID) ?? "unknown") (press_action=key, ignored)")
    }

    private func handleEncoderButtonClick(_ event: StateEvent, peripheralID: UUID) {
        let enc = config.encoderSettings(for: deviceID(for: peripheralID))
        if enc.pressAction == .recording {
            handleButtonClick(event, peripheralID: peripheralID)
            return
        }
        guard let spec = KeySpec.parse(enc.pressKey) else {
            NSLog("encoder press key invalid: \"\(enc.pressKey)\" on VS-\(deviceID(for: peripheralID) ?? "unknown"), click ignored")
            return
        }
        // 编码器单击在录音/识别中仍注入是有意设计：该键是用户显式配置的快捷键（如撤销），
        // 与会话状态正交；不同于 rotate 的录音中抑制。
        NSLog("encoder click on VS-\(deviceID(for: peripheralID) ?? "unknown"), injecting \(spec.displayText)")
        inputInjector.sendKeyCombo(spec)
    }

    private func handleEncoderButtonDoubleClick(_ event: StateEvent, peripheralID: UUID) {
        let enc = config.encoderSettings(for: deviceID(for: peripheralID))
        let deviceID = deviceID(for: peripheralID) ?? ""
        if enc.doubleClickAction == .recording {
            // 切换录音起停：复用固件 remote_button 通道（固件侧等价一次远程按下/松开，
            // 音频链路真实完整，等同 click_to_talk 点按起停）。remote_button 走
            // APP_INPUT_SOURCE_REMOTE，不受 encoder_recording_gate 门控约束——
            // press_action=key（门控关）时双击起停录音仍可用，属有意设计。
            let hasActive = activeSessionID != nil || activeSubtitleSessions[peripheralID] != nil
            NSLog("encoder double-click on VS-\(deviceID)\(hasActive ? ", remote stop recording" : ", remote start recording")")
            let requestID = nextHotkeyRequestID
            nextHotkeyRequestID &+= 1
            ble.sendRemoteButton(
                action: hasActive ? "up" : "down",
                deviceID: deviceID,
                requestID: requestID
            )
            return
        }
        // key 动作：沿用物理主键双击的取消结构，注入配置的按键（默认 enter=现行为）。
        cancelActiveSessionsForDoubleClick(peripheralID: peripheralID)
        if let spec = KeySpec.parse(enc.doubleClickKey) {
            NSLog("encoder double-click on VS-\(deviceID), injecting \(spec.displayText)")
            inputInjector.sendKeyCombo(spec)
        } else {
            NSLog("encoder double-click key invalid: \"\(enc.doubleClickKey)\" on VS-\(deviceID), fallback to Enter")
            inputInjector.sendEnter()
        }
        ble.sendUIState("ready", to: peripheralID)
        mainInputState = .ready
        statusController.setStatus("Ready")
    }

    // MARK: - 敲击事件（对齐 Windows HandleTapEvent）

    private func handleTapEvent(_ event: StateEvent, peripheralID: UUID) {
        // 总开关关闭则忽略（按设备取有效配置）。
        guard config.interactionSettings(for: deviceID(for: peripheralID)).tapToArrow else { return }
        // 体感态忽略敲击，避免与体感移动/点击冲突（对齐 Windows）。
        if isAirMouseActive(deviceID: deviceID(for: peripheralID)) { return }
        // 录音中或识别中忽略敲击，避免震动干扰当前语音周期。
        // 与双击主键不同：tap 不取消录音/识别，仅在不冲突时注入方向键。
        if mainInputState.isRecording || mainInputState.isFinalizing {
            return
        }
        // 节流：两次方向键注入最短间隔 500ms，防止快速连击导致光标连续下移。
        let now = Date()
        if let last = lastTapInjectAt, now.timeIntervalSince(last) < 0.5 {
            NSLog("tap detected on VS-\(deviceID(for: peripheralID) ?? "unknown"), throttled (<500ms since last)")
            return
        }
        lastTapInjectAt = now
        NSLog("tap detected on VS-\(deviceID(for: peripheralID) ?? "unknown"), sending ArrowDown")
        inputInjector.sendArrowDown()
        ble.sendUIState("ready", to: peripheralID)
    }

    // MARK: - 编码器旋转事件（对齐 Windows HandleEncoderRotate/InjectEncoderRotateSteps/
    // FlushEncoderRotatePending/EncoderRotateTick）

    /// steps 上限钳制：固件侧已截断到 uint8（255），桌面端再钳到物理合理值，
    /// 防伪造/异常 BLE 帧让注入循环放大挂死线程。真实 10ms 窗口内旋转 1~3 步。
    private static let maxEncoderRotateSteps: UInt32 = 64
    /// 停转窗口：连续旋转时事件间隔 <=10ms（加 BLE 抖动亦远小于此值），静默超过
    /// 250ms 无旋转事件即可靠判定停稳。
    private static let encoderRotateStopGap: TimeInterval = 0.25

    private func handleEncoderRotate(_ event: StateEvent, peripheralID: UUID) {
        let deviceID = deviceID(for: peripheralID) ?? ""
        let enc = config.encoderSettings(for: deviceID)
        // 总开关关闭则忽略。
        guard enc.toArrow else { return }
        // 体感态忽略旋转，避免与体感移动/点击冲突（固件侧也有体感门控，双保险）。
        if isAirMouseActive(deviceID: deviceID) { return }
        // 录音中或识别中忽略旋转，避免干扰当前语音周期（门控与 tap 一致）。
        if mainInputState.isRecording || mainInputState.isFinalizing {
            return
        }
        let rawSteps = event.steps ?? 0
        guard rawSteps > 0 else { return }
        let steps = min(rawSteps, Self.maxEncoderRotateSteps)
        // 多设备交替旋转：测速估计器是全局单例，换设备时重置冷启动，避免跨设备手势
        // 互相污染 EWMA 估计（阈值/方向可能按设备不同）。
        if deviceID != lastEncoderRotateDeviceID {
            encoderSpeedEstimator.reset()
            lastEncoderRotateDeviceID = deviceID
        }
        // 方向映射：默认 cw→rotate_cw_key / ccw→rotate_ccw_key；
        // rotation_invert=true 时翻转。direction 非 "ccw"（含空串/未知值）按 cw 处理，
        // 与固件只发 cw|ccw 的约定一致。
        let effectiveCCW = (event.direction == "ccw") != enc.rotationInvert
        let now = Date()
        if encoderRotateLockout {
            let stopped = lastEncoderRotateEventAt
                .map { now.timeIntervalSince($0) > Self.encoderRotateStopGap } ?? true
            if !stopped {
                // 锁定中：屏蔽一切旋转输出（含快甩减速段的慢速事件与换向事件）。
                // 不喂测速估计器：减速段样本与新手势无关，静默 250ms 后估计器自动冷启动。
                lastEncoderRotateEventAt = now
                NSLog("encoder rotate suppressed (lockout) on VS-\(deviceID) direction=\(event.direction ?? "") steps=\(steps)")
                return
            }
            // 已停稳：退出锁定，本事件走正常识别。
            encoderRotateLockout = false
        }
        // 快慢分档：EWMA 平滑估计测速（见 EncoderRotateSpeedEstimator）；估计值
        // >= rotate_fast_threshold 走快速档按键，否则走普通按键。
        let speedSps = encoderSpeedEstimator.addSample(now: now, steps: steps)
        let fast = EncoderRotateSpeedEstimator.isFast(
            smoothedSpeedSps: speedSps, thresholdSps: enc.rotateFastThreshold
        )
        let normalKey = effectiveCCW ? enc.rotateCcwKey : enc.rotateCwKey
        let fastKey = effectiveCCW ? enc.rotateCcwFastKey : enc.rotateCwFastKey
        if fast {
            // 快速甩动视为一次手势：注入一次快速键后进入停转锁定，直到停稳才恢复识别。
            encoderRotateLockout = true
            lastEncoderRotateEventAt = now
            if encoderPendingActive {
                // 加速段识别：挂起的慢速事件是本次快甩的起步，整段丢弃不注入。
                encoderPendingActive = false
                encoderPendingSteps = 0
                encoderPendingPeripheralID = nil
                stopEncoderRotateTimer()
                NSLog("encoder rotate pending discarded (acceleration) on VS-\(deviceID)")
            }
            // 选键：快速档 → 普通档 → 方向键兜底；一次手势只注入一次。
            var fastSpec = KeySpec.parse(fastKey)
            if fastSpec == nil {
                // 快速档按键非法（绕过加载校验直改内存/未来新键名）回退普通按键。
                NSLog("encoder rotate fast key invalid: \"\(fastKey)\" on VS-\(deviceID), fallback to normal key")
                fastSpec = KeySpec.parse(normalKey)
            }
            guard let spec = fastSpec else {
                // 非法配置回退方向键，保持可用。
                NSLog("encoder rotate key invalid: \"\(normalKey)\" on VS-\(deviceID), fallback to arrows")
                if effectiveCCW {
                    inputInjector.sendArrowUp()
                } else {
                    inputInjector.sendArrowDown()
                }
                return
            }
            // 与 tap 不同，旋转不回写 ui_state（无屏幕状态变化）。
            NSLog("encoder rotate on VS-\(deviceID) direction=\(event.direction ?? "") steps=\(steps)\(rawSteps > steps ? " (clamped from \(rawSteps))" : "") speed=\(Int(speedSps))sps [fast] -> \(spec.displayText)")
            inputInjector.sendKeyCombo(spec)
            return
        }
        // 慢速路径：延迟判定——先挂起累计，判定窗内判快则整段丢弃（见 fast 分支），
        // 到期由 encoderRotateTick 或此处新事件检查冲刷。window<=0 时立即注入（旧行为）。
        if enc.rotateDecideWindowMs <= 0 {
            injectEncoderRotateSteps(ccw: effectiveCCW, steps: steps, keyText: normalKey, deviceID: deviceID)
            return
        }
        if encoderPendingActive {
            let expired = now.timeIntervalSince(encoderPendingStartedAt) >=
                Double(enc.rotateDecideWindowMs) / 1000.0
            if expired || encoderPendingCCW != effectiveCCW {
                // 旧 pending 到期或换向：不是本次快甩的加速段，立即冲刷。
                flushEncoderRotatePending()
            }
        }
        if !encoderPendingActive {
            encoderPendingActive = true
            encoderPendingCCW = effectiveCCW
            encoderPendingSteps = 0
            encoderPendingStartedAt = now
            encoderPendingPeripheralID = peripheralID
            startEncoderRotateTimer()
        }
        encoderPendingSteps = min(encoderPendingSteps + steps, Self.maxEncoderRotateSteps)
        NSLog("encoder rotate pending on VS-\(deviceID) direction=\(event.direction ?? "") steps=\(steps) total=\(encoderPendingSteps)")
    }

    private func injectEncoderRotateSteps(ccw: Bool, steps: UInt32, keyText: String, deviceID: String) {
        guard let spec = KeySpec.parse(keyText) else {
            // 非法配置（绕过加载校验直改内存/未来新键名）回退方向键，保持可用。
            NSLog("encoder rotate key invalid: \"\(keyText)\" on VS-\(deviceID), fallback to arrows")
            for _ in 0..<steps {
                if ccw {
                    inputInjector.sendArrowUp()
                } else {
                    inputInjector.sendArrowDown()
                }
            }
            return
        }
        // 与 tap 不同，旋转不回写 ui_state（无屏幕状态变化）。
        NSLog("encoder rotate inject on VS-\(deviceID) steps=\(steps) -> \(spec.displayText)")
        for _ in 0..<steps {
            inputInjector.sendKeyCombo(spec)
        }
    }

    private func flushEncoderRotatePending() {
        guard encoderPendingActive else { return }
        let ccw = encoderPendingCCW
        let steps = encoderPendingSteps
        let peripheralID = encoderPendingPeripheralID
        encoderPendingActive = false
        encoderPendingSteps = 0
        encoderPendingPeripheralID = nil
        stopEncoderRotateTimer()
        // 按挂起 pending 来源设备取覆盖配置；设备中途断开则回全局默认（可接受）。
        let deviceID = peripheralID.flatMap { self.deviceID(for: $0) } ?? ""
        let enc = config.encoderSettings(for: deviceID)
        let key = ccw ? enc.rotateCcwKey : enc.rotateCwKey
        injectEncoderRotateSteps(ccw: ccw, steps: steps, keyText: key, deviceID: deviceID)
    }

    private func encoderRotateTick() {
        guard encoderPendingActive, let peripheralID = encoderPendingPeripheralID else { return }
        // 到期判定用挂起 pending 来源设备的覆盖配置（decide_window_ms 可按设备不同）。
        let enc = config.encoderSettings(for: deviceID(for: peripheralID))
        guard enc.rotateDecideWindowMs > 0 else { return }
        if Date().timeIntervalSince(encoderPendingStartedAt) >=
            Double(enc.rotateDecideWindowMs) / 1000.0 {
            flushEncoderRotatePending()
        }
    }

    private func startEncoderRotateTimer() {
        guard encoderRotateTimer == nil else { return }
        // 30ms 周期检查 pending 到期（对齐 Windows UI 层 30ms 定时器）。
        let timer = Timer(timeInterval: 0.03, repeats: true) { [weak self] _ in
            self?.encoderRotateTick()
        }
        RunLoop.main.add(timer, forMode: .common)
        encoderRotateTimer = timer
    }

    private func stopEncoderRotateTimer() {
        encoderRotateTimer?.invalidate()
        encoderRotateTimer = nil
    }

    private func handlePrimaryButtonDown(sessionID: UInt32?, peripheralID: UUID,
                                         triggerSource: String? = nil) {
        // 体感态：主键长按/按下不启动录音（点击由 button_click 映射为左键，对齐 Windows）。
        if isAirMouseActive(deviceID: deviceID(for: peripheralID)) { return }
        if config.defaultOutputProfile.target == .subtitle {
            handleSubtitlePrimaryButtonDown(
                sessionID: sessionID, peripheralID: peripheralID,
                triggerSource: triggerSource)
            return
        }
        if handleFrontButtonDuringPendingPaste(peripheralID: peripheralID) {
            return
        }
        if mainInputState.isBusy {
            if activePeripheralID != peripheralID {
                ble.sendUIState("ready", to: peripheralID)
            } else if mainInputState.isFinalizing || isWaitingForFinalText {
                ble.sendUIState("thinking", to: peripheralID)
            }
            NSLog("Ignoring primary button while main input is busy")
            return
        }
        guard let sessionID, sessionID != 0 else {
            NSLog("Ignoring primary button down with missing/zero session; sending ready")
            ble.sendUIState("ready", to: peripheralID)
            return
        }

        let sessionStartedAt = Date()
        mainInputState = .recording(sessionID: sessionID, peripheralID: peripheralID, startedAt: sessionStartedAt)
        LatencyTrace.emit("timeline", "event=keydown sid=\(sessionID)")
        // 会话音频来源（VS-/VG-/RC-）：网关中继遥控器语音键带 source=="xiaomi"。
        currentSessionSource = AudioSessionSource.resolve(
            triggerSource: triggerSource,
            deviceClass: ble.deviceClass(for: peripheralID))
        audioSeqGapTracker.reset()
        receivedAudioFrames = 0
        firstAudioFrameAt = nil
        lastAudioFrameAt = nil
        armRecordingInactivityWatchdog(sessionID: sessionID, peripheralID: peripheralID)
        bufferedOggChunks.removeAll(keepingCapacity: true)
        asrStarted = false
        sentFinalAudioChunk = false
        pastedFinalText = false
        pendingPasteState = .idle
        isShowingASRError = false
        oggMuxer.reset()
        rawOggMuxer.reset()
        if config.audioNoiseSuppression {
            do {
                audioEnhancer = try AudioEnhancer()
            } catch {
                NSLog("AudioEnhancer init failed: \(error.localizedDescription); audio passthrough")
                audioEnhancer = nil
            }
        } else {
            audioEnhancer = nil
        }
        audioEnhancerFallbackLogged = false
        if audioEnhancer != nil {
            // 增强开启：另存「增强前」配对文件（共享时间戳基名），供 audio_lab
            // 前后对比；字幕路径不增强，无 raw 副本。
            rawDebugAudioRecorder.start(
                deviceID: deviceID(for: peripheralID), sessionID: sessionID,
                devicePrefix: currentSessionSource.filenamePrefix,
                filenameSuffix: ".raw", startedAt: sessionStartedAt)
        }
        debugAudioRecorder.start(
            deviceID: deviceID(for: peripheralID), sessionID: sessionID,
            devicePrefix: currentSessionSource.filenamePrefix,
            filenameSuffix: "", startedAt: sessionStartedAt)
        statusController.showListening(deviceID: deviceID(for: peripheralID))
        sendUIStateForActiveDevice("recording")
    }

    private func handlePrimaryButtonUp(peripheralID: UUID) {
        if activeSubtitleSessions[peripheralID] != nil {
            handleSubtitlePrimaryButtonUp(peripheralID: peripheralID)
            return
        }
        guard case .recording(_, let recordingPeripheralID, _) = mainInputState,
              recordingPeripheralID == peripheralID
        else {
            return
        }
        let recordingDuration = currentRecordingDuration
        LatencyTrace.emit("timeline", "event=keyup rec_s=\(LatencyTrace.f(recordingDuration))")
        let isValidRecording = recordingDuration >= minimumRecordingDuration
        if !isValidRecording {
            cancelShortRecording()
        } else {
            beginWaitingForAudioEnd(reason: "button_up")
        }
    }

    private func handleAudioFrame(_ frame: AudioFrame, peripheralID: UUID) {
        if subtitleCycle(peripheralID: peripheralID, sessionID: frame.sessionID) != nil {
            handleSubtitleAudioFrame(frame, peripheralID: peripheralID)
            return
        }
        guard frame.sessionID == activeSessionID, activePeripheralID == peripheralID else { return }
        audioSeqGapTracker.feed(frame.seq)
        guard !sentFinalAudioChunk || (frame.isEnd && frame.payload.isEmpty) else { return }

        if frame.isEnd && frame.payload.isEmpty {
            cancelAudioEndTimeout()
            sendFinalOggChunkIfNeeded(recordingDuration: currentRecordingDuration)
            return
        }

        guard !frame.payload.isEmpty else { return }
        receivedAudioFrames += 1
        if receivedAudioFrames == 1 {
            LatencyTrace.emit("timeline", "event=first_audio sid=\(frame.sessionID)")
        }
        let frameArrivedAt = Date()
        if firstAudioFrameAt == nil { firstAudioFrameAt = frameArrivedAt }
        lastAudioFrameAt = frameArrivedAt
        armRecordingInactivityWatchdog(sessionID: frame.sessionID, peripheralID: peripheralID)
        if audioEnhancer != nil {
            // 增强前原件（含增强失败回退透传的帧——如实记录 ASR 实际消费前的形态）。
            rawDebugAudioRecorder.append(rawOggMuxer.append(
                opusPayload: frame.payload, isLast: frame.isEnd))
        }
        var payload = frame.payload
        if let audioEnhancer {
            if let enhanced = audioEnhancer.processFrame(frame.payload) {
                payload = enhanced
            } else if !audioEnhancerFallbackLogged {
                audioEnhancerFallbackLogged = true
                NSLog("AudioEnhancer processFrame failed; passthrough for rest of session")
            }
        }
        let oggChunk = oggMuxer.append(opusPayload: payload, isLast: frame.isEnd)
        debugAudioRecorder.append(oggChunk)
        sendOrBufferOggChunk(
            oggChunk,
            isLast: frame.isEnd,
            canStartASR: currentRecordingDuration >= minimumRecordingDuration
        )
        if frame.isEnd {
            cancelAudioEndTimeout()
            let recordingDuration = currentRecordingDuration
            sentFinalAudioChunk = true
            enterFinalizingState(reason: "audio_end")
            if !asrStarted && recordingDuration < minimumRecordingDuration {
                cancelShortRecording()
            } else if asrStarted {
                finishDebugAudioRecording(recordingDuration: recordingDuration)
                statusController.setStatus("Processing")
                sendUIStateForActiveDevice("thinking")
            } else {
                finishDebugAudioRecording(recordingDuration: recordingDuration)
                if !startASRAndFlushBufferedChunks(lastChunkIsFinal: true) {
                    finishWithASRError("Failed to start ASR")
                    return
                }
                statusController.setStatus("Processing")
                sendUIStateForActiveDevice("thinking")
            }
        }
    }

    private func beginWaitingForAudioEnd(reason: String) {
        guard !waitingForAudioEnd else { return }
        waitingForAudioEnd = true
        NSLog("Waiting for audio END frame reason=\(reason)")
        enterFinalizingState(reason: reason)
        scheduleAudioEndTimeout()
    }

    private func enterFinalizingState(reason: String) {
        guard case .recording(let sessionID, let peripheralID, let startedAt) = mainInputState else {
            return
        }
        recordingInactivityTimer?.invalidate()
        NSLog("Main input finalizing reason=\(reason)")
        mainInputState = .finalizing(sessionID: sessionID, peripheralID: peripheralID, startedAt: startedAt)
        statusController.setStatus("Processing")
        sendUIStateForActiveDevice("thinking")
    }

    private func scheduleAudioEndTimeout() {
        audioEndTimeoutTimer?.invalidate()
        let sessionID = activeSessionID
        let peripheralID = activePeripheralID
        audioEndTimeoutTimer = Timer.scheduledTimer(withTimeInterval: audioEndTimeout, repeats: false) { [weak self] _ in
            guard let self else { return }
            guard self.waitingForAudioEnd,
                  self.activeSessionID == sessionID,
                  self.activePeripheralID == peripheralID
            else { return }
            NSLog("Audio END timeout; finalizing buffered audio")
            self.sendFinalOggChunkIfNeeded(recordingDuration: self.currentRecordingDuration)
        }
    }

    private func cancelAudioEndTimeout() {
        waitingForAudioEnd = false
        audioEndTimeoutTimer?.invalidate()
        audioEndTimeoutTimer = nil
    }

    /// 录音中音频静默看门狗：每个音频帧到达时重新计时；到点仍无帧即按 audio_end 收尾。
    /// 回调内二次校验会话身份，过期定时器误触发为无害 no-op。
    private func armRecordingInactivityWatchdog(sessionID: UInt32, peripheralID: UUID) {
        recordingInactivityTimer?.invalidate()
        recordingInactivityTimer = Timer.scheduledTimer(
            withTimeInterval: recordingInactivityTimeout,
            repeats: false
        ) { [weak self] _ in
            guard let self else { return }
            guard case .recording(let activeSessionID, let activePeripheralID, _) = self.mainInputState,
                  activeSessionID == sessionID,
                  activePeripheralID == peripheralID
            else { return }
            NSLog("Recording inactivity timeout (no audio frames for %.1fs); finalizing buffered audio",
                  self.recordingInactivityTimeout)
            self.sendFinalOggChunkIfNeeded(recordingDuration: self.currentRecordingDuration)
        }
    }

    private func handleSubtitlePrimaryButtonDown(sessionID: UInt32?, peripheralID: UUID,
                                                  triggerSource: String? = nil) {
        guard let sessionID, sessionID != 0 else {
            NSLog("Ignoring subtitle button_down with missing/zero session dev=VS-\(deviceID(for: peripheralID) ?? "unknown"); sending ready")
            ble.sendUIState("ready", to: peripheralID)
            return
        }
        let deviceID = deviceID(for: peripheralID)
        NSLog("Subtitle button_down dev=VS-\(deviceID ?? "unknown") session=\(sessionID) active=\(activeSubtitleSessions[peripheralID].map(String.init) ?? "nil") existing=\(subtitleCycle(peripheralID: peripheralID, sessionID: sessionID) != nil)")
        if activeSubtitleSessions[peripheralID] == sessionID ||
            subtitleCycle(peripheralID: peripheralID, sessionID: sessionID) != nil {
            NSLog("Subtitle button_down ignored dev=VS-\(deviceID ?? "unknown") session=\(sessionID)")
            return
        }
        if let previousSessionID = activeSubtitleSessions[peripheralID] {
            NSLog("Subtitle button_down preempt active dev=VS-\(deviceID ?? "unknown") previous=\(previousSessionID) next=\(sessionID)")
            clearActiveSubtitleSession(peripheralID: peripheralID, sessionID: previousSessionID)
        }
        let cycle = SubtitleCycle(
            peripheralID: peripheralID,
            deviceID: deviceID,
            sessionID: sessionID,
            config: config,
            asr: makeAsr(config),
            makeDebugRecorder: makeDebugRecorder
        )
        configureSubtitleASRCallbacks(for: cycle)
        subtitleCycles[SubtitleCycleKey(peripheralID: peripheralID, sessionID: sessionID)] = cycle
        activeSubtitleSessions[peripheralID] = sessionID
        let cycleSource = AudioSessionSource.resolve(
            triggerSource: triggerSource,
            deviceClass: ble.deviceClass(for: peripheralID))
        LatencyTrace.emit("timeline", "event=keydown_subtitle sid=\(sessionID)")
        cycle.debugAudioRecorder.start(deviceID: deviceID, sessionID: sessionID,
                                       devicePrefix: cycleSource.filenamePrefix)
        NSLog("Subtitle cycle start dev=VS-\(deviceID ?? "unknown") session=\(sessionID)")
        statusController.showListening(deviceID: deviceID)
        ble.sendUIState("recording", to: peripheralID)
    }

    private func handleSubtitlePrimaryButtonUp(peripheralID: UUID) {
        guard let cycle = activeSubtitleCycle(peripheralID: peripheralID) else {
            NSLog("Subtitle button_up ignored no active cycle dev=VS-\(deviceID(for: peripheralID) ?? "unknown")")
            return
        }
        let sessionID = cycle.sessionID
        NSLog("Subtitle button_up dev=VS-\(cycle.deviceID ?? "unknown") session=\(sessionID) frames=\(cycle.receivedAudioFrames) duration=\(String(format: "%.3f", cycle.duration))")
        if cycle.duration < minimumRecordingDuration {
            cancelSubtitleCycle(peripheralID: peripheralID, reason: "short_recording")
        } else if cycle.receivedAudioFrames == 0 {
            finishSubtitleCycleWithError(
                peripheralID: peripheralID,
                sessionID: sessionID,
                message: "No audio frames from device"
            )
        } else {
            beginWaitingForSubtitleAudioEnd(cycle, reason: "button_up")
            finishSubtitleAudioInput(cycle)
        }
    }

    private func handleSubtitleAudioFrame(_ frame: AudioFrame, peripheralID: UUID) {
        guard let cycle = subtitleCycle(peripheralID: peripheralID, sessionID: frame.sessionID) else { return }
        if frame.isEnd && frame.payload.isEmpty {
            cancelSubtitleAudioEndTimeout(cycle)
            sendSubtitleFinalOggChunkIfNeeded(peripheralID: peripheralID, sessionID: frame.sessionID)
            return
        }
        guard !frame.payload.isEmpty else { return }
        cycle.receivedAudioFrames += 1
        let oggChunk = cycle.oggMuxer.append(opusPayload: frame.payload, isLast: frame.isEnd)
        cycle.debugAudioRecorder.append(oggChunk)
        sendOrBufferSubtitleOggChunk(
            oggChunk,
            isLast: frame.isEnd,
            canStartASR: cycle.duration >= minimumRecordingDuration,
            cycle: cycle
        )
        if frame.isEnd {
            cancelSubtitleAudioEndTimeout(cycle)
            cycle.sentFinalAudioChunk = true
            if !cycle.asrStarted && cycle.duration < minimumRecordingDuration {
                cancelSubtitleCycle(peripheralID: peripheralID, reason: "short_recording")
            } else if cycle.asrStarted {
                cycle.debugAudioRecorder.finish()
                finishSubtitleAudioInput(cycle)
            } else {
                cycle.debugAudioRecorder.finish()
                if !startSubtitleASRAndFlushBufferedChunks(cycle, lastChunkIsFinal: true) {
                    finishSubtitleCycleWithError(
                        peripheralID: peripheralID,
                        sessionID: cycle.sessionID,
                        message: "Failed to start ASR"
                    )
                    return
                }
                finishSubtitleAudioInput(cycle)
            }
        }
    }

    private func beginWaitingForSubtitleAudioEnd(_ cycle: SubtitleCycle, reason: String) {
        guard !cycle.waitingForAudioEnd else { return }
        cycle.waitingForAudioEnd = true
        NSLog("Waiting for subtitle audio END frame VS-\(cycle.deviceID ?? "unknown") reason=\(reason)")
        if config.interactionMode != .holdToTalk {
            statusController.setStatus("Processing")
            ble.sendUIState("thinking", to: cycle.peripheralID)
        }
        scheduleSubtitleAudioEndTimeout(cycle)
    }

    private func scheduleSubtitleAudioEndTimeout(_ cycle: SubtitleCycle) {
        cycle.audioEndTimeoutTimer?.invalidate()
        let peripheralID = cycle.peripheralID
        let sessionID = cycle.sessionID
        cycle.audioEndTimeoutTimer = Timer.scheduledTimer(withTimeInterval: audioEndTimeout, repeats: false) { [weak self] _ in
            guard let self,
                  let cycle = self.subtitleCycle(peripheralID: peripheralID, sessionID: sessionID),
                  cycle.waitingForAudioEnd
            else { return }
            NSLog("Subtitle audio END timeout VS-\(cycle.deviceID ?? "unknown"); finalizing buffered audio")
            self.sendSubtitleFinalOggChunkIfNeeded(peripheralID: peripheralID, sessionID: sessionID)
        }
    }

    private func cancelSubtitleAudioEndTimeout(_ cycle: SubtitleCycle) {
        cycle.waitingForAudioEnd = false
        cycle.audioEndTimeoutTimer?.invalidate()
        cycle.audioEndTimeoutTimer = nil
    }

    private func sendSubtitleFinalOggChunkIfNeeded(peripheralID: UUID, sessionID: UInt32) {
        guard let cycle = subtitleCycle(peripheralID: peripheralID, sessionID: sessionID),
              !cycle.sentFinalAudioChunk
        else { return }
        cycle.sentFinalAudioChunk = true
        LatencyTrace.emit("timeline", "event=keyup_subtitle sid=\(sessionID)")
        NSLog("Subtitle audio final dev=VS-\(cycle.deviceID ?? "unknown") session=\(sessionID) frames=\(cycle.receivedAudioFrames) asr_started=\(cycle.asrStarted)")
        cancelSubtitleAudioEndTimeout(cycle)
        if !cycle.asrStarted && cycle.duration < minimumRecordingDuration {
            cancelSubtitleCycle(peripheralID: peripheralID, reason: "short_recording")
            return
        }
        let finalChunk = cycle.oggMuxer.finish()
        cycle.debugAudioRecorder.append(finalChunk)
        cycle.debugAudioRecorder.finish()
        sendOrBufferSubtitleOggChunk(finalChunk, isLast: true, canStartASR: true, cycle: cycle)
    }

    private func finishSubtitleAudioInput(_ cycle: SubtitleCycle) {
        if config.interactionMode == .holdToTalk {
            NSLog("Subtitle audio input finished dev=VS-\(cycle.deviceID ?? "unknown") session=\(cycle.sessionID) -> device ready")
            clearActiveSubtitleSession(peripheralID: cycle.peripheralID, sessionID: cycle.sessionID)
            ble.sendUIState("ready", to: cycle.peripheralID)
        } else {
            statusController.setStatus("Processing")
            ble.sendUIState("thinking", to: cycle.peripheralID)
        }
    }

    private func sendOrBufferSubtitleOggChunk(_ chunk: Data, isLast: Bool, canStartASR: Bool, cycle: SubtitleCycle) {
        if cycle.asrStarted {
            cycle.asr.sendOggOpusChunk(chunk, isLast: isLast)
            return
        }
        cycle.bufferedOggChunks.append(chunk)
        guard canStartASR else { return }
        if !startSubtitleASRAndFlushBufferedChunks(cycle, lastChunkIsFinal: isLast) {
            finishSubtitleCycleWithError(
                peripheralID: cycle.peripheralID,
                sessionID: cycle.sessionID,
                message: "Failed to start ASR"
            )
        }
    }

    private func startSubtitleASRAndFlushBufferedChunks(_ cycle: SubtitleCycle, lastChunkIsFinal: Bool) -> Bool {
        guard !cycle.asrStarted else { return true }
        let useDefiniteSegments = shouldUseDefiniteSegments(for: outputProfile(for: cycle.deviceID))
        guard cycle.asr.start(options: ASRSessionOptions(
            hotwords: PunctuationHotwords.layered(config.asrHotwords,
                                                  enabled: config.punctuationHotwordsEnabled),
            dialogContext: recentDialogContext(),
            resultType: useDefiniteSegments ? .single : .full,
            showUtterances: useDefiniteSegments
        )) else {
            cycle.bufferedOggChunks.removeAll(keepingCapacity: true)
            return false
        }
        cycle.asrStarted = true
        LatencyTrace.emit("timeline", "event=asr_start_subtitle buffered=\(cycle.bufferedOggChunks.count)")
        for bufferedChunk in cycle.bufferedOggChunks.dropLast() {
            cycle.asr.sendOggOpusChunk(bufferedChunk, isLast: false)
        }
        if let lastChunk = cycle.bufferedOggChunks.last {
            cycle.asr.sendOggOpusChunk(lastChunk, isLast: lastChunkIsFinal)
        }
        cycle.bufferedOggChunks.removeAll(keepingCapacity: true)
        return true
    }

    private func sendFinalOggChunkIfNeeded(recordingDuration: TimeInterval) {
        guard !sentFinalAudioChunk else { return }
        sentFinalAudioChunk = true
        cancelAudioEndTimeout()
        recordingInactivityTimer?.invalidate()
        // 诊断锚点：音频流到达跨度 vs 录音时长。跨度远大于录音时长 = BLE 侧积压拖尾；
        // 跨度≈0 且 frames 少 = 设备侧没发帧。2026-10-11 排查识别延迟时加。
        let streamSpan = (firstAudioFrameAt != nil && lastAudioFrameAt != nil)
            ? lastAudioFrameAt!.timeIntervalSince(firstAudioFrameAt!)
            : 0
        NSLog("Audio stream summary frames=%d span=%.3fs recording=%.3fs",
              receivedAudioFrames, streamSpan, recordingDuration)
        enterFinalizingState(reason: "final_audio_sent")
        if !asrStarted && recordingDuration < minimumRecordingDuration {
            cancelShortRecording()
            return
        }
        if receivedAudioFrames == 0 {
            finishWithASRError("No audio frames from device")
            return
        }

        let finalChunk = oggMuxer.finish()
        debugAudioRecorder.append(finalChunk)
        finishDebugAudioRecording(recordingDuration: recordingDuration)
        sendOrBufferOggChunk(finalChunk, isLast: true, canStartASR: true)
        statusController.setStatus("Processing")
        sendUIStateForActiveDevice("thinking")
    }

    /// 调试音频落盘唯一出口：主 ogg + 侧车 + （增强会话）raw 配对收尾。
    /// 传输层指标口径与 Audio stream summary 日志一致（frames/span/recording）。
    private func finishDebugAudioRecording(recordingDuration: TimeInterval) {
        let streamSpan = (firstAudioFrameAt != nil && lastAudioFrameAt != nil)
            ? lastAudioFrameAt!.timeIntervalSince(firstAudioFrameAt!)
            : 0
        let sidecar = DebugAudioSidecar(
            source: currentSessionSource.rawValue,
            deviceClass: currentSessionSource.deviceClassTag,
            sessionID: activeSessionID,
            frames: receivedAudioFrames,
            streamSpanSeconds: streamSpan,
            recordingSeconds: recordingDuration,
            droppedFrames: audioSeqGapTracker.droppedFrames,
            noiseSuppression: audioEnhancer != nil)
        debugAudioRecorder.finish(sidecar: sidecar)
        if audioEnhancer != nil {
            rawDebugAudioRecorder.append(rawOggMuxer.finish())
            rawDebugAudioRecorder.finish()
        }
    }

    private func shouldSendPartialToDevice() -> Bool {
        sentFinalAudioChunk
    }

    private var currentRecordingDuration: TimeInterval {
        guard let activeSessionStartedAt else { return 0 }
        return Date().timeIntervalSince(activeSessionStartedAt)
    }

    private func sendOrBufferOggChunk(_ chunk: Data, isLast: Bool, canStartASR: Bool) {
        if asrStarted {
            asr.sendOggOpusChunk(chunk, isLast: isLast)
            return
        }

        bufferedOggChunks.append(chunk)
        guard canStartASR else { return }
        if !startASRAndFlushBufferedChunks(lastChunkIsFinal: isLast) {
            finishWithASRError("Failed to start ASR")
        }
    }

    private func startASRAndFlushBufferedChunks(lastChunkIsFinal: Bool) -> Bool {
        guard !asrStarted else { return true }
        let profile = outputProfile(for: activeDeviceID)
        let useDefiniteSegments = shouldUseDefiniteSegments(for: profile)
        guard asr.start(options: ASRSessionOptions(
            hotwords: PunctuationHotwords.layered(config.asrHotwords,
                                                  enabled: config.punctuationHotwordsEnabled),
            dialogContext: recentDialogContext(),
            resultType: useDefiniteSegments ? .single : .full,
            showUtterances: useDefiniteSegments
        )) else {
            bufferedOggChunks.removeAll(keepingCapacity: true)
            return false
        }

        asrStarted = true
        LatencyTrace.emit("timeline", "event=asr_start buffered=\(bufferedOggChunks.count)")
        for bufferedChunk in bufferedOggChunks.dropLast() {
            asr.sendOggOpusChunk(bufferedChunk, isLast: false)
        }
        if let lastChunk = bufferedOggChunks.last {
            asr.sendOggOpusChunk(lastChunk, isLast: lastChunkIsFinal)
        }
        bufferedOggChunks.removeAll(keepingCapacity: true)
        return true
    }

    private func cancelShortRecording() {
        NSLog("Ignoring short recording under \(minimumRecordingDuration)s")
        cancelAudioEndTimeout()
        recordingInactivityTimer?.invalidate()
        bufferedOggChunks.removeAll(keepingCapacity: true)
        asr.cancel()
        asrStarted = false
        sentFinalAudioChunk = false
        pastedFinalText = false
        debugAudioRecorder.discard()
        rawDebugAudioRecorder.discard()
        statusController.setStatus("Ready")
        statusController.hideOverlay()
        sendUIStateForActiveDevice("ready")
        mainInputState = .ready
    }

    /// - Parameter allowTargetedAlign: 本轮是否还允许 targeted 本地对齐兜底。对齐
    ///   NONE/失败后回退重入本函数时必须传 false——否则门控未命中会再次触发对齐，
    ///   形成「吞轮→对齐→回退→再对齐」循环（对齐每轮至多一次）。
    private func finishWithFinalText(_ rawText: String, allowTargetedAlign: Bool = true) {
        // 2026-12-23：短句/短语（≤12 grapheme）去掉 ASR 尾随自动标点 ——「上海。」→「上海」。
        let text = ShortUtterancePunctuation.strippingTrailingPunctuation(rawText)
        if text != rawText {
            NSLog("short utterance punctuation stripped raw_len=%d out_len=%d",
                  rawText.utf8.count, text.utf8.count)
        }
        debugAudioRecorder.updateLastSidecar(finalText: text)
        guard !pastedFinalText else { return }
        // 批次 2 交付 B：追问「第几个」的序数应答最优先（早于旧解析器与 targeted
        // 拦截；非应答一律放行，标点独词路径不受影响——收口仍在 finishWithRefinedText）。
        // 2026-12-23：「删除全部」的「确认」应答最优先（早于旧解析器与 targeted 拦截）。
        if handlePendingFieldClearIfMatched(text) { return }
        if handlePendingClarificationIfMatched(text) { return }
        // 语音编辑指令拦截（方案 §5.6/§4 关键原则 1）：必须在 beginSessionHistory /
        // 精修 / 翻译 / 粘贴之前判定；命中即整轮按命令处理并 return（不粘贴、不写历史）。
        if handleVoiceEditCommandIfMatched(text) { return }
        // WIN命令（2026-12-10 F13）：「复制/粘贴/剪切」→ 前台应用 Cmd+C/V/X。
        if handleWinCommandIfMatched(text) { return }
        // 回车/换行命令（2026-12-22）：整句「回车/换行」→ 前台输入一次 Return。
        if handleEnterCommandIfMatched(text) { return }
        // targeted 编辑（删除/替换最近一次输入中的指定词）：旧解析器优先、targeted
        // 其次（互不重叠）；同样命中即整轮接管并 return。
        if handleVoiceTargetedEditIfMatched(text, allowAlign: allowTargetedAlign) { return }
        // 标点独词输入：整轮 final 只说了标点名（如「逗号」）→ 直接注入符号
        // 本身。必须在改写对/精修之前拦截——精修 L1 规则会剥句首孤立标点，
        // 纯符号过精修管线会被清空，LLM 也无句子可修；字幕/翻译分支由
        // finishWithRefinedText 统一收口（译文标点形态交给翻译器）。
        if let symbol = SpokenPunctuation.symbolIfSoleUtterance(text) {
            NSLog("spoken punctuation only: '%@' -> '%@'", text, symbol)
            cancelStreamingRefinement()
            beginSessionHistory(rawAsr: text)
            finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
            finishWithRefinedText(symbol)
            return
        }
        // 会话历史草稿（用户数据飞轮 P0-3）：final 文本产出即建立，落库在
        // finishWithRefinedText（所有收口路径统一经过）。
        beginSessionHistory(rawAsr: text)
        // 新会话开始 = 上一轮编辑追踪窗口提前结束（Typeless track 边界同款）。
        finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
        // 改写对应用闭环（用户数据飞轮，doubao 方案 §3.1 应用位置 1）：全句精确命中
        // 改写对 → 直接替换（毫秒级零 LLM，同一错误第二次不犯），use_count 落盘。
        if let applied = applyCorrectionPairExact(rawAsr: text) {
            finishWithRefinedText(applied)
            return
        }
        // LLM 流式精修（对齐 Windows RefineStream 语义）：final 原文先经 LLM 改写，
        // overlay 进 refining 态后 token 增量追加（~60ms 节流）；失败/热词丢失/预算
        // 超时回退原文，SSE 失败客户端内部自动回退非流式。
        if config.refineEnabled, !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            // B3：短文本跳过精修，直接粘贴原文。
            guard text.trimmingCharacters(in: .whitespacesAndNewlines).count >= kRefineMinChars else {
                NSLog("refine skipped (short text) len=%d", text.utf8.count)
                cancelStreamingRefinement()
                finishWithRefinedText(text)
                return
            }
            statusController.showRefining(text, deviceID: activeDeviceID)
            cancelStreamingRefinement()
            let token = RefineCancelToken()
            refinementCancelToken = token
            let overlayDeviceID = activeDeviceID
            // B1 打点：begin 时刻，首 token/complete 分段耗时全靠它。
            let refineBeginAt = Date()
            NSLog("refine begin text_len=%d", text.utf8.count)
            // 节流状态（onToken 串行到达于 URLSession 线程，仅此处读写）。
            var accumulated = ""
            var lastUpdateAt = Date.distantPast
            var didLogFirstToken = false
            refiner.refineStream(
                text,
                promptOverride: config.refinePrompt,
                hotwords: hotwordsForLlmPrompts(),
                corrections: correctionPairsForLlmPrompts(),
                cancel: token,
                onToken: { [weak self] delta in
                    guard let self, !token.isCancelled, !self.pastedFinalText else { return }
                    if !didLogFirstToken {
                        didLogFirstToken = true
                        let ms = Int(Date().timeIntervalSince(refineBeginAt) * 1000)
                        NSLog("refine first token ms=%d", ms)
                        // onToken 在 URLSession 回调线程，定时器失效切回主线程。
                        DispatchQueue.main.async {
                            self.refineFirstTokenTimer?.invalidate()
                            self.refineFirstTokenTimer = nil
                        }
                    }
                    accumulated += delta
                    let now = Date()
                    guard now.timeIntervalSince(lastUpdateAt) >= 0.06 else { return }
                    lastUpdateAt = now
                    let snapshot = accumulated
                    DispatchQueue.main.async {
                        guard !token.isCancelled, !self.pastedFinalText else { return }
                        self.statusController.appendPartial(snapshot, deviceID: overlayDeviceID)
                    }
                },
                // 思考链活动同样证明端点存活：失效首 token 预算，防默认开思考的
                // 模型被 2.5s 预算误杀（总预算仍全程 armed 兜底思考过长的长尾）。
                onActivity: { [weak self] in
                    DispatchQueue.main.async {
                        self?.refineFirstTokenTimer?.invalidate()
                        self?.refineFirstTokenTimer = nil
                    }
                },
                onComplete: { [weak self] ok, result, fallback in
                    DispatchQueue.main.async {
                        guard let self, !token.isCancelled, !self.pastedFinalText else { return }
                        self.refinementCancelToken = nil
                        self.cancelRefineBudgetTimers()
                        var reason = fallback
                        if ok, !result.isEmpty,
                           !resultKeepsHotwords(
                               original: text, refined: result, hotwords: self.config.asrHotwords
                           ) {
                            reason = .hotwordGuard
                        }
                        NSLog("refine complete ok=%d ms=%d out_len=%d fallback=%@",
                              ok ? 1 : 0, Int(Date().timeIntervalSince(refineBeginAt) * 1000),
                              result.utf8.count, reason.rawValue)
                        if ok, !result.isEmpty, reason != .hotwordGuard {
                            // 纠错对挖掘（用户数据飞轮 P0-1）：original→refined 提取最小
                            // 替换片段对落盘，供后续精修 prompt few-shot 注入。
                            self.recordCorrectionPairs(original: text, refined: result)
                            // 热词候选挖掘（用户数据飞轮 P0-2，对齐 Windows
                            // MineHotwordCandidatesFromRefinement）：refined 新出现的
                            // 标识符样式词计数入池，达阈值提示用户确认。
                            self.mineHotwordCandidates(original: text, refined: result)
                            // 用最终累积文本做最后一次 UI 刷新。
                            self.statusController.showPartial(result, deviceID: overlayDeviceID)
                            self.finishWithRefinedText(result)
                        } else {
                            self.finishWithRefinedText(text)
                        }
                    }
                }
            )
            // B2：预算定时器在启动精修后 arm——放协调器层是为了覆盖
            // 「SSE 失败→非流式重发」的内部回退总时长（client 层看不到全程）。
            armRefineBudgetTimers(text: text, token: token, beginAt: refineBeginAt)
            return
        }
        finishWithRefinedText(text)
    }

    private func finishWithRefinedText(_ text: String) {
        guard !pastedFinalText else { return }
        // 热词使用统计：最终文本（精修或原文）中命中的热词计数 + 刷新时间戳
        //（对齐 Windows RecordHotwordUsageFromText；仅主线程调用，无锁）。
        recordHotwordUsage(fromText: text)
        // 会话历史落库（用户数据飞轮 P0-3）：refined/injected 先按 final 文本记，
        // translate 成功后回填 injected（见下方 transform 分支）。
        let sessionHistoryID = completeSessionHistory(finalText: text)
        let profile = outputProfile(for: activeDeviceID)
        if profile.target == .subtitle {
            pastedFinalText = true
            pendingPasteState = .idle
            let deviceID = activeDeviceID
            if !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                showSubtitleText(text, profile: profile, deviceID: deviceID)
            }
            finishRecognitionCycle()
            statusController.hideOverlay()
            statusController.setStatus("Ready")
            sendUIStateForActiveDevice("ready")
            mainInputState = .ready
            return
        }
        if text.isEmpty {
            pastedFinalText = true
            pendingPasteState = .idle
            finishRecognitionCycle()
            statusController.hideOverlay()
            statusController.setStatus("Ready")
            sendUIStateForActiveDevice("ready")
            mainInputState = .ready
            return
        }

        if profile.transform == .translate {
            pastedFinalText = true
            statusController.setStatus("Translating")
            transformText(text, profile: profile, deviceID: activeDeviceID) { [weak self] result in
                guard let self else { return }
                switch result {
                case .success(let translatedText):
                    // 会话历史回填实际注入文本（与 refined 不同：翻译产物）。
                    if let sessionHistoryID {
                        self.sessionHistoryStore?.updateInjectedText(
                            id: sessionHistoryID, text: translatedText
                        )
                    }
                    self.enterPendingConfirmation(text: translatedText)
                case .failure(let error):
                    self.finishWithASRError(error.localizedDescription)
                }
            }
            return
        }

        enterPendingConfirmation(text: text)
    }

    private func enterPendingConfirmation(text: String) {
        pastedFinalText = true
        lastRecoverableText = text
        lastRecoverablePeripheralID = activePeripheralID
        statusController.setHasRecoverableInput(true)
        pendingPasteState = .waitingToPaste(text: text)
        pendingPasteEnteredAt = Date()
        if let peripheralID = activePeripheralID {
            mainInputState = .pendingConfirmation(peripheralID: peripheralID)
        }
        NSLog("Enter pending confirmation dev=VS-%@ text_len=%d (overlay showFinal)",
              activeDeviceID ?? "unknown", text.utf8.count)
        statusController.showFinal(text, deviceID: activeDeviceID) { [weak self] in
            NSLog("Pending confirmation hidden; committing paste text_len=%d", text.utf8.count)
            self?.commitPendingPaste(text: text, manual: false)
        }
        sendUIStateForActiveDevice("pending_confirmation", text: text)
    }

    private func handleDefiniteSegment(_ segment: ASRSegment) {
        guard segment.definite, let deviceID = activeDeviceID else { return }
        let profile = outputProfile(for: deviceID)
        guard shouldUseDefiniteSegments(for: profile) else { return }
        statusController.hideOverlay(deviceID: deviceID)
        showSubtitleText(segment.text, profile: profile, deviceID: deviceID)
    }

    private func handleSubtitleDefiniteSegment(_ segment: ASRSegment, peripheralID: UUID) {
        guard segment.definite, let cycle = activeSubtitleCycle(peripheralID: peripheralID) else { return }
        let profile = outputProfile(for: cycle.deviceID)
        guard shouldUseDefiniteSegments(for: profile) else { return }
        statusController.hideOverlay(deviceID: cycle.deviceID)
        showSubtitleText(segment.text, profile: profile, deviceID: cycle.deviceID)
    }

    private func finishSubtitleCycleWithFinalText(peripheralID: UUID, sessionID: UInt32, text: String) {
        guard let cycle = subtitleCycle(peripheralID: peripheralID, sessionID: sessionID),
              !cycle.finishedFinalText
        else { return }
        cycle.finishedFinalText = true
        NSLog("Subtitle final text dev=VS-\(cycle.deviceID ?? "unknown") session=\(sessionID) text_len=\(text.count)")
        let profile = outputProfile(for: cycle.deviceID)
        if !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            showSubtitleText(text, profile: profile, deviceID: cycle.deviceID) { [weak self] didShowSubtitle in
                guard let self else { return }
                self.finishSubtitleCycle(
                    peripheralID: peripheralID,
                    sessionID: sessionID,
                    hideOverlay: didShowSubtitle &&
                        self.shouldHideOverlayForFinishedSubtitleCycle(
                            peripheralID: peripheralID,
                            sessionID: sessionID
                        )
                )
            }
            return
        }
        finishSubtitleCycle(
            peripheralID: peripheralID,
            sessionID: sessionID,
            hideOverlay: shouldHideOverlayForFinishedSubtitleCycle(peripheralID: peripheralID, sessionID: sessionID)
        )
    }

    private func finishSubtitleCycleWithError(peripheralID: UUID, sessionID: UInt32, message: String) {
        guard let cycle = subtitleCycle(peripheralID: peripheralID, sessionID: sessionID) else { return }
        NSLog("ASR error VS-\(cycle.deviceID ?? "unknown"): \(message)")
        cycle.asr.cancel()
        cycle.debugAudioRecorder.discard()
        cancelSubtitleAudioEndTimeout(cycle)
        clearActiveSubtitleSession(peripheralID: peripheralID, sessionID: sessionID)
        if !hasActiveSubtitleSession(peripheralID: peripheralID) {
            statusController.showError(message, deviceID: cycle.deviceID) { [weak self] in
                self?.ble.sendUIState("ready", to: peripheralID)
            }
        }
        subtitleCycles.removeValue(forKey: SubtitleCycleKey(peripheralID: peripheralID, sessionID: sessionID))
    }

    private func cancelSubtitleCycle(peripheralID: UUID, reason: String) {
        guard let cycle = activeSubtitleCycle(peripheralID: peripheralID) else { return }
        NSLog("Cancel subtitle cycle VS-\(cycle.deviceID ?? "unknown") reason=\(reason)")
        cycle.asr.cancel()
        cycle.debugAudioRecorder.discard()
        cancelSubtitleAudioEndTimeout(cycle)
        statusController.hideOverlay(deviceID: cycle.deviceID)
        ble.sendUIState("ready", to: peripheralID)
        clearActiveSubtitleSession(peripheralID: peripheralID, sessionID: cycle.sessionID)
        subtitleCycles.removeValue(
            forKey: SubtitleCycleKey(peripheralID: peripheralID, sessionID: cycle.sessionID)
        )
    }

    private func finishSubtitleCycle(peripheralID: UUID, sessionID: UInt32, hideOverlay: Bool) {
        guard let cycle = subtitleCycle(peripheralID: peripheralID, sessionID: sessionID) else { return }
        NSLog("Subtitle cycle finish dev=VS-\(cycle.deviceID ?? "unknown") session=\(sessionID) hide_overlay=\(hideOverlay) active=\(activeSubtitleSessions[peripheralID].map(String.init) ?? "nil")")
        if hideOverlay {
            statusController.hideOverlay(deviceID: cycle.deviceID)
        }
        clearActiveSubtitleSession(peripheralID: peripheralID, sessionID: sessionID)
        if !hasActiveSubtitleSession(peripheralID: peripheralID) {
            statusController.setStatus("Ready")
            ble.sendUIState("ready", to: peripheralID)
        }
        subtitleCycles.removeValue(forKey: SubtitleCycleKey(peripheralID: peripheralID, sessionID: sessionID))
    }

    private func shouldHideOverlayForFinishedSubtitleCycle(peripheralID: UUID, sessionID: UInt32) -> Bool {
        isActiveSubtitleCycle(peripheralID: peripheralID, sessionID: sessionID) ||
            !hasActiveSubtitleSession(peripheralID: peripheralID)
    }

    private func canUpdateOverlayForSubtitleCycle(peripheralID: UUID, sessionID: UInt32) -> Bool {
        activeSubtitleSessions[peripheralID].map { $0 == sessionID } ?? true
    }

    private func shouldSendSubtitlePartialToDevice(_ cycle: SubtitleCycle) -> Bool {
        guard isActiveSubtitleCycle(peripheralID: cycle.peripheralID, sessionID: cycle.sessionID) else {
            return false
        }
        return cycle.sentFinalAudioChunk
    }

    private func subtitleCycle(peripheralID: UUID, sessionID: UInt32) -> SubtitleCycle? {
        subtitleCycles[SubtitleCycleKey(peripheralID: peripheralID, sessionID: sessionID)]
    }

    private func activeSubtitleCycle(peripheralID: UUID) -> SubtitleCycle? {
        guard let sessionID = activeSubtitleSessions[peripheralID] else { return nil }
        return subtitleCycle(peripheralID: peripheralID, sessionID: sessionID)
    }

    private func isActiveSubtitleCycle(peripheralID: UUID, sessionID: UInt32) -> Bool {
        activeSubtitleSessions[peripheralID] == sessionID
    }

    private func hasActiveSubtitleSession(peripheralID: UUID) -> Bool {
        activeSubtitleSessions[peripheralID] != nil
    }

    private func clearActiveSubtitleSession(peripheralID: UUID, sessionID: UInt32) {
        if activeSubtitleSessions[peripheralID] == sessionID {
            activeSubtitleSessions.removeValue(forKey: peripheralID)
        }
    }

    private func cancelSubtitleCycles(peripheralID: UUID, reason: String) {
        NSLog("Cancel subtitle cycles \(peripheralID) reason=\(reason)")
        activeSubtitleSessions.removeValue(forKey: peripheralID)
        let keys = subtitleCycles.keys.filter { $0.peripheralID == peripheralID }
        for key in keys {
            guard let cycle = subtitleCycles[key] else { continue }
            cycle.asr.cancel()
            cycle.debugAudioRecorder.discard()
            cancelSubtitleAudioEndTimeout(cycle)
            subtitleCycles.removeValue(forKey: key)
        }
        statusController.hideOverlay(deviceID: deviceID(for: peripheralID))
        ble.sendUIState("ready", to: peripheralID)
    }

    private func showSubtitleText(
        _ text: String,
        profile: OutputProfile,
        deviceID: String?,
        completion: ((Bool) -> Void)? = nil
    ) {
        guard let deviceID else {
            completion?(false)
            return
        }
        // 标点独词转换（幂等：已是符号则原样直通）——字幕路径（含字幕周期
        // final 与 definite segment）不经过 finishWithFinalText，须在此收口。
        let text = SpokenPunctuation.symbolIfSoleUtterance(text) ?? text
        transformText(text, profile: profile, deviceID: deviceID) { [weak self] result in
            guard let self else { return }
            switch result {
            case .success(let outputText):
                NSLog("Subtitle show text dev=VS-\(deviceID) text_len=\(outputText.count)")
                self.subtitleController.show(
                    text: outputText,
                    deviceID: deviceID,
                    color: self.config.themeColor(for: deviceID)
                )
                completion?(true)
            case .failure(let error):
                self.statusController.showError(error.localizedDescription, deviceID: deviceID)
                completion?(false)
            }
        }
    }

    private func transformText(
        _ text: String,
        profile: OutputProfile,
        deviceID: String?,
        completion: @escaping (Result<String, Error>) -> Void
    ) {
        guard profile.transform == .translate else {
            completion(.success(text))
            return
        }
        translator.translate(
            text,
            targetLanguage: profile.translationTarget,
            hotwords: hotwordsForLlmPrompts()
        ) { [weak self] result in
            DispatchQueue.main.async {
                guard self != nil else { return }
                completion(result)
            }
        }
    }

    // MARK: - 流式精修取消与热词使用统计（对齐 Windows CancelStreamingRefinement /
    // HotwordsForLlmPrompts / RecordHotwordUsageFromText）

    /// 取消进行中的流式精修（新会话开始/取消识别/配置热更新时调用；仅主线程）。
    private func cancelStreamingRefinement() {
        refinementCancelToken?.cancel()
        refinementCancelToken = nil
        cancelRefineBudgetTimers()
    }

    // MARK: - 精修预算超时回退（B2；Windows 对齐见方案 B7）

    /// arm 双预算定时器（仅主线程；重复 arm 前先清旧的，防悬挂定时器误杀后续会话）。
    /// 首 token 预算单独一个，onToken 首次到达即失效；总预算全程 armed。
    private func armRefineBudgetTimers(text: String, token: RefineCancelToken, beginAt: Date) {
        cancelRefineBudgetTimers()
        refineFirstTokenTimer = Timer.scheduledTimer(
            withTimeInterval: kRefineFirstTokenBudget, repeats: false
        ) { [weak self] _ in
            self?.handleRefineBudgetExceeded(token: token, beginAt: beginAt, text: text,
                                             kind: "first_token")
        }
        let totalBudget = max(kRefineTotalBudgetFloor,
                              kRefineTotalBudgetPerByte * Double(text.utf8.count))
        refineTotalTimer = Timer.scheduledTimer(
            withTimeInterval: totalBudget, repeats: false
        ) { [weak self] _ in
            self?.handleRefineBudgetExceeded(token: token, beginAt: beginAt, text: text,
                                             kind: "total")
        }
    }

    private func cancelRefineBudgetTimers() {
        refineFirstTokenTimer?.invalidate()
        refineFirstTokenTimer = nil
        refineTotalTimer?.invalidate()
        refineTotalTimer = nil
    }

    /// 预算触发：取消精修（迟到的 complete 被 token 守卫丢弃）+ 回退原文走完既有粘贴链路。
    private func handleRefineBudgetExceeded(token: RefineCancelToken, beginAt: Date,
                                            text: String, kind: String) {
        // 二次校验会话身份：过期定时器误触发为无害 no-op。
        guard refinementCancelToken === token, !pastedFinalText else { return }
        NSLog("refine budget exceeded (%@) after %dms; pasting original text_len=%d",
              kind, Int(Date().timeIntervalSince(beginAt) * 1000), text.utf8.count)
        token.cancel()
        refinementCancelToken = nil
        cancelRefineBudgetTimers()
        finishWithRefinedText(text)
    }

    private var hotwordUsageURL: URL {
        AppConfig.configDirectory.appendingPathComponent("hotword_usage.json")
    }

    /// 精修/翻译 prompt 热词段：评分 top-50（高频 × 新近度 × 手动加权，对齐 Windows
    /// HotwordsForLlmPrompts——防大库稀释小模型注意力；ASR 通道热词不受此裁剪）。
    private func hotwordsForLlmPrompts() -> [String] {
        if hotwordUsageStore == nil {
            hotwordUsageStore = HotwordSelector.loadUsage(url: hotwordUsageURL)
        }
        return HotwordSelector.trimForPrompt(
            hotwordUsageStore ?? [:],
            hotwords: config.asrHotwords,
            maxWords: kHotwordPromptMaxWords,
            nowS: Int64(Date().timeIntervalSince1970)
        )
    }

    /// 最终文本命中热词的计数与时间戳刷新（大小写不敏感子串匹配），立即落盘。
    private func recordHotwordUsage(fromText text: String) {
        guard !text.isEmpty, !config.asrHotwords.isEmpty else { return }
        if hotwordUsageStore == nil {
            hotwordUsageStore = HotwordSelector.loadUsage(url: hotwordUsageURL)
        }
        var store = hotwordUsageStore ?? [:]
        HotwordSelector.recordUsage(
            &store, text: text, hotwords: config.asrHotwords,
            nowS: Int64(Date().timeIntervalSince1970)
        )
        hotwordUsageStore = store
        HotwordSelector.saveUsage(store, url: hotwordUsageURL)
    }

    private var usageEventsURL: URL {
        (userDataDirectoryOverride ?? AppConfig.configDirectory)
            .appendingPathComponent("usage_events.jsonl")
    }

    /// 负信号事件落 JSONL（用户数据飞轮 P1-1；对齐 WeType「上屏与回退都记录」）。
    /// 只记文本长度与热词命中名单，绝不记文本本身。
    private func recordUsageEvent(
        kind: String, text: String?, dwellSeconds: TimeInterval? = nil
    ) {
        let lowered = (text ?? "").lowercased()
        let matched = config.asrHotwords.filter { !$0.isEmpty && lowered.contains($0.lowercased()) }
        UsageEventLog.append(
            url: usageEventsURL,
            event: UsageEvent(
                kind: kind,
                ts: Int64(Date().timeIntervalSince1970),
                deviceID: activeDeviceID,
                textLength: (text ?? "").count,
                hotwords: matched,
                dwellSeconds: dwellSeconds
            )
        )
    }

    /// 取消结果文本中命中的热词负样本记分（评分负项，P1-1 采集的消费端）。
    private func recordHotwordNegative(fromText text: String) {
        guard !text.isEmpty, !config.asrHotwords.isEmpty else { return }
        if hotwordUsageStore == nil {
            hotwordUsageStore = HotwordSelector.loadUsage(url: hotwordUsageURL)
        }
        var store = hotwordUsageStore ?? [:]
        HotwordSelector.recordNegative(&store, text: text, hotwords: config.asrHotwords)
        hotwordUsageStore = store
        HotwordSelector.saveUsage(store, url: hotwordUsageURL)
    }

    private var correctionPairsURL: URL {
        (userDataDirectoryOverride ?? AppConfig.configDirectory)
            .appendingPathComponent("correction_pairs.json")
    }

    /// 精修 prompt 纠错 few-shot 段候选（用户数据飞轮 P0-1，对齐 Windows
    /// CorrectionPairsForLlmPrompts）：按 count/新近度 top-8，每次精修从磁盘现读，
    /// 不做内存缓存——文件小且写点分散。
    private func correctionPairsForLlmPrompts() -> [CorrectionPair] {
        return CorrectionPairs.trimForPrompt(
            CorrectionPairs.load(url: correctionPairsURL),
            maxPairs: kCorrectionPromptMaxPairs,
            app: frontmostAppBundleID?()
        )
    }

    /// 精修完成后的纠错对挖掘：original→refined 提取最小替换片段对，经 B13 单写
    /// 入口落盘 correction_pairs.json（与 config.toml 同目录），按当前前台应用
    /// 分桶（doubao §3.4：微信聊天桶与 IDE 桶的改写几乎不重叠）。
    private func recordCorrectionPairs(original: String, refined: String) {
        guard original != refined else { return }
        CorrectionPairs.recordToDisk(
            url: correctionPairsURL,
            pairs: CorrectionPairs.extractReplacementPairs(original, refined),
            nowTs: Int64(Date().timeIntervalSince1970),
            app: frontmostAppBundleID?() ?? ""
        )
    }

    /// 改写对全句精确命中应用（doubao 方案 §3.1 应用位置 1）：命中即返回替换文本
    /// 并把 use_count 落盘；未命中/库停用返回 nil 走既有精修管线。
    private func applyCorrectionPairExact(rawAsr: String) -> String? {
        let url = correctionPairsURL
        guard let pair = CorrectionPairs.exactReplacement(
            for: rawAsr, in: CorrectionPairs.load(url: url), app: frontmostAppBundleID?()
        ) else { return nil }
        CorrectionPairs.markUsedOnDisk(
            url: url, pair: pair, nowTs: Int64(Date().timeIntervalSince1970)
        )
        appliedCorrectionPair = pair
        NSLog("correction pair applied exact: len=%d", pair.after.utf8.count)
        return pair.after
    }

    private var hotwordCandidatesFileURL: URL {
        (userDataDirectoryOverride ?? AppConfig.configDirectory)
            .appendingPathComponent("hotword_candidates.json")
    }

    /// 精修完成后的热词候选挖掘（用户数据飞轮 P0-2，对齐 Windows
    /// MineHotwordCandidatesFromRefinement/RecordAndNotifyHotwordCandidates）：
    /// refined 新出现的标识符样式词走 B13 单写入口计数，本次新晋达阈值的词弹悬浮
    /// 提示（Windows 同款「托盘可能被静默、悬浮消息保证必现」策略），由用户在
    /// 设置-热词候选区确认加入/忽略——挖掘只产候选，绝不自动入表。
    private func mineHotwordCandidates(original: String, refined: String) {
        let mined = HotwordCandidateMiner.mineRefinementCandidates(
            original: original, refined: refined, existingHotwords: config.asrHotwords
        )
        guard !mined.isEmpty else { return }
        let suggestions = HotwordCandidateMiner.recordToDisk(url: hotwordCandidatesFileURL, words: mined)
        guard !suggestions.isEmpty else { return }
        NSLog("hotword candidates suggested: %@", suggestions.joined(separator: ", "))
        let suffix = trText?("hotwordCandidateNotifyBodySuffix") ?? "hotwordCandidateNotifyBodySuffix"
        statusController.showTimedMessage(suggestions.joined(separator: ", ") + suffix, duration: 3)
    }

    /// 最近精修文本作为火山 dialog_ctx 上下文（用户数据飞轮 P1-6，零新数据纯接线）：
    /// 取最近完成会话的 refined 文本（latestRefinedTexts 旧→新，符合对话语序），
    /// 总量截到 600 字符（dialog_ctx 预算 800 tokens，留余量给分词差异）——让
    /// 同音纠错在 ASR 第一遍发生，而不是等精修兜底。
    private func recentDialogContext() -> [String] {
        guard let store = sessionHistoryStore else { return [] }
        var dialog: [String] = []
        var total = 0
        for text in store.latestRefinedTexts(limit: 3) {
            let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmed.isEmpty else { continue }
            if total + trimmed.count > 600 { break }
            dialog.append(trimmed)
            total += trimmed.count
        }
        return dialog
    }

    /// 会话历史草稿（用户数据飞轮 P0-3）：final 文本产出即建立；空文本/工厂未装配
    ///（测试默认 nil）跳过。库打开/迁移失败降级停用，绝不阻塞主链路。
    private func beginSessionHistory(rawAsr: String) {
        pendingSessionHistory = nil
        guard let makeStore = makeSessionHistoryStore,
              !rawAsr.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else { return }
        if sessionHistoryStore == nil {
            sessionHistoryStore = makeStore(SessionHistoryStore.defaultURL)
        }
        guard sessionHistoryStore != nil else { return }
        let profile = outputProfile(for: activeDeviceID)
        let hotwordsJSON = config.asrHotwords.isEmpty
            ? nil
            : (try? JSONSerialization.data(withJSONObject: config.asrHotwords))
                .flatMap { String(data: $0, encoding: .utf8) }
        pendingSessionHistory = PendingSessionHistory(
            id: UUID().uuidString,
            createdAt: Int64(Date().timeIntervalSince1970),
            deviceID: activeDeviceID,
            asrProvider: config.asrProvider.rawValue,
            mode: profile.transform == .translate ? "translate" : "original",
            rawAsr: rawAsr,
            duration: mainInputState.startedAt.map { Date().timeIntervalSince($0) },
            hotwordsSent: hotwordsJSON
        )
    }

    /// 历史落库（用户数据飞轮 P0-3）：返回行 ID 供 translate 回填 injected。
    private func completeSessionHistory(finalText: String) -> String? {
        guard let store = sessionHistoryStore, let pending = pendingSessionHistory else {
            pendingSessionHistory = nil
            return nil
        }
        pendingSessionHistory = nil
        var record = SessionHistoryRecord(
            id: pending.id,
            createdAt: pending.createdAt,
            deviceID: pending.deviceID,
            asrProvider: pending.asrProvider,
            mode: pending.mode,
            rawAsr: pending.rawAsr,
            refinedText: finalText,
            injectedText: finalText,
            duration: pending.duration,
            hotwordsSent: pending.hotwordsSent
        )
        // 客户端元数据：app 版本（Typeless app_version 字段的等价物）。
        if let version = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String {
            record.clientMetadata = "{\"app_version\":\"\(version)\"}"
        }
        store.insert(record)
        lastSessionHistoryID = pending.id
        return pending.id
    }

    // ---- 编辑追踪（用户数据飞轮 P0-2，Typeless 方案：上屏之后才算完）----
    // 注入成功后启动有限读窗（8s 首读 + 每 10s 一读、最多 5 读）：读到的焦点字段
    // 与注入文本做区间 diff，产物（改动 span）落 history.edited_text 并把「注入→
    // 编辑后」对按 source=edit 记入纠错对库——用户手动修改是最强纠错信号。
    // 隐私红线：字段全文只在内存参与 diff，落库的只有改动 span；读取闭包未装配
    //（测试/未授权）整个追踪静默停用。

    private func beginEditTracking(injectedText: String) {
        finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
        guard let readFocusedFieldText, let historyID = lastSessionHistoryID,
              !injectedText.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else { return }
        editTrackingGeneration += 1
        editTrackingSession = EditTrackingSession(
            historyID: historyID, injectedText: injectedText, attempts: 0
        )
        if let store = sessionHistoryStore {
            store.updateEditedText(
                id: historyID, text: nil,
                status: EditTrackingStatus.pending, attempts: 0
            )
        }
        scheduleEditTrackingAttempt(delay: kEditTrackingFirstDelay)
    }

    private func scheduleEditTrackingAttempt(delay: TimeInterval) {
        guard editTrackingSession != nil else { return }
        let generation = editTrackingGeneration
        DispatchQueue.main.asyncAfter(deadline: .now() + delay) { [weak self] in
            self?.runEditTrackingAttempt(generation: generation)
        }
    }

    private func runEditTrackingAttempt(generation: Int) {
        guard generation == editTrackingGeneration, let tracking = editTrackingSession else { return }
        editTrackingSession?.attempts += 1
        // 焦点不可读（应用无 AX 树/权限/无文本焦点）：窗口内重试，耗尽判 TIMEOUT。
        guard let fieldText = readFocusedFieldText?(), !fieldText.isEmpty else {
            if let current = editTrackingSession, current.attempts >= kEditTrackingMaxAttempts {
                finishEditTracking(status: EditTrackingStatus.timeout, editedSpan: nil)
                return
            }
            scheduleEditTrackingAttempt(delay: kEditTrackingRetryDelay)
            return
        }
        // 未编辑（一致）或无法归因（公共前后缀 < 注入长度一半，焦点已切走/整体重写）：
        // 按无编辑收口（首次可读即收，避免无编辑会话烧满窗口）。
        guard let region = EditTracking.editedRegion(
            fieldText: fieldText, injectedText: tracking.injectedText
        ) else {
            finishEditTracking(status: EditTrackingStatus.extracted, editedSpan: nil)
            return
        }
        // 纯删除形态（字段侧中段为空）：无「错形→正形」锚点，不进纠错对库。
        guard !region.after.isEmpty else {
            finishEditTracking(status: EditTrackingStatus.extracted, editedSpan: nil)
            return
        }
        // 用户改动：落 history.edited_text（只存改动区间），并把「注入中段→编辑后」
        // 对按 source=edit 记入纠错对库（typeless P0-3 通道 2 的素材基础——用户手动
        // 修改是最强纠错信号）。
        finishEditTracking(status: EditTrackingStatus.extracted, editedSpan: region.after)
        let pairs = CorrectionPairs.extractReplacementPairs(region.before, region.after)
        CorrectionPairs.recordToDisk(
            url: correctionPairsURL, pairs: pairs,
            nowTs: Int64(Date().timeIntervalSince1970), source: "edit",
            app: frontmostAppBundleID?() ?? ""
        )
        NSLog("edit tracking captured span len=%d", region.after.utf8.count)
    }

    private func finishEditTracking(status: String, editedSpan: String?) {
        guard let tracking = editTrackingSession else { return }
        editTrackingSession = nil
        editTrackingGeneration += 1
        sessionHistoryStore?.updateEditedText(
            id: tracking.historyID, text: editedSpan, status: status, attempts: tracking.attempts
        )
        if status != EditTrackingStatus.pending {
            NSLog("edit tracking finished status=%@ attempts=%d", status, tracking.attempts)
        }
    }

    private func finishWithASRError(_ message: String) {
        NSLog("ASR error: \(message)")
        cancelAudioEndTimeout()
        asr.cancel()
        pendingPasteState = .idle
        debugAudioRecorder.discard()
        rawDebugAudioRecorder.discard()
        isShowingASRError = true
        errorRecoveryToken += 1
        let token = errorRecoveryToken
        let errorPeripheralID = activePeripheralID
        mainInputState = .error(peripheralID: errorPeripheralID)
        finishRecognitionCycle()
        sendUIStateForActiveDevice("error", text: message)
        statusController.showError(message, deviceID: activeDeviceID) { [weak self] in
            guard let self, self.errorRecoveryToken == token else { return }
            self.recoverFromASRError(hideOverlay: false)
        }
    }

    private func presentASRUpgradeAlert(url: URL, message: String) {
        statusController.hideOverlay { [weak self] in
            guard let self else { return }
            self.recoverFromASRError(hideOverlay: false)
            self.presentUpgradeAlertUI?(url, message)
        }
    }

    private func recoverFromASRError(hideOverlay: Bool = true) {
        guard isShowingASRError else { return }
        errorRecoveryToken += 1
        isShowingASRError = false
        if hideOverlay {
            statusController.hideOverlay()
        }
        if pairedDeviceIDs.isEmpty {
            statusController.setStatus("Pair a VoiceStick")
        } else {
            statusController.setStatus("Ready")
            sendUIStateForActiveDevice("ready")
            mainInputState = .ready
        }
    }

    private func commitPendingPaste(text: String, manual: Bool) {
        guard pendingPasteText == text else {
            return
        }

        completePendingPaste(text: text, manual: manual)
    }

    /// 无辅助功能权限时的注入兜底：悬浮窗提示（10s 节流，防编码器旋转等高频路径
    /// 刷屏）+ 转发 AppDelegate 弹每次启动一次的设置引导窗。
    private var lastAccessibilityWarningAt: Date?

    private func handleAccessibilityPermissionMissing() {
        let now = Date()
        if lastAccessibilityWarningAt == nil
            || now.timeIntervalSince(lastAccessibilityWarningAt!) > 10 {
            lastAccessibilityWarningAt = now
            statusController.showTimedMessage(
                (trText?("accessibilityPasteBlocked") ?? "accessibilityPasteBlocked"), duration: 2.5, deviceID: activeDeviceID
            )
        }
        onAccessibilityPermissionMissing?()
    }

    private func completePendingPaste(text rawText: String, manual: Bool) {
        // 批次 1（句中插入去句末句号，[output].midline_strip_period）：仅
        // focused_app 且配置开；读一次焦点字段，可读且光标后同一逻辑行还有非空白
        // 字符（句中插入）时去掉注入文本末尾一个句号。读不到字段（不可验证应用）
        // 原样注入，零行为变化。处理点在本入口 = 送 paste / lastInjection /
        // beginEditTracking 之前，历史库 injected 回填在后——三处记录一致，避免
        // 「记录的文本和字段里的不一致」重新制造 field_mismatch。翻译模式产物以
        // 句号结尾是正常语义，本逻辑同样适用（判定只看插入位置，不看模式）。
        // 独词标点安全网（幂等，与 Windows CompletePendingPaste 同口径）：
        // 上游 finishWithFinalText/showSubtitleText 已转换，这里兜未来任何旁路
        // 粘原文的路径——非独词/纯符号一律 nil 直通，零行为变化；语音编辑
        // 替换/撤销直调 paste 不经过本入口，不会被误转。
        let punctText = SpokenPunctuation.symbolIfSoleUtterance(rawText) ?? rawText
        let text = applyMidlinePeriodStrip(punctText)
        NSLog("Complete pending paste text_len=%d auto_enter=%d accessibility_trusted=%d midline_stripped=%d",
              text.utf8.count, config.autoEnter ? 1 : 0, (isProcessTrusted?() ?? false) ? 1 : 0,
              text != rawText ? 1 : 0)
        let shouldPressEnter = config.autoEnter
        // P3 反馈环保留信号（用户数据飞轮）：精确应用的对被用户确认保留 → recall+1。
        if let pair = appliedCorrectionPair {
            appliedCorrectionPair = nil
            CorrectionPairs.markRecalledOnDisk(url: correctionPairsURL, pair: pair)
        }
        // 负信号采集（P1-1）：确认动作 + 停留时长（疑惑度信号）。
        recordUsageEvent(
            kind: manual ? UsageEventKind.pasteManuallyConfirmed : UsageEventKind.pasteAutoConfirmed,
            text: text,
            dwellSeconds: Date().timeIntervalSince(pendingPasteEnteredAt)
        )
        pendingPasteState = .idle
        finishRecognitionCycle()
        statusController.setStatus("Ready")
        sendUIStateForActiveDevice("ready")
        mainInputState = .ready
        inputInjector.paste(text: text, pressEnter: shouldPressEnter)
        // 语音编辑：记录最近一次注入（方案 §6.1 记录点唯一 = 唯一粘贴 chokepoint）。
        // 无辅助功能权限时 paste 的 CGEvent 会被系统静默丢弃，此时不记，避免后续
        // 误以为自己注入过；新注入覆盖旧记录（始终只保留最近一次）。
        if !text.isEmpty, isProcessTrusted?() ?? false {
            lastInjection = LastInjection(
                text: text,
                remainingText: text,
                injectedAt: Date(),
                pressedEnter: shouldPressEnter,
                appID: frontmostAppBundleID?()
            )
            voiceEditGeneration += 1
            // 只记长度与目标应用（不记文本内容）：删除被 app_changed 拒绝时，
            // 日志要能直接看出「文本注入到了哪个应用」——2026-12-10 真机排查时
            // 缺这条只能去翻系统前台切换日志才能定位。
            NSLog("voice_edit record: len=%d app=%@", text.count,
                  lastInjection?.appID ?? "nil")
        }
        // 裸词成对符号（书名号→《》 等，SpokenPunctuation.pairSymbols）：
        // 粘贴后光标回移一格落到对中间。仅未自动回车时有意义（回车后光标已
        // 在下一行）；延迟发送避开 Cmd+V 落字处理（Chromium 系目标 paste 经
        // IPC 异步落字，立即发 Left 可能抢在落字前——最坏退化为光标停在对
        // 右侧，与无回移同效）；generation 守卫防延迟期间新注入把 Left 打进
        // 新上下文（与语音编辑轮询同款守卫）。
        if !shouldPressEnter, SpokenPunctuation.isPairSymbol(text),
           isProcessTrusted?() ?? false {
            let generation = voiceEditGeneration
            // 远控窗口的 Cmd+V 被 InputInjector 延后 settleDelay 才发出；
            // 回移 Left 必须排在它之后，否则光标会先左移、文字随后才落进对端。
            let caretDelay = RemoteDesktopClipboard.pairSymbolCaretDelay(for: lastInjection?.appID)
            DispatchQueue.main.asyncAfter(deadline: .now() + caretDelay) { [weak self] in
                guard let self, self.voiceEditGeneration == generation else { return }
                NSLog("pair caret: move left after injection len=%d", text.utf8.count)
                self.inputInjector.sendKeyCombo(
                    KeySpec(keyCode: 123, mediaKey: nil, displayText: "Left"))
            }
        }
        // 新注入清追问 pending 与撤销锚点（批次 2：pending 只等待对上一条指令的
        // 应答；新注入后字段必不等于编辑后状态，撤销记录一并作废）。
        pendingClarification = nil
        lastVoiceEdit = nil
        beginEditTracking(injectedText: text)
    }

    /// 句中句号剥离（交付 C 入口纯逻辑编排）：先做零成本预检（文本不以可剥离
    /// 句号结尾 → 不读字段，普通注入零额外开销）；候选才读一次焦点字段（含
    /// Electron 三级回退）判定句中插入并剥句号；剥了则回填会话历史 injected 文本
    ///（历史库/编辑追踪/lastInjection 三处一致）。读不到字段/非句中/配置关 → 原文。
    private func applyMidlinePeriodStrip(_ text: String) -> String {
        guard config.midlineStripPeriod,
              outputProfile(for: activeDeviceID).target == .focusedApp,
              VoiceEditAnchor.midlinePeriodStrippable(text) else { return text }
        guard let state = readFocusedFieldStateForVoiceEdit(),
              let caret = state.caretUTF16,
              state.selectionLength == 0,
              VoiceEditAnchor.isMidlineInsertion(fieldText: state.text, caretUTF16: caret)
        else { return text }
        let stripped = VoiceEditAnchor.stripMidlinePeriod(text: text, isMidline: true)
        if stripped != text, let historyID = lastSessionHistoryID {
            sessionHistoryStore?.updateInjectedText(id: historyID, text: stripped)
        }
        return stripped
    }

    // MARK: - 语音编辑指令（Voice Edit Commands；Doc/Plan/voice-edit-commands.md §4/§6/§8.1）

    /// finishWithFinalText 入口拦截：整句解析为编辑指令时吞掉本轮并按命令执行。
    /// 返回 true = 已按命令处理（调用方直接 return，绝不再粘贴/精修/写历史）。
    ///
    /// 顺序（方案 §8.1）：parse → pastedFinalText=true → finishEditTracking(skipped)
    /// → cancelStreamingRefinement → L0/L1 出计划 → 收尾（会清 pastedFinalText，故计划
    /// 先算好）→ 异步退格 → 完成后回主线程更新 LastInjection + toast（放收尾后，
    /// 避免被 hideOverlay 吞掉）。
    private func handleVoiceEditCommandIfMatched(_ text: String) -> Bool {
        let settings = config.voiceEdit
        guard settings.enabled else { return false }
        // 仅 focused_app 生效（决策点 D7）：字幕/微信输入法模式按原链路处理，不拦截。
        guard outputProfile(for: activeDeviceID).target == .focusedApp else { return false }
        // 2026-12-23：field_scope（键盘平替）放开显式数量到 999（「删除100个字」）。
        let parseMaxChars = settings.fieldScope ? max(settings.maxChars, 999) : settings.maxChars
        guard let command = VoiceEditParser.parse(
            text, defaultChars: settings.defaultChars, maxChars: parseMaxChars
        ) else { return false }

        // 批次 2 交付 E：「撤销/撤回(刚才的)」按上下文分流——有可用撤销记录时优先
        // 还原上一次语音修改（吞轮执行）；不满足（无记录/超时/换应用/字段不可读）
        // 返回 nil 落回下方原 deleteAll 语义（行为不变）。
        if command.action == .deleteAll, VoiceEditParser.isUndoPhrase(text),
           let undoEvaluation = evaluateVoiceEditUndo() {
            pastedFinalText = true
            pendingClarification = nil
            finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
            cancelStreamingRefinement()
            finishRecognitionCycle()
            statusController.hideOverlay()
            statusController.setStatus("Ready")
            sendUIStateForActiveDevice("ready")
            mainInputState = .ready
            switch undoEvaluation {
            case .fieldChanged:
                lastVoiceEdit = nil   // 一次性尝试：字段已变化即放弃该撤销锚点
                NSLog("voice_edit undo result=failure code=field_changed")
                statusController.showTimedMessage(
                    voiceEditText("voiceTargetedUndoChanged"), duration: 2.5,
                    deviceID: activeDeviceID)
            case .ready(let record):
                executeVoiceEditUndo(record)
            }
            return true
        }

        // 命中即吞掉本轮：置 pastedFinalText 阻止迟到回调二次粘贴。
        pastedFinalText = true
        // 其他语音编辑指令清追问 pending（批次 2 交付 B）。
        pendingClarification = nil
        // 命令轮不属于「语音输入内容」：结束上一轮编辑追踪（否则退格造成的字段变化
        // 会被误判为用户编辑写进纠错对），并停掉可能的精修（防御，正常不会在跑）。
        finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
        cancelStreamingRefinement()

        // 字段读取提前（2026-12-10）：一次读取同时供「选区删除」与 L1 校验使用，
        // 因此必须早于 L0 注入记录闸（手打文本 + 鼠标全选时根本没有注入记录）。
        let fieldState = readFocusedFieldStateForVoiceEdit(allowRemoteProbe: true)

        // 选区删除（2026-12-10「鼠标选中的内容可以删除 / 不要时限 / 不限字数」）：
        // 选区非空 → 一次退格整段删除（长度任意），不依赖注入记录、不看任何时间窗。
        // 安全输入框在 AX 读取层即返回 nil，不进本分支。
        if VoiceEditPlanner.selectionDeleteEligible(fieldState) {
            guard isProcessTrusted?() ?? false else {
                finishVoiceEditCommandRound()
                NSLog("voice_edit command=selection result=failure code=accessibility_denied")
                logVoiceEditFailure(
                    stage: "focused_element",
                    code: VoiceEditFailureCode.accessibilityDenied.rawValue)
                showVoiceEditFailureToast(.accessibilityDenied)
                return true
            }
            finishVoiceEditCommandRound()
            NSLog("voice_edit command=selection result=plan count=1")
            let generation = voiceEditGeneration
            injectVoiceEditBackspaces(1) { [weak self] in
                self?.finalizeVoiceEditSelectionDelete(generation: generation)
            }
            return true
        }

        // 2026-12-23：整框「删除全部」→ 只说口令不直接删，先挂起等「确认」。
        if command.action == .deleteAll, VoiceEditParser.isWholeFieldClearPhrase(text) {
            pendingFieldClear = PendingFieldClear(
                appBundleID: frontmostAppBundleID?(), createdAt: Date(),
                generation: voiceEditGeneration)
            pendingClarification = nil
            finishVoiceEditCommandRound()
            NSLog("voice_edit command=field_clear_pending field_len=%d", fieldState?.text.utf16.count ?? -1)
            statusController.showTimedMessage(
                voiceEditText("voiceEditFieldClearConfirm"), duration: 2.5,
                deviceID: activeDeviceID)
            return true
        }

        // 2026-12-23 键盘平替：field_scope 开且字段可读 → 不依赖 lastInjection 的
        // 字段级删除（删除100个字 / 删除前面三句话 / 记录用完后继续删除）。
        // 既有 anchor 通道优先；只有它必败/不够时才走新 planner：
        //   - 新增的 deleteFirstSentences；
        //   - 显式数量超过 maxChars（100 个字）或超过剩余 remainingText 长度；
        //   - lastInjection 不存在 / remaining 已空；
        //   - evaluateVoiceEditCommand 返回可降级的 failure 时。
        let fieldScopeCap = max(settings.maxChars, 999)
        var fieldScopePlan: VoiceEditFieldScopePlan?
        if settings.fieldScope, let state = fieldState,
           (state.selectionLength ?? 0) == 0, let caret = state.caretUTF16 {
            fieldScopePlan = VoiceEditFieldScopePlanner.plan(
                action: command.action, fieldText: state.text, caretUTF16: caret,
                maxChars: fieldScopeCap)
        }
        let mustUseFieldScope: Bool = {
            if case .deleteFirstSentences = command.action { return true }
            if lastInjection == nil || lastInjection?.remainingText.isEmpty == true { return true }
            if case .deleteLastChars(let n) = command.action, n > settings.maxChars { return true }
            if case .deleteLastChars(let n) = command.action,
               n > (lastInjection?.remainingText.count ?? 0) { return true }
            return false
        }()
        if mustUseFieldScope, let fieldScopePlan {
            finishVoiceEditCommandRound()
            NSLog("voice_edit field_scope action=%@ char_count=%d backspace=%d new_len=%d",
                  describeVoiceEditCommand(command), fieldScopePlan.charCount,
                  fieldScopePlan.backspaceCount, fieldScopePlan.newFieldText.utf16.count)
            executeVoiceEditFieldScopePlan(fieldScopePlan, command: command,
                                           generation: voiceEditGeneration)
            return true
        }

        let result = evaluateVoiceEditCommand(
            command, settings: settings, fieldState: fieldState)
        let commandDescription = describeVoiceEditCommand(command)

        // 旧锚定通道失败时，再给 field_scope 字段级删除一次机会（键盘平替）。
        if case .failure(let code) = result, let fieldScopePlan,
           [.noInjection, .fieldMismatch, .anchorAmbiguous, .verifyUnavailable].contains(code) {
            finishVoiceEditCommandRound()
            NSLog("voice_edit field_scope action=%@ char_count=%d backspace=%d new_len=%d (fallback from %@)",
                  describeVoiceEditCommand(command), fieldScopePlan.charCount,
                  fieldScopePlan.backspaceCount, fieldScopePlan.newFieldText.utf16.count, code.rawValue)
            executeVoiceEditFieldScopePlan(fieldScopePlan, command: command,
                                           generation: voiceEditGeneration)
            return true
        }

        // 收尾先做（命令轮不新增状态，方案 §8.1）：计划/记录已在上面算好；
        // toast 必须在收尾之后，避免被 hideOverlay 吞掉。
        finishVoiceEditCommandRound()

        switch result {
        case .failure(let code):
            NSLog("voice_edit command=%@ result=failure code=%@", commandDescription, code.rawValue)
            logVoiceEditFailure(stage: voiceEditFailureStage(for: code), code: code.rawValue)
            showVoiceEditFailureToast(code)
        case .plan(let plan):
            NSLog("voice_edit command=%@ result=plan count=%d chars=%d newline=%d verification=%@ move=%d fallback=%d",
                  commandDescription, plan.count, plan.charCount, plan.newlineCount,
                  plan.verification.rawValue, plan.needsCaretMove ? 1 : 0,
                  plan.caretFallback ? 1 : 0)
            if plan.caretFallback {
                NSLog("voice_edit tail_caret_fallback=1 count=%d", plan.count)
            }
            guard lastInjection != nil else { return true }
            // 批次 2 交付 E：尾删撤销素材（计划时刻算好；unverified 计划返回 nil 不记）。
            let undoIngredients = tailDeletionUndoIngredients(
                plan: plan, remainingText: lastInjection?.remainingText ?? "")
            // 批次 1：光标不在 anchorEnd 时先把光标移过去（选区写 + 轮询确认），
            // 移动失败零退格、记录保留；unverified 计划无锚（盲退格窗口照旧）。
            if plan.needsCaretMove {
                moveCaretForVoiceEditDeletion(
                    plan: plan, command: command, undoIngredients: undoIngredients,
                    generation: voiceEditGeneration, attempt: 0)
                return true
            }
            injectVoiceEditBackspaces(plan.count) { [weak self] in
                guard let self else { return }
                self.lastInjection?.remainingText = plan.newRemainingText
                self.lastInjection?.pressedEnter = plan.newPressedEnter
                self.recordTailDeletionUndo(ingredients: undoIngredients)
                self.showVoiceEditSuccessToast(command: command, plan: plan)
            }
        }
        return true
    }

    /// WIN命令（2026-12-10 需求 F13：「复制、粘贴、剪切」）：整句白名单命中 →
    /// 向前台应用发 Cmd+C/V/X。与语音编辑同一道闸（focused_app +
    /// voice_edit.enabled）；不读任何文本（无需 L1 校验），无辅助功能权限时明确
    /// 提示（CGEvent 注入会被静默丢弃）。「删除」不在本指令集内。
    private func handleWinCommandIfMatched(_ text: String) -> Bool {
        let settings = config.voiceEdit
        guard settings.enabled else { return false }
        guard outputProfile(for: activeDeviceID).target == .focusedApp else { return false }
        guard let command = VoiceEditParser.parseWinCommand(text) else { return false }

        // === 命中指令：本轮由 WIN命令接管，绝不进入精修/翻译/粘贴 ===
        pastedFinalText = true
        pendingClarification = nil
        finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
        cancelStreamingRefinement()

        let key: String
        let specName: String
        switch command {
        case .copy: key = "voiceWinCommandCopy"; specName = "win+c"
        case .paste: key = "voiceWinCommandPaste"; specName = "win+v"
        case .cut: key = "voiceWinCommandCut"; specName = "win+x"
        }
        guard isProcessTrusted?() ?? false else {
            finishVoiceEditCommandRound()
            NSLog("win_command spec=%@ result=failure code=accessibility_denied", specName)
            showVoiceEditFailureToast(.accessibilityDenied)
            return true
        }
        guard let spec = KeySpec.parse(specName) else {
            // KeySpec 白名单恒支持 win+字母；防御性收尾后放弃（不注入任何东西）。
            finishVoiceEditCommandRound()
            NSLog("win_command spec=%@ parse_failed", specName)
            return true
        }
        finishVoiceEditCommandRound()
        NSLog("win_command spec=%@ sent", spec.displayText)
        voiceEditInjectionQueue.async { [weak self] in
            guard let self else { return }
            self.inputInjector.sendKeyCombo(spec)
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.statusController.showTimedMessage(
                    self.voiceEditText(key), duration: 2.0,
                    deviceID: self.activeDeviceID)
            }
        }
        return true
    }

    /// 回车/换行命令（2026-12-22）：「回车」「换行」等整句白名单命中 → 向前台
    /// 应用输入一次 Return 键（多行文本换到下一行；聊天/提示词输入触发发送执行）。
    /// 与 WIN命令同一道闸（focused_app + voice_edit.enabled）；不读任何文本（无需
    /// L1 校验）；无辅助功能权限时明确提示（CGEvent 注入会被静默丢弃）。
    private func handleEnterCommandIfMatched(_ text: String) -> Bool {
        let settings = config.voiceEdit
        guard settings.enabled else { return false }
        guard outputProfile(for: activeDeviceID).target == .focusedApp else { return false }
        guard VoiceEditParser.isEnterCommand(text) else { return false }

        // === 命中指令：本轮由回车命令接管，绝不进入精修/翻译/粘贴 ===
        pastedFinalText = true
        pendingClarification = nil
        finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
        cancelStreamingRefinement()

        guard isProcessTrusted?() ?? false else {
            finishVoiceEditCommandRound()
            NSLog("enter_command spec=enter result=failure code=accessibility_denied")
            showVoiceEditFailureToast(.accessibilityDenied)
            return true
        }
        guard let spec = KeySpec.parse("enter") else {
            // KeySpec 白名单恒支持 enter；防御性收尾后放弃（不注入任何东西）。
            finishVoiceEditCommandRound()
            NSLog("enter_command spec=enter parse_failed")
            return true
        }
        // 注入记录语义与 auto_enter 一致：这次 Return 在已注入文本后多了一个换行，
        // 后续「删除最后 N 个字/句」把它与 auto_enter 换行同等对待（一并吃掉，
        // 不留空行）。字段实际没有换行时定位器按既有裸回落处理，不影响安全。
        lastInjection?.pressedEnter = true
        finishVoiceEditCommandRound()
        NSLog("enter_command spec=%@ sent", spec.displayText)
        voiceEditInjectionQueue.async { [weak self] in
            guard let self else { return }
            self.inputInjector.sendKeyCombo(spec)
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.statusController.showTimedMessage(
                    self.voiceEditText("voiceEnterCommandSent"), duration: 2.0,
                    deviceID: self.activeDeviceID)
            }
        }
        return true
    }

    /// 尾删前置光标移动（批次 1）：writeTargetedSelection(anchorEnd, 0) + 按
    /// kVoiceTargetedReadbackPollDelays 轮询 readFocusedFieldState 确认
    /// caretUTF16 == anchorEnd && selectionLength == 0；到位后退格路径照旧；
    /// 耗尽 → caret_move_failed，零退格、记录保留（用户可手动移过去再试）。
    /// 每次重试重写同一目标（幂等；Chromium 系目标选区写异步落地）。
    private func moveCaretForVoiceEditDeletion(
        plan: VoiceEditDeletionPlan, command: VoiceEditCommand,
        undoIngredients: TailUndoIngredients?, generation: Int, attempt: Int
    ) {
        guard generation == voiceEditGeneration else { return }
        let anchorEnd = plan.anchorEndUTF16
        guard let writer = writeTargetedSelection, anchorEnd >= 0 else {
            NSLog("voice_edit caret_move failed writer_absent anchor_end=%d", anchorEnd)
            logVoiceEditFailure(stage: "caret_move", code: VoiceEditFailureCode.caretMoveFailed.rawValue)
            showVoiceEditFailureToast(.caretMoveFailed)
            return
        }
        writer(anchorEnd, 0)
        if let state = readFocusedFieldStateForVoiceEdit(),
           state.caretUTF16 == anchorEnd, state.selectionLength == 0 {
            NSLog("voice_edit caret_move ok anchor_end=%d", anchorEnd)
            injectVoiceEditBackspaces(plan.count) { [weak self] in
                guard let self else { return }
                self.lastInjection?.remainingText = plan.newRemainingText
                self.lastInjection?.pressedEnter = plan.newPressedEnter
                self.recordTailDeletionUndo(ingredients: undoIngredients)
                self.showVoiceEditSuccessToast(command: command, plan: plan)
            }
            return
        }
        guard attempt < kVoiceTargetedReadbackPollDelays.count else {
            NSLog("voice_edit caret_move unconfirmed anchor_end=%d", anchorEnd)
            logVoiceEditFailure(stage: "caret_move", code: VoiceEditFailureCode.caretMoveFailed.rawValue)
            showVoiceEditFailureToast(.caretMoveFailed)
            return
        }
        DispatchQueue.main.asyncAfter(
            deadline: .now() + kVoiceTargetedReadbackPollDelays[attempt]
        ) { [weak self] in
            self?.moveCaretForVoiceEditDeletion(
                plan: plan, command: command, undoIngredients: undoIngredients,
                generation: generation, attempt: attempt + 1)
        }
    }

    /// L0 记录闸 + L1 目标校验（方案 §6.2/§6.3）：返回删除计划或拒绝码；
    /// 任一闸失败都绝不注入按键。检查顺序 = 方案 §6.2 编号顺序（记录→应用→权限）。
    /// 2026-12-10「删除不要时限」：scopeSeconds 不再参与（字段可验证即删，注入时长
    /// 不构成拒绝理由）；不可验证时由默认关闭的盲删窗决定（读不到字段一律拒绝）。
    private func evaluateVoiceEditCommand(
        _ command: VoiceEditCommand, settings: VoiceEditSettings,
        fieldState: FocusedFieldState?
    ) -> VoiceEditPlanResult {
        guard let record = lastInjection, !record.remainingText.isEmpty else {
            return .failure(.noInjection)
        }
        let elapsed = Date().timeIntervalSince(record.injectedAt)
        let currentApp = frontmostAppBundleID?()
        guard let recordedApp = record.appID, currentApp == recordedApp else {
            // 拒绝时同时记「记录里的应用」与「当前前台应用」：只记当前值无法判断
            // 是用户真的切了应用，还是注入时记错了目标（2026-12-10 排查实测教训）。
            NSLog("voice_edit app_changed recorded=%@ current=%@",
                  record.appID ?? "nil", currentApp ?? "nil")
            return .failure(.appChanged)
        }
        // 辅助功能权限与 CGEvent 注入同源：权限被收回后注入会被静默丢弃。
        guard isProcessTrusted?() ?? false else { return .failure(.accessibilityDenied) }
        // L1：可验证→必须通过；不可验证→由 verify_mode + 盲删窗（默认关）决定（§6.5）。
        return VoiceEditPlanner.plan(
            remainingText: record.remainingText,
            pressedEnter: record.pressedEnter,
            action: command.action,
            fieldText: fieldState?.text,
            caretUTF16: fieldState?.caretUTF16,
            selectionLength: fieldState?.selectionLength,
            maxChars: settings.maxChars,
            verifyMode: settings.verifyMode,
            unverifiedWindowOpen: VoiceEditPlanner.unverifiedWindowOpen(
                seconds: settings.unverifiedSeconds, elapsed: elapsed),
            fieldScopeEnabled: settings.fieldScope
        )
    }

    /// 命令轮统一收尾（方案 §8.1）：命令轮不新增状态；toast 必须在本调用之后，
    /// 避免被 hideOverlay 吞掉。
    private func finishVoiceEditCommandRound() {
        finishRecognitionCycle()
        statusController.hideOverlay()
        statusController.setStatus("Ready")
        sendUIStateForActiveDevice("ready")
        mainInputState = .ready
    }

    /// 选区删除收尾：退格已发出 → 决定注入记录去留（记录文本仍在框内 → 保留，后续
    ///「删除最后 N 字」照常可用；否则作废——动过任意选区后旧锚点不再可信，宁可诚实
    /// 提示「没有可删除的语音输入」也绝不拿失效锚点盲删）→ toast。
    private func finalizeVoiceEditSelectionDelete(generation: Int) {
        if generation == voiceEditGeneration, let record = lastInjection {
            let state = readFocusedFieldStateForVoiceEdit()
            let stillPresent = state?.text.contains(record.remainingText) ?? false
            if !stillPresent {
                lastInjection = nil
                voiceEditGeneration += 1
                NSLog("voice_edit selection: injection record invalidated")
            }
        }
        statusController.showTimedMessage(
            voiceEditText("voiceEditDeletedSelection"), duration: 2.0,
            deviceID: activeDeviceID)
    }

    // ---- 批次 1 交付 D：可观测性（fail_stage 日志）+ Electron AX 三级回退 ----

    /// 语音编辑读链统一入口：FocusedFieldAXReader 两级聚焦（system-wide → 前台应用）
    /// 都失败时，对前台 Electron/Chromium 应用设 AXManualAccessibility=true 后重试
    /// 一次（第三级）。每 bundle 至多重试一次（内存缓存，不落盘）；重试结果打
    /// `voice_edit ax_manual=0/1 bundle=…`。闭包未装配/无 bundle id = 无第三级。
    private var manualAccessibilityRetriedBundles: Set<String> = []

    private func readFocusedFieldStateForVoiceEdit(allowRemoteProbe: Bool = false) -> FocusedFieldState? {
        if let state = readFocusedFieldState?() { return state }
        if let enable = enableFocusedAppManualAccessibility,
           let bundle = frontmostAppBundleID?(), !bundle.isEmpty,
           !manualAccessibilityRetriedBundles.contains(bundle) {
            manualAccessibilityRetriedBundles.insert(bundle)
            let enabled = enable()
            NSLog("voice_edit ax_manual=%d bundle=%@", enabled ? 1 : 0, bundle)
            if enabled, let state = readFocusedFieldState?() { return state }
        }
        // 2026-12-23：远控窗口（ToDesk 等）的 AX 只有主控窗口，字段状态读不到。
        // 仅语音编辑指令轮显式打开 allowRemoteProbe：经远控双向剪贴板摸一遍字段
        // （App 层 probe；返回的 state 光标在文末）。applyMidlinePeriodStrip 等
        // 每次粘贴都会跑的路径不传这个开关 —— 否则会在粘贴前发 Cmd+A/C 乱动字段。
        if allowRemoteProbe,
           RemoteDesktopClipboard.isRemoteDesktopViewer(frontmostAppBundleID?()),
           let probe = probeRemoteFocusedFieldState {
            if let state = probe() {
                NSLog("voice_edit remote_probe=1 field_len=%d caret=%d sel=%d",
                      state.text.utf16.count, state.caretUTF16 ?? -1, state.selectionLength ?? -1)
                return state
            }
            NSLog("voice_edit remote_probe=0 bundle=%@", frontmostAppBundleID?() ?? "nil")
        }
        return nil
    }

    /// 失败日志（一行，只在失败路径打）：fail_stage 对应读取链失败环节；L0 类
    /// 拒绝发生在任何读取之前，归 first 环节 focused_element。bundle 用
    /// frontmostAppBundleID?()，nil → unknown。不记文本内容。
    private func logVoiceEditFailure(stage: String, code: String) {
        let line = "voice_edit fail_stage=\(stage) bundle=\(frontmostAppBundleID?() ?? "unknown") code=\(code)"
        if let voiceEditLog {
            voiceEditLog(line)
        } else {
            NSLog("%@", line)
        }
    }

    /// 尾删通道失败码 → 读取链环节（stage ∈ focused_element/field_text/
    /// selected_range/selected_text/anchor/caret_move）。
    private func voiceEditFailureStage(for code: VoiceEditFailureCode) -> String {
        switch code {
        case .verifyUnavailable: return "focused_element"   // 字段/光标读不到
        case .selectionPresent: return "selected_range"
        case .fieldMismatch, .anchorAmbiguous: return "anchor"  // 定位器语义失败
        case .caretMoveFailed: return "caret_move"
        case .caretNotEnd: return "selected_range"  // 枚举位保留（planner 已不再返回）
        // L0 拒绝（读取链未启动）与注入失败：归首环节。
        case .noInjection, .scopeExpired, .appChanged,
             .accessibilityDenied, .foregroundElevated, .injectFailed:
            return "focused_element"
        }
    }

    /// targeted 通道失败码 → 读取链环节（语义同 voiceEditFailureStage）。
    private func voiceTargetedFailureStage(for code: VoiceTargetedFailureCode) -> String {
        switch code {
        case .notFound, .ambiguous, .invalid: return "anchor"  // 匹配/解析层语义失败
        case .fieldMismatch, .anchorAmbiguous: return "anchor"
        case .verifyUnavailable: return "focused_element"
        case .caretNotEnd, .selectionPresent: return "selected_range"
        case .resultUnconfirmed: return "field_text"
        case .fieldTooLong: return "field_text"  // 字段已读到、超长保护
        case .positionOutOfRange: return "anchor"  // 位置选择层语义失败
        case .noInjection, .scopeExpired, .appChanged, .accessibilityDenied:
            return "focused_element"
        }
    }

    /// 异步退格注入（方案 §7.1）：后台串行队列 + 约 12ms 节拍；完成后回主线程收尾。
    /// CGEvent 投递线程安全（且 L0 已确认辅助功能权限），不占主线程。
    private func injectVoiceEditBackspaces(_ count: Int, completion: @escaping () -> Void) {
        guard count > 0, let backspace = KeySpec.parse("backspace") else {
            DispatchQueue.main.async(execute: completion)
            return
        }
        let injector = inputInjector
        voiceEditInjectionQueue.async {
            for index in 0..<count {
                injector.sendKeyCombo(backspace)
                if index + 1 < count { Thread.sleep(forTimeInterval: 0.012) }
            }
            DispatchQueue.main.async(execute: completion)
        }
    }

    // ---- 反馈文案（经 trText 单点闭包；缺 key 时 trText 现有行为回落 statusError）----

    private func describeVoiceEditCommand(_ command: VoiceEditCommand) -> String {
        switch command.action {
        case .deleteLastChars(let count): return "deleteLastChars(\(count))"
        case .deleteLastSentences(let count): return "deleteLastSentences(\(count))"
        case .deleteFirstSentences(let count): return "deleteFirstSentences(\(count))"
        case .deleteAll: return "deleteAll"
        }
    }

    /// 文案取值：trText 返回格式串（含 %d 时按 count 插值）。测试可注入恒等闭包
    ///（返回 key 本身）断言走到的 key。
    private func voiceEditText(_ key: String, count: Int? = nil) -> String {
        let format = trText?(key) ?? key
        guard let count else { return format }
        return String(format: format, count)
    }

    private func showVoiceEditFailureToast(_ code: VoiceEditFailureCode) {
        let key: String
        switch code {
        case .noInjection: key = "voiceEditNoInjection"
        case .scopeExpired: key = "voiceEditScopeExpired"
        case .appChanged: key = "voiceEditAppChanged"
        case .fieldMismatch: key = "voiceEditFieldMismatch"
        case .caretNotEnd: key = "voiceEditCaretNotEnd"
        case .selectionPresent: key = "voiceEditSelectionPresent"
        case .verifyUnavailable: key = "voiceEditVerifyUnavailable"
        case .foregroundElevated: key = "voiceEditForegroundElevated"
        case .accessibilityDenied: key = "voiceEditAccessibilityDenied"
        case .injectFailed: key = "voiceEditInjectFailed"
        case .anchorAmbiguous: key = "voiceEditAnchorAmbiguous"
        case .caretMoveFailed: key = "voiceEditCaretMoveFailed"
        }
        statusController.showTimedMessage(
            voiceEditText(key), duration: 2.5, deviceID: activeDeviceID
        )
    }

    private func showVoiceEditSuccessToast(command: VoiceEditCommand, plan: VoiceEditDeletionPlan) {
        let message: String
        switch command.action {
        case .deleteLastChars:
            message = voiceEditText("voiceEditDeletedChars", count: plan.charCount)
        case .deleteLastSentences(let count):
            message = count == 1
                ? voiceEditText("voiceEditDeletedSentenceOne")
                : voiceEditText("voiceEditDeletedSentences", count: count)
        case .deleteFirstSentences(let count):
            message = count == 1
                ? voiceEditText("voiceEditDeletedLeadingSentenceOne")
                : voiceEditText("voiceEditDeletedLeadingSentences", count: count)
        case .deleteAll:
            message = voiceEditText("voiceEditDeletedAll")
        }
        let suffix = plan.verification == .unverified
            ? voiceEditText("voiceEditUnverifiedSuffix") : ""
        statusController.showTimedMessage(
            message + suffix, duration: 2.0, deviceID: activeDeviceID
        )
    }

    // MARK: - Targeted 语音编辑（删除/替换最近一次输入中的指定词）

    /// finishWithFinalText 第二道拦截（旧解析器优先）：整句命中 targeted 语法（含
    /// 「刚才的」作用域的删除/替换）时吞掉本轮按命令执行；`.invalid`（空目标/空替换/
    /// 多分隔符/否定）同样吞掉并提示——命令文本绝不粘贴上屏。返回 true = 已接管。
    ///
    /// 安全模型（Doc/Plan/voice-edit-commands.md targeted 章节）：targeted 动作无论
    /// verify_mode 都必须 verified（严禁复用 8s unverified 盲删/盲改）；L1 要求完整
    /// remainingText 仍是字段后缀（不用旧最长前缀容错）；执行用平台精确选区 +
    /// 读回逐字确认，一次 Backspace 或 paste(pressEnter=false)，恢复末尾光标后终验。
    private func handleVoiceTargetedEditIfMatched(_ text: String, allowAlign: Bool = true) -> Bool {
        let settings = config.voiceEdit
        guard settings.enabled else { return false }
        guard outputProfile(for: activeDeviceID).target == .focusedApp else { return false }
        guard let parseResult = VoiceTargetedParser.parse(text) else { return false }
        // 自然简写不带「刚才的」时：X 在最近一次注入里存在才接管；批次 2（交付 C，
        // field_scope 开）再读一次字段——X 在整个输入框存在也接管（Tier 1 不命中时
        // 域解析落整框）；都不存在 → 本地对齐兜底（仍只针对最近一次注入，每轮至多
        // 一次），仍无果走普通文本，避免把不含上下文的「把A改成B」一律吞掉。
        if case .command(let command) = parseResult, !command.hasExplicitScope {
            var inRecent = false
            if let remainingText = lastInjection?.remainingText {
                inRecent = !VoiceTargetedMatcher.occurrences(
                    of: command.target, in: remainingText).isEmpty
            }
            if !inRecent {
                if config.voiceEdit.fieldScope,
                   let fieldState = readFocusedFieldStateForVoiceEdit(allowRemoteProbe: true),
                   fieldState.text.utf16.count <= kVoiceEditMaxVerifiableFieldUTF16,
                   !VoiceTargetedMatcher.occurrences(
                       of: command.target, in: fieldState.text).isEmpty {
                    performTargetedTakeover(text: text, parseResult: parseResult)
                    return true
                }
                return allowAlign && attemptLocalAlignOrFallback(text: text, command: command)
            }
        }

        performTargetedTakeover(text: text, parseResult: parseResult)
        return true
    }

    /// 自然简写门控未命中后的本地对齐兜底（Doc/Plan/voice-edit-commands.md targeted 章）：
    /// 未启用/未配置模型/无注入记录/拼音预筛无候选 → false（现行普通文本回退，行为不变）；
    /// 有候选 → **吞掉本轮同步路径**（置 pastedFinalText，阻止迟到粘贴），后台问本地模型，
    /// 结果回主线程：对齐成功 → 按对齐目标接管；NONE/失败/超时 → 重入普通文本路径。
    /// 期间用户开始新录音（activeSessionID 变化）→ 结果丢弃（本轮既不编辑也不粘贴）。
    /// 安全不变式：对齐候选恒为 remainingText 的真实子串（VoiceTargetedAlign.candidates），
    /// 模型输出被限制在候选枚举内；接管后仍走原 verified 选区/读回/终验链。
    private func attemptLocalAlignOrFallback(text: String, command: VoiceTargetedCommand) -> Bool {
        let settings = config.voiceEdit
        // localAlignModel 空 = 内嵌引擎默认档（LocalLlmRuntime 解析；模型缺失在
        // alignTarget 闭包内返回 nil → 普通文本回退），不再作为启用条件。
        guard settings.localAlignEnabled,
              let alignTarget,
              let remainingText = lastInjection?.remainingText else { return false }
        let candidates = VoiceTargetedAlign.candidates(
            asrTarget: command.target, remainingText: remainingText
        ).map { $0.text }
        guard !candidates.isEmpty else { return false }

        // 吞掉本轮：阻止 pending-confirmation 迟到粘贴；命令轮不新增状态。
        pastedFinalText = true
        finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
        cancelStreamingRefinement()
        statusController.setStatus("Processing")

        let sessionID = activeSessionID
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let answer = alignTarget(text, command.target, remainingText, candidates)
            DispatchQueue.main.async { [weak self] in
                guard let self, self.activeSessionID == sessionID else { return }
                if let aligned = answer, aligned != "NONE", candidates.contains(aligned) {
                    NSLog("voice_targeted align=1 target_len=%d cands=%d",
                          command.target.utf8.count, candidates.count)
                    let alignedCommand = VoiceTargetedCommand(
                        action: command.action, target: aligned,
                        position: command.position, hasExplicitScope: true)
                    self.performTargetedTakeover(text: text, parseResult: .command(alignedCommand))
                } else {
                    NSLog("voice_targeted align=0 cands=%d", candidates.count)
                    self.pastedFinalText = false
                    self.finishWithFinalText(text, allowTargetedAlign: false)
                }
            }
        }
        return true
    }

    /// targeted 接管主体（同步；原 handleVoiceTargetedEditIfMatched 后半段，供直命中与
    /// 对齐兜底两条入口复用）。
    private func performTargetedTakeover(text: String, parseResult: VoiceTargetedParseResult) {
        // 命中即吞掉本轮：置 pastedFinalText 阻止迟到回调二次粘贴；命令轮不属于
        // 「语音输入内容」——结束上一轮编辑追踪、停掉可能的精修、不写历史/纠错对。
        pastedFinalText = true
        // 新的语音编辑指令使旧追问失效（下方 .clarify 分支会存入新 pending）。
        pendingClarification = nil
        finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
        cancelStreamingRefinement()

        // 计划先算好（finishRecognitionCycle 会清 pastedFinalText，方案 §8.1 顺序）。
        let outcome: VoiceTargetedOutcome
        switch parseResult {
        case .invalid:
            outcome = .failure(.invalid)
        case .command(let command):
            outcome = evaluateVoiceTargetedCommand(command)
        }

        // 收尾先做（命令轮不新增状态）：toast 必须在收尾之后，避免被 hideOverlay 吞掉。
        finishRecognitionCycle()
        statusController.hideOverlay()
        statusController.setStatus("Ready")
        sendUIStateForActiveDevice("ready")
        mainInputState = .ready

        switch outcome {
        case .failure(let code):
            NSLog("voice_targeted result=failure code=%@", code.rawValue)
            logVoiceEditFailure(stage: voiceTargetedFailureStage(for: code), code: code.rawValue)
            // 位置越界提示携带域内实际出现次数（批次 2；域解析接入后由其 outOfRange
            // 结果提供，planner 失败路径从最近注入现算，读不到按 0）。
            var ordinalCount = 0
            if code == .positionOutOfRange,
               case .command(let failedCommand) = parseResult,
               let remaining = lastInjection?.remainingText {
                ordinalCount = VoiceTargetedMatcher.occurrences(
                    of: failedCommand.target, in: remaining).count
            }
            showVoiceTargetedFailureToast(code, count: ordinalCount)
        case .context(let command, let plan, let context):
            NSLog("voice_targeted action=%@ target_len=%d occ=%d/%d",
                  describeVoiceTargetedAction(command.action), plan.targetLength,
                  plan.occurrence.index + 1, plan.occurrence.total)
            executeVoiceTargetedEdit(command: command, plan: plan, context: context)
        case .clarify(let count, let domain):
            // 批次 2 交付 B：多处未消歧 → 存 pending 追问「第几个」。提示可显示
            // 目标词（本地 UI）；日志只记计数与域。
            guard case .command(let clarifyCommand) = parseResult else { return }
            pendingClarification = PendingVoiceEditClarification(
                command: clarifyCommand, domain: domain, occurrenceCount: count,
                appBundleID: frontmostAppBundleID?(), createdAt: Date(),
                generation: voiceEditGeneration)
            NSLog("voice_targeted clarify count=%d domain=%@", count, domain.rawValue)
            statusController.showTimedMessage(
                voiceEditTextCountText("voiceTargetedClarifyPrompt", count, clarifyCommand.target),
                duration: 4.0, deviceID: activeDeviceID)
        case .outOfRange(let count):
            // 批次 2 交付 C：直发指令带位置但序号越界（只有 N 处却说第五个）。
            NSLog("voice_targeted out_of_range count=%d", count)
            logVoiceEditFailure(stage: "anchor",
                                code: VoiceTargetedFailureCode.positionOutOfRange.rawValue)
            statusController.showTimedMessage(
                voiceEditText2("voiceTargetedOrdinalRange", count, count),
                duration: 2.5, deviceID: activeDeviceID)
        }
    }

    /// 「%d + %@」格式化助手（voiceTargetedClarifyPrompt）。
    private func voiceEditTextCountText(_ key: String, _ count: Int, _ text: String) -> String {
        let format = trText?(key) ?? key
        return String(format: format, count, text)
    }

    // ---- 2026-12-23 键盘平替：整框删除确认 + field_scope 删除 ----

    /// 「删除全部」后挂起；下一句「确认」→ 清空输入框；「取消」/超时/换应用/其他话 → 放弃。
    private func handlePendingFieldClearIfMatched(_ text: String) -> Bool {
        guard let pending = pendingFieldClear else { return false }
        let expired = Date().timeIntervalSince(pending.createdAt) > kFieldClearConfirmTimeout
        let appChanged = frontmostAppBundleID?() != pending.appBundleID
        let staleGeneration = pending.generation != voiceEditGeneration
        if expired || appChanged || staleGeneration {
            pendingFieldClear = nil
            return false
        }
        if VoiceEditParser.isFieldClearConfirmPhrase(text) {
            pendingFieldClear = nil
            pastedFinalText = true
            pendingClarification = nil
            finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
            cancelStreamingRefinement()
            finishVoiceEditCommandRound()
            NSLog("voice_edit field_clear confirm")
            executeFieldClearAll(generation: pending.generation)
            return true
        }
        if VoiceEditParser.isFieldClearCancelPhrase(text) {
            pendingFieldClear = nil
            pastedFinalText = true
            pendingClarification = nil
            finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
            cancelStreamingRefinement()
            finishVoiceEditCommandRound()
            NSLog("voice_edit field_clear cancelled")
            statusController.showTimedMessage(
                voiceEditText("voiceEditFieldClearCancelled"), duration: 2.0,
                deviceID: activeDeviceID)
            return true
        }
        pendingFieldClear = nil   // 不是应答：清挂起，放行本轮正常链路
        return false
    }

    /// 确认后清空整个字段：Cmd+A（真实 modifier 事件）→ 0.05s → Backspace。
    private func executeFieldClearAll(generation: Int) {
        guard generation == voiceEditGeneration else { return }
        guard isProcessTrusted?() ?? false else {
            logVoiceEditFailure(stage: "focused_element", code: VoiceEditFailureCode.accessibilityDenied.rawValue)
            showVoiceEditFailureToast(.accessibilityDenied)
            return
        }
        guard let selectAll = selectAllRemoteFocusedField,
              let backspace = KeySpec.parse("backspace") else {
            logVoiceEditFailure(stage: "focused_element", code: VoiceEditFailureCode.verifyUnavailable.rawValue)
            showVoiceEditFailureToast(.verifyUnavailable)
            return
        }
        selectAll()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) { [weak self] in
            guard let self, generation == self.voiceEditGeneration else { return }
            self.inputInjector.sendKeyCombo(backspace)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { [weak self] in
                guard let self, generation == self.voiceEditGeneration else { return }
                self.lastInjection = nil
                self.lastVoiceEdit = nil
                self.voiceEditGeneration += 1
                NSLog("voice_edit field_clear result=ok")
                self.statusController.showTimedMessage(
                    self.voiceEditText("voiceEditFieldCleared"), duration: 2.0,
                    deviceID: self.activeDeviceID)
            }
        }
    }

    /// field_scope 删除的落点：尾删计数 >0 直接连发退格；否则（删开头句）整框重写。
    private func executeVoiceEditFieldScopePlan(
        _ plan: VoiceEditFieldScopePlan, command: VoiceEditCommand, generation: Int
    ) {
        guard generation == voiceEditGeneration else { return }
        guard isProcessTrusted?() ?? false else {
            logVoiceEditFailure(stage: "focused_element", code: VoiceEditFailureCode.accessibilityDenied.rawValue)
            showVoiceEditFailureToast(.accessibilityDenied)
            return
        }
        if plan.backspaceCount > 0 {
            injectVoiceEditBackspaces(plan.backspaceCount) { [weak self] in
                guard let self else { return }
                self.lastInjection = nil
                self.lastVoiceEdit = nil
                self.voiceEditGeneration += 1
                NSLog("voice_edit field_scope result=ok action=%@ char_count=%d backspace=%d",
                      self.describeVoiceEditCommand(command), plan.charCount, plan.backspaceCount)
                self.showVoiceEditFieldScopeSuccessToast(command: command, charCount: plan.charCount)
            }
            return
        }
        executeVoiceEditFieldRewrite(plan, command: command, generation: generation)
    }

    private let kVoiceEditFieldRewriteVerifyDelays: [TimeInterval] = [0.1, 0.2, 0.4]

    /// 删开头 N 句：全选 → paste 新字段文本 → 探针读回确认。
    private func executeVoiceEditFieldRewrite(
        _ plan: VoiceEditFieldScopePlan, command: VoiceEditCommand, generation: Int
    ) {
        guard let selectAll = selectAllRemoteFocusedField else {
            logVoiceEditFailure(stage: "focused_element", code: VoiceEditFailureCode.verifyUnavailable.rawValue)
            showVoiceEditFailureToast(.verifyUnavailable)
            return
        }
        selectAll()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) { [weak self] in
            guard let self, generation == self.voiceEditGeneration else { return }
            self.inputInjector.paste(text: plan.newFieldText, pressEnter: false)
            let settle = RemoteDesktopClipboard.settleDelay(for: self.frontmostAppBundleID?())
            DispatchQueue.main.asyncAfter(deadline: .now() + settle + 0.15) { [weak self] in
                self?.finalizeVoiceEditFieldRewrite(plan, command: command,
                                                    generation: generation, attempt: 0)
            }
        }
    }

    private func finalizeVoiceEditFieldRewrite(
        _ plan: VoiceEditFieldScopePlan, command: VoiceEditCommand, generation: Int, attempt: Int
    ) {
        guard generation == voiceEditGeneration else { return }
        let state = readFocusedFieldStateForVoiceEdit(allowRemoteProbe: true)
        if state?.text == plan.newFieldText {
            lastInjection = nil
            lastVoiceEdit = nil
            voiceEditGeneration += 1
            NSLog("voice_edit field_scope result=ok action=%@ char_count=%d",
                  describeVoiceEditCommand(command), plan.charCount)
            showVoiceEditFieldScopeSuccessToast(command: command, charCount: plan.charCount)
            return
        }
        if attempt < kVoiceEditFieldRewriteVerifyDelays.count {
            DispatchQueue.main.asyncAfter(deadline: .now() + kVoiceEditFieldRewriteVerifyDelays[attempt]) { [weak self] in
                self?.finalizeVoiceEditFieldRewrite(plan, command: command,
                                                    generation: generation, attempt: attempt + 1)
            }
            return
        }
        NSLog("voice_edit field_scope verify unconfirmed expected_len=%d actual_len=%d",
              plan.newFieldText.utf8.count, state?.text.utf8.count ?? -1)
        logVoiceEditFailure(stage: "field_text", code: VoiceEditFailureCode.fieldMismatch.rawValue)
        showVoiceEditFailureToast(.fieldMismatch)
    }

    private func showVoiceEditFieldScopeSuccessToast(command: VoiceEditCommand, charCount: Int) {
        let message: String
        switch command.action {
        case .deleteLastChars:
            message = voiceEditText("voiceEditDeletedChars", count: charCount)
        case .deleteLastSentences(let count):
            message = count == 1
                ? voiceEditText("voiceEditDeletedSentenceOne")
                : voiceEditText("voiceEditDeletedSentences", count: count)
        case .deleteFirstSentences(let count):
            message = count == 1
                ? voiceEditText("voiceEditDeletedLeadingSentenceOne")
                : voiceEditText("voiceEditDeletedLeadingSentences", count: count)
        case .deleteAll:
            message = voiceEditText("voiceEditFieldCleared")
        }
        statusController.showTimedMessage(message, duration: 2.0, deviceID: activeDeviceID)
    }

    // ---- 批次 2 交付 B：追问「第几个」状态机 ----

    /// finishWithFinalText 最前面（早于旧解析器与 targeted 拦截）：pending 存在且
    /// 有效（20 秒 + 同前台应用 + 同代际）且本句是序数应答 → 吞轮处理；非应答内容
    /// 一律清 pending 放行正常链路（绝不吞用户的正常说话）。
    private func handlePendingClarificationIfMatched(_ text: String) -> Bool {
        guard let pending = pendingClarification else { return false }
        let timeout = clarificationTimeoutOverride ?? kVoiceEditClarificationTimeout
        let expired = Date().timeIntervalSince(pending.createdAt) > timeout
        let appChanged = frontmostAppBundleID?() != pending.appBundleID
        let staleGeneration = pending.generation != voiceEditGeneration
        if expired || appChanged || staleGeneration {
            pendingClarification = nil
            return false
        }
        guard let reply = VoiceEditOrdinalReplyParser.parse(
            text, target: pending.command.target) else {
            pendingClarification = nil   // 非应答：清 pending、按正常链路放行
            return false
        }
        // 序数应答：吞轮（不粘贴、不精修、不写历史）。
        pastedFinalText = true
        finishEditTracking(status: EditTrackingStatus.skipped, editedSpan: nil)
        cancelStreamingRefinement()
        finishRecognitionCycle()
        statusController.hideOverlay()
        statusController.setStatus("Ready")
        sendUIStateForActiveDevice("ready")
        mainInputState = .ready
        switch reply {
        case .cancel:
            pendingClarification = nil
            NSLog("voice_edit clarify cancel")
            statusController.showTimedMessage(
                voiceEditText("voiceTargetedClarifyCancelled"), duration: 2.5,
                deviceID: activeDeviceID)
        case .ordinal, .fromEnd:
            executeClarifiedReply(reply, pending: pending)
        }
        return true
    }

    /// 应答执行：重新过 L0 闸 + 读字段 + 锚定，在同一域内重算出现次数——
    /// 次数变化 → 「文本已变化」清 pending；越界 → 「只有 N 处」**保留** pending；
    /// 一致 → 走原 verified 链执行第 N 个。批次 2 交付 C 起支持整框域（重算对象
    /// = 字段全文）。
    private func executeClarifiedReply(
        _ reply: VoiceEditOrdinalReply, pending: PendingVoiceEditClarification
    ) {
        func rejectChanged() {
            pendingClarification = nil
            NSLog("voice_edit clarify changed")
            statusController.showTimedMessage(
                voiceEditText("voiceTargetedClarifyChanged"), duration: 2.5,
                deviceID: activeDeviceID)
        }
        guard isProcessTrusted?() ?? false else {
            rejectChanged()
            return
        }
        guard let fieldState = readFocusedFieldStateForVoiceEdit(allowRemoteProbe: true),
              let caret = fieldState.caretUTF16, let selection = fieldState.selectionLength,
              fieldState.text.utf16.count <= kVoiceEditMaxVerifiableFieldUTF16 else {
            pendingClarification = nil
            logVoiceEditFailure(stage: "focused_element",
                                code: VoiceTargetedFailureCode.verifyUnavailable.rawValue)
            showVoiceTargetedFailureToast(.verifyUnavailable)
            return
        }
        let recentContext = availableRecentTargetedDomain(
            fieldText: fieldState.text, caretUTF16: caret, selectionLength: selection)
        // 同域重算出现次数。
        let domainText: String
        switch pending.domain {
        case .lastInjection:
            guard let recentContext else {
                rejectChanged()   // 域已不可定位（记录/锚定变化）
                return
            }
            domainText = recentContext.recent.remainingText
        case .wholeField:
            guard fieldState.text.utf16.count <= kVoiceTargetedFieldScopeMaxUTF16 else {
                rejectChanged()
                return
            }
            domainText = fieldState.text
        }
        let matches = VoiceTargetedMatcher.occurrences(
            of: pending.command.target, in: domainText)
        guard matches.count == pending.occurrenceCount else {
            rejectChanged()   // 出现次数变化：宁拒勿错
            return
        }
        // 序号选择（第 N / 倒数第 N）；越界：吞轮提示「只有 N 处」，**保留** pending。
        let requested: Int
        switch reply {
        case .ordinal(let n): requested = n
        case .fromEnd(let n): requested = matches.count - n + 1
        case .cancel: return
        }
        guard requested >= 1, requested <= matches.count else {
            NSLog("voice_edit clarify out_of_range n=%d count=%d", requested, matches.count)
            statusController.showTimedMessage(
                voiceEditText2("voiceTargetedOrdinalRange", matches.count, matches.count),
                duration: 2.5, deviceID: activeDeviceID)
            return
        }
        // 次数一致：合成带位置指令走原 verified 链（与 evaluate 同一构建路径）。
        pendingClarification = nil
        let command = VoiceTargetedCommand(
            action: pending.command.action, target: pending.command.target,
            position: .ordinal(requested), hasExplicitScope: true)
        let outcome = buildTargetedExecution(
            command, domain: pending.domain, selected: matches[requested - 1],
            recentContext: recentContext, fieldState: fieldState,
            caret: caret, selection: selection)
        guard case .context(_, let plan, let context) = outcome else {
            if case .failure(let code) = outcome {
                NSLog("voice_edit clarify execute failure code=%@", code.rawValue)
                logVoiceEditFailure(stage: voiceTargetedFailureStage(for: code), code: code.rawValue)
                showVoiceTargetedFailureToast(code, count: matches.count)
            }
            return
        }
        NSLog("voice_edit clarify execute n=%d count=%d domain=%@",
              requested, matches.count, pending.domain.rawValue)
        executeVoiceTargetedEdit(command: command, plan: plan, context: context)
    }

    private enum VoiceTargetedOutcome {
        case failure(VoiceTargetedFailureCode)
        /// 执行上下文快照（值类型拷贝；异步终验时不受记录后续变化影响）。
        case context(VoiceTargetedCommand, VoiceTargetedPlan, VoiceTargetedEditContext)
        /// 批次 2 交付 B：目标多处未消歧 → 追问「第几个」（count=域内出现次数）。
        case clarify(count: Int, domain: VoiceTargetedDomainKind)
        /// 批次 2 交付 C：位置序号越界（count=域内出现次数，直发指令路径）。
        case outOfRange(count: Int)
    }

    /// 整框域编辑后的注入记录维护决定（计划时刻锚定可定位时计算，终验成功后应用）。
    private enum VoiceTargetedRecordAction: Equatable {
        /// lastInjection 域（成功后写 plan.newRemainingText）或计划时刻不可定位（不变）。
        case none
        /// 编辑区间完全落在 remaining 内 → 同步更新（携带新 remaining）。
        case update(String)
        /// 完全在锚段外 → 记录不变。
        case keep
        /// 跨越边界（含吃掉已记录换行）→ 记录作废。
        case invalidate
    }

    /// targeted 执行上下文：计划时刻从域文本 + 字段状态确定性拆解出的结构
    ///（值类型快照，供异步终验计算期望文本/光标，不引用可变记录）。
    /// 批次 1 语义：fieldPrefix/textAfterAnchor 按 anchored 段拆解（P1c 路径与旧
    /// 后缀拆解逐字节一致——回归底线）。批次 2（交付 C）：remainingText 泛化为
    /// **域文本**（lastInjection = remaining；wholeField = 字段全文，此时
    /// fieldPrefix/textAfterAnchor 恒 ""、anchor 为合成整框锚），并携带
    /// originalCaretUTF16（光标恢复「原位置+平移」）与 recordAction。
    private struct VoiceTargetedEditContext {
        let remainingText: String
        let pressedEnter: Bool
        /// anchored 段是否覆盖 remaining+1（= 旧 hasRecordedNewline：字段末尾存在
        /// 已记录 auto_enter 换行；P1c 裸回落时 false；整框域恒 false）。
        let hasRecordedNewline: Bool
        /// anchored 段之前的字段内容（用户既有内容，可空）。
        let fieldPrefix: String
        // ---- 批次 1（字段内定位）扩展 ----
        let anchorKind: VoiceEditAnchor.Kind
        /// anchored 段起点（字段绝对 UTF-16 偏移 = fieldPrefix.utf16.count）。
        let anchorStartUTF16: Int
        /// anchored 段终点（UTF-16 偏移）。
        let anchorEndUTF16: Int
        /// anchored 段之后的字段内容（终验期望文本 = fieldPrefix + newRemaining +
        /// (hasRecordedNewline ? "\n" : "") + textAfterAnchor；P1c 恒 ""）。
        let textAfterAnchor: String
        // ---- 批次 2（整框搜索域）扩展 ----
        let domain: VoiceTargetedDomainKind
        /// 计划时刻光标（UTF-16；光标恢复「原位置 + 平移」的基准）。
        let originalCaretUTF16: Int
        /// 整框域编辑后的注入记录维护决定（lastInjection 域恒 .none）。
        let recordAction: VoiceTargetedRecordAction
        /// 编辑前最近注入的 remainingText（撤销还原用；计划时刻不可定位 = nil）。
        let preEditRemainingText: String?

        /// 动作前字段全文（终验窗末区分「动作未落地」与「真不符」用）。
        var preActionText: String {
            fieldPrefix + remainingText + (hasRecordedNewline ? "\n" : "") + textAfterAnchor
        }
    }

    /// L0 作用域闸 + L1 目标校验（targeted 恒 verified）→ 执行上下文或拒绝码。
    /// 批次 2（交付 C）：`[voice_edit].field_scope` 开 → 域解析（Tier 1 最近一次
    /// 语音输入优先 → 整框；VoiceTargetedDomain 规则表）；关 → 批次 1 原路径
    ///（逐字节一致，回归开关红线）。
    private func evaluateVoiceTargetedCommand(
        _ command: VoiceTargetedCommand
    ) -> VoiceTargetedOutcome {
        guard isProcessTrusted?() ?? false else { return .failure(.accessibilityDenied) }
        guard let fieldState = readFocusedFieldStateForVoiceEdit(allowRemoteProbe: true),
              let caret = fieldState.caretUTF16, let selection = fieldState.selectionLength,
              fieldState.text.utf16.count <= kVoiceEditMaxVerifiableFieldUTF16 else {
            return .failure(.verifyUnavailable)
        }
        NSLog("voice_targeted field len=\(fieldState.text.utf16.count) caret=\(caret) sel=\(selection)")
        guard config.voiceEdit.fieldScope else {
            return evaluateTargetedBatch1(
                command, fieldState: fieldState, caret: caret, selection: selection)
        }
        // 最近一次语音输入域可用性 = L0 批次 1 闸（记录/时间窗/同前台应用）+ 锚定。
        let recentContext = availableRecentTargetedDomain(
            fieldText: fieldState.text, caretUTF16: caret, selectionLength: selection)
        let domainOutcome = VoiceTargetedDomain.resolve(
            command: command, recent: recentContext?.recent, fieldText: fieldState.text)
        switch domainOutcome {
        case .failure(let code):
            return .failure(code)
        case .clarify(let count, let domain):
            return .clarify(count: count, domain: domain)
        case .outOfRange(let count):
            return .outOfRange(count: count)
        case .execute(let domain, let selected):
            return buildTargetedExecution(
                command, domain: domain, selected: selected,
                recentContext: recentContext, fieldState: fieldState,
                caret: caret, selection: selection)
        }
    }

    /// 批次 1 原路径（field_scope=false；与批次 1 逐字节一致）：L0 记录闸 → 锚定 →
    /// planner（无追问/整框；歧义 = 旧 ambiguous 失败）。
    private func evaluateTargetedBatch1(
        _ command: VoiceTargetedCommand,
        fieldState: FocusedFieldState, caret: Int, selection: Int
    ) -> VoiceTargetedOutcome {
        guard let record = lastInjection, !record.remainingText.isEmpty else {
            return .failure(.noInjection)
        }
        let elapsed = Date().timeIntervalSince(record.injectedAt)
        guard elapsed <= TimeInterval(config.voiceEdit.scopeSeconds) else {
            return .failure(.scopeExpired)
        }
        guard let recordedApp = record.appID, frontmostAppBundleID?() == recordedApp else {
            return .failure(.appChanged)
        }
        let anchorResult = VoiceEditAnchor.locate(
            remaining: record.remainingText,
            pressedEnter: record.pressedEnter,
            fieldText: fieldState.text,
            caretUTF16: caret,
            selectionLength: selection
        )
        guard case .anchored(let anchor) = anchorResult else {
            if case .failure(let code) = anchorResult {
                return .failure(code == .anchorAmbiguous ? .anchorAmbiguous : .fieldMismatch)
            }
            return .failure(.fieldMismatch)
        }
        let planResult = VoiceTargetedPlanner.plan(
            command: command,
            remainingText: record.remainingText,
            pressedEnter: record.pressedEnter,
            anchor: anchor,
            fieldText: fieldState.text,
            caretUTF16: caret,
            selectionLength: selection
        )
        guard case .plan(let plan) = planResult else {
            if case .failure(let code) = planResult { return .failure(code) }
            return .failure(.verifyUnavailable)
        }
        let context = makeTargetedEditContext(
            remainingText: record.remainingText, pressedEnter: record.pressedEnter,
            fieldText: fieldState.text, caretUTF16: caret, anchor: anchor)
        return .context(command, plan, context)
    }

    /// 最近一次语音输入域可用性（批次 2 域解析输入）：L0 批次 1 闸（记录非空 /
    /// 时间窗 / 同前台应用）+ 字段内多级锚定全通过才非 nil；锚定失败码不透传
    ///（域语义＝「不可定位 → 整框」，与 VoiceTargetedDomain 规则表一致）。
    private func availableRecentTargetedDomain(
        fieldText: String, caretUTF16: Int, selectionLength: Int
    ) -> (recent: VoiceTargetedRecentDomain, record: LastInjection)? {
        guard let record = lastInjection, !record.remainingText.isEmpty else { return nil }
        guard Date().timeIntervalSince(record.injectedAt)
            <= TimeInterval(config.voiceEdit.scopeSeconds) else { return nil }
        guard let recordedApp = record.appID, frontmostAppBundleID?() == recordedApp else {
            return nil
        }
        let anchorResult = VoiceEditAnchor.locate(
            remaining: record.remainingText,
            pressedEnter: record.pressedEnter,
            fieldText: fieldText,
            caretUTF16: caretUTF16,
            selectionLength: selectionLength
        )
        guard case .anchored(let anchor) = anchorResult else { return nil }
        return (
            VoiceTargetedRecentDomain(remainingText: record.remainingText, anchor: anchor),
            record
        )
    }

    /// 域解析 execute → planner + 执行上下文（两域共用；wholeField 用合成整框锚 +
    /// 记录维护三情形计算）。
    private func buildTargetedExecution(
        _ command: VoiceTargetedCommand,
        domain: VoiceTargetedDomainKind,
        selected: VoiceTargetedOccurrence,
        recentContext: (recent: VoiceTargetedRecentDomain, record: LastInjection)?,
        fieldState: FocusedFieldState, caret: Int, selection: Int
    ) -> VoiceTargetedOutcome {
        let domainText: String
        let pressedEnter: Bool
        let anchor: VoiceEditAnchor
        var recordAction = VoiceTargetedRecordAction.none
        switch domain {
        case .lastInjection:
            guard let recentContext else { return .failure(.fieldMismatch) }  // 防御（resolver 保证）
            domainText = recentContext.recent.remainingText
            pressedEnter = recentContext.record.pressedEnter
            anchor = recentContext.recent.anchor
        case .wholeField:
            domainText = fieldState.text
            pressedEnter = false
            anchor = VoiceEditAnchor(
                kind: .wholeField, anchorStart: 0,
                anchorEnd: fieldState.text.utf16.count)
            // 注入记录维护三情形（计划时刻锚定可定位时；交付 C）。
            if let recentContext {
                let editStart = selected.utf16Start
                let editEnd = editStart + selected.utf16Length
                let remStart = recentContext.recent.anchor.anchorStart
                let remEnd = remStart + recentContext.recent.remainingText.utf16.count
                if editStart >= remStart && editEnd <= remEnd {
                    // 完全在内：把同一编辑映射到 remaining（UTF-16 拼接，grapheme 对齐）。
                    let replacement: String
                    switch command.action {
                    case .delete: replacement = ""
                    case .replace(let text): replacement = text
                    }
                    let units = Array(recentContext.recent.remainingText.utf16)
                    let relStart = editStart - remStart
                    var newUnits = Array(units[0..<relStart])
                    newUnits.append(contentsOf: Array(replacement.utf16))
                    newUnits.append(contentsOf: Array(units[(relStart + selected.utf16Length)...]))
                    recordAction = .update(String(decoding: newUnits, as: UTF16.self))
                } else if editEnd <= recentContext.recent.anchor.anchorStart
                    || editStart >= recentContext.recent.anchor.anchorEnd {
                    recordAction = .keep
                } else {
                    recordAction = .invalidate
                }
            }
        }
        let planResult = VoiceTargetedPlanner.plan(
            command: command,
            remainingText: domainText,
            pressedEnter: pressedEnter,
            anchor: anchor,
            fieldText: fieldState.text,
            caretUTF16: caret,
            selectionLength: selection
        )
        guard case .plan(let plan) = planResult else {
            if case .failure(let code) = planResult { return .failure(code) }
            return .failure(.verifyUnavailable)
        }
        let context = makeTargetedEditContext(
            remainingText: domainText, pressedEnter: pressedEnter,
            fieldText: fieldState.text, caretUTF16: caret, anchor: anchor,
            domain: domain, recordAction: recordAction,
            preEditRemainingText: domain == .wholeField
                ? recentContext?.recent.remainingText : nil)
        return .context(command, plan, context)
    }

    /// 锚定结构拆解（快照；UTF-16 码元切片 → String，与选区 API 同口径）。
    /// evaluate 与追问应答执行共用，保证上下文构造唯一。
    private func makeTargetedEditContext(
        remainingText: String, pressedEnter: Bool, fieldText: String,
        caretUTF16: Int, anchor: VoiceEditAnchor,
        domain: VoiceTargetedDomainKind = .lastInjection,
        recordAction: VoiceTargetedRecordAction = .none,
        preEditRemainingText: String? = nil
    ) -> VoiceTargetedEditContext {
        let fieldUnits = Array(fieldText.utf16)
        let fieldPrefix = String(decoding: fieldUnits[..<anchor.anchorStart], as: UTF16.self)
        let textAfterAnchor = String(decoding: fieldUnits[anchor.anchorEnd...], as: UTF16.self)
        // 已记录换行：锚段长度 = remaining+1（P1c 裸回落/无换行时 = remaining）。
        let hasNewline = pressedEnter
            && anchor.anchorEnd - anchor.anchorStart == remainingText.utf16.count + 1
        return VoiceTargetedEditContext(
            remainingText: remainingText,
            pressedEnter: pressedEnter,
            hasRecordedNewline: hasNewline,
            fieldPrefix: fieldPrefix,
            anchorKind: anchor.kind,
            anchorStartUTF16: anchor.anchorStart,
            anchorEndUTF16: anchor.anchorEnd,
            textAfterAnchor: textAfterAnchor,
            domain: domain,
            originalCaretUTF16: caretUTF16,
            recordAction: recordAction,
            preEditRemainingText: preEditRemainingText ?? remainingText
        )
    }

    /// targeted 执行（主线程串行；单条命令内无循环注入，无 UI 阻塞）：
    ///   1. 平台精确选区（UTF-16，绝对偏移 = 字段尾差 + remaining 内偏移）；
    ///   2. 读回实际选中文本，逐字 == target 才继续（不符 → 恢复末尾光标 + 提示，
    ///      零删除/零粘贴，记录保留——字段文本未被改动）；
    ///   3. 一次 Backspace（删除）或 paste(pressEnter=false)（替换，复用粘贴通道）；
    ///   4. 延时后恢复光标到字段末尾并终验（读回字段文本 + 光标折叠在末尾）；
    ///   5. 终验通过 → 更新 remainingText（pressedEnter 不变；targeted 不消费换行）
    ///      + 成功 toast；不通过 → 记录失效（防陈旧偏移继续编辑）+ 提示检查，不重试。
    private func executeVoiceTargetedEdit(
        command: VoiceTargetedCommand, plan: VoiceTargetedPlan,
        context: VoiceTargetedEditContext
    ) {
        let generation = voiceEditGeneration
        // 2026-12-23：远控窗口的 AX 选区写不到被控端字段 → 走整字段重写路径。
        if RemoteDesktopClipboard.isRemoteDesktopViewer(frontmostAppBundleID?()) {
            executeRemoteVoiceTargetedEdit(command: command, plan: plan, context: context)
            return
        }
        guard let writer = writeTargetedSelection, readTargetedSelectedText != nil else {
            // 平台能力缺失 = 不可验证：targeted 恒 verified → 拒绝（不修改）。
            logVoiceEditFailure(stage: "selected_range", code: VoiceTargetedFailureCode.verifyUnavailable.rawValue)
            showVoiceTargetedFailureToast(.verifyUnavailable)
            return
        }
        let fieldUTF16 = context.remainingText.utf16.count + context.fieldPrefix.utf16.count
            + (context.hasRecordedNewline ? 1 : 0) + context.textAfterAnchor.utf16.count
        // 绝对选区起点 = anchored 段起点 + remaining 内偏移（锚段/换行已在计划时刻
        // 确定性拆解，天然覆盖 auto_enter 换行在段内与段后的布局）。
        let selectionLocation = context.anchorStartUTF16 + plan.occurrence.utf16Start

        // 1. 设置精确选区（只写选区，不写整个字段 Value）；失败尽力恢复安全光标。
        guard selectionLocation >= 0, writer(selectionLocation, plan.occurrence.utf16Length) else {
            _ = writer(fieldUTF16, 0)
            logVoiceEditFailure(stage: "selected_range", code: VoiceTargetedFailureCode.verifyUnavailable.rawValue)
            showVoiceTargetedFailureToast(.verifyUnavailable)
            return
        }
        // 2. 读回实际选中文本并逐字确认（带重试轮询，Chromium 系目标写入异步生效）。
        verifyTargetedSelectionThenAct(
            command: command, plan: plan, context: context,
            generation: generation, fieldUTF16: fieldUTF16, attempt: 0)
    }

    /// 远控窗口的 targeted 编辑（2026-12-23）：AX 选区写不了被控端，改走
    /// 「全选 → 粘贴整段终态文本」的整字段重写（当前 ToDesk 实测）。终态文本由
    /// 计划时刻的 context + plan 确定（等价于把 occurrence 换成 replacement 后的
    /// 字段全文）；终验复用 finalizeTargetedEdit 的字段文本比对。
    private func executeRemoteVoiceTargetedEdit(
        command: VoiceTargetedCommand, plan: VoiceTargetedPlan,
        context: VoiceTargetedEditContext
    ) {
        let generation = voiceEditGeneration
        guard let selectAll = selectAllRemoteFocusedField else {
            logVoiceEditFailure(stage: "focused_element", code: VoiceTargetedFailureCode.verifyUnavailable.rawValue)
            showVoiceTargetedFailureToast(.verifyUnavailable)
            return
        }
        let expectedFinalText = context.fieldPrefix + plan.newRemainingText
            + (context.hasRecordedNewline ? "\n" : "") + context.textAfterAnchor
        NSLog("voice_targeted remote_rewrite=1 expected_len=%d", expectedFinalText.utf16.count)

        // 2026-12-23 二轮（性能/可靠性）：
        // - 探针不再还原旧剪贴板（见 RemoteDesktopFieldProbe 注释），并把其中 100ms/150ms
        //   固定等待缩到 50ms/20ms → 探针 ~150ms。
        // - 全选后不再额外等 0.15s 再调 paste（Cmd+V 本身还要等 settle 0.5s）。
        // - 验证提前到 Cmd+V 发出后 0.15s（不等 1.0s 的剪贴板回滚；探针的 Cmd+C 会
        //   让 InputInjector 的还原守卫自然跳过）→ 目标耗时 2.2s+ → ~0.9s。
        // - 远控终验不走 writeTargetedSelection 的 AX 调用（写不到被控端，且 AX 超时
        //   曾把首探针拖晚 ~1.8s，导致 6 次重试烧 4.3s）；光标由 Cmd+End 保证在文末。
        selectAll()
        inputInjector.paste(text: expectedFinalText, pressEnter: false)
        let verifyDelay = RemoteDesktopClipboard.remoteDesktopSettleDelay + 0.15
        DispatchQueue.main.asyncAfter(deadline: .now() + verifyDelay) { [weak self] in
            guard let self, generation == self.voiceEditGeneration else { return }
            self.finalizeRemoteTargetedEdit(
                expectedFinalText: expectedFinalText, preActionText: context.preActionText,
                plan: plan, context: context, command: command,
                generation: generation, attempt: 0)
        }
    }

    private let kVoiceTargetedRemoteVerifyPollDelays: [TimeInterval] = [0.1, 0.2, 0.4]

    /// 远控 targeted 终验（2026-12-23 二轮）：不走 AX 写选区，只以探针读回字段文本
    /// 是否等于 expectedFinalText 为成功判据（光标已由探针 Cmd+End 放文末）。
    /// 失败分类与原 finalizeTargetedEdit 同：仍为动作前旧文本 → 记录保留（同命令可
    /// 重试）；变成第三种文本 → 记录失效。重试节拍比本机版短（[0.1,0.2,0.4]）。
    private func finalizeRemoteTargetedEdit(
        expectedFinalText: String, preActionText: String, plan: VoiceTargetedPlan,
        context: VoiceTargetedEditContext, command: VoiceTargetedCommand,
        generation: Int, attempt: Int
    ) {
        guard generation == voiceEditGeneration else { return }
        let state = readFocusedFieldStateForVoiceEdit(allowRemoteProbe: true)
        if state?.text == expectedFinalText {
            applyTargetedRecordMaintenance(context: context, plan: plan)
            recordTargetedUndo(command: command, plan: plan, context: context,
                               postEditFieldText: expectedFinalText)
            NSLog("voice_targeted result=ok target_len=\(plan.targetLength)")
            showVoiceTargetedSuccessToast(plan: plan)
            return
        }
        if attempt < kVoiceTargetedRemoteVerifyPollDelays.count {
            DispatchQueue.main.asyncAfter(
                deadline: .now() + kVoiceTargetedRemoteVerifyPollDelays[attempt]
            ) { [weak self] in
                self?.finalizeRemoteTargetedEdit(
                    expectedFinalText: expectedFinalText, preActionText: preActionText,
                    plan: plan, context: context, command: command,
                    generation: generation, attempt: attempt + 1)
            }
            return
        }
        let stillOld = state?.text == preActionText
        NSLog("voice_targeted verify unconfirmed expected_len=\(expectedFinalText.utf8.count) actual_len=\(state?.text.utf8.count ?? -1) still_old=\(stillOld ? 1 : 0)")
        if stillOld {
            logVoiceEditFailure(stage: "field_text", code: VoiceTargetedFailureCode.resultUnconfirmed.rawValue)
            showVoiceTargetedFailureToast(.resultUnconfirmed)
            return
        }
        invalidateVoiceTargetedRecord(generation: generation)
        logVoiceEditFailure(stage: "field_text", code: VoiceTargetedFailureCode.resultUnconfirmed.rawValue)
        showVoiceTargetedFailureToast(.resultUnconfirmed)
    }

    /// 步骤 2（读回确认，可重试）+ 步骤 3（执行单次动作）+ 步骤 4/5 排程。
    /// 读回不符先按节拍重试再拒绝；重试耗尽仍不符才恢复安全光标（末尾折叠）+
    /// 提示，零删除/零粘贴，记录保留——字段文本未被改动。
    private func verifyTargetedSelectionThenAct(
        command: VoiceTargetedCommand, plan: VoiceTargetedPlan,
        context: VoiceTargetedEditContext,
        generation: Int, fieldUTF16: Int, attempt: Int
    ) {
        guard generation == voiceEditGeneration else { return }
        guard let writer = writeTargetedSelection, readTargetedSelectedText != nil else {
            logVoiceEditFailure(stage: "selected_range", code: VoiceTargetedFailureCode.verifyUnavailable.rawValue)
            showVoiceTargetedFailureToast(.verifyUnavailable)
            return
        }
        let selectedText = readTargetedSelectedText?()
        guard selectedText == command.target else {
            if attempt < kVoiceTargetedReadbackPollDelays.count {
                if attempt == 0 {
                    NSLog("voice_targeted readback retry got_len=%d",
                          selectedText?.utf8.count ?? -1)
                }
                DispatchQueue.main.asyncAfter(
                    deadline: .now() + kVoiceTargetedReadbackPollDelays[attempt]
                ) { [weak self] in
                    self?.verifyTargetedSelectionThenAct(
                        command: command, plan: plan, context: context,
                        generation: generation, fieldUTF16: fieldUTF16,
                        attempt: attempt + 1)
                }
                return
            }
            NSLog("voice_targeted readback mismatch expected_len=%d got_len=%d",
                  command.target.utf8.count, selectedText?.utf8.count ?? -1)
            _ = writer(fieldUTF16, 0)
            logVoiceEditFailure(stage: "selected_text", code: VoiceTargetedFailureCode.fieldMismatch.rawValue)
            showVoiceTargetedFailureToast(.fieldMismatch)
            return
        }
        // 3. 执行（单次动作）。
        switch plan.action {
        case .delete:
            guard let backspace = KeySpec.parse("backspace") else {
                // 修改前失败（key_spec 白名单恒支持 backspace，防御路径）：恢复安全
                // 光标、记录保留有效，不按「结果未确认」失效记录。
                _ = writer(fieldUTF16, 0)
                logVoiceEditFailure(stage: "selected_range", code: VoiceTargetedFailureCode.verifyUnavailable.rawValue)
                showVoiceTargetedFailureToast(.verifyUnavailable)
                return
            }
            inputInjector.sendKeyCombo(backspace)
        case .replace(let replacement):
            inputInjector.paste(text: replacement, pressEnter: false)
        }
        // 4/5. 延时恢复光标 + 终验（stale generation 直接丢弃，不覆盖新记录）。
        // 批次 1：终验期望文本按锚定结构（P1c 时 textAfterAnchor=""，与旧公式
        // 逐字节一致）。
        // 批次 2（交付 C）：光标恢复统一为「原位置 + 平移」——原光标 ≤ 编辑区间
        // 起点 → 不变；≥ 终点 → 加长度差（末尾追加情形与批次 1「恢复段末/字段末」
        // 结果完全一致——回归底线）；区间内 → 编辑后区间末尾（P1b/段中由「移到
        // 段末」改为留在原位附近，属有意变化，见 Doc/Plan §17）。
        let expectedFinalText = context.fieldPrefix + plan.newRemainingText
            + (context.hasRecordedNewline ? "\n" : "") + context.textAfterAnchor
        let preActionText = context.preActionText
        let insertedLength: Int
        switch plan.action {
        case .delete: insertedLength = 0
        case .replace(let replacement): insertedLength = replacement.utf16.count
        }
        let restoreCaretUTF16 = VoiceTargetedCursorMath.restoredCaret(
            originalCaretUTF16: context.originalCaretUTF16,
            rangeStartUTF16: context.anchorStartUTF16 + plan.occurrence.utf16Start,
            rangeLengthUTF16: plan.occurrence.utf16Length,
            insertedLengthUTF16: insertedLength)
        DispatchQueue.main.asyncAfter(deadline: .now() + kVoiceTargetedVerifyDelay) { [weak self] in
            self?.finalizeTargetedEdit(
                expectedFinalText: expectedFinalText, preActionText: preActionText, plan: plan,
                restoreCaretUTF16: restoreCaretUTF16, context: context, command: command,
                generation: generation, attempt: 0)
        }
    }

    /// 步骤 4/5（终验，可重试）：光标恢复写与 Backspace/粘贴一样在部分目标应用
    /// 异步落地，立即读可能仍见写入前状态；**成功判据是字段文本终验**——光标/
    /// 选区只作 best-effort 恢复（2026-10-31 起不再作为失败条件，未落地只记日志）。
    /// 文本不符重试耗尽才判未确认——不自动重试修改、不宣称成功、不盲目撤销。
    /// 窗末按内容分类（2026-10-31）：文本仍是动作前原样＝动作未落地（粘贴迟到/
    /// 丢失）→ **记录保留**只提示——后缀不变量仍成立，重试命令要么直接生效、要么
    /// 被锚定/planner 校验拦下，均不污染字段；文本变成第三种内容＝真不符 → 记录
    /// 失效防陈旧偏移继续编辑。
    private func finalizeTargetedEdit(
        expectedFinalText: String, preActionText: String, plan: VoiceTargetedPlan,
        restoreCaretUTF16: Int, context: VoiceTargetedEditContext,
        command: VoiceTargetedCommand, generation: Int, attempt: Int
    ) {
        guard generation == voiceEditGeneration else { return }
        // 光标恢复 best-effort（批次 2 交付 C：原位置+平移；末尾追加情形与批次 1
        // 「恢复段末/字段末」结果一致）。
        _ = writeTargetedSelection?(restoreCaretUTF16, 0)
        let state = readFocusedFieldStateForVoiceEdit(allowRemoteProbe: true)
        let textMatches = state?.text == expectedFinalText
        if textMatches,
           state?.caretUTF16 == restoreCaretUTF16,
           state?.selectionLength == 0 {
            applyTargetedRecordMaintenance(context: context, plan: plan)
            recordTargetedUndo(command: command, plan: plan, context: context,
                               postEditFieldText: expectedFinalText)
            NSLog("voice_targeted result=ok target_len=\(plan.targetLength)")
            showVoiceTargetedSuccessToast(plan: plan)
            return
        }
        if attempt < kVoiceTargetedVerifyPollDelays.count {
            DispatchQueue.main.asyncAfter(
                deadline: .now() + kVoiceTargetedVerifyPollDelays[attempt]
            ) { [weak self] in
                self?.finalizeTargetedEdit(
                    expectedFinalText: expectedFinalText, preActionText: preActionText,
                    plan: plan, restoreCaretUTF16: restoreCaretUTF16, context: context,
                    command: command, generation: generation, attempt: attempt + 1)
            }
            return
        }
        if textMatches {
            // 文本已确认但光标恢复写未落地：修改本身已验证完成，不再判「结果未
            // 确认」，只记日志；记录照常更新，允许连续编辑。
            NSLog("voice_targeted caret restore unconfirmed caret=\(state?.caretUTF16 ?? -1) sel=\(state?.selectionLength ?? -1) count=\(restoreCaretUTF16)")
            applyTargetedRecordMaintenance(context: context, plan: plan)
            recordTargetedUndo(command: command, plan: plan, context: context,
                               postEditFieldText: expectedFinalText)
            NSLog("voice_targeted result=ok target_len=\(plan.targetLength)")
            showVoiceTargetedSuccessToast(plan: plan)
            return
        }
        let stillOld = state?.text == preActionText
        NSLog("voice_targeted verify unconfirmed expected_len=\(expectedFinalText.utf8.count) actual_len=\(state?.text.utf8.count ?? -1) still_old=\(stillOld ? 1 : 0)")
        if stillOld {
            // 动作未落地（粘贴迟到/丢失）：记录保留，允许同命令直接重试。
            logVoiceEditFailure(stage: "field_text", code: VoiceTargetedFailureCode.resultUnconfirmed.rawValue)
            showVoiceTargetedFailureToast(.resultUnconfirmed)
            return
        }
        // 真不符：记录失效防陈旧偏移继续编辑。
        invalidateVoiceTargetedRecord(generation: generation)
        logVoiceEditFailure(stage: "field_text", code: VoiceTargetedFailureCode.resultUnconfirmed.rawValue)
        showVoiceTargetedFailureToast(.resultUnconfirmed)
    }

    private func invalidateVoiceTargetedRecord(generation: Int) {
        guard generation == voiceEditGeneration else { return }
        lastInjection = nil
    }

    /// 终验成功后的注入记录维护（批次 2 交付 C）：
    /// lastInjection 域 → 写 plan.newRemainingText（批次 1 行为不变）；整框域 →
    /// 三情形（update 同步映射 / keep 不变 / invalidate 作废）。
    private func applyTargetedRecordMaintenance(
        context: VoiceTargetedEditContext, plan: VoiceTargetedPlan
    ) {
        switch context.domain {
        case .lastInjection:
            lastInjection?.remainingText = plan.newRemainingText
        case .wholeField:
            switch context.recordAction {
            case .none:
                break   // 计划时刻最近输入不可定位 → 记录不变
            case .update(let newRemaining):
                lastInjection?.remainingText = newRemaining
                NSLog("voice_targeted record update len=%d", newRemaining.utf16.count)
            case .keep:
                break   // 编辑完全在锚段外 → 记录不变
            case .invalidate:
                NSLog("voice_targeted record invalidate")
                lastInjection = nil
            }
        }
    }

    // ---- 批次 2 交付 E：上下文撤销 ----

    /// targeted 成功后记撤销锚点：编辑后区间 = [选区起点, 插入长度)，原文本 = 目标词。
    private func recordTargetedUndo(
        command: VoiceTargetedCommand, plan: VoiceTargetedPlan,
        context: VoiceTargetedEditContext, postEditFieldText: String
    ) {
        let insertedText: String
        switch plan.action {
        case .delete: insertedText = ""
        case .replace(let replacement): insertedText = replacement
        }
        lastVoiceEdit = LastVoiceEdit(
            postEditFieldText: postEditFieldText,
            editStartUTF16: context.anchorStartUTF16 + plan.occurrence.utf16Start,
            editLengthUTF16: insertedText.utf16.count,
            insertedText: insertedText,
            originalText: command.target,
            preEditRemainingText: context.preEditRemainingText,
            appBundleID: frontmostAppBundleID?(),
            createdAt: Date(),
            generation: voiceEditGeneration)
    }

    /// 尾删撤销素材（计划时刻算好，退格完成回调里配合读回的字段全文落记录）：
    /// 正常计划 = remaining 尾部 charCount 个 grapheme（+ 已记录换行）；降级计划 =
    /// 光标前 charCount 个 grapheme（字段前缀）。unverified 计划不记（无从定位）。
    private struct TailUndoIngredients {
        let deletedText: String
        let editStartUTF16: Int
        let preEditRemainingText: String
    }

    private func tailDeletionUndoIngredients(
        plan: VoiceEditDeletionPlan, remainingText: String
    ) -> TailUndoIngredients? {
        guard plan.verification == .verified, plan.anchorEndUTF16 >= 0 else { return nil }
        if plan.caretFallback {
            guard let fieldText = readFocusedFieldStateForVoiceEdit()?.text else { return nil }
            let units = Array(fieldText.utf16)
            let prefix = String(
                decoding: units[0..<min(plan.anchorEndUTF16, units.count)], as: UTF16.self)
            let chars = Array(prefix)
            let count = min(plan.charCount, chars.count)
            guard count > 0 else { return nil }
            let deleted = String(chars[(chars.count - count)...])
            return TailUndoIngredients(
                deletedText: deleted,
                editStartUTF16: plan.anchorEndUTF16 - deleted.utf16.count,
                preEditRemainingText: remainingText)
        }
        let chars = Array(remainingText)
        let count = min(plan.charCount, chars.count)
        guard count > 0 || plan.newlineCount > 0 else { return nil }
        var deleted = count > 0 ? String(chars[(chars.count - count)...]) : ""
        if plan.newlineCount > 0 { deleted += "\n" }
        return TailUndoIngredients(
            deletedText: deleted,
            editStartUTF16: plan.anchorEndUTF16 - deleted.utf16.count,
            preEditRemainingText: remainingText)
    }

    /// 退格完成回调：读一次字段得到 postEditFieldText 落撤销记录；读不到则不记
    ///（撤销不可用）。
    private func recordTailDeletionUndo(ingredients: TailUndoIngredients?) {
        guard let ingredients,
              let state = readFocusedFieldStateForVoiceEdit() else { return }
        lastVoiceEdit = LastVoiceEdit(
            postEditFieldText: state.text,
            editStartUTF16: ingredients.editStartUTF16,
            editLengthUTF16: 0,
            insertedText: "",
            originalText: ingredients.deletedText,
            preEditRemainingText: ingredients.preEditRemainingText,
            appBundleID: frontmostAppBundleID?(),
            createdAt: Date(),
            generation: voiceEditGeneration)
    }

    private enum VoiceEditUndoEvaluation {
        case ready(LastVoiceEdit)
        case fieldChanged
    }

    /// 撤销可用性判定：记录存在、≤30 秒、同前台应用、AX 权限、字段可读 → 字段全文
    /// 严格等于 postEditFieldText 为 ready，否则 fieldChanged；其余条件不满足返回
    /// nil（走原 deleteAll 语义）。
    private func evaluateVoiceEditUndo() -> VoiceEditUndoEvaluation? {
        guard let record = lastVoiceEdit else { return nil }
        let window = undoWindowOverride ?? kVoiceEditUndoWindow
        guard Date().timeIntervalSince(record.createdAt) <= window else { return nil }
        guard frontmostAppBundleID?() == record.appBundleID else { return nil }
        guard isProcessTrusted?() ?? false else { return nil }
        guard let fieldState = readFocusedFieldStateForVoiceEdit(),
              fieldState.text.utf16.count <= kVoiceEditMaxVerifiableFieldUTF16 else {
            return nil
        }
        return fieldState.text == record.postEditFieldText ? .ready(record) : .fieldChanged
    }

    /// 撤销执行（沿用 targeted verified 链形态）：选中编辑后区间（删除类折叠）→
    /// 读回确认（替换类逐字 == 插入文本）→ 粘贴原文本 → 终验 == 编辑前全文 →
    /// 恢复 remainingText。记录在进入时即清除（一级撤销，撤销本身不可再撤销）。
    private func executeVoiceEditUndo(_ record: LastVoiceEdit) {
        lastVoiceEdit = nil
        // 平台能力：写选区必需；读回仅替换类（编辑后区间非折叠）需要。
        guard let writer = writeTargetedSelection,
              record.editLengthUTF16 == 0 || readTargetedSelectedText != nil else {
            NSLog("voice_edit undo result=failure code=%@",
                  VoiceTargetedFailureCode.verifyUnavailable.rawValue)
            logVoiceEditFailure(stage: "selected_range",
                                code: VoiceTargetedFailureCode.verifyUnavailable.rawValue)
            showVoiceTargetedFailureToast(.verifyUnavailable)
            return
        }
        guard writer(record.editStartUTF16, record.editLengthUTF16) else {
            NSLog("voice_edit undo result=failure code=%@",
                  VoiceTargetedFailureCode.verifyUnavailable.rawValue)
            logVoiceEditFailure(stage: "selected_range",
                                code: VoiceTargetedFailureCode.verifyUnavailable.rawValue)
            showVoiceTargetedFailureToast(.verifyUnavailable)
            return
        }
        verifyUndoSelectionThenPaste(record: record, generation: voiceEditGeneration, attempt: 0)
    }

    private func verifyUndoSelectionThenPaste(record: LastVoiceEdit, generation: Int, attempt: Int) {
        guard generation == voiceEditGeneration else { return }
        if record.editLengthUTF16 > 0 {
            let selected = readTargetedSelectedText?()
            guard selected == record.insertedText else {
                if attempt < kVoiceTargetedReadbackPollDelays.count {
                    DispatchQueue.main.asyncAfter(
                        deadline: .now() + kVoiceTargetedReadbackPollDelays[attempt]
                    ) { [weak self] in
                        self?.verifyUndoSelectionThenPaste(
                            record: record, generation: generation, attempt: attempt + 1)
                    }
                    return
                }
                _ = writeTargetedSelection?(record.editStartUTF16, 0)
                NSLog("voice_edit undo result=failure code=%@",
                      VoiceTargetedFailureCode.fieldMismatch.rawValue)
                logVoiceEditFailure(stage: "selected_text",
                                    code: VoiceTargetedFailureCode.fieldMismatch.rawValue)
                statusController.showTimedMessage(
                    voiceEditText("voiceTargetedUndoChanged"), duration: 2.5,
                    deviceID: activeDeviceID)
                return
            }
        }
        // 单次动作：粘贴原文本（删除类在折叠光标处插入；替换类覆盖选区）。
        inputInjector.paste(text: record.originalText, pressEnter: false)
        let postUnits = Array(record.postEditFieldText.utf16)
        let editEnd = min(record.editStartUTF16 + record.editLengthUTF16, postUnits.count)
        let expectedText = String(decoding: postUnits[0..<min(record.editStartUTF16, postUnits.count)], as: UTF16.self)
            + record.originalText
            + String(decoding: postUnits[editEnd...], as: UTF16.self)
        let restoreCaret = record.editStartUTF16 + record.originalText.utf16.count
        DispatchQueue.main.asyncAfter(deadline: .now() + kVoiceTargetedVerifyDelay) { [weak self] in
            self?.finalizeVoiceEditUndo(
                record: record, expectedText: expectedText, restoreCaretUTF16: restoreCaret,
                generation: generation, attempt: 0)
        }
    }

    private func finalizeVoiceEditUndo(
        record: LastVoiceEdit, expectedText: String, restoreCaretUTF16: Int,
        generation: Int, attempt: Int
    ) {
        guard generation == voiceEditGeneration else { return }
        _ = writeTargetedSelection?(restoreCaretUTF16, 0)
        let state = readFocusedFieldStateForVoiceEdit()
        if state?.text == expectedText {
            if let pre = record.preEditRemainingText, lastInjection != nil {
                lastInjection?.remainingText = pre
            }
            NSLog("voice_edit undo result=ok len=%d", record.originalText.utf16.count)
            statusController.showTimedMessage(
                voiceEditText("voiceTargetedUndoOk"), duration: 2.0, deviceID: activeDeviceID)
            return
        }
        if attempt < kVoiceTargetedVerifyPollDelays.count {
            DispatchQueue.main.asyncAfter(
                deadline: .now() + kVoiceTargetedVerifyPollDelays[attempt]
            ) { [weak self] in
                self?.finalizeVoiceEditUndo(
                    record: record, expectedText: expectedText,
                    restoreCaretUTF16: restoreCaretUTF16,
                    generation: generation, attempt: attempt + 1)
            }
            return
        }
        let stillOld = state?.text == record.postEditFieldText
        NSLog("voice_edit undo result=failure code=%@ still_old=%d",
              VoiceTargetedFailureCode.resultUnconfirmed.rawValue, stillOld ? 1 : 0)
        logVoiceEditFailure(stage: "field_text",
                            code: VoiceTargetedFailureCode.resultUnconfirmed.rawValue)
        showVoiceTargetedFailureToast(.resultUnconfirmed)
    }

    private func describeVoiceTargetedAction(_ action: VoiceTargetedAction) -> String {
        switch action {
        case .delete: return "targetedDelete"
        case .replace: return "targetedReplace"
        }
    }

    private func showVoiceTargetedFailureToast(
        _ code: VoiceTargetedFailureCode, count: Int = 0
    ) {
        if code == .positionOutOfRange {
            // 「只有 N 处，请说第 1 到第 N 个」（两个 %d；count 由域解析/匹配层携带）。
            statusController.showTimedMessage(
                voiceEditText2("voiceTargetedOrdinalRange", count, count),
                duration: 2.5, deviceID: activeDeviceID
            )
            return
        }
        let key: String
        switch code {
        case .notFound: key = "voiceTargetedNotFound"
        case .ambiguous: key = "voiceTargetedAmbiguous"
        case .invalid: key = "voiceTargetedInvalid"
        case .fieldMismatch: key = "voiceTargetedTextChanged"
        case .caretNotEnd: key = "voiceEditCaretNotEnd"
        case .selectionPresent: key = "voiceEditSelectionPresent"
        case .verifyUnavailable: key = "voiceEditVerifyUnavailable"
        case .resultUnconfirmed: key = "voiceTargetedUnconfirmed"
        case .noInjection: key = "voiceEditNoInjection"
        case .scopeExpired: key = "voiceEditScopeExpired"
        case .appChanged: key = "voiceEditAppChanged"
        case .accessibilityDenied: key = "voiceEditAccessibilityDenied"
        case .anchorAmbiguous: key = "voiceEditAnchorAmbiguous"
        case .fieldTooLong: key = "voiceEditFieldTooLong"
        case .positionOutOfRange: key = "voiceTargetedOrdinalRange"  // 上方已特判
        }
        statusController.showTimedMessage(
            voiceEditText(key), duration: 2.5, deviceID: activeDeviceID
        )
    }

    /// 双整数格式化助手（voiceTargetedOrdinalRange 等「%d…%d」文案）。
    private func voiceEditText2(_ key: String, _ count1: Int, _ count2: Int) -> String {
        let format = trText?(key) ?? key
        return String(format: format, count1, count2)
    }

    private func showVoiceTargetedSuccessToast(plan: VoiceTargetedPlan) {
        let key: String
        switch plan.action {
        case .delete: key = "voiceTargetedDeleted"
        case .replace: key = "voiceTargetedReplaced"
        }
        statusController.showTimedMessage(
            voiceEditText(key, count: plan.targetLength), duration: 2.0, deviceID: activeDeviceID
        )
    }

    private var isWaitingForFinalText: Bool {
        mainInputState.isFinalizing &&
            sentFinalAudioChunk &&
            asrStarted &&
            pendingPasteState.isIdle &&
            !pastedFinalText
    }

    private var pendingPasteText: String? {
        switch pendingPasteState {
        case .idle:
            return nil
        case .waitingToPaste(let text), .paused(let text):
            return text
        }
    }

    public func restoreLastInputConfirmation() -> Bool {
        restoreLastInputConfirmation(peripheralID: lastRecoverablePeripheralID)
    }

    private func restoreLastInputConfirmation(peripheralID: UUID?) -> Bool {
        guard
            pendingPasteState.isIdle,
            !mainInputState.isBusy,
            !isWaitingForFinalText,
            let text = lastRecoverableText,
            !text.isEmpty
        else {
            return false
        }

        pendingPasteState = .paused(text: text)
        if let peripheralID {
            mainInputState = .pausedConfirmation(peripheralID: peripheralID)
        }
        statusController.showPausedFinal(text, deviceID: activeDeviceID)
        sendUIStateForActiveDevice("pending_confirmation", text: text)
        return true
    }

    /// 「待粘贴确认」态的进入时刻（防卡死保险用：超过 60s 视为陈旧残留，
    /// 新会话按键时自动提交旧文本归位，而非静默吞掉按键）。
    private var pendingPasteEnteredAt = Date.distantPast

    private func handleFrontButtonDuringPendingPaste(peripheralID: UUID) -> Bool {
        switch pendingPasteState {
        case .idle:
            return false
        case .waitingToPaste(let text):
            guard activePeripheralID == peripheralID else { return true }
            // 防卡死保险：确认态滞留 >60s（正常 0.4s 自动提交）视为状态机残留
            //（如实例重启前的会话、hide 回调丢失），自动提交旧文本归位，
            // 本次按键继续走正常新会话路径而非被吞。
            if Date().timeIntervalSince(pendingPasteEnteredAt) > 60 {
                NSLog("Stale pending confirmation (%.0fs); force committing before new session",
                      Date().timeIntervalSince(pendingPasteEnteredAt))
                pendingPasteState = .idle
                completePendingPaste(text: text, manual: false)
                return false
            }
            pendingPasteState = .paused(text: text)
            mainInputState = .pausedConfirmation(peripheralID: peripheralID)
            statusController.showPausedFinal(text, deviceID: deviceID(for: peripheralID))
            sendUIStateForActiveDevice("pending_confirmation", text: text)
            return true
        case .paused(let text):
            guard activePeripheralID == peripheralID else { return true }
            statusController.hideOverlay { [weak self] in
                self?.commitPendingPaste(text: text, manual: true)
            }
            return true
        }
    }

    private func cancelPendingPaste(peripheralID: UUID) {
        if activeSessionID != nil {
            if activePeripheralID == peripheralID {
                cancelRecognitionInProgress()
            }
            return
        }
        if isWaitingForFinalText {
            guard activePeripheralID == peripheralID else { return }
            cancelRecognitionInProgress()
            return
        }
        if pendingPasteText == nil {
            _ = restoreLastInputConfirmation(peripheralID: peripheralID)
            return
        }
        guard activePeripheralID == peripheralID else { return }
        // P3 反馈环：应用后被取消 = 未保留，清锚不增 recall。
        appliedCorrectionPair = nil
        // 负信号采集（P1-1）：待确认文本被取消 + 停留时长 + 热词负样本记分。
        if case .waitingToPaste(let text) = pendingPasteState {
            recordHotwordNegative(fromText: text)
            recordUsageEvent(
                kind: UsageEventKind.pasteCanceled, text: text,
                dwellSeconds: Date().timeIntervalSince(pendingPasteEnteredAt)
            )
        }
        pendingPasteState = .idle
        finishRecognitionCycle()
        statusController.hideOverlay()
        statusController.setStatus("Ready")
        sendUIStateForActiveDevice("ready")
        mainInputState = .ready
    }

    private func cancelRecognitionInProgress() {
        // 负信号采集（P1-1）：识别中途取消/重录（无文本）。
        recordUsageEvent(kind: UsageEventKind.recognitionCanceled, text: nil)
        cancelStreamingRefinement()
        cancelAudioEndTimeout()
        asr.cancel()
        pendingPasteState = .idle
        finishRecognitionCycle()
        statusController.hideOverlay()
        statusController.setStatus("Ready")
        sendUIStateForActiveDevice("ready")
        mainInputState = .ready
    }

    private func cancelActiveCycleIfDeviceDisconnected() {
        // 断连设备的体感态清理（对齐 Windows CancelActiveCycleIfDeviceDisconnected）。
        clearAirMouseForInactiveDevices(reason: "disconnected")
        // 断连后不会再有 gateway_key 抬起沿：清连发 hold 防僵尸连发
        //（repeater 另有 maxHoldMs 兜底，此处即时收敛）。
        gatewayRepeater.reset()
        syncGatewayRepeatTimer()
        let disconnectedSubtitleKeys = subtitleCycles.keys.filter { !ble.isConnected($0.peripheralID) }
        for key in disconnectedSubtitleKeys {
            guard let cycle = subtitleCycles[key] else { continue }
            cycle.asr.cancel()
            cycle.debugAudioRecorder.discard()
            statusController.hideOverlay(deviceID: cycle.deviceID)
            clearActiveSubtitleSession(peripheralID: key.peripheralID, sessionID: key.sessionID)
            subtitleCycles.removeValue(forKey: key)
        }
        guard let activePeripheralID, !ble.isConnected(activePeripheralID) else { return }
        if waitingForAudioEnd {
            sendFinalOggChunkIfNeeded(recordingDuration: currentRecordingDuration)
            return
        }
        asr.cancel()
        pendingPasteState = .idle
        mainInputState = .ready
        debugAudioRecorder.discard()
        rawDebugAudioRecorder.discard()
        finishRecognitionCycle()
        statusController.hideOverlay()
        subtitleController.hideAll()
    }

    private func finishRecognitionCycle() {
        cancelAudioEndTimeout()
        asrStarted = false
        sentFinalAudioChunk = false
        pastedFinalText = false
        bufferedOggChunks.removeAll(keepingCapacity: true)
    }

    private func updateDeviceFirmwareInfo(event: StateEvent, peripheralID: UUID) {
        guard let deviceID = ble.deviceID(for: peripheralID) else { return }
        var info = firmwareInfoByDeviceID[deviceID] ?? DeviceFirmwareInfo()
        if let hardware = event.hardware {
            info.hardware = hardware
        }
        if let firmwareVersion = event.firmwareVersion {
            info.currentVersion = firmwareVersion
        }
        info.errorMessage = nil
        firmwareInfoByDeviceID[deviceID] = info
        refreshFirmwareAvailability()
    }

    private func startFirmwareManifestRefreshTimer() {
        firmwareManifestRefreshTimer?.invalidate()
        firmwareManifestRefreshTimer = Timer.scheduledTimer(withTimeInterval: 60 * 60, repeats: true) { [weak self] _ in
            self?.checkFirmwareUpdatesIfNeeded(force: false, showErrors: false)
        }
    }

    private func checkFirmwareUpdatesIfNeeded(force: Bool, showErrors: Bool) {
        if firmwareManifestCheckInFlight {
            return
        }
        if !force,
           let lastFirmwareManifestCheckAt,
           Date().timeIntervalSince(lastFirmwareManifestCheckAt) < firmwareManifestCacheDuration {
            refreshFirmwareAvailability()
            return
        }

        firmwareManifestCheckInFlight = true
        setFirmwareChecking(true)
        firmwareManifestClient.fetchManifest { [weak self] result in
            DispatchQueue.main.async {
                guard let self else { return }
                self.firmwareManifestCheckInFlight = false
                self.setFirmwareChecking(false)
                switch result {
                case .success(let manifest):
                    NSLog("Firmware manifest version=\(manifest.version) hardware=\(manifest.hardware)")
                    self.lastFirmwareManifestCheckAt = Date()
                    self.latestFirmwareManifest = manifest
                    self.clearFirmwareErrors()
                    self.refreshFirmwareAvailability()
                case .failure(let error):
                    NSLog("Firmware manifest check failed: \(error.localizedDescription)")
                    if showErrors {
                        self.setFirmwareError(error.localizedDescription)
                    } else {
                        self.refreshFirmwareAvailability()
                    }
                }
            }
        }
    }

    private func refreshFirmwareAvailability() {
        for (deviceID, var info) in firmwareInfoByDeviceID {
            info.latestVersion = nil
            info.updateAvailable = false
            guard let manifest = latestFirmwareManifest else {
                firmwareInfoByDeviceID[deviceID] = info
                continue
            }
            guard let hardware = info.hardware else {
                firmwareInfoByDeviceID[deviceID] = info
                continue
            }
            guard let currentVersion = info.currentVersion else {
                firmwareInfoByDeviceID[deviceID] = info
                continue
            }
            guard hardware == manifest.hardware else {
                NSLog("Firmware availability VS-\(deviceID) hardware=\(hardware) current=\(currentVersion) latest=\(manifest.version) update=false reason=hardware_mismatch manifest_hardware=\(manifest.hardware)")
                firmwareInfoByDeviceID[deviceID] = info
                continue
            }
            info.latestVersion = manifest.version
            info.updateAvailable = FirmwareVersion.isVersion(currentVersion, olderThan: manifest.version)
            firmwareInfoByDeviceID[deviceID] = info
            NSLog("Firmware availability VS-\(deviceID) hardware=\(hardware) current=\(currentVersion) latest=\(manifest.version) update=\(info.updateAvailable)")
            maybeShowFirmwareUpdatePromptAfterPairing(deviceID: deviceID, info: info)
        }
        statusController.setFirmwareInfo(firmwareInfoByDeviceID)
    }

    private func maybeShowFirmwareUpdatePromptAfterPairing(deviceID: String, info: DeviceFirmwareInfo) {
        guard
            pendingFirmwareUpdatePromptDeviceIDs.contains(deviceID),
            let currentVersion = info.currentVersion,
            let latestVersion = info.latestVersion
        else {
            return
        }
        guard info.updateAvailable else {
            pendingFirmwareUpdatePromptDeviceIDs.remove(deviceID)
            return
        }
        pendingFirmwareUpdatePromptDeviceIDs.remove(deviceID)
        // 最低兼容版本优先用 manifest 下发的 min_version（可远端抬升门槛），
        // 缺失时回退本地常量（老 manifest/离线场景）。
        let minimumVersion = latestFirmwareManifest?.effectiveMinimumVersion(
            fallback: AppConfig.minimumCompatibleFirmwareVersion
        ) ?? AppConfig.minimumCompatibleFirmwareVersion
        let isBelowMinimum = FirmwareVersion.isVersion(
            currentVersion,
            olderThan: minimumVersion
        )
        DispatchQueue.main.async { [onFirmwareUpdatePrompt] in
            onFirmwareUpdatePrompt?(deviceID, currentVersion, latestVersion, isBelowMinimum)
        }
    }

    private func setFirmwareChecking(_ isChecking: Bool) {
        for deviceID in pairedDeviceIDs {
            var info = firmwareInfoByDeviceID[deviceID] ?? DeviceFirmwareInfo()
            info.isChecking = isChecking
            if isChecking {
                info.errorMessage = nil
            }
            firmwareInfoByDeviceID[deviceID] = info
        }
        statusController.setFirmwareInfo(firmwareInfoByDeviceID)
    }

    private func clearFirmwareErrors() {
        for (deviceID, var info) in firmwareInfoByDeviceID {
            info.errorMessage = nil
            firmwareInfoByDeviceID[deviceID] = info
        }
    }

    private func setFirmwareError(_ message: String) {
        for deviceID in pairedDeviceIDs {
            var info = firmwareInfoByDeviceID[deviceID] ?? DeviceFirmwareInfo()
            info.errorMessage = message
            firmwareInfoByDeviceID[deviceID] = info
        }
        statusController.setFirmwareInfo(firmwareInfoByDeviceID)
    }

    private var activeSessionID: UInt32? {
        mainInputState.sessionID
    }

    private var activePeripheralID: UUID? {
        mainInputState.peripheralID
    }

    private var activeSessionStartedAt: Date? {
        mainInputState.startedAt
    }

    private func sendUIStateForActiveDevice(_ state: String, text: String = "") {
        ble.sendUIState(state, text: text, to: activePeripheralID)
    }

    private var activeDeviceID: String? {
        activePeripheralID.flatMap { ble.deviceID(for: $0) }
    }

    private func outputProfile(for deviceID: String?) -> OutputProfile {
        config.outputProfile(for: deviceID)
    }

    private func shouldUseDefiniteSegments(for profile: OutputProfile) -> Bool {
        profile.target == .subtitle && config.interactionMode == .clickToTalk
    }

    private func deviceID(for peripheralID: UUID) -> String? {
        ble.deviceID(for: peripheralID)
    }

    // MARK: - 全局热键（对齐 Windows HandleGlobalHotkeyPressed/Released）

    private var hotkeyIsDown = false
    private var hotkeyActiveDeviceID: String?
    private var nextHotkeyRequestID: UInt32 = 1

    /// 热键按下：目标 = 活跃设备（已连接）否则首台已连接 StickS3；
    /// 按住说话模式记录按下态等松开，点击说话模式固件侧按 down 翻转起停。
    public func handleGlobalHotkeyPressed() {
        guard !hotkeyIsDown else { return }
        let connected = ble.connectedStickDeviceIDs()
        let target: String?
        if let active = activeDeviceID, connected.contains(active) {
            target = active
        } else {
            target = connected.first
        }
        guard let targetDevice = target else {
            statusController.setStatus(config.pairedDeviceIDs.isEmpty
                ? "Hotkey: pair a VoiceStick first"
                : "Hotkey: VoiceStick not connected; press the main button to wake it")
            return
        }
        let requestID = nextHotkeyRequestID
        nextHotkeyRequestID &+= 1
        if config.interactionMode == .holdToTalk {
            hotkeyIsDown = true
            hotkeyActiveDeviceID = targetDevice
        }
        ble.sendRemoteButton(action: "down", deviceID: targetDevice, requestID: requestID)
        statusController.setStatus("Recording (hotkey) on VS-\(targetDevice)")
    }

    /// 热键松开：仅按住说话模式补发 remote_button_up。
    public func handleGlobalHotkeyReleased() {
        guard config.interactionMode == .holdToTalk else { return }
        guard hotkeyIsDown else { return }
        let target = hotkeyActiveDeviceID
        hotkeyIsDown = false
        hotkeyActiveDeviceID = nil
        if let target, ble.isConnected(deviceID: target) {
            let requestID = nextHotkeyRequestID
            nextHotkeyRequestID &+= 1
            ble.sendRemoteButton(action: "up", deviceID: target, requestID: requestID)
        }
    }
}
