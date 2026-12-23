import AppKit
import VoiceStickCore  // N1: XiaomiSettings 下沉 Core 后需显式导入

/// 设置窗口（布局与显隐规则对齐 Windows SettingsDialog）：
/// - 通用：界面语言下拉（System/English/简体中文）+ 开发者模式勾选（始终可见，实时重排）。
/// - 语音识别：Provider（VoiceStick Cloud 仅老配置仍为其时插入，对齐 Windows 下拉下线策略；
///   末位「本地语音识别（离线）」虚项——选中=local_asr.enabled 且 asrProvider 保留云端值，
///   选中才显示模型目录/状态/下载按钮）、API Key/资源 ID（开发者模式可见；资源 ID 仅
///   Volcengine；本地选中时一并隐藏）、热词。
///   腾讯云的 API Key 框即 SecretId（对齐 Windows，SecretKey/AppId 只走 config.toml 手编），
///   引擎模型下拉对所有用户可见（默认 Hy-ASR，可改回 16k_zh / 16k_zh_en；Windows 侧引擎只走 config.toml）。
/// - 文本精修：LLM Base URL/API Key/Model（开发者模式），精修勾选与提示词（勾选可见）。
/// - 输出：输出目标（开发者模式；macOS 无微信输入法项）。
/// - 语音编辑：语音编辑指令开关 + 单独「删除」默认字数 + 边界说明（始终可见）。
/// - 系统（开发者模式）：开机自启（macOS 13+）、IMU 调试。
/// - 音频文件（开发者模式）：调试音频开关与目录。
/// 语言保存在 AppDelegate onConfigChanged 生效（重建托盘菜单）；本窗口自身靠
/// 关闭后重开重建文案（AppDelegate 保存后丢弃缓存的本控制器）。
/// 整块内容装在滚动视图里：开发者模式全展开行数可能超过屏幕，窗口高度由
/// resizeWindowToFit 封顶为屏幕可用高度，超出部分纵向滚动查看。
final class SettingsWindowController: NSWindowController {
    private let languagePopup = NSPopUpButton()
    private let developerModeButton = NSButton(checkboxWithTitle: "", target: nil, action: nil)
    private let providerPopup = NSPopUpButton()
    private let apiKeyField = NSSecureTextField()
    private let applyTrialAPIKeyButton = NSButton(title: "", target: nil, action: nil)
    private let resourcePopup = NSPopUpButton()
    // 腾讯引擎模型（provider=腾讯云 且开发者模式时可见；macOS 独有，Windows 暂只走 config.toml）。
    private let tencentEnginePopup = NSPopUpButton()
    /// 下拉各项对应的引擎 ID（可选引擎 + 配置了列表外引擎时追加的原值）。
    private var tencentEngineIDs: [String] = []
    private let hotwordsTextView = NSTextView()
    private let hotwordsScrollView = NSScrollView()
    // 热词候选（用户数据飞轮 P0-2，对齐 Windows SettingsDialog 候选块：列表 + 加入/忽略；
    // macOS 用下拉替代列表框，无候选时整块隐藏）。
    private let candidatePopup = NSPopUpButton()
    private let candidateAddButton = NSButton(title: "", target: nil, action: nil)
    private let candidateDismissButton = NSButton(title: "", target: nil, action: nil)
    private let llmBaseURLField = NSTextField()
    private let llmAPIKeyField = NSSecureTextField()
    private let llmModelField = NSTextField()
    private let refineButton = NSButton(checkboxWithTitle: "", target: nil, action: nil)
    private let refinePromptTextView = NSTextView()
    private let refinePromptScrollView = NSScrollView()
    private let outputTargetPopup = NSPopUpButton()
    // 字幕字号（subtitle_font_size；开发者模式输出区，输出目标为字幕时显示）。
    private let subtitleFontSizeStepper = NSStepper()
    private let subtitleFontSizeValueLabel = NSTextField(labelWithString: "64")
    private var subtitleFontSizeRow: NSStackView?
    // 语音编辑区块（方案 §9.2：开关 + 默认删除字数 + 边界说明）。
    private let voiceEditButton = NSButton(checkboxWithTitle: "", target: nil, action: nil)
    private let voiceEditDefaultCharsStepper = NSStepper()
    private let voiceEditDefaultCharsValueLabel = NSTextField(labelWithString: "1")
    private var voiceEditDefaultCharsRow: NSStackView?
    private let launchAtLoginButton = NSButton(checkboxWithTitle: "", target: nil, action: nil)
    private let imuDebugButton = NSButton(checkboxWithTitle: "", target: nil, action: nil)
    private let debugAudioButton = NSButton(checkboxWithTitle: "", target: nil, action: nil)
    private let debugAudioDirectoryField = NSTextField()
    // 本地语音识别（离线）条件行（对齐 Windows D1/D2：provider 下拉本地虚项
    // 选中才显示模型选择/目录/状态/下载按钮；切换回去无缝恢复云端配置）。
    private let localModelPopup = NSPopUpButton()
    private let localModelsDirField = NSTextField()
    private let localStatusField = NSTextField(labelWithString: "")
    private let downloadModelsButton = NSButton(title: "", target: nil, action: nil)
    private var localModelRow: NSStackView?
    private var localModelsDirRow: NSStackView?
    private var localStatusRow: NSStackView?
    // 本地文本精修（provider=local 时的条件区块；checkbox 与「文本精修」区块的
    // refineButton 同步——两者绑同一顶层 refine_enabled）。
    private let localRefineButton = NSButton(checkboxWithTitle: "", target: nil, action: nil)
    private let localRefineStatusField = NSTextField(labelWithString: "")
    private var localRefineRow: NSStackView?
    // 语音编辑区块的目标词对齐行（voiceEdit 开关条件区）。
    private let voiceEditAlignButton = NSButton(checkboxWithTitle: "", target: nil, action: nil)
    private let voiceEditAlignStatusField = NSTextField(labelWithString: "")
    private var voiceEditAlignRow: NSStackView?
    private var modelDownloadWindow: ModelDownloadWindowController?
    private let statusLabel = NSTextField(labelWithString: "")

    private let stack = NSStackView()
    private var apiKeyRow: NSStackView?
    private var resourceRow: NSStackView?
    private var tencentEngineRow: NSStackView?
    private var refinePromptRow: NSStackView?
    private var llmBaseURLRow: NSStackView?
    private var llmAPIKeyRow: NSStackView?
    private var llmModelRow: NSStackView?
    private var outputSectionTitle: NSView?
    private var outputRow: NSStackView?
    private var systemSectionTitle: NSView?
    private var launchAtLoginRow: NSStackView?
    private var imuDebugRow: NSStackView?
    private var hotwordCandidateSectionTitle: NSView?
    private var hotwordCandidateRow: NSStackView?
    private var audioSectionTitle: NSView?
    private var debugAudioRow: NSStackView?
    private var debugDirRow: NSStackView?

    private var currentDisplayedProvider: ASRProvider = .volcengine
    /// 开发者模式勾选状态（实时重排用，Save 时落盘）。
    private var developerMode = false
    var onConfigChanged: ((AppConfig) -> Void)?

    private var config: AppConfig

    init(config: AppConfig = AppConfig.load()) {
        self.config = config
        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 560, height: 560),
            styleMask: [.titled, .closable, .miniaturizable],
            backing: .buffered,
            defer: false
        )
        window.title = tr(.settingsTitle)
        window.isReleasedWhenClosed = false
        super.init(window: window)
        buildContent()
        loadConfigIntoFields()
        resizeWindowToFit(animated: false)
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(apiKeyFieldDidChange),
            name: NSControl.textDidChangeNotification,
            object: apiKeyField
        )
        NotificationCenter.default.addObserver(
            self,
            selector: #selector(localModelsDirDidChange),
            name: NSControl.textDidChangeNotification,
            object: localModelsDirField
        )
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    deinit {
        NotificationCenter.default.removeObserver(self)
    }

    func show() {
        config = AppConfig.load()
        loadConfigIntoFields()
        resizeWindowToFit(animated: false)
        showWindow(nil)
        window?.makeFirstResponder(providerPopup)
        window?.center()
        NSApp.activate(ignoringOtherApps: true)
    }

    private func buildContent() {
        guard let contentView = window?.contentView else { return }

        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 16
        // 24 内边距放进 edgeInsets（随内容滚动，滚动范围天然正确），不写进
        // 文档视图对 clip view 的约束——那会被 AppKit 并入滚动定位导致贴边/范围错。
        stack.edgeInsets = NSEdgeInsets(top: 24, left: 24, bottom: 24, right: 24)
        stack.translatesAutoresizingMaskIntoConstraints = false

        // 内容装进滚动视图（开发者模式行数多，窗口封顶后靠滚动查看，见 resizeWindowToFit）。
        // 文档视图必须是翻转容器：非翻转文档在内容增高时 AppKit 锚定左下角，
        // 打开窗口会停内容底部；翻转后锚定左上角，打开即在顶部。
        let documentView = FlippedDocumentView()
        documentView.translatesAutoresizingMaskIntoConstraints = false
        documentView.addSubview(stack)
        NSLayoutConstraint.activate([
            stack.topAnchor.constraint(equalTo: documentView.topAnchor),
            stack.leadingAnchor.constraint(equalTo: documentView.leadingAnchor),
            stack.trailingAnchor.constraint(equalTo: documentView.trailingAnchor),
            stack.bottomAnchor.constraint(equalTo: documentView.bottomAnchor)
        ])
        let contentScrollView = NSScrollView()
        contentScrollView.hasVerticalScroller = true
        contentScrollView.autohidesScrollers = true
        contentScrollView.drawsBackground = false
        contentScrollView.automaticallyAdjustsContentInsets = false
        contentScrollView.translatesAutoresizingMaskIntoConstraints = false
        contentScrollView.documentView = documentView
        contentView.addSubview(contentScrollView)

        // ===== 通用 =====
        stack.addArrangedSubview(sectionTitle(tr(.settingsSectionGeneral)))
        languagePopup.addItems(withTitles: UiLanguage.allCases.map { $0.displayName })
        stack.addArrangedSubview(row(label: tr(.settingsLanguage), control: languagePopup))
        developerModeButton.title = tr(.settingsDeveloperMode)
        developerModeButton.target = self
        developerModeButton.action = #selector(developerModeToggled)
        stack.addArrangedSubview(row(label: "", control: developerModeButton))

        // ===== 语音识别 =====
        stack.addArrangedSubview(sectionTitle(tr(.settingsSectionAsr)))
        configureProviderPopup()
        stack.addArrangedSubview(row(label: tr(.settingsProvider), control: providerPopup))
        configureApplyTrialAPIKeyButton()
        let apiKeyRow = row(label: tr(.settingsApiKey), control: apiKeyControl())
        self.apiKeyRow = apiKeyRow
        stack.addArrangedSubview(apiKeyRow)
        configureResourcePopup()
        let resourceRow = row(label: tr(.settingsResourceId), control: resourcePopup)
        self.resourceRow = resourceRow
        stack.addArrangedSubview(resourceRow)
        // 腾讯引擎模型行（引擎说明挂在标签旁 ⓘ 的悬停 toolTip）。引擎名较长，
        // 限制下拉宽度防止带 ⓘ 后整行超出可用宽度（截断由下拉框自行省略）。
        tencentEnginePopup.widthAnchor.constraint(lessThanOrEqualToConstant: 350).isActive = true
        tencentEnginePopup.cell?.lineBreakMode = .byTruncatingTail
        let tencentEngineRow = row(
            label: tr(.settingsTencentEngine), control: tencentEnginePopup,
            infoTip: tr(.settingsTencentEngineHint)
        )
        self.tencentEngineRow = tencentEngineRow
        stack.addArrangedSubview(tencentEngineRow)
        // 本地语音识别（离线）条件行（显隐见 updateVisibility；顺序对齐 Windows：
        // provider → 密钥/资源 → 模型 → 模型目录 → 状态+下载 → 热词）。
        localModelPopup.removeAllItems()
        localModelPopup.addItems(withTitles: LocalAsrModel.availableCases.map {
            Self.localModelDisplayName($0)
        })
        localModelPopup.target = self
        localModelPopup.action = #selector(localModelChanged)
        let localModelRow = row(label: tr(.settingsLocalModel), control: localModelPopup)
        self.localModelRow = localModelRow
        stack.addArrangedSubview(localModelRow)
        let localBrowseButton = NSButton(
            title: tr(.settingsChooseDir), target: self, action: #selector(chooseLocalModelsDir))
        let localDirControl = NSStackView()
        localDirControl.orientation = .horizontal
        localDirControl.alignment = .centerY
        localDirControl.spacing = 8
        localModelsDirField.widthAnchor.constraint(equalToConstant: 240).isActive = true
        localDirControl.addArrangedSubview(localModelsDirField)
        localDirControl.addArrangedSubview(localBrowseButton)
        let localModelsDirRow = row(
            label: tr(.settingsLocalModelsDir), control: localDirControl,
            infoTip: tr(.settingsLocalModelsDirHint)
        )
        self.localModelsDirRow = localModelsDirRow
        stack.addArrangedSubview(localModelsDirRow)
        downloadModelsButton.title = tr(.settingsDownloadModels)
        downloadModelsButton.target = self
        downloadModelsButton.action = #selector(downloadModels)
        let localStatusControl = NSStackView()
        localStatusControl.orientation = .horizontal
        localStatusControl.alignment = .centerY
        localStatusControl.spacing = 8
        localStatusField.lineBreakMode = .byTruncatingMiddle
        let statusSpacer = NSView()
        statusSpacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        localStatusControl.addArrangedSubview(localStatusField)
        localStatusControl.addArrangedSubview(statusSpacer)
        localStatusControl.addArrangedSubview(downloadModelsButton)
        let localStatusRow = row(label: "", control: localStatusControl)
        self.localStatusRow = localStatusRow
        stack.addArrangedSubview(localStatusRow)
        // 本地文本精修（对齐 Windows 本地区块：复选框 + 模型状态）。
        localRefineButton.title = tr(.settingsLocalRefine)
        localRefineButton.target = self
        localRefineButton.action = #selector(localRefineToggled)
        let refineControl = NSStackView()
        refineControl.orientation = .vertical
        refineControl.alignment = .leading
        refineControl.spacing = 4
        refineControl.addArrangedSubview(localRefineButton)
        localRefineStatusField.textColor = .secondaryLabelColor
        refineControl.addArrangedSubview(localRefineStatusField)
        let localRefineRow = row(label: "", control: refineControl)
        self.localRefineRow = localRefineRow
        stack.addArrangedSubview(localRefineRow)
        configureMultiline(textView: hotwordsTextView, scrollView: hotwordsScrollView, height: 78)
        stack.addArrangedSubview(row(
            label: tr(.settingsHotwords), control: hotwordsScrollView,
            infoTip: tr(.settingsHotwordsHint)
        ))

        // ===== 热词候选（有候选才显示，对齐 Windows 布局 lambda 判定）=====
        let candidateTitle = sectionTitle(
            tr(.settingsSectionHotwordCandidates), infoTip: tr(.settingsHotwordCandidatesHint)
        )
        hotwordCandidateSectionTitle = candidateTitle
        stack.addArrangedSubview(candidateTitle)
        candidatePopup.target = self
        candidatePopup.action = #selector(candidateSelectionChanged)
        candidateAddButton.title = tr(.settingsHotwordCandidateAdd)
        candidateAddButton.target = self
        candidateAddButton.action = #selector(addHotwordCandidate)
        candidateDismissButton.title = tr(.settingsHotwordCandidateDismiss)
        candidateDismissButton.target = self
        candidateDismissButton.action = #selector(dismissHotwordCandidate)
        let candidateControl = NSStackView()
        candidateControl.orientation = .horizontal
        candidateControl.alignment = .centerY
        candidateControl.spacing = 8
        candidateControl.addArrangedSubview(candidatePopup)
        candidateControl.addArrangedSubview(candidateAddButton)
        candidateControl.addArrangedSubview(candidateDismissButton)
        candidatePopup.widthAnchor.constraint(greaterThanOrEqualToConstant: 190).isActive = true
        let candidateRow = row(label: "", control: candidateControl)
        hotwordCandidateRow = candidateRow
        stack.addArrangedSubview(candidateRow)

        // ===== 文本精修 =====
        stack.addArrangedSubview(sectionTitle(tr(.settingsSectionRefine)))
        let llmBaseURLRow = row(label: tr(.settingsLlmBaseUrl), control: llmBaseURLField)
        let llmAPIKeyRow = row(label: tr(.settingsApiKey), control: llmAPIKeyField)
        let llmModelRow = row(label: tr(.settingsLlmModel), control: llmModelField)
        self.llmBaseURLRow = llmBaseURLRow
        self.llmAPIKeyRow = llmAPIKeyRow
        self.llmModelRow = llmModelRow
        stack.addArrangedSubview(llmBaseURLRow)
        stack.addArrangedSubview(llmAPIKeyRow)
        stack.addArrangedSubview(llmModelRow)
        refineButton.title = tr(.settingsRefineText)
        refineButton.target = self
        refineButton.action = #selector(refineToggled)
        stack.addArrangedSubview(row(label: "", control: refineButton))
        configureMultiline(textView: refinePromptTextView, scrollView: refinePromptScrollView, height: 72)
        let refinePromptRow = row(label: tr(.settingsRefinePrompt), control: refinePromptScrollView)
        self.refinePromptRow = refinePromptRow
        stack.addArrangedSubview(refinePromptRow)

        // ===== 输出 =====
        let outputTitle = sectionTitle(tr(.settingsSectionOutput))
        outputSectionTitle = outputTitle
        stack.addArrangedSubview(outputTitle)
        outputTargetPopup.addItems(withTitles: [
            OutputTarget.focusedApp.displayName,
            OutputTarget.subtitle.displayName
        ])
        outputTargetPopup.target = self
        outputTargetPopup.action = #selector(outputTargetChanged)
        let outputRow = row(label: tr(.settingsOutputTarget), control: outputTargetPopup)
        self.outputRow = outputRow
        stack.addArrangedSubview(outputRow)
        // 字幕字号：输出目标=字幕时显示；步进器调节 subtitle_font_size，缺省 64（原版式）。
        subtitleFontSizeStepper.minValue = Double(SubtitleFontSizing.range.lowerBound)
        subtitleFontSizeStepper.maxValue = Double(SubtitleFontSizing.range.upperBound)
        subtitleFontSizeStepper.increment = 2
        subtitleFontSizeStepper.valueWraps = false
        subtitleFontSizeStepper.target = self
        subtitleFontSizeStepper.action = #selector(subtitleFontSizeChanged)
        subtitleFontSizeValueLabel.alignment = .center
        subtitleFontSizeValueLabel.widthAnchor.constraint(equalToConstant: 32).isActive = true
        let subtitleFontSizeControl = NSStackView()
        subtitleFontSizeControl.orientation = .horizontal
        subtitleFontSizeControl.alignment = .centerY
        subtitleFontSizeControl.spacing = 8
        subtitleFontSizeControl.addArrangedSubview(subtitleFontSizeValueLabel)
        subtitleFontSizeControl.addArrangedSubview(subtitleFontSizeStepper)
        let subtitleFontSizeRow = row(
            label: tr(.settingsSubtitleFontSize), control: subtitleFontSizeControl,
            infoTip: tr(.settingsSubtitleFontSizeHint))
        self.subtitleFontSizeRow = subtitleFontSizeRow
        stack.addArrangedSubview(subtitleFontSizeRow)

        // ===== 语音编辑（Doc/Plan/voice-edit-commands.md §9.2；默认开，非开发者模式也可见）=====
        stack.addArrangedSubview(sectionTitle(
            tr(.settingsSectionVoiceEdit), infoTip: tr(.settingsVoiceEditHint)
        ))
        voiceEditButton.title = tr(.settingsVoiceEditEnabled)
        voiceEditButton.target = self
        voiceEditButton.action = #selector(voiceEditToggled)
        stack.addArrangedSubview(row(label: "", control: voiceEditButton))
        voiceEditDefaultCharsStepper.minValue = Double(VoiceEditSettings.defaultCharsRange.lowerBound)
        voiceEditDefaultCharsStepper.maxValue = Double(VoiceEditSettings.defaultCharsRange.upperBound)
        voiceEditDefaultCharsStepper.increment = 1
        voiceEditDefaultCharsStepper.valueWraps = false
        voiceEditDefaultCharsStepper.target = self
        voiceEditDefaultCharsStepper.action = #selector(voiceEditDefaultCharsChanged)
        voiceEditDefaultCharsValueLabel.alignment = .center
        voiceEditDefaultCharsValueLabel.widthAnchor.constraint(equalToConstant: 24).isActive = true
        let voiceEditCharsControl = NSStackView()
        voiceEditCharsControl.orientation = .horizontal
        voiceEditCharsControl.alignment = .centerY
        voiceEditCharsControl.spacing = 8
        voiceEditCharsControl.addArrangedSubview(voiceEditDefaultCharsValueLabel)
        voiceEditCharsControl.addArrangedSubview(voiceEditDefaultCharsStepper)
        let voiceEditCharsRow = row(
            label: tr(.settingsVoiceEditDefaultChars), control: voiceEditCharsControl
        )
        voiceEditDefaultCharsRow = voiceEditCharsRow
        stack.addArrangedSubview(voiceEditCharsRow)
        // 目标词本地对齐（voiceEdit 开关条件区；它服务于云端+本地两种 ASR）。
        voiceEditAlignButton.title = tr(.settingsVoiceEditAlign)
        voiceEditAlignButton.target = self
        voiceEditAlignButton.action = #selector(voiceEditAlignToggled)
        let alignControl = NSStackView()
        alignControl.orientation = .vertical
        alignControl.alignment = .leading
        alignControl.spacing = 4
        alignControl.addArrangedSubview(voiceEditAlignButton)
        voiceEditAlignStatusField.textColor = .secondaryLabelColor
        alignControl.addArrangedSubview(voiceEditAlignStatusField)
        let alignRow = row(label: "", control: alignControl)
        voiceEditAlignRow = alignRow
        stack.addArrangedSubview(alignRow)

        // ===== 系统 =====
        let systemTitle = sectionTitle(tr(.settingsSectionSystem))
        systemSectionTitle = systemTitle
        stack.addArrangedSubview(systemTitle)
        launchAtLoginButton.title = tr(.settingsLaunchAtLogin)
        let launchAtLoginRow = row(label: "", control: launchAtLoginButton)
        self.launchAtLoginRow = launchAtLoginRow
        stack.addArrangedSubview(launchAtLoginRow)
        imuDebugButton.title = tr(.settingsShowImuDebug)
        let imuDebugRow = row(label: "", control: imuDebugButton)
        self.imuDebugRow = imuDebugRow
        stack.addArrangedSubview(imuDebugRow)

        // ===== 音频文件 =====
        let audioTitle = sectionTitle(tr(.settingsSectionAudioFiles))
        audioSectionTitle = audioTitle
        stack.addArrangedSubview(audioTitle)
        debugAudioButton.title = tr(.settingsDebugAudio)
        let debugAudioRow = row(label: "", control: debugAudioButton)
        self.debugAudioRow = debugAudioRow
        stack.addArrangedSubview(debugAudioRow)
        let debugDirControl = NSStackView()
        debugDirControl.orientation = .horizontal
        debugDirControl.alignment = .centerY
        debugDirControl.spacing = 8
        debugAudioDirectoryField.isEditable = false
        debugAudioDirectoryField.lineBreakMode = .byTruncatingMiddle
        let chooseButton = NSButton(title: tr(.settingsChooseDir), target: self, action: #selector(chooseDebugDirectory))
        debugDirControl.addArrangedSubview(debugAudioDirectoryField)
        debugDirControl.addArrangedSubview(chooseButton)
        debugAudioDirectoryField.widthAnchor.constraint(equalToConstant: 260).isActive = true
        let debugDirRow = row(label: tr(.settingsDebugDir), control: debugDirControl)
        self.debugDirRow = debugDirRow
        stack.addArrangedSubview(debugDirRow)

        // ===== 底部按钮行 =====
        let buttonRow = NSStackView()
        buttonRow.orientation = .horizontal
        buttonRow.alignment = .centerY
        buttonRow.spacing = 10
        let openFolderButton = NSButton(title: tr(.settingsOpenConfigFolder), target: self, action: #selector(openConfigFolder))
        let audioDebugButton = NSButton(title: tr(.settingsAudioDebug), target: self, action: #selector(launchAudioDebug))
        let spacer = NSView()
        spacer.setContentHuggingPriority(.defaultLow, for: .horizontal)
        let saveButton = NSButton(title: tr(.save), target: self, action: #selector(saveSettings))
        saveButton.keyEquivalent = "\r"
        buttonRow.addArrangedSubview(openFolderButton)
        buttonRow.addArrangedSubview(audioDebugButton)
        buttonRow.addArrangedSubview(statusLabel)
        buttonRow.addArrangedSubview(spacer)
        buttonRow.addArrangedSubview(saveButton)
        stack.addArrangedSubview(buttonRow)
        buttonRow.widthAnchor.constraint(equalTo: stack.widthAnchor).isActive = true

        statusLabel.textColor = .secondaryLabelColor
        // 底部行较宽：状态文案最长（试用流程）时先截断自身，不挤压两侧按钮。
        statusLabel.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)

        NSLayoutConstraint.activate([
            contentScrollView.leadingAnchor.constraint(equalTo: contentView.leadingAnchor),
            contentScrollView.trailingAnchor.constraint(equalTo: contentView.trailingAnchor),
            contentScrollView.topAnchor.constraint(equalTo: contentView.topAnchor),
            contentScrollView.bottomAnchor.constraint(equalTo: contentView.bottomAnchor),
            // 文档视图（翻转容器）只钉上/左/右，高度随 stack intrinsic，才能纵向滚动。
            documentView.topAnchor.constraint(equalTo: contentScrollView.contentView.topAnchor),
            documentView.leadingAnchor.constraint(equalTo: contentScrollView.contentView.leadingAnchor),
            documentView.trailingAnchor.constraint(equalTo: contentScrollView.contentView.trailingAnchor)
        ])
    }

    /// 重建腾讯引擎下拉项：可选引擎；配置了列表外的引擎名时原样保留为一项，
    /// 保存时不被悄悄改写成别的引擎。
    private func rebuildTencentEnginePopupItems() {
        tencentEngineIDs = TencentAsrEngine.selectable.map(\.id)
        var titles = TencentAsrEngine.selectable.map(\.label)
        let engine = config.tencentEngineModelType
        if !tencentEngineIDs.contains(engine) {
            tencentEngineIDs.append(engine)
            titles.append(engine.isEmpty ? tr(.settingsTencentEngineUnset) : engine)
        }
        tencentEnginePopup.removeAllItems()
        tencentEnginePopup.addItems(withTitles: titles)
    }

    /// 下拉当前选中的引擎 ID（显示名随界面语言变，按索引映射而不是比对标题）。
    private func selectedTencentEngineID() -> String {
        let index = tencentEnginePopup.indexOfSelectedItem
        return tencentEngineIDs.indices.contains(index)
            ? tencentEngineIDs[index]
            : config.tencentEngineModelType
    }

    private func configureResourcePopup() {
        resourcePopup.addItems(withTitles: AppConfig.supportedResourceIDs)
    }

    private func configureProviderPopup() {
        providerPopup.target = self
        providerPopup.action = #selector(providerSelectionChanged)
    }

    /// 重建 Provider 下拉项（对齐 Windows：VoiceStick Cloud 已下线，仅老配置仍为其
    /// 时插入；**本地虚项恒为末位**——索引语义见 ProviderPopupMapping）。
    private func rebuildProviderPopupItems() {
        providerPopup.removeAllItems()
        if config.asrProvider == .voiceStickCloud {
            providerPopup.addItem(withTitle: ASRProvider.voiceStickCloud.displayName)
        }
        providerPopup.addItems(withTitles: [
            ASRProvider.volcengine.displayName,
            ASRProvider.tencent.displayName
        ])
        providerPopup.addItem(withTitle: tr(.settingsProviderLocal))
    }

    private func configureApplyTrialAPIKeyButton() {
        applyTrialAPIKeyButton.title = tr(.settingsApplyTrial)
        applyTrialAPIKeyButton.target = self
        applyTrialAPIKeyButton.action = #selector(applyTrialAPIKey)
    }

    private func apiKeyControl() -> NSStackView {
        let stack = NSStackView()
        stack.orientation = .horizontal
        stack.alignment = .centerY
        stack.spacing = 8
        apiKeyField.widthAnchor.constraint(greaterThanOrEqualToConstant: 190).isActive = true
        applyTrialAPIKeyButton.widthAnchor.constraint(equalToConstant: 102).isActive = true
        stack.addArrangedSubview(apiKeyField)
        stack.addArrangedSubview(applyTrialAPIKeyButton)
        return stack
    }

    private func configureMultiline(textView: NSTextView, scrollView: NSScrollView, height: CGFloat) {
        scrollView.hasVerticalScroller = true
        scrollView.borderType = .bezelBorder
        scrollView.heightAnchor.constraint(equalToConstant: height).isActive = true
        scrollView.translatesAutoresizingMaskIntoConstraints = false

        textView.isRichText = false
        textView.isEditable = true
        textView.isSelectable = true
        textView.font = .systemFont(ofSize: 13)
        textView.textColor = .textColor
        textView.backgroundColor = .textBackgroundColor
        textView.drawsBackground = true
        textView.textContainerInset = NSSize(width: 4, height: 4)
        textView.minSize = NSSize(width: 0, height: scrollView.contentSize.height)
        textView.maxSize = NSSize(width: CGFloat.greatestFiniteMagnitude, height: CGFloat.greatestFiniteMagnitude)
        textView.isVerticallyResizable = true
        textView.isHorizontallyResizable = false
        textView.autoresizingMask = [.width]
        textView.frame = NSRect(origin: .zero, size: NSSize(width: 300, height: height))
        textView.textContainer?.containerSize = NSSize(
            width: textView.frame.width,
            height: CGFloat.greatestFiniteMagnitude
        )
        textView.textContainer?.widthTracksTextView = true
        scrollView.documentView = textView
    }

    private func loadConfigIntoFields() {
        if let languageIndex = UiLanguage.allCases.firstIndex(of: config.uiLanguage) {
            languagePopup.selectItem(at: languageIndex)
        }
        developerMode = config.developerMode
        developerModeButton.state = developerMode ? .on : .off

        currentDisplayedProvider = config.asrProvider
        rebuildProviderPopupItems()
        providerPopup.selectItem(withTitle: config.asrProvider.displayName)
        // 本地识别开启（虚项选中 = local_asr.enabled；asrProvider 保留云端值）。
        if config.localAsr.enabled {
            providerPopup.selectItem(at: providerPopup.numberOfItems - 1)
        }
        apiKeyField.stringValue = apiKey(for: config.asrProvider)
        rebuildTencentEnginePopupItems()
        tencentEnginePopup.selectItem(
            at: tencentEngineIDs.firstIndex(of: config.tencentEngineModelType) ?? 0)
        if let modelIndex = LocalAsrModel.availableCases.firstIndex(of: config.localAsr.model) {
            localModelPopup.selectItem(at: modelIndex)
        }
        localModelsDirField.stringValue = config.localAsr.modelsDir
        hotwordsTextView.string = config.asrHotwords.joined(separator: ",")

        llmBaseURLField.stringValue = config.llmBaseURL
        llmAPIKeyField.stringValue = config.llmAPIKey
        llmModelField.stringValue = config.llmModel
        refineButton.state = config.refineEnabled ? .on : .off
        // 提示词留空表示用内置默认：编辑框显示默认全文，保存时与默认一致则回写空串
        //（对齐 Windows LoadConfigIntoControls/SaveSettings 的往返语义）。
        refinePromptTextView.string = config.refinePrompt.isEmpty
            ? LLMRefinementClient.buildPrompt(override: "", hotwords: [])
            : config.refinePrompt

        outputTargetPopup.selectItem(withTitle: config.defaultOutputProfile.target.displayName)
        subtitleFontSizeValueLabel.stringValue = "\(SubtitleFontSizing.clamp(config.subtitleFontSize))"
        subtitleFontSizeStepper.intValue = Int32(SubtitleFontSizing.clamp(config.subtitleFontSize))
        voiceEditButton.state = config.voiceEdit.enabled ? .on : .off
        voiceEditDefaultCharsValueLabel.stringValue = "\(config.voiceEdit.defaultChars)"
        voiceEditDefaultCharsStepper.intValue = Int32(config.voiceEdit.defaultChars)
        localRefineButton.state = config.refineEnabled ? .on : .off
        voiceEditAlignButton.state = config.voiceEdit.localAlignEnabled ? .on : .off
        launchAtLoginButton.state = config.launchAtLogin ? .on : .off
        imuDebugButton.state = config.showIMUDebug ? .on : .off
        debugAudioButton.state = config.debugAudioCache ? .on : .off
        debugAudioDirectoryField.stringValue = config.debugAudioDirectory.path

        if resourcePopup.itemTitles.contains(config.resourceID) {
            resourcePopup.selectItem(withTitle: config.resourceID)
        }
        refreshHotwordCandidates()
        updateVisibility()
        updateLocalAsrStatus()
        updateLocalLlmStatus()
        statusLabel.stringValue = ""
    }

    /// 行显隐（对齐 Windows Relayout 的 vis 谓词）：隐藏行在 NSStackView 中不占位。
    /// 候选下拉重填（对齐 Windows RefreshHotwordCandidates）：重填后无选中，
    /// 加入/忽略按钮禁用；整块显隐由 updateVisibility 按候选数判定。
    private func refreshHotwordCandidates() {
        let store = HotwordCandidateMiner.load(url: hotwordCandidatesURL)
        let words = HotwordCandidateMiner.pendingSuggestions(store)
        candidatePopup.removeAllItems()
        candidatePopup.addItems(withTitles: words)
        candidateAddButton.isEnabled = !words.isEmpty
        candidateDismissButton.isEnabled = !words.isEmpty
    }

    /// 选中候选词（无选中禁用按钮，对齐 Windows 列表选中语义）。
    @objc private func candidateSelectionChanged() {
        let hasSelection = candidatePopup.indexOfSelectedItem >= 0
            && candidatePopup.numberOfItems > 0
        candidateAddButton.isEnabled = hasSelection
        candidateDismissButton.isEnabled = hasSelection
    }

    /// 「加入热词」：追加到热词编辑框（保存时随热词表持久化，此处不改 config，
    /// 对齐 Windows OnHotwordCandidateAdd），并从候选存储移除。
    @objc private func addHotwordCandidate() {
        let index = candidatePopup.indexOfSelectedItem
        guard index >= 0, index < candidatePopup.numberOfItems else { return }
        let word = candidatePopup.titleOfSelectedItem ?? ""
        guard !word.isEmpty else { return }
        let current = hotwordsTextView.string.trimmingCharacters(in: .whitespacesAndNewlines)
        hotwordsTextView.string = current.isEmpty ? word : current + "," + word
        HotwordCandidateMiner.consumeOnDisk(url: hotwordCandidatesURL, word: word)
        refreshHotwordCandidates()
        updateVisibility()
        resizeWindowToFit(animated: true)
    }

    /// 「忽略」：记入 dismissed（永不建议），并从 counts/notified 移除。
    @objc private func dismissHotwordCandidate() {
        guard let word = candidatePopup.titleOfSelectedItem, !word.isEmpty else { return }
        HotwordCandidateMiner.dismissOnDisk(url: hotwordCandidatesURL, word: word)
        refreshHotwordCandidates()
        updateVisibility()
        resizeWindowToFit(animated: true)
    }

    private var hotwordCandidatesURL: URL {
        AppConfig.configDirectory.appendingPathComponent("hotword_candidates.json")
    }

    private func updateVisibility() {
        // 本地虚项选中态（末位判定；对齐 Windows ProviderComboLocalSelected）。
        let localSelected = localProviderSelected()
        apiKeyRow?.isHidden = !developerMode || localSelected
        resourceRow?.isHidden = !(developerMode && currentDisplayedProvider == .volcengine) || localSelected
        // 引擎是默认值（Hy-ASR），必须让普通用户也能改回通用引擎，不再只限开发者模式。
        let tencentEngineHidden = currentDisplayedProvider != .tencent || localSelected
        tencentEngineRow?.isHidden = tencentEngineHidden
        localModelRow?.isHidden = !localSelected
        localModelsDirRow?.isHidden = !localSelected
        localStatusRow?.isHidden = !localSelected
        localRefineRow?.isHidden = !localSelected
        voiceEditAlignRow?.isHidden = voiceEditButton.state != .on
        llmBaseURLRow?.isHidden = !developerMode
        llmAPIKeyRow?.isHidden = !developerMode
        llmModelRow?.isHidden = !developerMode
        refinePromptRow?.isHidden = refineButton.state != .on
        voiceEditDefaultCharsRow?.isHidden = voiceEditButton.state != .on

        outputSectionTitle?.isHidden = !developerMode
        outputRow?.isHidden = !developerMode
        subtitleFontSizeRow?.isHidden = !developerMode
            || outputTargetPopup.titleOfSelectedItem != OutputTarget.subtitle.displayName

        systemSectionTitle?.isHidden = !developerMode
        if #available(macOS 13.0, *) {
            launchAtLoginRow?.isHidden = !developerMode
        } else {
            // SMAppService.mainApp 需 macOS 13+，低版本整行隐藏
            launchAtLoginRow?.isHidden = true
        }
        imuDebugRow?.isHidden = !developerMode

        audioSectionTitle?.isHidden = !developerMode
        debugAudioRow?.isHidden = !developerMode
        debugDirRow?.isHidden = !developerMode

        // 热词候选整块显隐：无待确认候选时全部隐藏（对齐 Windows candidate_words_ 判定）。
        let hasCandidates = candidatePopup.numberOfItems > 0
        hotwordCandidateSectionTitle?.isHidden = !hasCandidates
        hotwordCandidateRow?.isHidden = !hasCandidates

        updateApplyTrialButton()
    }

    /// 按可见行动态调整窗口高度（保持顶边位置不动）；高度封顶为屏幕可用高度减
    /// 标题栏与安全边距，超出部分由滚动视图滚动（开发者模式全展开可能超屏）。
    private func resizeWindowToFit(animated: Bool) {
        guard let window, let contentView = window.contentView else { return }
        contentView.layoutSubtreeIfNeeded()
        var targetHeight = stack.fittingSize.height + 48
        if let visibleFrame = window.screen?.visibleFrame ?? NSScreen.main?.visibleFrame {
            targetHeight = min(targetHeight, visibleFrame.height - 60)
        }
        guard abs(contentView.frame.height - targetHeight) > 1 else { return }
        var frame = window.frame
        let delta = targetHeight - contentView.frame.height
        frame.size.height += delta
        frame.origin.y -= delta
        window.setFrame(frame, display: true, animate: animated)
    }

    @objc private func developerModeToggled() {
        developerMode = developerModeButton.state == .on
        updateVisibility()
        resizeWindowToFit(animated: true)
    }

    @objc private func outputTargetChanged() {
        updateVisibility()
        resizeWindowToFit(animated: true)
    }

    @objc private func subtitleFontSizeChanged() {
        subtitleFontSizeValueLabel.stringValue = "\(subtitleFontSizeStepper.intValue)"
    }

    @objc private func voiceEditToggled() {
        updateVisibility()
        resizeWindowToFit(animated: true)
    }

    @objc private func voiceEditDefaultCharsChanged() {
        voiceEditDefaultCharsValueLabel.stringValue = "\(voiceEditDefaultCharsStepper.intValue)"
    }

    @objc private func providerSelectionChanged() {
        saveDisplayedAPIKey()
        currentDisplayedProvider = selectedProvider()
        config.asrProvider = currentDisplayedProvider
        apiKeyField.stringValue = apiKey(for: currentDisplayedProvider)
        updateVisibility()
        resizeWindowToFit(animated: true)
    }

    @objc private func apiKeyFieldDidChange() {
        updateApplyTrialButton()
    }

    @objc private func localModelsDirDidChange() {
        updateLocalAsrStatus()
        updateLocalLlmStatus()
    }

    /// 本地虚项是否选中（索引末位判定；标题随界面语言变，不比标题）。
    private func localProviderSelected() -> Bool {
        ProviderPopupMapping.isLocal(
            index: providerPopup.indexOfSelectedItem,
            itemCount: providerPopup.numberOfItems)
    }

    /// 模型下拉显示名（与 Windows 同名）。
    private static func localModelDisplayName(_ model: LocalAsrModel) -> String {
        switch model {
        case .senseVoice: return tr(.settingsLocalModelSenseVoice)
        case .cohereTranscribe: return tr(.settingsLocalModelCohere)
        case .cohereTranscribeMLX: return tr(.settingsLocalModelCohereMLX)
        }
    }

    /// 当前下拉选中的模型族（越界回退默认）。
    private func selectedLocalModel() -> LocalAsrModel {
        let index = localModelPopup.indexOfSelectedItem
        let all = LocalAsrModel.availableCases
        return all.indices.contains(index) ? all[index] : .default
    }

    /// 按当前下拉构造 LocalAsrSettings（解析目录/校验状态共用）。
    private func localAsrSettingsFromControls() -> LocalAsrSettings {
        var settings = LocalAsrSettings()
        settings.model = selectedLocalModel()
        settings.modelsDir = localModelsDirField.stringValue
        return settings
    }

    /// 模型下拉变化：刷新目录占位与状态行。
    @objc private func localModelChanged() {
        updateVisibility()
        updateLocalAsrStatus()
        resizeWindowToFit(animated: true)
    }

    /// 模型目录 + 运行时就位状态（存在性检查，UI 线程安全；全量 SHA 校验在
    /// 下载会话的 worker 线程做——对齐 Windows 状态行只查存在的口径）。
    private func updateLocalAsrStatus() {
        let settings = localAsrSettingsFromControls()
        let model = settings.model
        let resolved = settings.resolvedModelsDir(configDirectory: AppConfig.configDirectory)
        localModelsDirField.placeholderString = resolved
        if LocalAsrClient.validateModelsDir(resolved, model: model) == nil {
            // MLX 运行时随 app 链接（MLX Swift），不依赖 sherpa-onnx dylib——仅 sherpa 路径查。
            if model == .cohereTranscribeMLX || SherpaOfflineAsrEngine.runtimeDylibAvailable() {
                localStatusField.stringValue = tr(.settingsLocalStatusReady)
                localStatusField.textColor = .systemGreen
            } else {
                localStatusField.stringValue = tr(.settingsLocalStatusMissingRuntime)
                localStatusField.textColor = .systemOrange
            }
        } else {
            localStatusField.stringValue = tr(.settingsLocalStatusMissingModel)
            localStatusField.textColor = .systemRed
        }
    }

    @objc private func chooseLocalModelsDir() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        let current = localModelsDirField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        if current.isEmpty {
            panel.directoryURL = AppConfig.configDirectory
        } else if current.hasPrefix("/") {
            panel.directoryURL = URL(fileURLWithPath: current)
        }
        if panel.runModal() == .OK, let url = panel.url {
            localModelsDirField.stringValue = url.path
            updateLocalAsrStatus()
        }
    }

    /// 本地精修复选框：与「文本精修」区块的 refineButton 双向同步（绑同一字段）。
    @objc private func localRefineToggled() {
        refineButton.state = localRefineButton.state
        updateVisibility()
        resizeWindowToFit(animated: true)
    }

    @objc private func voiceEditAlignToggled() {
        updateLocalLlmStatus()
    }

    /// refineButton 联动（refineToggled 里反向同步）。
    @objc private func refineToggled() {
        localRefineButton.state = refineButton.state
        updateVisibility()
        resizeWindowToFit(animated: true)
    }

    /// 本地 LLM 档位就位状态（存在性检查，UI 线程安全）：3B 精修 / 1.5B 对齐。
    private func updateLocalLlmStatus() {
        func llmStatus(tierPath: String?, readyText: String, missingText: String) -> String {
            guard LlamaCppEngine.runtimeDylibAvailable() else {
                return tr(.settingsLocalRefineNoRuntime)
            }
            return tierPath != nil ? readyText : missingText
        }
        localRefineStatusField.stringValue = llmStatus(
            tierPath: LocalLlmRuntime.refineModelPath(
                modelsDir: localModelsDirField.stringValue,
                override: config.localAsr.refineModel,
                configDirectory: AppConfig.configDirectory),
            readyText: tr(.settingsLocalRefineReady),
            missingText: tr(.settingsLocalRefineMissing))
        voiceEditAlignStatusField.stringValue = llmStatus(
            tierPath: LocalLlmRuntime.alignModelPath(
                modelsDir: localModelsDirField.stringValue,
                override: config.voiceEdit.localAlignModel,
                configDirectory: AppConfig.configDirectory),
            readyText: tr(.settingsVoiceEditAlignReady),
            missingText: tr(.settingsVoiceEditAlignMissing))
    }

    /// 「下载模型…」：打开下载向导（asr/llm 安装根 = 当前编辑框解析出的模型目录；
    /// runtime 安装根固定 Application Support）。完成即刷新状态行，用户仍需点保存。
    @objc private func downloadModels() {
        let settings = localAsrSettingsFromControls()
        let resolved = settings.resolvedModelsDir(configDirectory: AppConfig.configDirectory)
        let controller = ModelDownloadWindowController(
            asrModelsDir: resolved, model: settings.model)
        controller.onCompleted = { [weak self] in
            self?.updateLocalAsrStatus()
            self?.updateLocalLlmStatus()
        }
        modelDownloadWindow = controller
        controller.show()
    }

    @objc private func applyTrialAPIKey() {
        saveDisplayedAPIKey()
        guard currentDisplayedProvider == .voiceStickCloud else { return }

        applyTrialAPIKeyButton.isEnabled = false
        statusLabel.stringValue = tr(.settingsApplyingTrial)
        VoiceStickCloudAPI.applyTrialAPIKey(
            cloudURL: config.voiceStickCloudURL,
            deviceID: config.pairedDeviceIDs.first
        ) { [weak self] result in
            DispatchQueue.main.async {
                guard let self else { return }
                self.applyTrialAPIKeyButton.isEnabled = true
                switch result {
                case .success(.apiKey(let apiKey)):
                    self.config.voiceStickAPIKey = apiKey
                    self.apiKeyField.stringValue = apiKey
                    self.statusLabel.stringValue = tr(.settingsTrialApplied)
                    self.updateApplyTrialButton()
                case .success(.url(let url)):
                    self.statusLabel.stringValue = tr(.settingsTrialPageOpened)
                    if !NSWorkspace.shared.open(url) {
                        self.showErrorAlert(
                            title: tr(.settingsTrialOpenFailedTitle),
                            message: url.absoluteString
                        )
                    }
                case .failure(let error):
                    self.statusLabel.stringValue = ""
                    self.showErrorAlert(
                        title: tr(.settingsTrialFailedTitle),
                        message: error.localizedDescription
                    )
                    self.updateApplyTrialButton()
                }
            }
        }
    }

    @objc private func chooseDebugDirectory() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        panel.directoryURL = URL(fileURLWithPath: debugAudioDirectoryField.stringValue)
        if panel.runModal() == .OK, let url = panel.url {
            debugAudioDirectoryField.stringValue = url.path
        }
    }

    @objc private func saveSettings() {
        saveDisplayedAPIKey()
        let provider = selectedProvider()
        let resourceID = resourcePopup.titleOfSelectedItem ?? config.resourceID

        var outputProfile = config.defaultOutputProfile
        outputProfile.target = outputTargetPopup.titleOfSelectedItem == OutputTarget.subtitle.displayName
            ? .subtitle
            : .focusedApp

        // 与内置默认一致的精修提示词回写空串（对齐 Windows SaveSettings）。
        let refinePrompt = refinePromptTextView.string
        let defaultRefinePrompt = LLMRefinementClient.buildPrompt(override: "", hotwords: [])
        let savedRefinePrompt = refinePrompt == defaultRefinePrompt ? "" : refinePrompt

        // N1 根刀：跨模块成员构造改拷贝-变异式（public init() 后隐式成员构造不可用）。
        var updatedConfig = config
        updatedConfig.asrProvider = provider
        updatedConfig.voiceStickAPIKey = config.voiceStickAPIKey
        updatedConfig.voiceStickCloudURL = config.voiceStickCloudURL
        updatedConfig.volcengineAPIKey = config.volcengineAPIKey
        updatedConfig.tencentSecretID = config.tencentSecretID
        updatedConfig.tencentSecretKey = config.tencentSecretKey
        updatedConfig.tencentAppid = config.tencentAppid
        let tencentEngine = selectedTencentEngineID()
        if tencentEngine != config.tencentEngineModelType, tencentEngine == TencentAsrEngine.hy {
            // 重新选了 Hy-ASR：清掉它被拒后的冷却期，下一次识别立刻重试。
            TencentAsrEngine.clearHySuppression()
        }
        updatedConfig.tencentEngineModelType = tencentEngine
        updatedConfig.tencentHotwordID = config.tencentHotwordID
        updatedConfig.llmBaseURL = llmBaseURLField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        updatedConfig.llmAPIKey = llmAPIKeyField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        updatedConfig.llmModel = llmModelField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        updatedConfig.refineEnabled = refineButton.state == .on
        updatedConfig.refinePrompt = savedRefinePrompt
        updatedConfig.llmDisableThinking = config.llmDisableThinking
        updatedConfig.interactionMode = config.interactionMode
        updatedConfig.uiLanguage = selectedLanguage()
        updatedConfig.resourceID = resourceID
        updatedConfig.asrHotwords = AppConfig.hotwordList(hotwordsTextView.string)
        // 本地语音识别：虚项选中 = enabled（asrProvider 上面已按云端值写入）。
        updatedConfig.localAsr = config.localAsr
        updatedConfig.localAsr.enabled = localProviderSelected()
        updatedConfig.localAsr.model = selectedLocalModel()
        updatedConfig.localAsr.modelsDir = localModelsDirField.stringValue
            .trimmingCharacters(in: .whitespacesAndNewlines)
        updatedConfig.pairedDeviceIDs = config.pairedDeviceIDs
        updatedConfig.deviceThemeColors = config.deviceThemeColors
        updatedConfig.deviceOverlayPositions = config.deviceOverlayPositions
        updatedConfig.deviceThemeSizes = config.deviceThemeSizes
        updatedConfig.defaultOutputProfile = outputProfile
        updatedConfig.deviceOutputProfiles = config.deviceOutputProfiles
        updatedConfig.subtitleFontSize = SubtitleFontSizing.clamp(
            Int(subtitleFontSizeStepper.intValue))
        updatedConfig.autoEnter = config.autoEnter
        // 语音编辑：只暴露开关与默认删除字数；其余字段（max_chars/scope_seconds/
        // verify_mode/unverified_seconds）保留 config.toml 手编值。
        updatedConfig.voiceEdit = config.voiceEdit
        updatedConfig.voiceEdit.enabled = voiceEditButton.state == .on
        updatedConfig.voiceEdit.defaultChars = Int(voiceEditDefaultCharsStepper.intValue)
        updatedConfig.voiceEdit.localAlignEnabled = voiceEditAlignButton.state == .on
        updatedConfig.debugAudioCache = debugAudioButton.state == .on
        updatedConfig.debugAudioDirectory = URL(fileURLWithPath: debugAudioDirectoryField.stringValue, isDirectory: true)
        updatedConfig.pairedDevices = config.pairedDevices
        updatedConfig.deviceXiaomiSettings = config.deviceXiaomiSettings
        updatedConfig.xiaomiSuppressF5 = config.xiaomiSuppressF5
        updatedConfig.globalHotkeyEnabled = config.globalHotkeyEnabled
        updatedConfig.globalHotkey = config.globalHotkey
        updatedConfig.launchAtLogin = launchAtLoginButton.state == .on
        updatedConfig.developerMode = developerMode
        updatedConfig.showIMUDebug = imuDebugButton.state == .on
        updatedConfig.interactionSettings = config.interactionSettings
        updatedConfig.deviceInteractionSettings = config.deviceInteractionSettings
        updatedConfig.encoderSettings = config.encoderSettings
        updatedConfig.deviceEncoderSettings = config.deviceEncoderSettings
        updatedConfig.airMouse = config.airMouse
        updatedConfig.deviceButtonsSettings = config.deviceButtonsSettings
        config = updatedConfig

        do {
            try config.save()
            onConfigChanged?(config)
            statusLabel.stringValue = tr(.settingsSaved)
            window?.close()
        } catch {
            statusLabel.stringValue = ""
            showErrorAlert(title: tr(.settingsSaveFailedTitle), message: error.localizedDescription)
        }
    }

    /// 语言下拉按 indexOfSelectedItem 映射 UiLanguage.allCases（显示名随界面语言变，
    /// 用索引而非标题比对）。
    private func selectedLanguage() -> UiLanguage {
        let index = languagePopup.indexOfSelectedItem
        guard index >= 0, index < UiLanguage.allCases.count else { return config.uiLanguage }
        return UiLanguage.allCases[index]
    }

    @objc private func openConfigFolder() {
        AppConfig.openConfigDirectory()
    }

    /// 「启动音频调试」：起 scripts/e2e_test/spectrogram_server.py（浏览器列调试会话并回听
    /// .ogg/.wav，与 Windows 设置「打开频谱查看器」同一入口）。服务首启后进程常驻：
    /// 再次点击先在候选端口里找「页面对得上」的既有服务直接重开页面；端口被别的程序
    /// 占用（本机常见：另有一个 python -m http.server 蹲在 8765）则顺延到下一个空闲端口，
    /// 既不再把陌生监听当成自己的服务（旧写法会把陌生页面当调试页打开），也不再二次绑
    /// 端口静默失败。
    @objc private func launchAudioDebug() {
        if let port = audioDebugPortCandidates.first(where: { audioDebugPageServed(on: $0) }) {
            openAudioDebugPage(port: port)
            return
        }
        guard let script = audioDebugScriptPath() else {
            showErrorAlert(title: tr(.settingsAudioDebugFailedTitle), message: tr(.settingsAudioDebugNotFound))
            return
        }
        guard let port = audioDebugPortCandidates.first(where: { !audioDebugPortListening($0) }) else {
            showErrorAlert(title: tr(.settingsAudioDebugFailedTitle), message: tr(.settingsAudioDebugPortBusy))
            return
        }
        let process = Process()
        let python = ["/usr/bin/python3", "/opt/homebrew/bin/python3", "/usr/local/bin/python3"]
            .first { FileManager.default.isExecutableFile(atPath: $0) }
        if let python {
            process.executableURL = URL(fileURLWithPath: python)
            process.arguments = [script, "--port", String(port)]
        } else {
            process.executableURL = URL(fileURLWithPath: "/usr/bin/env")
            process.arguments = ["python3", script, "--port", String(port)]
        }
        // 传当前编辑框内容：未保存的目录修改也对本次调试生效；为空则由脚本读 config.toml。
        let dir = debugAudioDirectoryField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        if !dir.isEmpty {
            process.arguments?.append(contentsOf: ["--dir", dir])
        }
        process.standardOutput = FileHandle.nullDevice
        process.standardError = FileHandle.nullDevice
        do {
            try process.run()
        } catch {
            showErrorAlert(title: tr(.settingsAudioDebugFailedTitle), message: tr(.settingsAudioDebugNotFound))
        }
    }

    private func openAudioDebugPage(port: Int) {
        if let url = URL(string: "http://127.0.0.1:\(port)/") {
            NSWorkspace.shared.open(url)
        }
    }

    /// 与 Windows OpenSpectrogramViewer 对齐的脚本解析：app 内 Resources（发布包
    /// 已随包分发）→ exe 同目录 → 向上逐级找仓库根（开发构建）。
    private func audioDebugScriptPath() -> String? {
        let fm = FileManager.default
        // 发布包：脚本由 build-macos.sh 拷入 Contents/Resources。
        if let resourceDir = Bundle.main.resourceURL {
            let bundled = resourceDir.appendingPathComponent("spectrogram_server.py")
            if fm.fileExists(atPath: bundled.path) { return bundled.path }
        }
        guard let exeDir = Bundle.main.executableURL?.deletingLastPathComponent() else { return nil }
        let sibling = exeDir.appendingPathComponent("spectrogram_server.py")
        if fm.fileExists(atPath: sibling.path) { return sibling.path }
        var dir = exeDir
        for _ in 0..<8 {
            dir = dir.deletingLastPathComponent()
            let candidate = dir.appendingPathComponent("scripts/e2e_test/spectrogram_server.py")
            if fm.fileExists(atPath: candidate.path) { return candidate.path }
        }
        return nil
    }

    private func selectedProvider() -> ASRProvider {
        // 本地虚项：保留云端值（切回云端项无缝恢复；asrProvider 落盘仍是云端）。
        if localProviderSelected() { return currentDisplayedProvider }
        switch providerPopup.titleOfSelectedItem {
        case ASRProvider.voiceStickCloud.displayName:
            return .voiceStickCloud
        case ASRProvider.volcengine.displayName:
            return .volcengine
        case ASRProvider.tencent.displayName:
            return .tencent
        default:
            return config.asrProvider
        }
    }

    private func apiKey(for provider: ASRProvider) -> String {
        switch provider {
        case .voiceStickCloud:
            return config.voiceStickAPIKey
        case .volcengine:
            return config.volcengineAPIKey
        case .tencent:
            return config.tencentSecretID
        }
    }

    private func saveDisplayedAPIKey() {
        let value = apiKeyField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines)
        switch currentDisplayedProvider {
        case .voiceStickCloud:
            config.voiceStickAPIKey = value
        case .volcengine:
            config.volcengineAPIKey = value
        case .tencent:
            config.tencentSecretID = value
        }
    }

    private func updateApplyTrialButton() {
        let isCloud = currentDisplayedProvider == .voiceStickCloud
        let isEmpty = apiKeyField.stringValue.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
        applyTrialAPIKeyButton.isHidden = !(developerMode && isCloud && isEmpty)
    }

    private func showErrorAlert(title: String, message: String) {
        let alert = NSAlert()
        alert.alertStyle = .warning
        alert.messageText = title
        alert.informativeText = message
        alert.addButton(withTitle: tr(.ok))
        if let window {
            alert.beginSheetModal(for: window)
        } else {
            alert.runModal()
        }
    }

    private func sectionTitle(_ title: String, infoTip: String? = nil) -> NSView {
        let label = NSTextField(labelWithString: title)
        label.font = .systemFont(ofSize: 13, weight: .semibold)
        label.textColor = .secondaryLabelColor
        guard let infoTip else { return label }
        let row = NSStackView()
        row.orientation = .horizontal
        row.alignment = .centerY
        row.spacing = 6
        row.addArrangedSubview(label)
        row.addArrangedSubview(infoIcon(infoTip))
        return row
    }

    private func row(label: String, control: NSView, infoTip: String? = nil) -> NSStackView {
        let row = NSStackView()
        row.orientation = .horizontal
        row.alignment = .centerY
        row.spacing = 12
        let labelView = NSTextField(labelWithString: label)
        labelView.alignment = .right
        labelView.textColor = .secondaryLabelColor
        labelView.widthAnchor.constraint(equalToConstant: 120).isActive = true
        if control is NSTextField || control is NSPopUpButton || control is NSStackView || control is NSScrollView {
            control.widthAnchor.constraint(greaterThanOrEqualToConstant: 300).isActive = true
        }
        if let infoTip {
            // 说明挂到标签旁 ⓘ 的悬停 toolTip，不再占用页面行。
            let labelColumn = NSStackView()
            labelColumn.orientation = .horizontal
            labelColumn.alignment = .centerY
            labelColumn.spacing = 4
            labelColumn.addArrangedSubview(labelView)
            labelColumn.addArrangedSubview(infoIcon(infoTip))
            row.addArrangedSubview(labelColumn)
        } else {
            row.addArrangedSubview(labelView)
        }
        row.addArrangedSubview(control)
        return row
    }

    /// 说明入口 ⓘ：悬停显示完整说明（替代原先直接铺在页面上的 hintRow 文本）。
    private func infoIcon(_ tip: String) -> NSView {
        let configuration = NSImage.SymbolConfiguration(pointSize: 12, weight: .regular)
        let symbol = NSImage(systemSymbolName: "info.circle", accessibilityDescription: tip)?
            .withSymbolConfiguration(configuration)
        symbol?.isTemplate = true
        let imageView = NSImageView(image: symbol ?? NSImage(size: NSSize(width: 16, height: 16)))
        imageView.contentTintColor = .secondaryLabelColor
        imageView.toolTip = tip
        imageView.widthAnchor.constraint(equalToConstant: 16).isActive = true
        imageView.heightAnchor.constraint(equalToConstant: 16).isActive = true
        return imageView
    }
}

/// 滚动视图文档容器：翻转坐标系（原点左上）。NSStackView 非翻转，直接作
/// documentView 时内容增高会被 AppKit 锚定左下角，窗口打开停在内容底部。
private final class FlippedDocumentView: NSView {
    override var isFlipped: Bool { true }
}

/// 频谱调试服务的端口候选：8765 起顺延（本机 8765 常被别的本地预览服务占着）。
private let audioDebugPortCandidates = Array(8765..<8790)

/// 频谱调试页独有的标记（页面 <title>）：用来把「我们的服务」
/// 与「恰好占用同一端口的陌生本地服务」区分开。改 spectrogram_server.py 标题须同步这里。
private let audioDebugPageMarker = "<title>VoiceStick 频谱调试</title>"

/// 端口有监听（loopback connect 收/拒均为即时返回）。
/// 文件作用域函数：类内裸调 `close` 会被 NSWindowController 的实例方法遮蔽。
private func audioDebugPortListening(_ port: Int) -> Bool {
    let fd = socket(AF_INET, SOCK_STREAM, 0)
    guard fd >= 0 else { return false }
    defer { close(fd) }
    var addr = sockaddr_in()
    addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
    addr.sin_family = sa_family_t(AF_INET)
    addr.sin_port = in_port_t(port).bigEndian
    addr.sin_addr.s_addr = inet_addr("127.0.0.1")
    return withUnsafePointer(to: &addr) {
        $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) == 0
        }
    }
}

/// 该端口的监听者是不是「我们自己的」频谱调试页：发一条 HTTP/1.0 GET，看响应首段
/// 是否带页面标题。任何异常（连不上/超时/非 UTF-8）一律当「不是我们」，
/// 调用方据此顺延端口，而不是把一个陌生页面当调试页打开。
private func audioDebugPageServed(on port: Int) -> Bool {
    guard audioDebugPortListening(port) else { return false }
    let fd = socket(AF_INET, SOCK_STREAM, 0)
    guard fd >= 0 else { return false }
    defer { close(fd) }
    var timeout = timeval(tv_sec: 1, tv_usec: 0)
    _ = setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, socklen_t(MemoryLayout<timeval>.size))
    _ = setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, socklen_t(MemoryLayout<timeval>.size))
    var addr = sockaddr_in()
    addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
    addr.sin_family = sa_family_t(AF_INET)
    addr.sin_port = in_port_t(port).bigEndian
    addr.sin_addr.s_addr = inet_addr("127.0.0.1")
    let connected = withUnsafePointer(to: &addr) {
        $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
            connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) == 0
        }
    }
    guard connected else { return false }
    let request = Array("GET / HTTP/1.0\r\nHost: 127.0.0.1\r\n\r\n".utf8)
    let sent = request.withUnsafeBufferPointer { buf -> Int in
        guard let base = buf.baseAddress else { return -1 }
        return send(fd, UnsafeRawPointer(base), buf.count, 0)
    }
    guard sent == request.count else { return false }
    var body = Data()
    var buffer = [UInt8](repeating: 0, count: 2048)
    while body.count < 8192 {
        let n = buffer.withUnsafeMutableBytes { recv(fd, $0.baseAddress, $0.count, 0) }
        guard n > 0 else { break }
        body.append(contentsOf: buffer[0..<n])
    }
    guard let text = String(data: body, encoding: .utf8) else { return false }
    return text.contains(audioDebugPageMarker)
}
