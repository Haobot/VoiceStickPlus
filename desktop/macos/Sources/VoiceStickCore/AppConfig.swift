import Foundation
import TOMLKit


/// 悬浮窗主题色（对齐 Windows OverlayThemeColor，菜单顺序：自动/白/黑/粉/绿/黄/蓝/紫）。
/// auto 为默认：Windows 按悬浮窗背景亮度采样选白/黑；macOS 无录屏权限无法采样屏幕，
/// 跟随系统深浅外观近似（浅色→黑主题、深色→白主题）。
public struct AppConfig {
    public var asrProvider: ASRProvider
    public var voiceStickAPIKey: String
    public var voiceStickCloudURL: String
    public var volcengineAPIKey: String
    /// 腾讯云实时语音识别凭据（对齐 Windows tencent_*；加载时 Trim，引擎模型默认 Hy-ASR）。
    public var tencentSecretID: String
    public var tencentSecretKey: String
    public var tencentAppid: String
    public var tencentEngineModelType: String
    public var tencentHotwordID: String
    public var llmBaseURL: String
    public var llmAPIKey: String
    public var llmModel: String
    /// ASR 文本精修开关与自定义 prompt（对齐 Windows refine_enabled/refine_prompt；
    /// 默认开（对齐 Windows 默认），prompt 留空用内置默认）。
    public var refineEnabled: Bool
    public var refinePrompt: String
    /// 向所有 LLM 请求注入 enable_thinking:false 关闭深度思考（对齐 Windows，默认开）。
    public var llmDisableThinking: Bool
    public var interactionMode: InteractionMode
    /// 界面语言（对齐 Windows ui_language，默认 system 跟随系统）。
    public var uiLanguage: UiLanguage
    public var resourceID: String
    public var asrHotwords: [String]
    /// 标点名进 ASR 热词（分层垫底，PunctuationHotwords；对齐 Windows
    /// punctuation_hotwords_enabled，默认开）：治 ASR 对低频标点名的语言模型
    /// 漂移（破折号→或者好等，2026-12-18 采样实证热词可纠正）。关闭回落旧行为。
    public var punctuationHotwordsEnabled: Bool = true
    public var pairedDeviceIDs: [String]
    public var deviceThemeColors: [String: OverlayThemeColor]
    public var deviceOverlayPositions: [String: OverlayPosition]
    public var deviceThemeSizes: [String: OverlayThemeSize]
    public var defaultOutputProfile: OutputProfile
    public var deviceOutputProfiles: [String: OutputProfile]
    public var autoEnter: Bool
    /// 句中插入去句末句号（[output].midline_strip_period，批次 1；默认 true）：
    /// 光标后同一逻辑行还有非空白字符时，去掉注入文本末尾一个句号
    ///（。／．／.（前字符非 ASCII 字母数字）；！？不去）。读不到字段不处理。
    public var midlineStripPeriod: Bool
    public var debugAudioCache: Bool
    public var debugAudioDirectory: URL
    /// ASR 前桌面端人声增强/降噪（RNNoise，对齐 Windows 侧规划中的同名能力）：
    /// 解码 Opus→RNNoise→重编码后送 ASR，默认关（PoC 阶段，config 显式开启）。
    public var audioNoiseSuppression: Bool
    /// 配对设备条目表（paired_device CSV 数组持久化），与 pairedDeviceIDs 同步维护。
    public var pairedDevices: [PairedDeviceEntry]
    /// [device.<id>.xiaomi] 按设备覆盖（键为归一化 4 位大写 hex ID）。
    public var deviceXiaomiSettings: [String: XiaomiSettings]
    /// 小米语音键按下时遥控器固件会多发一个 F5 键：是否由事件钩子吞掉（默认开）。
    public var xiaomiSuppressF5: Bool
    /// 全局热键开关与绑定（对齐 Windows global_hotkey_enabled / global_hotkey，
    /// 默认开 + "Alt+X"=Option+X；键名语法跨端兼容：Alt→⌥、Win→⌘、Ctrl→⌃、Shift→⇧）。
    public var globalHotkeyEnabled: Bool
    public var globalHotkey: String
    /// 开机自启动（对齐 Windows launch_at_login，默认开；macOS 13+ 经 SMAppService 生效）。
    public var launchAtLogin: Bool
    /// 开发者模式（对齐 Windows developer_mode，默认关）：设置窗口放出 API Key/资源 ID/
    /// LLM 凭据/输出目标/系统区/调试开关等高级行，勾选实时生效。
    public var developerMode: Bool
    /// IMU 调试显示开关（对齐 Windows show_imu_debug，默认关）：经 control_rx 下发固件，
    /// 固件在屏幕上渲染 IMU 调试信息。
    public var showIMUDebug: Bool
    /// 全局默认设备交互设置（对齐 Windows default_interaction_settings，顶层键
    /// imu_wake_sensitivity/tap_to_arrow/tap_sensitivity/air_mouse_sensitivity_x/y）。
    public var interactionSettings: InteractionSettings
    /// [device.<id>.interaction] 按设备覆盖（键为归一化 4 位大写 hex ID，加载时已用
    /// 全局默认填平）。
    public var deviceInteractionSettings: [String: InteractionSettings]
    /// 全局默认编码器设置（对齐 Windows default_encoder_settings，顶层键 encoder_*）。
    public var encoderSettings: EncoderSettings
    /// [device.<id>.encoder] 按设备覆盖（键名去 encoder_ 前缀，加载时已用全局默认填平）。
    public var deviceEncoderSettings: [String: EncoderSettings]
    /// 体感鼠标全局进阶参数（对齐 Windows 顶层键 air_mouse_*，默认值=真机标定）。
    public var airMouse: AirMouseSettings
    /// 根 [buttons] 全局键位映射表（Windows [xiaomi.keys] 的 macOS 对应物）：网关模式下
    /// 遥控器配对在 StickS3、无 RC 配对条目，协调器的 gateway_keymap 路由推导与
    /// gateway_key 消费回落于此；直连 RC 的 [device.<id>.buttons] 覆盖仍优先。
    public var globalButtonsSettings: ButtonsSettings = .default
    /// [device.<id>.buttons] 按设备覆盖（小米遥控器按键映射；键为归一化 4 位大写 hex ID）。
    public var deviceButtonsSettings: [String: ButtonsSettings]
    /// [voice_edit] 语音编辑指令配置（方案 §9.1）：默认开、单独「删除」删 1 字、
    /// verify_mode=auto（8s 不可验证窗口）；false 时完全回到现状。
    public var voiceEdit: VoiceEditSettings
    /// [local_asr] 本地离线 ASR（SenseVoice；默认关，键名与 Windows 同名）。
    public var localAsr: LocalAsrSettings
    /// 字幕字号（`subtitle_font_size`，双端同名同默认）：字幕窗口的首选字号，
    /// 超长文本自动在 [首选×44/64, 首选] 内缩小到 ≤2 行；默认 64 = 既有版式。
    public var subtitleFontSize: Int = SubtitleFontSizing.defaultSize

    public static var configDirectory: URL {
        FileManager.default
            .homeDirectoryForCurrentUser
            .appendingPathComponent("Library/Application Support/VoiceStick", isDirectory: true)
    }

    public static var configURL: URL {
        configDirectory.appendingPathComponent("config.toml")
    }

    public static var defaultDebugAudioDirectory: URL {
        configDirectory.appendingPathComponent("DebugAudio", isDirectory: true)
    }

    public static let supportedResourceIDs = [
        "volc.seedasr.sauc.duration",
        "volc.seedasr.sauc.concurrent",
        "volc.bigasr.sauc.duration",
        "volc.bigasr.sauc.concurrent"
    ]

    public static let defaultVoiceStickCloudURL = "wss://api.xiaozhi.me/voicestick/asr/"
    public static let volcengineWebSocketURL = "wss://openspeech.bytedance.com/api/v3/sauc/bigmodel_async"
    public static let websiteURL = URL(string: "https://haobot.github.io/VoiceStickPlus/")!
    public static let minimumCompatibleFirmwareVersion = "0.3.0"

    public static var configExists: Bool {
        FileManager.default.fileExists(atPath: configURL.path)
    }

    // ---- 内置凭据回退（对齐 Windows Active*()：配置值优先，空则回退编译期内置；
    // 不修改 config 字段、不落盘。内测构建经 BuiltinSecrets 预打包，公开构建全空。）----

    public var activeVolcengineAPIKey: String {
        resolveActiveString(volcengineAPIKey, builtin: BuiltInSecretSlots.volcengineAPIKey)
    }

    public var activeTencentSecretID: String {
        resolveActiveString(tencentSecretID, builtin: BuiltInSecretSlots.tencentSecretID)
    }

    public var activeTencentSecretKey: String {
        resolveActiveString(tencentSecretKey, builtin: BuiltInSecretSlots.tencentSecretKey)
    }

    public var activeTencentAppid: String {
        resolveActiveString(tencentAppid, builtin: BuiltInSecretSlots.tencentAppid)
    }

    public var activeLlmAPIKey: String {
        resolveActiveString(llmAPIKey, builtin: BuiltInSecretSlots.llmAPIKey)
    }

    public var activeLlmBaseURL: String {
        resolveActiveString(llmBaseURL, builtin: BuiltInSecretSlots.llmBaseURL)
    }

    public var activeLlmModel: String {
        resolveActiveString(llmModel, builtin: BuiltInSecretSlots.llmModel)
    }

    /// 首启引导（内测包开箱即用，对齐 Windows「内置 key 跳过 onboarding」）：
    /// config.toml 不存在且内置凭据带可用 ASR provider 时，落一份默认配置
    ///（provider 指向内置凭据方；不带任何密钥——Active 层运行时回退），
    /// 使 applicationDidFinishLaunching 走 startApp 而非 onboarding 向导。
    /// 公开构建（无内置凭据）保持原行为不变。
    public static func bootstrapBuiltinDefaultsIfNeeded() {
        guard !configExists, let provider = BuiltInSecretSlots.builtinProvider else { return }
        var defaults = AppConfig.defaults
        defaults.asrProvider = provider
        defaults.resourceID = resourceIDValue(defaults.resourceID, default: defaults.resourceID)
        try? defaults.save()
        NSLog("BuiltinSecrets: bootstrapped default config with provider \(provider.rawValue)")
    }

    public static var defaults: AppConfig {
        AppConfig(
            asrProvider: .voiceStickCloud,
            voiceStickAPIKey: "",
            voiceStickCloudURL: defaultVoiceStickCloudURL,
            volcengineAPIKey: "",
            tencentSecretID: "",
            tencentSecretKey: "",
            tencentAppid: "",
            // 默认引擎 Hy-ASR（2026-12-17 起；能力与回退见 TencentAsrEngine）。
            tencentEngineModelType: TencentAsrEngine.hy,
            tencentHotwordID: "",
            llmBaseURL: "https://api.openai.com/v1",
            llmAPIKey: "",
            llmModel: "gpt-5.5",
            refineEnabled: true,
            refinePrompt: "",
            llmDisableThinking: true,
            interactionMode: .holdToTalk,
            uiLanguage: .system,
            resourceID: supportedResourceIDs[0],
            asrHotwords: [],
            punctuationHotwordsEnabled: true,
            pairedDeviceIDs: [],
            deviceThemeColors: [:],
            deviceOverlayPositions: [:],
            deviceThemeSizes: [:],
            defaultOutputProfile: .default,
            deviceOutputProfiles: [:],
            autoEnter: true,
            midlineStripPeriod: true,
            debugAudioCache: false,
            debugAudioDirectory: defaultDebugAudioDirectory,
            audioNoiseSuppression: false,
            pairedDevices: [],
            deviceXiaomiSettings: [:],
            xiaomiSuppressF5: true,
            globalHotkeyEnabled: true,
            globalHotkey: "Alt+X",
            launchAtLogin: true,
            developerMode: false,
            showIMUDebug: false,
            interactionSettings: .default,
            deviceInteractionSettings: [:],
            encoderSettings: .default,
            deviceEncoderSettings: [:],
            airMouse: .default,
            deviceButtonsSettings: [:],
            voiceEdit: .default,
            localAsr: .default,
            subtitleFontSize: SubtitleFontSizing.defaultSize
        )
    }

    public static func load() -> AppConfig {
        let defaults = Self.defaults

        guard let text = try? String(contentsOf: configURL) else {
            return defaults
        }

        let parsed = parseWithMigration(text: text, defaults: defaults)
        // 旧配置迁移回写（仅 TOML 解析成功的文件；逐行兜底解析是有损的，不拿它回写）：
        // 把 config_version 落盘，之后用户再明确写 16k_zh 才会被当成选择保留下来，
        // 否则每次启动都又被迁回新默认值。
        if parsed.migratedDefaultEngine {
            try? parsed.config.save()
            NSLog("AppConfig: migrated legacy default Tencent engine \(TencentAsrEngine.fallback) -> \(parsed.config.tencentEngineModelType)")
        }
        return parsed.config
    }

    /// 从 TOML 文本解析配置（纯函数，不触碰磁盘；单测直接喂字符串）。
    /// TOML 解码失败回退 legacy 逐行解析（兼容古早配置），与原 load() 行为一致。
    public static func parse(text: String, defaults: AppConfig = Self.defaults) -> AppConfig {
        parseWithMigration(text: text, defaults: defaults).config
    }

    /// `parse` 的完整结果。`migratedDefaultEngine` = 本次解析把旧配置里的默认引擎
    /// `16k_zh` 换成了新默认值（见 `TencentAsrEngine.isLegacyDefault`），且文件是 TOML
    /// 解析成功的（可以安全回写）；`load()` 据此回写 `config_version`。
    public static func parseWithMigration(text: String, defaults: AppConfig = Self.defaults)
        -> (config: AppConfig, migratedDefaultEngine: Bool) {
        guard let file = try? TOMLDecoder().decode(ConfigFile.self, from: TOMLTable(string: text)) else {
            // 逐行兜底解析是有损的（device 等表读不全），迁移只在内存里生效、不回写。
            return (loadLegacy(text: text, defaults: defaults), false)
        }

        let interaction = interactionSettingsValue(file, default: defaults.interactionSettings)
        let encoder = encoderSettingsValue(file, default: defaults.encoderSettings)
        var config = AppConfig(
            asrProvider: asrProviderValue(file.asr_provider, default: defaults.asrProvider),
            voiceStickAPIKey: file.voicestick_api_key ?? defaults.voiceStickAPIKey,
            voiceStickCloudURL: file.voicestick_cloud_url ?? defaults.voiceStickCloudURL,
            volcengineAPIKey: file.volcengine_api_key ?? file.api_key ?? defaults.volcengineAPIKey,
            tencentSecretID: trimmed(file.tencent_secret_id, default: defaults.tencentSecretID),
            tencentSecretKey: trimmed(file.tencent_secret_key, default: defaults.tencentSecretKey),
            tencentAppid: trimmed(file.tencent_appid, default: defaults.tencentAppid),
            // 引擎名归一化（Hy-ASR 别名收敛）+ 旧配置迁移，见 engineModelType(_:fileConfigVersion:defaults:)。
            tencentEngineModelType: engineModelType(file.tencent_engine_model_type,
                                                     fileConfigVersion: file.config_version,
                                                     defaults: defaults),
            tencentHotwordID: trimmed(file.tencent_hotword_id, default: defaults.tencentHotwordID),
            llmBaseURL: file.llm_base_url ?? defaults.llmBaseURL,
            llmAPIKey: file.llm_api_key ?? defaults.llmAPIKey,
            llmModel: file.llm_model ?? defaults.llmModel,
            refineEnabled: file.refine_enabled ?? defaults.refineEnabled,
            refinePrompt: file.refine_prompt ?? defaults.refinePrompt,
            llmDisableThinking: file.llm_disable_thinking ?? defaults.llmDisableThinking,
            interactionMode: interactionModeValue(file.interaction_mode, default: defaults.interactionMode),
            uiLanguage: uiLanguageValue(file.ui_language, default: defaults.uiLanguage),
            resourceID: resourceIDValue(file.resource_id, default: defaults.resourceID),
            asrHotwords: hotwordList(file.asr_hotwords ?? ""),
            punctuationHotwordsEnabled: file.punctuation_hotwords_enabled
                ?? defaults.punctuationHotwordsEnabled,
            pairedDeviceIDs: deviceIDList(file.paired_device_ids ?? ""),
            deviceThemeColors: deviceThemeColorMap(file.device_theme_colors ?? ""),
            deviceOverlayPositions: deviceOverlayPositionMap(file.device_overlay_positions ?? ""),
            deviceThemeSizes: deviceThemeSizeMap(file.device_theme_sizes ?? ""),
            defaultOutputProfile: VoiceStickCore.outputProfile(
                target: file.output?.target ?? file.output_target,
                transform: file.output?.transform ?? file.text_transform,
                translationTarget: file.output?.translation_target ?? file.translation_target,
                default: defaults.defaultOutputProfile
            ),
            deviceOutputProfiles: deviceOutputProfileMap(
                file.device,
                defaultProfile: VoiceStickCore.outputProfile(
                    target: file.output?.target ?? file.output_target,
                    transform: file.output?.transform ?? file.text_transform,
                    translationTarget: file.output?.translation_target ?? file.translation_target,
                    default: defaults.defaultOutputProfile
                )
            ),
            autoEnter: file.auto_enter ?? defaults.autoEnter,
            midlineStripPeriod: file.output?.midline_strip_period ?? defaults.midlineStripPeriod,
            debugAudioCache: file.debug_audio_cache ?? defaults.debugAudioCache,
            debugAudioDirectory: directoryValue(file.debug_audio_dir, default: defaults.debugAudioDirectory),
            audioNoiseSuppression: file.audio_noise_suppression ?? defaults.audioNoiseSuppression,
            pairedDevices: pairedDeviceEntryList(file.paired_device ?? []),
            deviceXiaomiSettings: deviceXiaomiSettingsMap(file.device),
            xiaomiSuppressF5: file.xiaomi_suppress_f5 ?? defaults.xiaomiSuppressF5,
            globalHotkeyEnabled: file.global_hotkey_enabled ?? defaults.globalHotkeyEnabled,
            globalHotkey: (file.global_hotkey?.isEmpty == false) ? file.global_hotkey! : defaults.globalHotkey,
            launchAtLogin: file.launch_at_login ?? defaults.launchAtLogin,
            developerMode: file.developer_mode ?? defaults.developerMode,
            showIMUDebug: file.show_imu_debug ?? defaults.showIMUDebug,
            interactionSettings: interaction,
            deviceInteractionSettings: deviceInteractionSettingsMap(file.device, fallback: interaction),
            encoderSettings: encoder,
            deviceEncoderSettings: deviceEncoderSettingsMap(file.device, fallback: encoder),
            airMouse: airMouseSettingsValue(
                // LenientDouble 解包（整数形态宽容，见 ConfigFileModels 注释）。
                tau: file.air_mouse_tau?.value,
                invertY: file.air_mouse_invert_y,
                curveLowThresh: file.air_mouse_curve_low_thresh?.value,
                curveHighThresh: file.air_mouse_curve_high_thresh?.value,
                curveLowFactor: file.air_mouse_curve_low_factor?.value,
                curveHighFactor: file.air_mouse_curve_high_factor?.value,
                neutralDeadzone: file.air_mouse_neutral_deadzone?.value,
                controlMode: file.air_mouse_control_mode,
                rateGain: file.air_mouse_rate_gain?.value,
                rateFriction: file.air_mouse_rate_friction?.value,
                rateMaxSpeed: file.air_mouse_rate_max_speed?.value,
                default: defaults.airMouse
            ),
            deviceButtonsSettings: deviceButtonsSettingsMap(file.device),
            voiceEdit: voiceEditSettingsValue(file.voice_edit, default: defaults.voiceEdit),
            localAsr: localAsrSettingsValue(file.local_asr, default: defaults.localAsr),
            subtitleFontSize: SubtitleFontSizing.clamp(file.subtitle_font_size ?? defaults.subtitleFontSize)
        )
        // 根 [buttons] 全局键位表（网关模式）；缺段回落默认。
        config.globalButtonsSettings = file.buttons.map {
            VoiceStickCore.buttonsSettings(from: $0)
        } ?? defaults.globalButtonsSettings
        recoverTencentSecretID(&config)
        return (config, TencentAsrEngine.isLegacyDefault(file.tencent_engine_model_type ?? "",
                                                         fileConfigVersion: file.config_version))
    }

    /// 引擎键取值：归一化（Hy-ASR 别名收敛）+ 旧配置迁移——没有 `config_version` 的文件里
    /// `16k_zh` 是旧默认值被 app 原样落盘的，不是用户选择，换成当前默认值
    ///（见 `TencentAsrEngine.isLegacyDefault`）。
    private static func engineModelType(_ fileValue: String?, fileConfigVersion: Int?,
                                        defaults: AppConfig) -> String {
        let engine = TencentAsrEngine.normalize(fileValue ?? defaults.tencentEngineModelType)
        return TencentAsrEngine.isLegacyDefault(engine, fileConfigVersion: fileConfigVersion)
            ? defaults.tencentEngineModelType
            : engine
    }

    /// air_mouse_* 顶层键解析（对齐 Windows：越界/非法回落默认，见 AirMouseSettings.applyClamps）。
    private static func airMouseSettingsValue(
        tau: Double?, invertY: Bool?,
        curveLowThresh: Double?, curveHighThresh: Double?,
        curveLowFactor: Double?, curveHighFactor: Double?,
        neutralDeadzone: Double?, controlMode: String?,
        rateGain: Double?, rateFriction: Double?, rateMaxSpeed: Double?,
        default fallback: AirMouseSettings
    ) -> AirMouseSettings {
        var settings = fallback
        if let value = tau { settings.tau = AirMouseKin.tauClamp(value) }
        if let value = invertY { settings.invertY = value }
        if let value = curveLowThresh { settings.curveLowThresh = value }
        if let value = curveHighThresh { settings.curveHighThresh = value }
        if let value = curveLowFactor { settings.curveLowFactor = value }
        if let value = curveHighFactor { settings.curveHighFactor = value }
        if let value = neutralDeadzone { settings.neutralDeadzone = AirMouseKin.neutralDeadzoneClamp(value) }
        if let value = controlMode { settings.controlMode = AirMouseControlMode.fromName(value).name }
        if let value = rateGain { settings.rateGain = AirMouseKin.rateGainClamp(value) }
        if let value = rateFriction { settings.rateFriction = AirMouseKin.rateFrictionClamp(value) }
        if let value = rateMaxSpeed { settings.rateMaxSpeed = AirMouseKin.rateMaxSpeedClamp(value) }
        return settings
    }

    public func save() throws {
        try FileManager.default.createDirectory(at: Self.configDirectory, withIntermediateDirectories: true)
        try serializedText().write(to: Self.configURL, atomically: true, encoding: .utf8)
    }

    /// 序列化为 TOML 文本（纯函数，不触碰磁盘；单测与 parse(text:) 对拍 round-trip）。
    public func serializedText() -> String {
        var text = """
        config_version = \(TencentAsrEngine.configVersion)
        asr_provider = "\(asrProvider.rawValue)"
        voicestick_api_key = "\(voiceStickAPIKey.tomlEscaped)"
        voicestick_cloud_url = "\(voiceStickCloudURL.tomlEscaped)"
        volcengine_api_key = "\(volcengineAPIKey.tomlEscaped)"
        tencent_secret_id = "\(tencentSecretID.tomlEscaped)"
        tencent_secret_key = "\(tencentSecretKey.tomlEscaped)"
        tencent_appid = "\(tencentAppid.tomlEscaped)"
        tencent_engine_model_type = "\(tencentEngineModelType.tomlEscaped)"
        tencent_hotword_id = "\(tencentHotwordID.tomlEscaped)"
        llm_base_url = "\(llmBaseURL.tomlEscaped)"
        llm_api_key = "\(llmAPIKey.tomlEscaped)"
        llm_model = "\(llmModel.tomlEscaped)"
        refine_enabled = \(refineEnabled.tomlValue)
        refine_prompt = "\(refinePrompt.tomlEscaped)"
        llm_disable_thinking = \(llmDisableThinking.tomlValue)
        interaction_mode = "\(interactionMode.rawValue)"
        ui_language = "\(uiLanguage.rawValue)"
        resource_id = "\(resourceID.tomlEscaped)"
        asr_hotwords = "\(asrHotwords.joined(separator: ",").tomlEscaped)"
        punctuation_hotwords_enabled = \(punctuationHotwordsEnabled.tomlValue)
        paired_device_ids = "\(pairedDeviceIDs.joined(separator: ",").tomlEscaped)"
        device_theme_colors = "\(deviceThemeColorText.tomlEscaped)"
        device_overlay_positions = "\(deviceOverlayPositionText.tomlEscaped)"
        device_theme_sizes = "\(deviceThemeSizeText.tomlEscaped)"
        auto_enter = \(autoEnter.tomlValue)
        xiaomi_suppress_f5 = \(xiaomiSuppressF5.tomlValue)
        global_hotkey_enabled = \(globalHotkeyEnabled.tomlValue)
        global_hotkey = "\(globalHotkey.tomlEscaped)"
        launch_at_login = \(launchAtLogin.tomlValue)
        developer_mode = \(developerMode.tomlValue)
        show_imu_debug = \(showIMUDebug.tomlValue)
        subtitle_font_size = \(subtitleFontSize)
        imu_wake_sensitivity = "\(interactionSettings.imuWakeSensitivity.rawValue)"
        tap_to_arrow = \(interactionSettings.tapToArrow.tomlValue)
        tap_sensitivity = \(interactionSettings.tapSensitivity)
        air_mouse_sensitivity_x = \(interactionSettings.airMouseSensitivityX)
        air_mouse_sensitivity_y = \(interactionSettings.airMouseSensitivityY)
        air_mouse_tau = \(airMouse.tomlNumber(airMouse.tau))
        air_mouse_invert_y = \(airMouse.invertY.tomlValue)
        air_mouse_curve_low_thresh = \(airMouse.tomlNumber(airMouse.curveLowThresh))
        air_mouse_curve_high_thresh = \(airMouse.tomlNumber(airMouse.curveHighThresh))
        air_mouse_curve_low_factor = \(airMouse.tomlNumber(airMouse.curveLowFactor))
        air_mouse_curve_high_factor = \(airMouse.tomlNumber(airMouse.curveHighFactor))
        air_mouse_neutral_deadzone = \(airMouse.tomlNumber(airMouse.neutralDeadzone))
        air_mouse_control_mode = "\(airMouse.controlMode.tomlEscaped)"
        air_mouse_rate_gain = \(airMouse.tomlNumber(airMouse.rateGain))
        air_mouse_rate_friction = \(airMouse.tomlNumber(airMouse.rateFriction))
        air_mouse_rate_max_speed = \(airMouse.tomlNumber(airMouse.rateMaxSpeed))
        encoder_to_arrow = \(encoderSettings.toArrow.tomlValue)
        encoder_rotation_invert = \(encoderSettings.rotationInvert.tomlValue)
        encoder_rotate_cw_key = "\(encoderSettings.rotateCwKey.tomlEscaped)"
        encoder_rotate_ccw_key = "\(encoderSettings.rotateCcwKey.tomlEscaped)"
        encoder_rotate_fast_threshold = \(encoderSettings.rotateFastThreshold)
        encoder_rotate_cw_fast_key = "\(encoderSettings.rotateCwFastKey.tomlEscaped)"
        encoder_rotate_ccw_fast_key = "\(encoderSettings.rotateCcwFastKey.tomlEscaped)"
        encoder_rotate_decide_window_ms = \(encoderSettings.rotateDecideWindowMs)
        encoder_led_color = "\(encoderSettings.ledColor.rawValue)"
        encoder_press_action = "\(encoderSettings.pressAction.rawValue)"
        encoder_press_key = "\(encoderSettings.pressKey.tomlEscaped)"
        encoder_double_click_action = "\(encoderSettings.doubleClickAction.rawValue)"
        encoder_double_click_key = "\(encoderSettings.doubleClickKey.tomlEscaped)"
        debug_audio_cache = \(debugAudioCache.tomlValue)
        debug_audio_dir = "\(debugAudioDirectory.path.tomlEscaped)"
        audio_noise_suppression = \(audioNoiseSuppression.tomlValue)
        """
        text += pairedDevicesText
        text += """

        [output]
        target = "\(defaultOutputProfile.target.rawValue)"
        transform = "\(defaultOutputProfile.transform.rawValue)"
        translation_target = "\(defaultOutputProfile.translationTarget.tomlEscaped)"
        midline_strip_period = \(midlineStripPeriod.tomlValue)
        """
        return text + voiceEditText + localAsrText + globalButtonsText
            + deviceOutputProfileText + deviceXiaomiSettingsText
            + deviceInteractionSettingsText + deviceEncoderSettingsText
            + deviceButtonsSettingsText
    }

    private static func loadLegacy(text: String, defaults: AppConfig) -> AppConfig {
        var values: [String: String] = [:]
        var pairedDeviceLines: [String] = []
        var inPairedDeviceArray = false
        for rawLine in text.split(separator: "\n") {
            let line = rawLine.trimmingCharacters(in: .whitespaces)
            guard !line.isEmpty, !line.hasPrefix("#") else { continue }
            // paired_device 数组块（现行序列化格式 paired_device = [ ... ]）：逐行收
            // CSV 元素（对齐 Windows legacy 保留 paired_device 的语义），"]" 行收尾。
            if inPairedDeviceArray {
                if line.hasPrefix("]") {
                    inPairedDeviceArray = false
                    continue
                }
                var element = line
                if element.hasSuffix(",") { element.removeLast() }
                element = element.trimmingCharacters(in: CharacterSet(charactersIn: "\""))
                if !element.isEmpty { pairedDeviceLines.append(element) }
                continue
            }
            let parts = line.split(separator: "=", maxSplits: 1).map(String.init)
            guard parts.count == 2 else { continue }
            let key = parts[0].trimmingCharacters(in: .whitespaces)
            let value = parts[1].trimmingCharacters(in: .whitespaces).trimmingCharacters(in: CharacterSet(charactersIn: "\""))
            // 单行 `paired_device = "csv"`（Windows legacy 行式）也收。
            if key == "paired_device" {
                if value == "[" {
                    inPairedDeviceArray = true
                } else if !value.isEmpty {
                    pairedDeviceLines.append(value)
                }
                continue
            }
            values[key] = value
        }

        let interaction = interactionSettingsValue(values, default: defaults.interactionSettings)
        let encoder = encoderSettingsValue(values, default: defaults.encoderSettings)
        var config = AppConfig(
            asrProvider: asrProviderValue(values["asr_provider"], default: defaults.asrProvider),
            voiceStickAPIKey: values["voicestick_api_key"] ?? defaults.voiceStickAPIKey,
            voiceStickCloudURL: values["voicestick_cloud_url"] ?? defaults.voiceStickCloudURL,
            volcengineAPIKey: values["volcengine_api_key"] ?? values["api_key"] ?? defaults.volcengineAPIKey,
            tencentSecretID: trimmed(values["tencent_secret_id"], default: defaults.tencentSecretID),
            tencentSecretKey: trimmed(values["tencent_secret_key"], default: defaults.tencentSecretKey),
            tencentAppid: trimmed(values["tencent_appid"], default: defaults.tencentAppid),
            tencentEngineModelType: engineModelType(values["tencent_engine_model_type"],
                                                     fileConfigVersion: values["config_version"].flatMap(Int.init),
                                                     defaults: defaults),
            tencentHotwordID: trimmed(values["tencent_hotword_id"], default: defaults.tencentHotwordID),
            llmBaseURL: values["llm_base_url"] ?? defaults.llmBaseURL,
            llmAPIKey: values["llm_api_key"] ?? defaults.llmAPIKey,
            llmModel: values["llm_model"] ?? defaults.llmModel,
            refineEnabled: boolValue(values["refine_enabled"], default: defaults.refineEnabled),
            refinePrompt: values["refine_prompt"] ?? defaults.refinePrompt,
            llmDisableThinking: boolValue(values["llm_disable_thinking"], default: defaults.llmDisableThinking),
            interactionMode: interactionModeValue(values["interaction_mode"], default: defaults.interactionMode),
            uiLanguage: uiLanguageValue(values["ui_language"], default: defaults.uiLanguage),
            resourceID: resourceIDValue(values["resource_id"], default: defaults.resourceID),
            asrHotwords: hotwordList(values["asr_hotwords"] ?? ""),
            punctuationHotwordsEnabled: boolValue(values["punctuation_hotwords_enabled"],
                                                  default: defaults.punctuationHotwordsEnabled),
            pairedDeviceIDs: deviceIDList(values["paired_device_ids"] ?? ""),
            deviceThemeColors: deviceThemeColorMap(values["device_theme_colors"] ?? ""),
            deviceOverlayPositions: deviceOverlayPositionMap(values["device_overlay_positions"] ?? ""),
            deviceThemeSizes: deviceThemeSizeMap(values["device_theme_sizes"] ?? ""),
            defaultOutputProfile: VoiceStickCore.outputProfile(
                target: values["output_target"],
                transform: values["text_transform"],
                translationTarget: values["translation_target"],
                default: defaults.defaultOutputProfile
            ),
            deviceOutputProfiles: [:],
            autoEnter: boolValue(values["auto_enter"], default: defaults.autoEnter),
            // legacy 逐行解析不跟踪表头：[output] 段裸键与顶层键同桶（既有行为）。
            midlineStripPeriod: boolValue(values["midline_strip_period"], default: defaults.midlineStripPeriod),
            debugAudioCache: boolValue(values["debug_audio_cache"], default: defaults.debugAudioCache),
            debugAudioDirectory: directoryValue(values["debug_audio_dir"], default: defaults.debugAudioDirectory),
            audioNoiseSuppression: boolValue(values["audio_noise_suppression"], default: defaults.audioNoiseSuppression),
            pairedDevices: pairedDeviceEntryList(pairedDeviceLines),
            // [device.<id>.xiaomi] 表放弃解析（表结构超出逐行解析能力；
            // Windows legacy 同样不解析 device 表）。
            deviceXiaomiSettings: [:],
            xiaomiSuppressF5: boolValue(values["xiaomi_suppress_f5"], default: defaults.xiaomiSuppressF5),
            globalHotkeyEnabled: boolValue(values["global_hotkey_enabled"], default: defaults.globalHotkeyEnabled),
            globalHotkey: values["global_hotkey"].flatMap { $0.isEmpty ? nil : $0 } ?? defaults.globalHotkey,
            launchAtLogin: boolValue(values["launch_at_login"], default: defaults.launchAtLogin),
            developerMode: boolValue(values["developer_mode"], default: defaults.developerMode),
            showIMUDebug: boolValue(values["show_imu_debug"], default: defaults.showIMUDebug),
            interactionSettings: interaction,
            // [device.<id>.interaction]/[device.<id>.encoder] 表放弃解析（表结构超出
            // 逐行解析能力；Windows legacy 同样不解析 device 表）。
            deviceInteractionSettings: [:],
            encoderSettings: encoder,
            deviceEncoderSettings: [:],
            airMouse: airMouseSettingsValue(
                tau: values["air_mouse_tau"].flatMap(Double.init),
                invertY: values["air_mouse_invert_y"].map { boolValue($0, default: defaults.airMouse.invertY) },
                curveLowThresh: values["air_mouse_curve_low_thresh"].flatMap(Double.init),
                curveHighThresh: values["air_mouse_curve_high_thresh"].flatMap(Double.init),
                curveLowFactor: values["air_mouse_curve_low_factor"].flatMap(Double.init),
                curveHighFactor: values["air_mouse_curve_high_factor"].flatMap(Double.init),
                neutralDeadzone: values["air_mouse_neutral_deadzone"].flatMap(Double.init),
                controlMode: values["air_mouse_control_mode"],
                rateGain: values["air_mouse_rate_gain"].flatMap(Double.init),
                rateFriction: values["air_mouse_rate_friction"].flatMap(Double.init),
                rateMaxSpeed: values["air_mouse_rate_max_speed"].flatMap(Double.init),
                default: defaults.airMouse
            ),
            deviceButtonsSettings: [:],
            voiceEdit: voiceEditSettingsValue(values, default: defaults.voiceEdit),
            localAsr: localAsrSettingsValue(AppConfig.localAsrValues(values), default: defaults.localAsr),
            subtitleFontSize: SubtitleFontSizing.clamp(
                Int(values["subtitle_font_size"] ?? "") ?? defaults.subtitleFontSize)
        )
        recoverTencentSecretID(&config)
        return config
    }


    private static func trimmed(_ text: String?, default defaultValue: String) -> String {
        guard let text else { return defaultValue }
        return text.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// 对齐 Windows MaybeRecoverTencentSecretId：修复早期对话框把 Tencent SecretId
    /// 误写进 volcengine_api_key 的字段映射 bug（provider=tencent 且 volcengine key
    /// 形如 AKID… 且 tencent_secret_id 无效时回迁）。Windows 触发后立即重存盘；
    /// macOS parse 是纯函数，只在内存回迁，持久化留给下一次 save()。
    private static func recoverTencentSecretID(_ config: inout AppConfig) {
        guard config.asrProvider == .tencent,
              config.volcengineAPIKey.hasPrefix("AKID"),
              !config.tencentSecretID.hasPrefix("AKID") else { return }
        config.tencentSecretID = config.volcengineAPIKey
        config.volcengineAPIKey = ""
    }

    private static func directoryValue(_ text: String?, default defaultValue: URL) -> URL {
        guard let text, !text.isEmpty else { return defaultValue }
        let expanded = (text as NSString).expandingTildeInPath
        return URL(fileURLWithPath: expanded, isDirectory: true)
    }

    private static func asrProviderValue(_ text: String?, default defaultValue: ASRProvider) -> ASRProvider {
        guard let text, let provider = ASRProvider(rawValue: text) else { return defaultValue }
        return provider
    }

    private static func interactionModeValue(_ text: String?, default defaultValue: InteractionMode) -> InteractionMode {
        guard let text, let mode = InteractionMode(rawValue: text) else { return defaultValue }
        return mode
    }

    /// 对齐 Windows UiLanguageFromName：zh_CN/zh-CN/zh 兼容，非法值回 system。
    private static func uiLanguageValue(_ text: String?, default defaultValue: UiLanguage) -> UiLanguage {
        guard let text else { return defaultValue }
        return UiLanguage(configValue: text)
    }




    private static func resourceIDValue(_ text: String?, default defaultValue: String) -> String {
        guard let text, supportedResourceIDs.contains(text) else { return defaultValue }
        return text
    }

    /// N1：实现已下沉 VoiceStickCore（ConfigParsing.swift）；保留静态门面，
    /// 全仓 AppConfig.normalizedDeviceID / Self.normalizedDeviceID 调用点零改动。
    public static func normalizedDeviceID(_ text: String) -> String {
        VoiceStickCore.normalizedDeviceID(text)
    }

    public static func hotwordList(_ text: String) -> [String] {
        text.split { character in
            character == "," || character == "\n" || character == "\r"
        }
            .map { String($0).trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .reduce(into: []) { hotwords, hotword in
                if !hotwords.contains(hotword) {
                    hotwords.append(hotword)
                }
            }
    }

    public static func deviceThemeColorMap(_ text: String) -> [String: OverlayThemeColor] {
        text.split(separator: ",").reduce(into: [:]) { colorsByDeviceID, rawPair in
            let parts = rawPair.split(separator: ":", maxSplits: 1).map(String.init)
            guard parts.count == 2 else { return }
            let deviceID = normalizedDeviceID(parts[0])
            let colorName = parts[1].trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
            guard deviceID.count == 4,
                  deviceID.allSatisfy({ $0.isASCII && $0.isHexDigit }),
                  let color = OverlayThemeColor(rawValue: colorName) else { return }
            colorsByDeviceID[deviceID] = color
        }
    }

    public func themeColor(for deviceID: String?) -> OverlayThemeColor {
        guard let deviceID else { return .auto }
        return deviceThemeColors[Self.normalizedDeviceID(deviceID)] ?? .auto
    }

    public static func deviceOverlayPositionMap(_ text: String) -> [String: OverlayPosition] {
        text.split(separator: ",").reduce(into: [:]) { positionsByDeviceID, rawPair in
            let parts = rawPair.split(separator: ":", maxSplits: 1).map(String.init)
            guard parts.count == 2 else { return }
            let deviceID = normalizedDeviceID(parts[0])
            let positionName = parts[1].trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
            guard deviceID.count == 4,
                  deviceID.allSatisfy({ $0.isASCII && $0.isHexDigit }),
                  let position = OverlayPosition(rawValue: positionName) else { return }
            positionsByDeviceID[deviceID] = position
        }
    }

    public func overlayPosition(for deviceID: String?) -> OverlayPosition {
        guard let deviceID else { return .bottomCenter }
        return deviceOverlayPositions[Self.normalizedDeviceID(deviceID)] ?? .bottomCenter
    }

    public static func deviceThemeSizeMap(_ text: String) -> [String: OverlayThemeSize] {
        text.split(separator: ",").reduce(into: [:]) { sizesByDeviceID, rawPair in
            let parts = rawPair.split(separator: ":", maxSplits: 1).map(String.init)
            guard parts.count == 2 else { return }
            let deviceID = normalizedDeviceID(parts[0])
            let sizeName = parts[1].trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
            guard deviceID.count == 4,
                  deviceID.allSatisfy({ $0.isASCII && $0.isHexDigit }),
                  let size = OverlayThemeSize(rawValue: sizeName) else { return }
            sizesByDeviceID[deviceID] = size
        }
    }

    public func themeSize(for deviceID: String?) -> OverlayThemeSize {
        guard let deviceID else { return .big }
        return deviceThemeSizes[Self.normalizedDeviceID(deviceID)] ?? .big
    }

    public func outputProfile(for deviceID: String?) -> OutputProfile {
        guard let deviceID, let deviceProfile = deviceOutputProfiles[Self.normalizedDeviceID(deviceID)] else {
            return defaultOutputProfile
        }
        return OutputProfile(
            target: defaultOutputProfile.target,
            transform: deviceProfile.transform,
            translationTarget: deviceProfile.translationTarget
        )
    }

    // ---- 配对设备条目（paired_device CSV，对齐 Windows Parse/FormatPairedDeviceEntry）----

    /// 解析一行 CSV：`id,addr,address_kind,name[,hardware,firmware_version]`。
    /// 与 Windows next_field 语义一致：只取前 6 段，缺省段补空字符串，多余段丢弃。
    // N1：parsePairedDeviceEntry / formatPairedDeviceEntry / pairedDeviceEntryList
    // 已下沉 VoiceStickCore（ConfigParsing.swift），非限定调用经 import 解析。

    public func pairedDeviceEntry(forID deviceID: String) -> PairedDeviceEntry? {
        let normalized = Self.normalizedDeviceID(deviceID)
        return pairedDevices.first { $0.deviceID == normalized }
    }

    /// 按 CoreBluetooth 外设 UUID 查找（addr 段存大写 uuidString，大小写不敏感比较）。
    public func pairedDeviceEntry(forPeripheralUUID uuidString: String) -> PairedDeviceEntry? {
        let target = uuidString.uppercased()
        return pairedDevices.first { $0.address.uppercased() == target }
    }

    /// 设备 hardware 标识（如 "stick_s3"/"xiaomi_remote_2_pro"）；未配对返回 nil。
    public func hardware(forID deviceID: String) -> String? {
        pairedDeviceEntry(forID: deviceID)?.hardware
    }

    /// 更新或追加配对设备条目并触发存盘（对齐 Windows SavePairedDevice：整条目替换，
    /// 同时保证 id 进入 pairedDeviceIDs）。id 归一化、addr 大写化。
    /// 返回存盘是否成功；id 归一化为空（非法）时拒绝落库并返回 false。
    public mutating func savePairedDevice(id: String, addr: String, kind: String, name: String,
                                   hardware: String, firmwareVersion: String) -> Bool {
        let deviceID = Self.normalizedDeviceID(id)
        guard !deviceID.isEmpty else { return false }
        upsertPairedDevice(PairedDeviceEntry(
            deviceID: deviceID,
            address: addr.uppercased(),
            addressKind: kind,
            name: name,
            hardware: hardware,
            firmwareVersion: firmwareVersion
        ))
        do {
            try save()
            return true
        } catch {
            return false
        }
    }

    /// 纯内存 upsert（不存盘），savePairedDevice 与单测共用。
    public mutating func upsertPairedDevice(_ entry: PairedDeviceEntry) {
        guard !entry.deviceID.isEmpty else { return }
        if let index = pairedDevices.firstIndex(where: { $0.deviceID == entry.deviceID }) {
            pairedDevices[index] = entry
        } else {
            pairedDevices.append(entry)
        }
        if !pairedDeviceIDs.contains(entry.deviceID) {
            pairedDeviceIDs.append(entry.deviceID)
        }
    }

    /// 移除配对设备：连带清 paired_devices 条目与全部按设备覆盖并触发存盘
    ///（对齐 Windows RemovePairedDevice）。
    public mutating func removePairedDevice(id: String) {
        let deviceID = Self.normalizedDeviceID(id)
        pairedDevices.removeAll { $0.deviceID == deviceID }
        pairedDeviceIDs.removeAll { $0 == deviceID }
        deviceThemeColors.removeValue(forKey: deviceID)
        deviceOverlayPositions.removeValue(forKey: deviceID)
        deviceThemeSizes.removeValue(forKey: deviceID)
        deviceOutputProfiles.removeValue(forKey: deviceID)
        deviceXiaomiSettings.removeValue(forKey: deviceID)
        deviceInteractionSettings.removeValue(forKey: deviceID)
        deviceEncoderSettings.removeValue(forKey: deviceID)
        deviceButtonsSettings.removeValue(forKey: deviceID)
        try? save()
    }

    // ---- 小米遥控器 [device.<id>.xiaomi] 覆盖（对齐 Windows XiaomiSettingsForDevice）----

    /// 返回设备有效小米设置：有覆盖返回覆盖（加载时已用默认填平），否则全局默认。
    public func xiaomiSettings(for deviceID: String?) -> (gainDb: Double, doubleClickMs: Int,
                                                          hpf: Bool, agc: Bool) {
        guard let deviceID,
              let settings = deviceXiaomiSettings[Self.normalizedDeviceID(deviceID)] else {
            return (XiaomiSettings.default.gainDb, XiaomiSettings.default.doubleClickMs,
                    XiaomiSettings.default.hpf, XiaomiSettings.default.agc)
        }
        return (settings.gainDb, settings.doubleClickMs, settings.hpf, settings.agc)
    }

    /// 解析 [device.<id>.xiaomi] 表：以默认填平；double_click_ms <= 0 保留默认
    ///（对齐 Windows ParseXiaomiSettings）。gain_db 的 ±24 限幅在消费侧（后处理）完成。
    // ---- 小米遥控器 [device.<id>.buttons] 覆盖（按键映射）----

    public func interactionSettings(for deviceID: String?) -> InteractionSettings {
        guard let deviceID,
              let settings = deviceInteractionSettings[Self.normalizedDeviceID(deviceID)] else {
            return interactionSettings
        }
        return settings
    }

    /// 返回设备有效编码器设置：有覆盖返回覆盖（加载时已用全局默认填平），否则全局默认。
    public func encoderSettings(for deviceID: String?) -> EncoderSettings {
        guard let deviceID,
              let settings = deviceEncoderSettings[Self.normalizedDeviceID(deviceID)] else {
            return encoderSettings
        }
        return settings
    }

    // ---- 小米遥控器按键映射（根 [buttons] 全局表 + [device.<id>.buttons] 覆盖）----

    /// 全局有效键位映射（根 [buttons]，语义对齐 Windows [xiaomi.keys]）：默认拦截关闭、
    /// 全部原生；网关模式无配对 RC 条目时即以此推导 gateway_keymap 路由与 gateway_key
    /// 消费。设备覆盖见 buttonsSettings(for:)。
    public var buttonsSettings: ButtonsSettings { globalButtonsSettings }

    /// 返回设备有效按键映射：有覆盖返回覆盖（加载时已校验回填），否则全局默认。
    public func buttonsSettings(for deviceID: String?) -> ButtonsSettings {
        guard let deviceID,
              let settings = deviceButtonsSettings[Self.normalizedDeviceID(deviceID)] else {
            return buttonsSettings
        }
        return settings
    }

    /// 按前台应用合并 app 级覆盖（三期）。v1 无 app 级覆盖存储，等价设备有效值；
    /// AppDelegate 每次前台切换经此 resolve，将来加 app 覆盖表只改这里。
    public func effectiveButtonsSettings(for deviceID: String?, activeApp: String) -> ButtonsSettings {
        buttonsSettings(for: deviceID)
    }

    /// 对齐 Windows：按键字段仅当 ParseKeySpec 成功才覆盖 fallback；press_key 唯一允许空。

    private var deviceThemeColorText: String {
        deviceThemeColors
            .filter { pairedDeviceIDs.contains($0.key) && $0.value != .auto }
            .sorted { $0.key < $1.key }
            .map { "\($0.key):\($0.value.rawValue)" }
            .joined(separator: ",")
    }

    private var deviceOverlayPositionText: String {
        deviceOverlayPositions
            .filter { pairedDeviceIDs.contains($0.key) && $0.value != .bottomCenter }
            .sorted { $0.key < $1.key }
            .map { "\($0.key):\($0.value.rawValue)" }
            .joined(separator: ",")
    }

    private var deviceThemeSizeText: String {
        deviceThemeSizes
            .filter { pairedDeviceIDs.contains($0.key) && $0.value != .big }
            .sorted { $0.key < $1.key }
            .map { "\($0.key):\($0.value.rawValue)" }
            .joined(separator: ",")
    }

    /// paired_device 数组段（对齐 Windows Save：为空不写出）。
    private var pairedDevicesText: String {
        guard !pairedDevices.isEmpty else { return "" }
        let lines = pairedDevices
            .map { "  \"\(formatPairedDeviceEntry($0).tomlEscaped)\"," }
            .joined(separator: "\n")
        return "\npaired_device = [\n\(lines)\n]\n"
    }

    private var deviceOutputProfileText: String {
        deviceOutputProfiles
            .filter { pairedDeviceIDs.contains($0.key) && $0.value != defaultOutputProfile }
            .sorted { $0.key < $1.key }
            .map { deviceID, profile in
                """

                [device.\(deviceID).output]
                transform = "\(profile.transform.rawValue)"
                translation_target = "\(profile.translationTarget.tomlEscaped)"
                """
            }
            .joined(separator: "\n")
    }

    /// [device.<id>.xiaomi] 覆盖段（对齐 Windows Save：未配对或与默认一致不写出；
    /// 写出的表全量含 4 个字段，保证自含、加载顺序无关）。
    private var deviceXiaomiSettingsText: String {
        deviceXiaomiSettings
            .filter { pairedDeviceIDs.contains($0.key) && $0.value != .default }
            .sorted { $0.key < $1.key }
            .map { deviceID, settings in
                """

                [device.\(deviceID).xiaomi]
                gain_db = \(settings.gainDb)
                double_click_ms = \(settings.doubleClickMs)
                hpf = \(settings.hpf.tomlValue)
                agc = \(settings.agc.tomlValue)
                """
            }
            .joined(separator: "\n")
    }

    /// keys 子表键值行（native 不落盘、disabled 用 none 哨兵、key 走 TOML 转义；
    /// 根 [buttons] 与 [device.<id>.buttons] 两段共用，保证两端 round-trip 同形）。
    private func buttonsKeyLines(_ settings: ButtonsSettings) -> [String] {
        settings.mappings
            .sorted { $0.key < $1.key }
            .compactMap { key, mapping -> String? in
                switch mapping.action {
                case .native:
                    return nil
                case .disabled:
                    return "\(key) = \"\(buttonsDisabledSentinel)\""
                case .key:
                    return "\(key) = \"\(mapping.key.tomlEscaped)\""
                }
            }
    }

    /// 长按连发节拍行（与默认一致不落盘，同「不落盘默认」语义）。
    private func buttonsRepeatLines(_ settings: ButtonsSettings) -> [String] {
        var lines: [String] = []
        if settings.repeatDelayMs != ButtonsSettings.defaultRepeatDelayMs {
            lines.append("repeat_delay_ms = \(settings.repeatDelayMs)")
        }
        if settings.repeatIntervalMs != ButtonsSettings.defaultRepeatIntervalMs {
            lines.append("repeat_interval_ms = \(settings.repeatIntervalMs)")
        }
        return lines
    }

    /// [local_asr] 表：恒写出（含默认值，models_dir 空即默认路径）。
    private var localAsrText: String {
        """

        [local_asr]
        enabled = \(localAsr.enabled.tomlValue)
        model = "\(localAsr.model.rawValue)"
        models_dir = "\(localAsr.modelsDir.tomlEscaped)"
        refine_model = "\(localAsr.refineModel.tomlEscaped)"
        refine_num_threads = \(localAsr.refineNumThreads)
        partial_interval_ms = \(localAsr.partialIntervalMs)
        """
    }

    /// legacy 逐行解析的 [local_asr] 键提取：表头被丢弃后键以裸名出现，但顶层
    /// 键解析器只收集首表——[local_asr] 非首表时拿不到。与 [voice_edit] 同约束
    ///（见 voiceEditSettingsValue legacy 版注释），按现有 legacy 能力尽力而为。
    private static func localAsrValues(_ values: [String: String]) -> LocalAsrConfigFile? {
        var file = LocalAsrConfigFile()
        file.enabled = values["enabled"].map { boolValue($0, default: false) }
        file.model = values["model"]
        file.models_dir = values["models_dir"]
        file.refine_model = values["refine_model"]
        file.refine_num_threads = values["refine_num_threads"].flatMap { Int($0) }
        file.partial_interval_ms = values["partial_interval_ms"].flatMap { Int($0) }
        return file
    }

    /// [voice_edit] 表（方案 §9.1）：恒写出（含默认值），便于用户发现/手改配置；
    /// 表结构自含、加载顺序无关。
    private var voiceEditText: String {
        """

        [voice_edit]
        enabled = \(voiceEdit.enabled.tomlValue)
        default_chars = \(voiceEdit.defaultChars)
        max_chars = \(voiceEdit.maxChars)
        scope_seconds = \(voiceEdit.scopeSeconds)
        verify_mode = "\(voiceEdit.verifyMode.rawValue)"
        unverified_seconds = \(voiceEdit.unverifiedSeconds)
        field_scope = \(voiceEdit.fieldScope.tomlValue)
        local_align_enabled = \(voiceEdit.localAlignEnabled.tomlValue)
        local_align_model = "\(voiceEdit.localAlignModel.tomlEscaped)"
        local_align_timeout_ms = \(voiceEdit.localAlignTimeoutMS)
        """
    }

    /// 根 [buttons] 全局段（网关模式键位映射；与默认一致不写出 = Windows
    /// [xiaomi.keys] 同款「不落盘默认」语义；写出的表自含、加载顺序无关）。
    private var globalButtonsText: String {
        guard globalButtonsSettings != .default else { return "" }
        var text = "\n\n[buttons]"
        if globalButtonsSettings.intercept {
            text += "\nintercept = true"
        }
        for line in buttonsRepeatLines(globalButtonsSettings) {
            text += "\n\(line)"
        }
        let keys = buttonsKeyLines(globalButtonsSettings)
        if !keys.isEmpty {
            text += "\n\n[buttons.keys]\n"
            text += keys.joined(separator: "\n")
        }
        return text
    }

    /// [device.<id>.buttons] 覆盖段（未配对或与默认一致不写出；只写出非原生条目，
    /// 自含、加载顺序无关）。
    private var deviceButtonsSettingsText: String {
        deviceButtonsSettings
            .filter { pairedDeviceIDs.contains($0.key) && $0.value != .default }
            .sorted { $0.key < $1.key }
            .map { deviceID, settings -> String in
                var text = "\n\n[device.\(deviceID).buttons]"
                if settings.intercept {
                    text += "\nintercept = true"
                }
                for line in buttonsRepeatLines(settings) {
                    text += "\n\(line)"
                }
                let keys = buttonsKeyLines(settings)
                if !keys.isEmpty {
                    text += "\n\n[device.\(deviceID).buttons.keys]\n"
                    text += keys.joined(separator: "\n")
                }
                return text
            }
            .joined()
    }

    /// [device.<id>.interaction] 覆盖段（对齐 Windows Save：未配对或与全局默认一致
    /// 不写出；写出的表全量含 5 个字段，保证自含、加载顺序无关）。
    private var deviceInteractionSettingsText: String {
        deviceInteractionSettings
            .filter { pairedDeviceIDs.contains($0.key) && $0.value != interactionSettings }
            .sorted { $0.key < $1.key }
            .map { deviceID, settings in
                """

                [device.\(deviceID).interaction]
                imu_wake_sensitivity = "\(settings.imuWakeSensitivity.rawValue)"
                tap_to_arrow = \(settings.tapToArrow.tomlValue)
                tap_sensitivity = \(settings.tapSensitivity)
                air_mouse_sensitivity_x = \(settings.airMouseSensitivityX)
                air_mouse_sensitivity_y = \(settings.airMouseSensitivityY)
                """
            }
            .joined(separator: "\n")
    }

    /// [device.<id>.encoder] 覆盖段（对齐 Windows Save：未配对或与全局默认一致
    /// 不写出；写出的表全量含 13 个字段（键名去 encoder_ 前缀），保证自含、加载顺序无关）。
    private var deviceEncoderSettingsText: String {
        deviceEncoderSettings
            .filter { pairedDeviceIDs.contains($0.key) && $0.value != encoderSettings }
            .sorted { $0.key < $1.key }
            .map { deviceID, settings in
                """

                [device.\(deviceID).encoder]
                to_arrow = \(settings.toArrow.tomlValue)
                rotation_invert = \(settings.rotationInvert.tomlValue)
                rotate_cw_key = "\(settings.rotateCwKey.tomlEscaped)"
                rotate_ccw_key = "\(settings.rotateCcwKey.tomlEscaped)"
                rotate_fast_threshold = \(settings.rotateFastThreshold)
                rotate_cw_fast_key = "\(settings.rotateCwFastKey.tomlEscaped)"
                rotate_ccw_fast_key = "\(settings.rotateCcwFastKey.tomlEscaped)"
                rotate_decide_window_ms = \(settings.rotateDecideWindowMs)
                led_color = "\(settings.ledColor.rawValue)"
                press_action = "\(settings.pressAction.rawValue)"
                press_key = "\(settings.pressKey.tomlEscaped)"
                double_click_action = "\(settings.doubleClickAction.rawValue)"
                double_click_key = "\(settings.doubleClickKey.tomlEscaped)"
                """
            }
            .joined(separator: "\n")
    }
}
