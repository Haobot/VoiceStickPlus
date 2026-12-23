#pragma once

#include "app_config.h"

#include <string>
#include <string_view>

namespace voicestick {

// 稳定语义 key，不要用英文原文做 key，以免文案微调破坏索引。
enum class StringId {
    // 通用
    kOk,
    kCancel,
    kSave,
    kClose,

    // 设置窗口
    kSettingsTitle,
    kSettingsLanguage,
    kSettingsLanguageSystem,
    kSettingsLanguageEnglish,
    kSettingsLanguageChineseSimplified,
    kSettingsProvider,
    kSettingsProviderLocal,
    kSettingsApiKey,
    kSettingsResourceId,
    kSettingsHotwords,
    kSettingsHotwordsHint,
    kSettingsLlmBaseUrl,
    kSettingsLlmApiKey,
    kSettingsLlmModel,
    kSettingsRefineText,
    kSettingsRefinePrompt,
    kSettingsLaunchAtLogin,
    kSettingsSelectionHotword,
    kSettingsSelectionHotwordHint,
    kSettingsSectionHotwordProcess,
    kSettingsHotwordProcessEnable,
    kSettingsHotwordProcessPrompt,
    kSettingsDebugAudio,
    kSettingsShowImuDebug,
    kSettingsImuWakeSensitivity,
    kSettingsImuWakeSensitivityLow,
    kSettingsImuWakeSensitivityMedium,
    kSettingsImuWakeSensitivityHigh,
    kSettingsTapToArrow,
    kSettingsTapSensitivity,
    kSettingsAirMouseSensitivityX,
    kSettingsAirMouseSensitivityY,
    kSettingsOutputTarget,
    kSettingsOutputTargetFocusedApp,
    kSettingsOutputTargetSubtitle,
    kSettingsOutputTargetWechatInputMethod,
    kSettingsOutputTargetVirtualMic,
    kSettingsWechatHotkey,
    kSettingsWechatVirtualMic,
    kSettingsWechatAutoSwitch,
    kSettingsWechatVirtualMicCapture,
    kSettingsTriggerMode,
    kSettingsTriggerModeHold,
    kSettingsTriggerModeClick,
    // 虚拟麦克风改名（显示为设备名，如 VS-091C）。
    kSettingsRenameVirtualMic,
    kSettingsRenameVirtualMicButton,
    kRenameVirtualMicConfirmTitle,
    kRenameVirtualMicConfirmBody,
    kRenameVirtualMicSuccess,
    kRenameVirtualMicFailed,
    kRenameVirtualMicNotFound,
    kRenameVirtualMicAlreadyNamed,
    kSettingsDebugDir,
    kSettingsChooseDir,
    kSettingsOpenConfigFolder,
    kSettingsApplyTrial,
    kSettingsApplyingTrial,
    kSettingsTrialApplied,
    kSettingsTrialPageOpened,
    kSettingsTrialFailedTitle,
    kSettingsTrialFailedMessage,
    kSettingsSaved,
    kSettingsSaveFailed,
    kSettingsSectionGeneral,
    kSettingsSectionAsr,
    kSettingsSectionRefine,
    kSettingsSectionOutput,
    kSettingsSectionDevice,
    kSettingsSectionSystem,
    kSettingsSectionAudioFiles,
    kSettingsOpenSpectrogram,
    kSettingsSpectrogramNotFound,
    kSettingsDeveloperMode,
    kSettingsLocalMicModelsDir,
    kSettingsLocalMicHotkey,
    kSettingsLocalMicHotkeyHint,
    kSettingsLocalMicBrowse,
    kSettingsLocalMicCapture,
    kSettingsLocalMicCapturing,
    kSettingsLocalMicHotkeyUnsupported,
    kSettingsLocalMicModelsOk,
    kSettingsLocalMicModelsMissing,
    kSettingsLocalMicDownload,
    kModelDownloadTitle,
    kModelDownloadIntro,
    kModelDownloadAsrItem,
    kModelDownloadRefineItem,
    kModelDownloadDiskSpace,
    kModelDownloadStart,
    kModelDownloadRunning,
    kModelDownloadDone,
    kModelDownloadDoneRefineMissing,
    kModelDownloadFailed,
    kModelDownloadCancelled,

    // 托盘菜单
    kMenuPairDevice,
    kMenuSettings,
    kMenuQuit,
    kMenuRelaunchElevated,
    kMenuWebsite,
    kMenuCheckAppUpdates,
    kMenuFlashTool,
    kMenuCorpusTool,
    kMenuRestoreLastInput,
    kMenuInteraction,
    kMenuHoldToTalk,
    kMenuClickToTalk,
    kMenuAutoEnter,
    kMenuLaunchAtLogin,
    kMenuSelectionHotword,
    kMenuOutput,
    kMenuOutputFocusedApp,
    kMenuOutputSubtitle,
    kMenuTranslation,
    kMenuOriginal,
    kMenuThemeColor,
    kMenuThemeSize,
    kMenuOverlayPosition,
    kMenuForgetDevice,
    kMenuUpdateFirmware,
    kMenuUpdateFirmwareFromFile,
    kMenuHomeIconChange,
    kMenuHomeIconReset,
    kMenuFirmwareUpToDate,
    kMenuHotkey,
    kMenuHotkeyEnabled,
    kMenuHotkeyCustom,
    kMenuLocalMicHotkey,
    kMenuHotkeyConflictTitle,
    kMenuHotkeyConflictBody,

    // 设备状态
    kStatusNoPairedDevices,
    kStatusScanning,
    kStatusConnected,
    kStatusDisconnected,
    kStatusReady,
    kStatusAirMouseActive,

    // 配对窗口
    kPairTitle,
    kPairScanning,
    kPairNoDevices,
    kPairConnect,
    kPairConnecting,
    kPairConnected,
    kPairFailed,
    kPairSignal,
    kPairBluetoothAddress,
    kPairManualIdHint,
    kPairButton,
    kPairRetry,
    kPairStillScanning,
    kPairScanFailed,
    kPairScanDeaf,
    kPairAlreadyPaired,
    kPairWaitingForName,
    kPairSelectDeviceWithId,
    kPairSelectDevice,
    kPairEnterManualId,
    kPairSavedManualWaiting,
    kPairPairingDevice,
    kPairConnectedFinishing,
    kPairPairedDevice,
    kPairPairedDeviceFirmware,
    kPairTimedOut,
    kPairFoundCount,
    kPairScanningCount,
    // 双模扫描候选/设备类型标签与小米遥控器 OS 配对引导
    kDeviceTypeVoiceStick,
    kDeviceTypeXiaomiRemote,
    kDeviceTypeXiaomiRemote2Pro,
    kPairXiaomiOsPairing,
    kPairXiaomiBondFailed,
    // 网关模式下抑制直连遥控器（Doc/Plan/xiaomi-gateway-direct-atvv-suppression.md）
    kPairGatewayRelayedSuffix,
    kPairGatewayRelayedBlocked,

    // 引导窗口
    kOnboardingTitle,
    kOnboardingSubtitle,
    kOnboardingGetStarted,
    kOnboardingSetupTitle,
    kOnboardingDeviceStep,
    kOnboardingAsrStep,
    kOnboardingReadyStep,
    kOnboardingBack,
    kOnboardingNext,
    kOnboardingFinish,
    kOnboardingDevicePairedContinue,
    kOnboardingPairDeviceTitle,
    kOnboardingPairDeviceDescription,
    kOnboardingPairDeviceInstruction,
    kOnboardingPairAnotherDevice,
    kOnboardingPairDeviceButton,
    kOnboardingChooseAsr,
    kOnboardingProvider,
    kOnboardingApiKey,
    kOnboardingResource,
    kOnboardingReadyTitle,
    kOnboardingReadyInstruction,
    kOnboardingApplyingTrial,
    kOnboardingTrialApplied,
    kOnboardingTrialOpenFailed,
    kOnboardingTrialPageOpened,
    kOnboardingTrialApplyFailed,
    kOnboardingPairDeviceFirst,
    kOnboardingSkipDeviceConfirm,
    kOnboardingEnterApiKey,
    kOnboardingDeviceNotPaired,
    kOnboardingDeviceSummary,
    kOnboardingAsrSummary,

    // 固件更新
    kFirmwareUpdateTitle,
    kFirmwareUpdateAvailable,
    kFirmwareUpdateRequired,
    kFirmwareUpdateButton,
    kFirmwareUpdateUpToDate,
    kFirmwareUpdating,
    kFirmwareUpdateSuccess,
    kFirmwareUpdateFailed,
    kFirmwareUpdateFinalizing,
    kFirmwareUpdateTransferring,
    kFirmwareUpdatedTitle,
    kFirmwareUpdatedDetail,
    kFirmwareCancellingTitle,
    kFirmwareCancellingDetail,
    kFirmwareDownloading,
    kFirmwareCheckFailed,
    kFirmwareChecking,
    kFirmwareUpdateAvailableMenu,
    kFirmwareLatestMenu,
    kFirmwareUpdateTo,
    kFirmwareUpdatePromptTitleRequired,
    kFirmwareUpdatePromptTitleAvailable,
    kFirmwareUpdatePromptBody,
    kFirmwareUpdateAdvancedComFlash,

    // 热键设置
    kHotkeyTitle,
    kHotkeyEnabled,
    kHotkeyPreset,
    kHotkeyCustomKey,
    kHotkeyCurrent,
    kHotkeyCaptureButton,
    kHotkeyCapturePrompt,
    kHotkeyHint,
    kHotkeyMissingModifier,
    kHotkeyConflictTitle,
    kHotkeyConflictMessage,
    // 快捷键录入超时提示（前台为提权窗口时键盘事件被 UIPI 隔离的引导）。
    kHotkeyCaptureTimeoutTitle,
    kHotkeyCaptureTimeoutBody,

    // 云服务提示
    kCloudNeedsAttentionTitle,
    kCloudOpenPageQuestion,

    // 提权重启
    kRelaunchFailedTitle,
    kRelaunchFailedPath,
    kRelaunchFailedUac,
    kElevationNeededTitle,
    kElevationNeededBody,

    // 通知
    kNotificationPairedTitle,
    kNotificationManualPairSavedTitle,
    kNotificationManualPairSavedBody,
    kNotificationFirmwareUpdatedTitle,
    kNotificationFirmwareUpdatedBody,
    kNotificationHomeIconDone,
    kNotificationHomeIconReset,
    kNotificationAppUpdateTitle,
    kNotificationAppUpdateBody,

    // 悬浮窗
    kOverlayListening,
    kOverlayThinking,
    kOverlayError,
    kOverlayAsrError,
    kOverlayNoSpeech,

    // 通知
    kNotificationHotkeyConflictTitle,
    kNotificationHotkeyConflictBody,

    // 划词添加热词
    kSelectionHotwordButton,
    kSelectionHotwordAddedTitle,
    kSelectionHotwordAddedBody,
    kSelectionHotwordDuplicateTitle,
    kSelectionHotwordDuplicateBody,
    kSelectionHotwordEmptyTitle,
    kSelectionHotwordEmptyBody,
    kSelectionHotwordTooLongTitle,
    kSelectionHotwordTooLongBody,
    kHotwordCandidateNotifyTitle,
    kHotwordCandidateNotifyBodySuffix,
    kSettingsHotwordCandidatesLabel,
    kSettingsHotwordCandidateAddButton,
    kSettingsHotwordCandidateDismissButton,

    // 热词纠错（划词纠错按钮 + 纠错对话框 + 保存反馈）
    kSelectionCorrectionButton,
    kCorrectionDialogTitle,
    kCorrectionWrongLabel,
    kCorrectionRightLabel,
    kCorrectionSuggestLabel,
    kCorrectionSuggestLoading,
    kCorrectionSuggestNone,
    kCorrectionSuggestFailed,
    kCorrectionNoKey,
    kCorrectionSaveButton,
    kCorrectionSavedTitle,
    kCorrectionSavedBody,
    kCorrectionEmptyTitle,
    kCorrectionEmptyBody,
    kCorrectionDuplicateBody,

    // 热词处理（LLM 提炼）
    kHotwordProcessExtracting,
    kHotwordProcessAdded,
    kHotwordProcessAllDuplicate,
    kHotwordProcessEmptyResult,
    kHotwordProcessFailed,
    kHotwordProcessNoKey,

    // 编码器设置节
    kSettingsSectionEncoder,
    kSettingsEncoderToArrow,
    kSettingsEncoderRotationInvert,
    kSettingsEncoderRotateCwKey,
    kSettingsEncoderRotateCcwKey,
    kSettingsEncoderRotateFastThreshold,
    kSettingsEncoderRotateCwFastKey,
    kSettingsEncoderRotateCcwFastKey,
    kSettingsEncoderLedColor,
    kSettingsEncoderPressAction,
    kSettingsEncoderDoubleClickAction,
    kSettingsEncoderActionRecording,
    kSettingsEncoderActionKey,
    kSettingsEncoderLedRed,
    kSettingsEncoderLedGreen,
    kSettingsEncoderLedBlue,
    kSettingsEncoderLedYellow,
    kSettingsEncoderLedPurple,
    kSettingsEncoderLedCyan,
    kSettingsEncoderLedWhite,
    kSettingsEncoderLedOff,
    kSettingsEncoderInvalidKey,
    kSettingsEncoderRotateDecideWindow,
    kSettingsEncoderPressKey,
    kSettingsEncoderDoubleClickKey,

    // 设备级编码器设置（托盘设备子菜单入口 + 独立对话框）
    kMenuEncoderSettings,
    // {0} = 设备 ID（如 5A74）
    kEncoderSettingsTitle,
    kEncoderSettingsRestoreDefaults,
    // 设备级交互设置（托盘设备子菜单入口 + 独立对话框）
    kMenuInteractionSettings,
    // {0} = 设备 ID（如 5A74）
    kInteractionSettingsTitle,

    // 设备级遥控器设置（小米遥控器，托盘设备子菜单入口 + 独立对话框）
    kMenuRemoteSettings,
    // {0} = 设备 ID（如 RC-3A7F）
    kRemoteSettingsTitle,
    kSettingsRemoteGainDb,
    kSettingsRemoteDoubleClickMs,
    // 提示行：设置值在会话创建时消费，热更不重配已连接会话
    kRemoteSettingsEffectiveNextConnect,

    // 电池电压监测（托盘设备子菜单入口 + 独立监测窗口，仅连接设备显示）
    kMenuBatteryMonitor,
    // {0} = 设备 ID
    kBatteryMonitorTitle,
    kBatteryMonitorStart,
    kBatteryMonitorStop,
    kBatteryMonitorExportCsv,
    kBatteryMonitorExportPng,
    kBatteryMonitorClose,
    kBatteryMonitorStatusIdle,
    kBatteryMonitorStatusAnchoring,
    kBatteryMonitorStatusProbing,
    // {0}=周期序号 {1}=样本数 {2}=下次采集倒计时
    kBatteryMonitorStatusMonitoring,
    // {0}=样本数
    kBatteryMonitorStatusFinished,
    // {0}=原因
    kBatteryMonitorStatusError,
    kBatteryMonitorWarnUsbPower,
    kBatteryMonitorErrProbeTimeout,
    kBatteryMonitorErrDumpTimeout,
    kBatteryMonitorErrRestart,
    kBatteryMonitorErrDisconnected,
    kBatteryMonitorStatusWaitingReconnect,
    kBatteryMonitorErrCleared,
    kBatteryMonitorErrSaveFailed,
    kBatteryMonitorSavedTo,
    kBatteryMonitorAxisTime,
    kBatteryMonitorAxisVoltage,
    kBatteryMonitorChartTitle,
    // 供电态（USB）10min 自动关机开关（监测窗口右上角勾选框）
    kBatteryMonitorUsbAutoOff,
    // 开发者模式开关（监测窗口右上角勾选框，供电态开关左侧）：总时长 60 → 10 分钟
    kBatteryMonitorDevMode,
    // 开发者模式下的空闲状态说明文案（含时长缩短说明与开始指引）
    kBatteryMonitorStatusIdleDev,
    // 充电状态指示器（监测窗口左上角，开发者模式开关左侧）：{0} = 预计充满分钟数
    kBatteryMonitorCharging,
    // 充电状态指示器：电量接近充满时的文案
    kBatteryMonitorChargingAlmostFull,
    // 电池供电续航指示器（同位置，不充电时）：{0} = 预计可用时长（分钟或小时分钟）
    kBatteryMonitorOnBattery,

    // 热词预算裁剪提示（前缀 + 「保留数/总数」 + 后缀拼接）
    kHotwordTrimTitle,
    kHotwordTrimBodyPrefix,
    kHotwordTrimBodySuffix,

    // 小米遥控器按键映射（托盘设备子菜单入口 + 独立对话框，仅小米遥控器显示）
    kMenuXiaomiKeymap,
    // 麦克风模式（设备级复选框：勾选后该设备音频渲染到系统虚拟麦克风，取代 ASR）
    kMenuMicMode,
    kStatusMicModeEnabled,
    kNotificationMicModeOnBody,
    kNotificationMicModeOffBody,
    // {0} = 设备 ID（如 RC-3A7F）
    kXiaomiKeymapTitle,
    kXiaomiKeymapCurrentMapping,
    kXiaomiKeymapNotMapped,
    kXiaomiKeymapCapture,
    kXiaomiKeymapCapturing,
    kXiaomiKeymapClear,
    kXiaomiKeymapManualHint,
    kXiaomiKeymapApply,
    kXiaomiKeymapInvalid,
    // mic 键选中时右侧说明：语音键为语音输入专用
    kXiaomiKeymapMicNote,
    // 画布底部提示
    kXiaomiKeymapClickHint,
    // 录入超时提示（UIPI 隔离 + RC003 批次返回键被系统丢弃，两种原因并存）
    kXiaomiKeymapCaptureHintTitle,
    kXiaomiKeymapCaptureHintBody,
    // 13 个按键名（kXiaomiMappableButtons 12 键 + mic）
    kXiaomiButtonPower,
    kXiaomiButtonMic,
    kXiaomiButtonUp,
    kXiaomiButtonDown,
    kXiaomiButtonLeft,
    kXiaomiButtonRight,
    kXiaomiButtonOk,
    kXiaomiButtonBack,
    kXiaomiButtonHome,
    kXiaomiButtonVolumeUp,
    kXiaomiButtonVolumeDown,
    kXiaomiButtonMenu,
    kXiaomiButtonTv,

    // 热词分区管理（分类下拉）
    kSettingsHotwordCategory,
    kSettingsHotwordCategoryDefault,
    kSettingsHotwordCategoryAddButton,
    kSettingsHotwordCategoryDeleteButton,
    kSettingsHotwordCategoryAddTitle,
    kSettingsHotwordCategoryNamePrompt,
    kSettingsHotwordCategoryEmptyName,
    kSettingsHotwordCategoryDuplicate,
    kSettingsHotwordCategoryNameTooLong,
    kSettingsHotwordCategoryDeleteConfirm,
    kSettingsHotwordCategoryLastOne,
    kSettingsHotwordCategoryTrimmed,
    kSelectionHotwordCategoryFullTitle,
    kSelectionHotwordCategoryFullBody,

    // 智能热词管理（上下文自动切换 + 容量动态管理 + 活跃度可视化）
    // 切换提示：前缀 + 分类名 + 后缀（如 已切换热词库：程序）
    kSmartHotwordSwitchedBodyPrefix,
    kSmartHotwordSwitchedBodySuffix,
    // 逐出通知（5 分钟节流）：前缀 + 被逐出词
    kSmartHotwordEvictedTitle,
    kSmartHotwordEvictedBodyPrefix,
    // 设置页开关 + 活跃度对话框入口按钮
    kSettingsSmartHotwordEnable,
    kSettingsHotwordActivityButton,
    // 热词碟（设置页只读面板，Doc/Plan/hotword-tray-and-domain-context.md）
    kSettingsHotwordTrayTitle,
    kSettingsHotwordTrayRefresh,
    // 提示行：prefix + 已入碟数 + infix + 碟容量 + suffix
    kSettingsHotwordTrayHintPrefix,
    kSettingsHotwordTrayHintInfix,
    kSettingsHotwordTrayHintSuffix,
    kSettingsHotwordTrayEmpty,
    // 回收池词在碟中的来源显示名
    kHotwordTraySourceEvicted,
    // 活跃度对话框
    kHotwordActivityTitle,
    kHotwordActivityRefreshButton,
    kHotwordActivityColWord,
    kHotwordActivityColCategory,
    // 回收池第二列：词被逐出时所在的分类
    kHotwordActivityColOrigCategory,
    kHotwordActivityColCount,
    kHotwordActivityColScore,
    // 距上次使用的天数（闲置天数）
    kHotwordActivityColDaysSinceUse,
    // 距逐出的天数
    kHotwordActivityColEvictedDays,
    // 状态行前缀："活跃分类："
    kHotwordActivityActiveCategoryLabel,
    // 状态行尾部：词数超过软限 5 时显示"监控中"，否则"正常"
    kHotwordActivityStatusMonitoring,
    kHotwordActivityStatusNormal,
    // 回收池分组标签
    kHotwordActivityEvictedGroup,
    // 回收池清空按钮 + 确认框（正文 = 前缀 + 词数 + 后缀）
    kHotwordActivityClearPoolButton,
    kHotwordActivityClearConfirmTitle,
    kHotwordActivityClearConfirmBodyPrefix,
    kHotwordActivityClearConfirmBodySuffix,
    // usage tap 增强按键识别（按键映射对话框开关 + 链路状态行）
    kXiaomiHidTapToggleLabel,
    kXiaomiHidTapHint,
    kXiaomiHidTapStateDisabled,
    kXiaomiHidTapStateNoHost,
    kXiaomiHidTapStatePending,
    kXiaomiHidTapStateConnected,
    // 网关软件路由键长按连发间隔（按键映射对话框滑块）
    kXiaomiGatewayRepeatLabel,
    kXiaomiHidTapStateStale,
    kSettingsLocalRefineEnable,
    kSettingsLocalRefineModelOk,
    kSettingsLocalRefineModelMissing,
    kSettingsLocalRefinePrompt,
    kSettingsLocalRefineCrossTurn,
    kSettingsLocalRefineCrossTurnOk,
    kSettingsLocalRefineCrossTurnDegraded,

    // 划词纠错（S1）
    kSelectionHotwordCorrectButton,
    kSelectionCorrectionTitle,
    kSelectionCorrectionWrongLabel,
    kSelectionCorrectionCandidatesLabel,
    kSelectionCorrectionLoading,
    kSelectionCorrectionNoCandidates,
    kSelectionCorrectionManualLabel,

    // 离线授权（Doc/Plan/offline-license-activation.md）
    kLicenseSectionTitle,        // "License" / "授权"
    kLicenseStatusTrial,         // "Trial: %d days remaining" / "试用剩余 %d 天"
    kLicenseStatusActive,        // "Licensed until %s" / "已授权至 %s"
    kLicenseStatusPerpetual,     // "Licensed (perpetual)" / "已授权（买断）"
    kLicenseStatusExpired,       // "License expired" / "授权已到期，请购买续期"
    kLicenseActivateButton,      // "Activate..." / "激活…"
    kLicenseActivatePrompt,      // "Enter license key:" / "请输入授权码："
    kLicenseActivateSuccess,     // "License activated." / "激活成功"
    kLicenseActivateFailFormat,  // "Invalid license key format." / "授权码格式无效"
    kLicenseActivateFailBinding, // "This key is bound to another device/machine." / "该授权码绑定了其他设备/电脑"
    kLicenseActivateFailExpired, // "This license key has expired." / "该授权码已过期"
    kLicenseDeviceRequired,      // "Connect your paired voice device first." / "请先连接已配对的语音设备"
    kLicenseLocalBlocked,        // "Local ASR requires an active license (trial expired)." / "本地语音识别需要有效授权（试用已到期）"

    // 僵尸会话（心跳静默超时）提示：必须由用户到系统蓝牙设置重新配对才能恢复。
    // 放在 kLicenseLocalBlocked 之后，localization.cc 的 kStringCount 哨兵同步更新。
    kStaleSessionTitle,          // "Voice input needs re-pairing" / "语音输入需要重新配对"
    kStaleSessionBody,           // 说明删除并重新添加设备的操作步骤

    // VS 设备配对时系统级配对失败（软前置降级）：提示补救方式但继续配对
    kPairOsBondOptionalFailed,

    // B14：热词统一口径（hotword_selector::ValidateHotword）的拒绝提示——原四处各写
    // 一套规则，"加进去但不生效"且无提示。
    kSelectionHotwordInvalidTitle,  // "Invalid Hotword" / "非法热词"
    kSelectionHotwordInvalidBody,   // 说明字符/长度原因 + 追加原文

    // D10b：键位映射对话框的设备路由回执行标签（值 = "key=route, …" 列表）
    kGatewayDeviceRoutesLabel,      // "Device routes:" / "设备路由回执："

    // 语音编辑指令（Doc/Plan/voice-edit-commands.md）：设置区块 + 执行反馈。
    // StringId 只允许在末尾追加（core_tests_license_ima.cc 的
    // LocalizationTablesAreComplete 断言要求中英双表逐项非空）。
    kVoiceEditSectionTitle,        // "Voice Editing" / "语音编辑"
    kVoiceEditEnable,              // 开关
    kVoiceEditDefaultChars,        // "Characters to delete for bare "delete"" / 默认删除字数
    kVoiceEditHintRuntime,        // 作用域说明
    kVoiceEditHintMode,           // 模式说明
    kVoiceEditDeletedChars,       // "Deleted %d characters" / "已删除 %d 个字"
    kVoiceEditDeletedSentence,    // "Deleted the last sentence" / "已删除最后一句"
    kVoiceEditDeletedSentences,   // "Deleted the last %d sentences" / "已删除最后 %d 句"
    kVoiceEditDeletedAll,         // "Deleted this dictation" / "已删除本次输入"
    kVoiceEditNoTarget,           // "No voice input to delete" / "没有可删除的语音输入"
    kVoiceEditWrongWindow,        // "The active window changed; nothing deleted"
    kVoiceEditElevated,           // "Cannot delete in an elevated window"
    kVoiceEditCursorMoved,        // "Cursor moved; nothing deleted"
    kVoiceEditSelectionActive,    // "Clear the selection first"
    kVoiceEditPassword,           // "Voice delete is not supported in password fields"
    kVoiceEditTextChanged,        // "The dictated text has changed; nothing deleted"
    kVoiceEditUnverifiedExpired,  // "Too late to verify the cursor; nothing deleted"
    kVoiceEditUnreadable,         // "Cannot verify the cursor; nothing deleted"
    // targeted 语音编辑（删除/替换最近一次输入中的指定词；只能在末尾追加）。
    kVoiceTargetedDeleted,        // "Deleted %d characters" / "已删除 %d 个字"
    kVoiceTargetedReplaced,       // "Replaced %d characters" / "已替换 %d 个字"
    kVoiceTargetedNotFound,       // 目标词不在最近一次输入中
    kVoiceTargetedAmbiguous,      // 多处匹配未指定位置
    kVoiceTargetedInvalid,        // 指令不完整（空目标/空替换/多分隔符/否定）
    kVoiceTargetedTextChanged,    // 字段尾部与记录不符（含手工改动/选区读回不符）
    kVoiceTargetedUnconfirmed,    // 修改已发出但终验不符（记录已失效）
    // 语音编辑批次 1（字段内定位）：新失败码文案（只能在末尾追加，
    // LocalizationTablesAreComplete 断言双表逐项非空）。
    kVoiceEditAnchorAmbiguous,   // anchored 段出现多次（零容错拒绝）
    kVoiceEditCaretMoveFailed,   // 尾删前置光标移动失败（零退格）
    // 语音编辑批次 2（整框搜索域 + 追问 + 撤销）：新失败码/追问/撤销文案
    //（只能在末尾追加，双端与 macOS L10nKey 同语义）。
    kVoiceEditFieldTooLong,      // 整框域字段超长
    kVoiceTargetedOrdinalRange,  // 位置序号越界（只有 N 处，请说第 1 到第 N 个）
    kVoiceTargetedClarifyPrompt, // 追问「第几个」（%d 处 + 目标词 %@）
    kVoiceTargetedClarifyCancelled,  // 已取消修改
    kVoiceTargetedClarifyChanged,    // 文本已变化，请重新说修改指令
    kVoiceTargetedUndoOk,       // 已撤销修改
    kVoiceTargetedUndoChanged,  // 文本已变化，无法撤销
    kPasteElevated,             // 目标窗口权限较高，无法输入；请以管理员身份运行 VoiceStick
    // 批量删除导致字段清空（非结构化删除）：拒绝并提示手动清空。
    kVoiceEditDeleteAllNotSupported,

    // 本地识别第二模型族（[local_asr].model）：设置页模型族下拉 + 下载向导
    // Cohere ASR 条目。只能在末尾追加，localization.cc 的 kStringCount 哨兵
    // 与中英双表同步更新（LocalizationTablesAreComplete 断言）。
    kSettingsLocalMicModel,         // "Model" / "识别模型"
    kSettingsLocalModelSenseVoice,  // "SenseVoice (multilingual, auto)"
    kSettingsLocalModelCohere,      // "Cohere Transcribe 2.0 Nano (multilingual)"
    kModelDownloadAsrItemCohere,    // 下载向导 Cohere ASR 条目（约 0.66GB）
    // 选区删除（2026-12-10「鼠标选中的内容可以删除」）：只能在末尾追加，
    // localization.cc 的 kStringCount 哨兵与中英双表同步更新。
    kVoiceEditDeletedSelection,     // "Deleted the selected text" / "已删除选中的内容"
    // WIN命令（2026-12-10 F13）：只能在末尾追加，kStringCount 哨兵同步更新。
    kVoiceWinCommandCopy,           // "Copy shortcut sent" / "已发送复制"
    kVoiceWinCommandPaste,          // "Paste shortcut sent" / "已发送粘贴"
    kVoiceWinCommandCut,            // "Cut shortcut sent" / "已发送剪切"
    // 腾讯引擎模型（设置页「语音识别」区，选腾讯云时显示；文案对齐 macOS
    // settingsTencentEngine*）：只能在末尾追加，kStringCount 哨兵与中英双表同步更新。
    kSettingsTencentEngine,         // "Tencent Engine Model" / "腾讯引擎模型"
    kSettingsTencentEngineHint,     // 默认 Hy-ASR / 流量 / 自动回退说明
    kSettingsTencentEngineHy,       // 下拉项：Hy-ASR（默认，大模型 2.0）
    kSettingsTencentEngine16kZh,    // 下拉项：16k_zh（通用引擎，上行 Opus）
    kSettingsTencentEngine16kZhEn,  // 下拉项：16k_zh_en（大模型 1.0）
    kSettingsTencentEngineUnset,    // "（未设置）" / "(not set)"

    // 托盘一级菜单「我要反馈」：只能在末尾追加，kStringCount 哨兵同步更新。
    kMenuFeedback,
    kFeedbackTitle,
    kFeedbackPrompt,
    kFeedbackPrivacy,
    kFeedbackSubmit,
    kFeedbackSubmitting,
    kFeedbackEmpty,
    kFeedbackSuccess,
    kFeedbackFailed,
    // 回车命令（2026-12-22：「回车 / 换行」→ 一次 Return）；只能在末尾追加。
    kVoiceEnterCommandSent,
    // 字幕字号（subtitle_font_size）：设置页输出区「字幕字号」下拉；只能在末尾追加。
    kSettingsSubtitleFontSize,
    // 语音「我要反馈」唤醒后，LLM 梳理摘要期间的浮窗提示；只能在末尾追加。
    kFeedbackSummarizing,
    // Wi-Fi 配网 + Wi-Fi OTA（protocol.md「Wi-Fi Provisioning & COS OTA」）；
    // 只能在末尾追加，kStringCount 哨兵与中英双表同步更新。
    kMenuWifiProvision,
    kMenuWifiOta,
    kWifiProvisionTitle,
    kWifiProvisionMessage,
    kWifiSsidLabel,
    kWifiPasswordLabel,
    kWifiProvisionEmptySsid,
    kWifiProvisionInvalid,
    kWifiOtaConfirmTitle,
    kWifiOtaConfirmMessage,
    kWifiProvisionSent,
    kWifiOtaStarted,
    // 2026-12-23 语音删除键盘平替（开头 N 句 + 整框清空确认）；只能在末尾追加。
    kVoiceEditDeletedLeadingSentenceOne,
    kVoiceEditDeletedLeadingSentences,
    kVoiceEditFieldClearConfirm,
    kVoiceEditFieldCleared,
    kVoiceEditFieldClearCancelled,
};

// 返回 UTF-8 本地化文本
std::string Tr(StringId id, UiLanguage language);

// 返回 UTF-16 本地化文本，适用于 Win32 宽字符 API
std::wstring TrW(StringId id, UiLanguage language);

std::string BatteryStatusText(int level_percent, bool charging, bool usb_powered, UiLanguage language);
std::wstring DeviceTitleWithBattery(const std::wstring& title,
                                    int level_percent,
                                    bool charging,
                                    bool usb_powered,
                                    UiLanguage language);

// 检查英文表和中文表是否对所有 StringId 都有非空条目
bool LocalizationTablesAreComplete();

} // namespace voicestick
