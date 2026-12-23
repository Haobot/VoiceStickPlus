#include "localization.h"

#include <Windows.h>

#include <array>
#include <string_view>

namespace voicestick {

namespace {

constexpr std::size_t kStringCount =
    static_cast<std::size_t>(StringId::kVoiceEditFieldClearCancelled) + 1;

using StringTable = std::array<std::string_view, kStringCount>;

constexpr std::size_t Index(StringId id) {
    return static_cast<std::size_t>(id);
}

constexpr StringTable EnglishStrings() {
    StringTable table{};
    table[Index(StringId::kOk)] = "OK";
    table[Index(StringId::kCancel)] = "Cancel";
    table[Index(StringId::kSave)] = "Save";
    table[Index(StringId::kClose)] = "Close";
    table[Index(StringId::kSettingsTitle)] = "VoiceStick Settings";
    table[Index(StringId::kSettingsLanguage)] = "Language";
    table[Index(StringId::kSettingsLanguageSystem)] = "Follow System";
    table[Index(StringId::kSettingsLanguageEnglish)] = "English";
    table[Index(StringId::kSettingsLanguageChineseSimplified)] = "Simplified Chinese";
    table[Index(StringId::kSettingsProvider)] = "Provider";
    table[Index(StringId::kSettingsProviderLocal)] = "Local ASR (offline, no cloud key)";
    table[Index(StringId::kSettingsApiKey)] = "API Key";
    table[Index(StringId::kSettingsResourceId)] = "Resource ID";
    table[Index(StringId::kSettingsHotwords)] = "Hotwords";
    table[Index(StringId::kSettingsHotwordsHint)] =
        "Separate hotwords with commas or new lines. Up to 25 per category; "
        "only the selected category is used for recognition.";
    table[Index(StringId::kSettingsLlmBaseUrl)] = "Base URL";
    table[Index(StringId::kSettingsLlmApiKey)] = "API Key";
    table[Index(StringId::kSettingsLlmModel)] = "Model";
    table[Index(StringId::kSettingsRefineText)] = "Refine text (remove pause spaces, fix punctuation, drop fillers)";
    table[Index(StringId::kSettingsRefinePrompt)] = "Refine Prompt";
    table[Index(StringId::kSettingsLaunchAtLogin)] = "Start VoiceStick when Windows starts";
    table[Index(StringId::kSettingsSelectionHotword)] = "Show 'Add to Hotwords' button when selecting text";
    table[Index(StringId::kSettingsSelectionHotwordHint)] = "Select text in any app to quickly add it as a hotword.";
    table[Index(StringId::kSettingsSectionHotwordProcess)] = "Hotword Processing";
    table[Index(StringId::kSettingsHotwordProcessEnable)] = "Extract hotwords from selected text with LLM";
    table[Index(StringId::kSettingsHotwordProcessPrompt)] = "Extraction prompt";
    table[Index(StringId::kSettingsDebugAudio)] = "Save debug audio files";
    table[Index(StringId::kSettingsShowImuDebug)] = "Show accelerometer debug values";
    table[Index(StringId::kSettingsImuWakeSensitivity)] = "Wake Sensitivity";
    table[Index(StringId::kSettingsImuWakeSensitivityLow)] = "Low";
    table[Index(StringId::kSettingsImuWakeSensitivityMedium)] = "Medium";
    table[Index(StringId::kSettingsImuWakeSensitivityHigh)] = "High";
    table[Index(StringId::kSettingsTapToArrow)] = "Double-tap device to press Down arrow";
    table[Index(StringId::kSettingsTapSensitivity)] = "Tap Sensitivity";
    table[Index(StringId::kSettingsAirMouseSensitivityX)] = "Left/Right Sensitivity";
    table[Index(StringId::kSettingsAirMouseSensitivityY)] = "Up/Down Sensitivity";
    table[Index(StringId::kSettingsOutputTarget)] = "Output Target";
    table[Index(StringId::kSettingsOutputTargetFocusedApp)] = "Focused App";
    table[Index(StringId::kSettingsOutputTargetSubtitle)] = "Subtitle";
    table[Index(StringId::kSettingsOutputTargetWechatInputMethod)] = "Third-party Input Method";
    table[Index(StringId::kSettingsOutputTargetVirtualMic)] = "Virtual Microphone (app recognition)";
    table[Index(StringId::kSettingsSubtitleFontSize)] = "Subtitle font size (20-120)";
    table[Index(StringId::kFeedbackSummarizing)] = "Organizing your feedback...";
    table[Index(StringId::kMenuWifiProvision)] = "Provision Wi-Fi...";
    table[Index(StringId::kMenuWifiOta)] = "Update Firmware via Wi-Fi...";
    table[Index(StringId::kWifiProvisionTitle)] = "Provision Wi-Fi";
    table[Index(StringId::kWifiProvisionMessage)] = "Enter the SSID and password for the Stick S3. The credentials are sent over BLE and stored on the device; they are never written to the app log.";
    table[Index(StringId::kWifiSsidLabel)] = "SSID";
    table[Index(StringId::kWifiPasswordLabel)] = "Password";
    table[Index(StringId::kWifiProvisionEmptySsid)] = "SSID cannot be empty.";
    table[Index(StringId::kWifiProvisionInvalid)] = "SSID must be 1–32 bytes and the password at most 63 bytes.";
    table[Index(StringId::kWifiOtaConfirmTitle)] = "Update Firmware via Wi-Fi";
    table[Index(StringId::kWifiOtaConfirmMessage)] = "The Stick S3 will fetch the latest COS firmware manifest over Wi-Fi, download and verify the image, install it, then reboot. Keep the device powered during the update.";
    table[Index(StringId::kWifiProvisionSent)] = "Wi-Fi provisioning sent";
    table[Index(StringId::kWifiOtaStarted)] = "Wi-Fi OTA started";
    table[Index(StringId::kVoiceEditDeletedLeadingSentenceOne)] = "Deleted the first sentence";
    table[Index(StringId::kVoiceEditDeletedLeadingSentences)] = "Deleted the first %d sentences";
    table[Index(StringId::kVoiceEditFieldClearConfirm)] = "Clear the whole field? Say “confirm” to delete it all";
    table[Index(StringId::kVoiceEditFieldCleared)] = "Cleared the whole field";
    table[Index(StringId::kVoiceEditFieldClearCancelled)] = "Cancelled";
    table[Index(StringId::kSettingsWechatHotkey)] = "Voice Hotkey";
    table[Index(StringId::kSettingsWechatVirtualMic)] = "Virtual Microphone Playback Name";
    table[Index(StringId::kSettingsWechatAutoSwitch)] = "Auto-switch default recording device during recording";
    table[Index(StringId::kSettingsWechatVirtualMicCapture)] = "Virtual Microphone Capture Name";
    table[Index(StringId::kSettingsTriggerMode)] = "Trigger Mode";
    table[Index(StringId::kSettingsTriggerModeHold)] = "Hold (WeChat Input Method)";
    table[Index(StringId::kSettingsTriggerModeClick)] = "Click (Typeless, etc.)";
    table[Index(StringId::kSettingsRenameVirtualMic)] = "Virtual Microphone";
    table[Index(StringId::kSettingsRenameVirtualMicButton)] = "Show as device name";
    table[Index(StringId::kRenameVirtualMicConfirmTitle)] = "Rename Virtual Microphone";
    table[Index(StringId::kRenameVirtualMicConfirmBody)] =
        "Rename the system virtual microphone (e.g. CABLE Output) to your device name "
        "(e.g. VS-091C), so it is easy to find in app microphone lists. "
        "Administrator approval is required; reinstalling VB-CABLE restores the original "
        "name. Continue?";
    table[Index(StringId::kRenameVirtualMicSuccess)] =
        "Virtual microphone renamed. If an app still shows the old name, restart that app.";
    table[Index(StringId::kRenameVirtualMicFailed)] = "Failed to rename virtual microphone.";
    table[Index(StringId::kRenameVirtualMicNotFound)] =
        "Virtual microphone device not found. Please install VB-CABLE first "
        "(https://vb-audio.com/Cable/), then try again.";
    table[Index(StringId::kRenameVirtualMicAlreadyNamed)] =
        "Virtual microphone already shows the device name.";
    table[Index(StringId::kSettingsDebugDir)] = "Audio Folder";
    table[Index(StringId::kSettingsChooseDir)] = "Choose...";
    table[Index(StringId::kSettingsOpenConfigFolder)] = "Open Config Folder";
    table[Index(StringId::kSettingsApplyTrial)] = "Apply Trial";
    table[Index(StringId::kSettingsApplyingTrial)] = "Applying trial API key...";
    table[Index(StringId::kSettingsTrialApplied)] = "Trial API key applied.";
    table[Index(StringId::kSettingsTrialPageOpened)] = "Opened trial application page.";
    table[Index(StringId::kSettingsTrialFailedTitle)] = "Could Not Apply Trial API Key";
    table[Index(StringId::kSettingsTrialFailedMessage)] = "Please try again later.";
    table[Index(StringId::kSettingsSaved)] = "Settings saved.";
    table[Index(StringId::kSettingsSaveFailed)] = "Could not save settings.";
    table[Index(StringId::kSettingsSectionGeneral)] = "General";
    table[Index(StringId::kSettingsSectionAsr)] = "Speech Recognition";
    table[Index(StringId::kSettingsSectionRefine)] = "Text Refinement";
    table[Index(StringId::kSettingsSectionOutput)] = "Output";
    table[Index(StringId::kSettingsSectionDevice)] = "Device Interaction";
    table[Index(StringId::kSettingsSectionSystem)] = "System";
    table[Index(StringId::kSettingsSectionAudioFiles)] = "Audio Files";
    table[Index(StringId::kSettingsOpenSpectrogram)] = "Open Spectrum Viewer";
    table[Index(StringId::kSettingsSpectrogramNotFound)] =
        "Could not launch the spectrum viewer. Make sure Python is installed and "
        "scripts/e2e_test/spectrogram_server.py exists in the repository.";
    table[Index(StringId::kSettingsDeveloperMode)] = "Developer Mode (show all advanced settings)";
    table[Index(StringId::kSettingsLocalMicModelsDir)] = "Models directory";
    table[Index(StringId::kSettingsLocalMicHotkey)] = "Push-to-talk key";
    table[Index(StringId::kSettingsLocalMicHotkeyHint)] =
        "Examples: right ctrl / capslock / f9. Hold to talk, release to insert.";
    table[Index(StringId::kSettingsLocalMicBrowse)] = "Browse...";
    table[Index(StringId::kSettingsLocalMicCapture)] = "Capture key";
    table[Index(StringId::kSettingsLocalMicCapturing)] = "Press a key (Esc to cancel)...";
    table[Index(StringId::kSettingsLocalMicHotkeyUnsupported)] =
        "That key is not supported for push-to-talk. Try right/left ctrl|shift|alt, "
        "capslock, f1-f24 or a letter/number key.";
    table[Index(StringId::kSettingsLocalMicModelsOk)] = "✓ Models ready";
    table[Index(StringId::kSettingsLocalMicModelsMissing)] =
        "✗ Model files not found (check the model directory or click Download Models…)";
    table[Index(StringId::kSettingsLocalMicDownload)] = "Download models...";
    table[Index(StringId::kModelDownloadTitle)] = "Download Local Models";
    table[Index(StringId::kModelDownloadIntro)] =
        "Downloads local recognition & refinement models to your user folder. "
        "About 240 MB (required) + 1.1 GB (optional).";
    table[Index(StringId::kModelDownloadAsrItem)] =
        "Speech recognition model (required, ~240 MB)";
    table[Index(StringId::kModelDownloadRefineItem)] =
        "Text refinement model (optional, ~1.1 GB, skip for rules-only)";
    table[Index(StringId::kModelDownloadDiskSpace)] = "Disk space needed: about %s";
    table[Index(StringId::kModelDownloadStart)] = "Start download";
    table[Index(StringId::kModelDownloadRunning)] = "Downloading...";
    table[Index(StringId::kModelDownloadDone)] =
        "Download complete. Click \"Save\" to enable local speech recognition.";
    table[Index(StringId::kModelDownloadDoneRefineMissing)] =
        "Recognition model ready. Refinement model was not downloaded; "
        "rule-based refinement will be used.";
    table[Index(StringId::kModelDownloadFailed)] = "Download failed:";
    table[Index(StringId::kModelDownloadCancelled)] =
        "Cancelled. Partial progress is kept and resumes next time.";
    table[Index(StringId::kMenuPairDevice)] = "Pair Device...";
    table[Index(StringId::kMenuSettings)] = "Settings...";
    table[Index(StringId::kMenuQuit)] = "Quit";
    table[Index(StringId::kMenuRelaunchElevated)] = "Restart as Administrator";
    table[Index(StringId::kMenuWebsite)] = "Website";
    table[Index(StringId::kMenuCheckAppUpdates)] = "Check for App Updates...";
    table[Index(StringId::kMenuFlashTool)] = "Firmware Flash Tool...";
    table[Index(StringId::kMenuCorpusTool)] = "Corpus Test Marker...";
    table[Index(StringId::kMenuRestoreLastInput)] = "Restore Last Input";
    table[Index(StringId::kMenuInteraction)] = "Interaction";
    table[Index(StringId::kMenuHoldToTalk)] = "Hold to Talk";
    table[Index(StringId::kMenuClickToTalk)] = "Click to Talk";
    table[Index(StringId::kMenuAutoEnter)] = "Press Return After Paste";
    table[Index(StringId::kMenuLaunchAtLogin)] = "Start at Login";
    table[Index(StringId::kMenuSelectionHotword)] = "Selection Hotword";
    table[Index(StringId::kMenuOutput)] = "Output";
    table[Index(StringId::kMenuOutputFocusedApp)] = "Focused App";
    table[Index(StringId::kMenuOutputSubtitle)] = "Subtitle";
    table[Index(StringId::kMenuTranslation)] = "Translation";
    table[Index(StringId::kMenuOriginal)] = "Original";
    table[Index(StringId::kMenuThemeColor)] = "Theme Color";
    table[Index(StringId::kMenuThemeSize)] = "Theme Size";
    table[Index(StringId::kMenuOverlayPosition)] = "Overlay Position";
    table[Index(StringId::kMenuForgetDevice)] = "Forget Device";
    table[Index(StringId::kMenuUpdateFirmware)] = "Update Firmware...";
    table[Index(StringId::kMenuUpdateFirmwareFromFile)] = "Update Firmware from File...";
    table[Index(StringId::kMenuHomeIconChange)] = "Change Home Icon...";
    table[Index(StringId::kMenuHomeIconReset)] = "Restore Default Home Icon";
    table[Index(StringId::kMenuFirmwareUpToDate)] = "Firmware Up to Date";
    table[Index(StringId::kMenuHotkey)] = "Hotkey";
    table[Index(StringId::kMenuHotkeyEnabled)] = "Enable Hotkey";
    table[Index(StringId::kMenuHotkeyCustom)] = "Customize Hotkey...";
    table[Index(StringId::kMenuLocalMicHotkey)] = "Push-to-talk key...";
    table[Index(StringId::kMenuHotkeyConflictTitle)] = "Hotkey registration failed";
    table[Index(StringId::kMenuHotkeyConflictBody)] = "The selected hotkey is already in use. Choose another hotkey from the menu.";
    table[Index(StringId::kStatusNoPairedDevices)] = "No paired VoiceStick devices";
    table[Index(StringId::kStatusScanning)] = "Scanning...";
    table[Index(StringId::kStatusConnected)] = "Connected";
    table[Index(StringId::kStatusDisconnected)] = "Disconnected";
    table[Index(StringId::kStatusReady)] = "Ready";
    table[Index(StringId::kStatusAirMouseActive)] = "Air Mouse active (side key to exit)";
    table[Index(StringId::kPairTitle)] = "Pair VoiceStick";
    table[Index(StringId::kPairScanning)] = "Scanning for VoiceStick devices...";
    table[Index(StringId::kPairNoDevices)] = "No VoiceStick devices found.";
    table[Index(StringId::kPairConnect)] = "Connect";
    table[Index(StringId::kPairConnecting)] = "Connecting...";
    table[Index(StringId::kPairConnected)] = "Connected.";
    table[Index(StringId::kPairFailed)] = "Pairing failed.";
    table[Index(StringId::kPairSignal)] = "Signal";
    table[Index(StringId::kPairBluetoothAddress)] = "Bluetooth Address";
    table[Index(StringId::kPairManualIdHint)] = "Can't find it? Enter the 4-digit ID shown on the Stick:";
    table[Index(StringId::kPairButton)] = "Pair";
    table[Index(StringId::kPairRetry)] = "Retry";
    table[Index(StringId::kPairStillScanning)] = "Still scanning... retrying Bluetooth scan";
    table[Index(StringId::kPairScanFailed)] = "Bluetooth scan failed.";
    table[Index(StringId::kPairScanDeaf)] =
        "No Bluetooth advertisements received at all. Make sure Bluetooth is on; "
        "if it is, reboot the PC or disable/re-enable the Bluetooth adapter in "
        "Device Manager, then reopen this dialog.";
    table[Index(StringId::kPairAlreadyPaired)] = "This device is already paired. Forget it first or wait for reconnect.";
    table[Index(StringId::kPairWaitingForName)] = "Waiting for device name. Move the Stick closer or enter its ID below.";
    table[Index(StringId::kPairSelectDeviceWithId)] = "Select a VoiceStick with a device ID";
    table[Index(StringId::kPairSelectDevice)] = "Select a device";
    table[Index(StringId::kPairEnterManualId)] = "Enter the 4-digit ID shown on the Stick screen";
    table[Index(StringId::kPairSavedManualWaiting)] = "Saved %s; waiting for advertisement...";
    table[Index(StringId::kPairPairingDevice)] = "Pairing %s...";
    table[Index(StringId::kPairConnectedFinishing)] = "Connected to %s. Finishing up...";
    table[Index(StringId::kPairPairedDevice)] = "Paired %s";
    table[Index(StringId::kPairPairedDeviceFirmware)] = "Paired %s firmware %s";
    table[Index(StringId::kPairTimedOut)] = "Pairing timed out";
    table[Index(StringId::kPairFoundCount)] = "%s found";
    table[Index(StringId::kPairScanningCount)] = "Scanning (%s advertisements)";
    table[Index(StringId::kDeviceTypeVoiceStick)] = "Voice Stick";
    table[Index(StringId::kDeviceTypeXiaomiRemote)] = "Xiaomi Remote";
    table[Index(StringId::kDeviceTypeXiaomiRemote2Pro)] = "Xiaomi Remote 2 Pro";
    table[Index(StringId::kPairXiaomiOsPairing)] = "Pairing with Windows Bluetooth...";
    table[Index(StringId::kPairXiaomiBondFailed)] =
        "Windows pairing failed. Remove the remote in Bluetooth settings, then re-add it and rescan.";
    table[Index(StringId::kPairGatewayRelayedSuffix)] = " (relayed by the StickS3)";
    table[Index(StringId::kPairGatewayRelayedBlocked)] =
        "Gateway mode is on: the remote is relayed by the StickS3 and must not be paired with this PC. "
        "Turn gateway mode off on the device to use the remote directly.";
    table[Index(StringId::kOnboardingTitle)] = "Welcome to VoiceStick";
    table[Index(StringId::kOnboardingSubtitle)] = "Pair your device and start voice input from anywhere.";
    table[Index(StringId::kOnboardingGetStarted)] = "Get Started";
    table[Index(StringId::kOnboardingSetupTitle)] = "Set up VoiceStick";
    table[Index(StringId::kOnboardingDeviceStep)] = "Device";
    table[Index(StringId::kOnboardingAsrStep)] = "Voice Recognition";
    table[Index(StringId::kOnboardingReadyStep)] = "Ready";
    table[Index(StringId::kOnboardingBack)] = "Back";
    table[Index(StringId::kOnboardingNext)] = "Next";
    table[Index(StringId::kOnboardingFinish)] = "Finish";
    table[Index(StringId::kOnboardingDevicePairedContinue)] = "Device paired. Continue to voice recognition.";
    table[Index(StringId::kOnboardingPairDeviceTitle)] = "Pair your VoiceStick device.";
    table[Index(StringId::kOnboardingPairDeviceDescription)] = "Turn on your StickS3, then use the pairing window to select it.";
    table[Index(StringId::kOnboardingPairDeviceInstruction)] = "Press the front button on your device to dictate into the focused app.";
    table[Index(StringId::kOnboardingPairAnotherDevice)] = "Pair Another Device...";
    table[Index(StringId::kOnboardingPairDeviceButton)] = "Pair Device...";
    table[Index(StringId::kOnboardingChooseAsr)] = "Choose your speech recognition service.";
    table[Index(StringId::kOnboardingProvider)] = "Provider:";
    table[Index(StringId::kOnboardingApiKey)] = "API Key:";
    table[Index(StringId::kOnboardingResource)] = "Resource:";
    table[Index(StringId::kOnboardingReadyTitle)] = "VoiceStick is ready.";
    table[Index(StringId::kOnboardingReadyInstruction)] = "Press the front button on your device to dictate into the focused app.";
    table[Index(StringId::kOnboardingApplyingTrial)] = "Applying trial API key...";
    table[Index(StringId::kOnboardingTrialApplied)] = "Trial API key applied.";
    table[Index(StringId::kOnboardingTrialOpenFailed)] = "Could not open the trial application page.";
    table[Index(StringId::kOnboardingTrialPageOpened)] = "Opened trial application page.";
    table[Index(StringId::kOnboardingTrialApplyFailed)] = "Could not apply a trial API key.";
    table[Index(StringId::kOnboardingPairDeviceFirst)] = "Pair a VoiceStick device first.";
    table[Index(StringId::kOnboardingSkipDeviceConfirm)] =
        "No device paired yet. You can finish setup now, flash firmware later via the tray menu "
        "\"Firmware Flash Tool...\", then pair the device.\n\nContinue without pairing a device?";
    table[Index(StringId::kOnboardingEnterApiKey)] = "Enter an API key or apply a trial key.";
    table[Index(StringId::kOnboardingDeviceNotPaired)] = "Device: Not paired";
    table[Index(StringId::kOnboardingDeviceSummary)] = "Device: VS-%s";
    table[Index(StringId::kOnboardingAsrSummary)] = "ASR: %s";
    table[Index(StringId::kFirmwareUpdateTitle)] = "Firmware Update";
    table[Index(StringId::kFirmwareUpdateAvailable)] = "A firmware update is available.";
    table[Index(StringId::kFirmwareUpdateRequired)] = "A firmware update is required.";
    table[Index(StringId::kFirmwareUpdateButton)] = "Update";
    table[Index(StringId::kFirmwareUpdateUpToDate)] = "Firmware is up to date.";
    table[Index(StringId::kFirmwareUpdating)] = "Updating firmware...";
    table[Index(StringId::kFirmwareUpdateSuccess)] = "Firmware updated successfully.";
    table[Index(StringId::kFirmwareUpdateFailed)] = "Firmware update failed.";
    table[Index(StringId::kFirmwareUpdateFinalizing)] = "Finalizing firmware update...";
    table[Index(StringId::kFirmwareUpdateTransferring)] = "Transferring firmware over BLE...";
    table[Index(StringId::kFirmwareUpdatedTitle)] = "Firmware Updated";
    table[Index(StringId::kFirmwareUpdatedDetail)] = "The device is rebooting into the new firmware.";
    table[Index(StringId::kFirmwareCancellingTitle)] = "Cancelling Firmware Update";
    table[Index(StringId::kFirmwareCancellingDetail)] = "Stopping transfer and asking the device to abort.";
    table[Index(StringId::kFirmwareDownloading)] = "Downloading OTA firmware %s...";
    table[Index(StringId::kFirmwareCheckFailed)] = "Firmware Check Failed";
    table[Index(StringId::kFirmwareChecking)] = "Checking for firmware updates...";
    table[Index(StringId::kFirmwareUpdateAvailableMenu)] = "Update available: %s";
    table[Index(StringId::kFirmwareLatestMenu)] = "Latest firmware %s";
    table[Index(StringId::kFirmwareUpdateTo)] = "Update to %s...";
    table[Index(StringId::kFirmwareUpdatePromptTitleRequired)] = "Firmware update recommended";
    table[Index(StringId::kFirmwareUpdatePromptTitleAvailable)] = "Firmware update available";
    table[Index(StringId::kFirmwareUpdatePromptBody)] = "VS-%s is running firmware %s.\n\nThe latest firmware is %s.";
    table[Index(StringId::kFirmwareUpdateAdvancedComFlash)] = "Advanced: COM Flash...";
    table[Index(StringId::kHotkeyTitle)] = "Hotkey Settings";
    table[Index(StringId::kHotkeyEnabled)] = "Enable global hotkey";
    table[Index(StringId::kHotkeyPreset)] = "Preset";
    table[Index(StringId::kHotkeyCustomKey)] = "Custom Key";
    table[Index(StringId::kHotkeyCurrent)] = "Current hotkey:";
    table[Index(StringId::kHotkeyCaptureButton)] = "Click to record hotkey";
    table[Index(StringId::kHotkeyCapturePrompt)] = "Press a hotkey combination...";
    table[Index(StringId::kHotkeyHint)] = "Hint: at least 1 modifier (Ctrl/Alt/Shift/Win) + 1 main key";
    table[Index(StringId::kHotkeyMissingModifier)] = "Error: at least 1 modifier is required (Ctrl/Alt/Shift/Win)";
    table[Index(StringId::kHotkeyConflictTitle)] = "Hotkey conflict";
    table[Index(StringId::kHotkeyConflictMessage)] = "This hotkey is already used by another app. Choose another combination.";
    table[Index(StringId::kHotkeyCaptureTimeoutTitle)] = "Hotkey capture";
    table[Index(StringId::kHotkeyCaptureTimeoutBody)] =
        "No key press was detected, so compatibility capture mode is now active. Press the "
        "target hotkey again — it is now recognized no matter which window has focus, "
        "including elevated (administrator) ones. Note: in this mode the key press also "
        "reaches the foreground window.";
    table[Index(StringId::kCloudNeedsAttentionTitle)] = "VoiceStick Cloud needs attention";
    table[Index(StringId::kCloudOpenPageQuestion)] = "Open the VoiceStick Cloud page?";

    // Restart as administrator
    table[Index(StringId::kRelaunchFailedTitle)] = "Could Not Restart as Administrator";
    table[Index(StringId::kRelaunchFailedPath)] =
        "Could not get the program path. Right-click VoiceStick.exe and choose \"Run as administrator\".";
    table[Index(StringId::kRelaunchFailedUac)] =
        "UAC was not confirmed or failed. Right-click VoiceStick.exe and choose \"Run as administrator\".";
    table[Index(StringId::kElevationNeededTitle)] = "VoiceStick Needs Administrator Rights";
    table[Index(StringId::kElevationNeededBody)] =
        "%s is running with elevated privileges, so voice input is blocked by the system. "
        "Right-click the tray icon -> Restart as Administrator, then retry.";

    table[Index(StringId::kNotificationPairedTitle)] = "VoiceStick paired";
    table[Index(StringId::kNotificationManualPairSavedTitle)] = "VoiceStick pairing saved";
    table[Index(StringId::kNotificationManualPairSavedBody)] = "Waiting for VS-%s to advertise.";
    table[Index(StringId::kNotificationFirmwareUpdatedTitle)] = "VoiceStick firmware updated";
    table[Index(StringId::kNotificationFirmwareUpdatedBody)] = "The device is rebooting into the new firmware.";
    table[Index(StringId::kNotificationHomeIconDone)] = "Home icon updated";
    table[Index(StringId::kNotificationHomeIconReset)] = "Home icon restored to default";
    table[Index(StringId::kNotificationAppUpdateTitle)] = "VoiceStick update available";
    table[Index(StringId::kNotificationAppUpdateBody)] = "A new version of VoiceStick is available. Click here to learn more.";
    table[Index(StringId::kOverlayListening)] = "Listening...";
    table[Index(StringId::kOverlayThinking)] = "Thinking...";
    table[Index(StringId::kOverlayError)] = "Error";
    table[Index(StringId::kOverlayAsrError)] = "ASR Error";
    table[Index(StringId::kOverlayNoSpeech)] = "No speech detected";
    table[Index(StringId::kNotificationHotkeyConflictTitle)] = "Hotkey registration failed";
    table[Index(StringId::kNotificationHotkeyConflictBody)] = "The selected hotkey is already in use. Choose another hotkey from the menu.";

    // 划词添加热词
    table[Index(StringId::kSelectionHotwordButton)] = "Add to Hotwords";
    table[Index(StringId::kSelectionHotwordAddedTitle)] = "Hotword Added";
    table[Index(StringId::kSelectionHotwordAddedBody)] = "Added to hotwords: ";
    table[Index(StringId::kSelectionHotwordDuplicateTitle)] = "Already a Hotword";
    table[Index(StringId::kSelectionHotwordDuplicateBody)] = "Already in hotwords: ";
    table[Index(StringId::kSelectionHotwordEmptyTitle)] = "No Text Selected";
    table[Index(StringId::kSelectionHotwordEmptyBody)] = "No selectable text was found.";
    table[Index(StringId::kSelectionHotwordTooLongTitle)] = "Selection Too Long";
    table[Index(StringId::kSelectionHotwordTooLongBody)] = "Selection is too long to be a hotword and was ignored.";
    table[Index(StringId::kSelectionHotwordInvalidTitle)] = "Invalid Hotword";
    table[Index(StringId::kSelectionHotwordInvalidBody)] =
        "Selection has unsupported characters or exceeds the hotword limits; ignored: ";
    table[Index(StringId::kGatewayDeviceRoutesLabel)] = "Device routes:";
    table[Index(StringId::kHotwordCandidateNotifyTitle)] = "Hotword Suggestion";
    table[Index(StringId::kHotwordCandidateNotifyBodySuffix)] =
        " was corrected repeatedly. Review it in Settings - Hotwords.";
    table[Index(StringId::kSettingsHotwordCandidatesLabel)] =
        "Suggested hotwords (auto-mined from corrections, added only on your confirmation):";
    table[Index(StringId::kSettingsHotwordCandidateAddButton)] = "Add";
    table[Index(StringId::kSettingsHotwordCandidateDismissButton)] = "Dismiss";

    // 热词纠错（划词纠错按钮 + 纠错对话框 + 保存反馈）
    table[Index(StringId::kSelectionCorrectionButton)] = "Correct";
    table[Index(StringId::kCorrectionDialogTitle)] = "Hotword Correction";
    table[Index(StringId::kCorrectionWrongLabel)] = "Wrong text:";
    table[Index(StringId::kCorrectionRightLabel)] = "Correct text:";
    table[Index(StringId::kCorrectionSuggestLabel)] =
        "AI suggestions (click one to save):";
    table[Index(StringId::kCorrectionSuggestLoading)] = "Fetching AI suggestions...";
    table[Index(StringId::kCorrectionSuggestNone)] = "(no suggestions)";
    table[Index(StringId::kCorrectionSuggestFailed)] = "Failed to get AI suggestions";
    table[Index(StringId::kCorrectionNoKey)] = "LLM API key not configured";
    table[Index(StringId::kCorrectionSaveButton)] = "Save Correction";
    table[Index(StringId::kCorrectionSavedTitle)] = "Correction Saved";
    table[Index(StringId::kCorrectionSavedBody)] = "Correction rule saved: ";
    table[Index(StringId::kCorrectionEmptyTitle)] = "No Correction Text";
    table[Index(StringId::kCorrectionEmptyBody)] = "Please enter the correct text.";
    table[Index(StringId::kCorrectionDuplicateBody)] =
        "An existing rule for this wrong text was updated to: ";

    // 热词处理（LLM 提炼）
    table[Index(StringId::kHotwordProcessExtracting)] = "Extracting hotwords...";
    table[Index(StringId::kHotwordProcessAdded)] = "Hotwords added: ";
    table[Index(StringId::kHotwordProcessAllDuplicate)] = "No new hotwords (all already exist)";
    table[Index(StringId::kHotwordProcessEmptyResult)] = "No hotwords extracted";
    table[Index(StringId::kHotwordProcessFailed)] = "Hotword extraction failed";
    table[Index(StringId::kHotwordProcessNoKey)] = "LLM API key not configured";

    // 编码器设置节
    table[Index(StringId::kSettingsSectionEncoder)] = "Encoder";
    table[Index(StringId::kSettingsEncoderToArrow)] = "Inject keys on rotate";
    table[Index(StringId::kSettingsEncoderRotationInvert)] = "Invert rotation direction";
    table[Index(StringId::kSettingsEncoderRotateCwKey)] = "Clockwise key";
    table[Index(StringId::kSettingsEncoderRotateCcwKey)] = "Counter-clockwise key";
    table[Index(StringId::kSettingsEncoderRotateFastThreshold)] = "Fast threshold (detents/s)";
    table[Index(StringId::kSettingsEncoderRotateCwFastKey)] = "Fast clockwise key";
    table[Index(StringId::kSettingsEncoderRotateCcwFastKey)] = "Fast counter-clockwise key";
    table[Index(StringId::kSettingsEncoderLedColor)] = "Recording LED color";
    table[Index(StringId::kSettingsEncoderPressAction)] = "Press action";
    table[Index(StringId::kSettingsEncoderDoubleClickAction)] = "Double-click action";
    table[Index(StringId::kSettingsEncoderActionRecording)] = "Recording";
    table[Index(StringId::kSettingsEncoderActionKey)] = "Custom key";
    table[Index(StringId::kSettingsEncoderLedRed)] = "Red";
    table[Index(StringId::kSettingsEncoderLedGreen)] = "Green";
    table[Index(StringId::kSettingsEncoderLedBlue)] = "Blue";
    table[Index(StringId::kSettingsEncoderLedYellow)] = "Yellow";
    table[Index(StringId::kSettingsEncoderLedPurple)] = "Purple";
    table[Index(StringId::kSettingsEncoderLedCyan)] = "Cyan";
    table[Index(StringId::kSettingsEncoderLedWhite)] = "White";
    table[Index(StringId::kSettingsEncoderLedOff)] = "Off";
    table[Index(StringId::kSettingsEncoderInvalidKey)] = "Invalid encoder key syntax (e.g. \"down\", \"ctrl+z\"); the field was not saved.";
    table[Index(StringId::kSettingsEncoderRotateDecideWindow)] = "Decide window (ms)";
    table[Index(StringId::kSettingsEncoderPressKey)] = "Press key";
    table[Index(StringId::kSettingsEncoderDoubleClickKey)] = "Double-click key";
    table[Index(StringId::kMenuEncoderSettings)] = "Encoder settings...";
    table[Index(StringId::kEncoderSettingsTitle)] = "Encoder settings - VS-{0}";
    table[Index(StringId::kEncoderSettingsRestoreDefaults)] = "Restore defaults";
    table[Index(StringId::kMenuInteractionSettings)] = "Device interaction settings...";
    table[Index(StringId::kInteractionSettingsTitle)] = "Device interaction - VS-{0}";
    table[Index(StringId::kMenuRemoteSettings)] = "Remote settings...";
    table[Index(StringId::kRemoteSettingsTitle)] = "Remote settings - RC-{0}";
    table[Index(StringId::kSettingsRemoteGainDb)] = "Gain (dB, -24 to 24)";
    table[Index(StringId::kSettingsRemoteDoubleClickMs)] = "Double-click window (ms, 200 to 600)";
    table[Index(StringId::kRemoteSettingsEffectiveNextConnect)] =
        "Changes take effect on the next connection.";
    table[Index(StringId::kMenuBatteryMonitor)] = "Battery voltage monitor...";
    table[Index(StringId::kBatteryMonitorTitle)] = "Battery Voltage Monitor - VS-{0}";
    table[Index(StringId::kBatteryMonitorStart)] = "Start";
    table[Index(StringId::kBatteryMonitorStop)] = "Stop";
    table[Index(StringId::kBatteryMonitorExportCsv)] = "Export CSV...";
    table[Index(StringId::kBatteryMonitorExportPng)] = "Export PNG...";
    table[Index(StringId::kBatteryMonitorClose)] = "Close";
    table[Index(StringId::kBatteryMonitorStatusIdle)] =
        "Idle. Click Start to run a {0}-minute monitoring session (one sample per minute).";
    table[Index(StringId::kBatteryMonitorStatusAnchoring)] = "Synchronizing time anchor...";
    table[Index(StringId::kBatteryMonitorStatusProbing)] = "Probing log baseline...";
    table[Index(StringId::kBatteryMonitorStatusMonitoring)] =
        "Monitoring: cycle {0}/{3}, {1} points, next sample in {2}";
    table[Index(StringId::kBatteryMonitorStatusFinished)] =
        "Finished: {0} points collected.";
    table[Index(StringId::kBatteryMonitorStatusError)] = "Aborted: {0}";
    table[Index(StringId::kBatteryMonitorWarnUsbPower)] =
        "Tip: keep the device on USB power while monitoring; on battery it powers off "
        "after about 10 minutes idle.";
    table[Index(StringId::kBatteryMonitorErrProbeTimeout)] = "log probe timed out (device not responding)";
    table[Index(StringId::kBatteryMonitorErrDumpTimeout)] = "voltage log export timed out repeatedly";
    table[Index(StringId::kBatteryMonitorErrRestart)] = "device restarted (uptime went backwards)";
    table[Index(StringId::kBatteryMonitorErrDisconnected)] = "device disconnected";
    table[Index(StringId::kBatteryMonitorStatusWaitingReconnect)] =
        "Disconnected; waiting for reconnection to resume (device keeps logging)";
    table[Index(StringId::kBatteryMonitorErrCleared)] = "device log was cleared (total shrank)";
    table[Index(StringId::kBatteryMonitorErrSaveFailed)] = "save failed: {0}";
    table[Index(StringId::kBatteryMonitorSavedTo)] = "Saved: ";
    table[Index(StringId::kBatteryMonitorAxisTime)] = "Time (min)";
    table[Index(StringId::kBatteryMonitorAxisVoltage)] = "Voltage (mV)";
    // {0}=设备ID {1}=点数
    table[Index(StringId::kBatteryMonitorChartTitle)] = "VS-{0} battery voltage ({1} points)";
    table[Index(StringId::kBatteryMonitorUsbAutoOff)] = "Auto power-off on USB (10 min)";
    table[Index(StringId::kBatteryMonitorDevMode)] = "Developer mode";
    table[Index(StringId::kBatteryMonitorStatusIdleDev)] =
        "Developer mode: total duration shortened to 10 minutes (default 60) for quick "
        "verification. Click Start.";
    // {0}=预计充满分钟数
    table[Index(StringId::kBatteryMonitorCharging)] = "Charging: full in {0} min";
    table[Index(StringId::kBatteryMonitorChargingAlmostFull)] = "Charging: almost full";
    // {0}=预计可用时长（X min / Xh Ym）
    table[Index(StringId::kBatteryMonitorOnBattery)] = "Est. runtime: {0}";
    table[Index(StringId::kHotwordTrimTitle)] = "Hotword Budget Trimmed";
    table[Index(StringId::kHotwordTrimBodyPrefix)] =
        "Hotwords exceed the per-session budget; kept by usage frequency: ";
    table[Index(StringId::kHotwordTrimBodySuffix)] =
        ". The rest are skipped this session (see log for details).";
    table[Index(StringId::kMenuXiaomiKeymap)] = "Key mapping...";
    table[Index(StringId::kMenuMicMode)] = "Microphone Mode";
    table[Index(StringId::kStatusMicModeEnabled)] = "Microphone Mode Enabled";
    table[Index(StringId::kNotificationMicModeOnBody)] =
        "This device now streams audio to the system virtual microphone. "
        "Select it as the input device in your app (e.g. CABLE Output).";
    table[Index(StringId::kNotificationMicModeOffBody)] =
        "This device is back to voice recognition.";
    table[Index(StringId::kXiaomiKeymapTitle)] = "Key mapping - RC-{0}";
    table[Index(StringId::kXiaomiKeymapCurrentMapping)] = "Current mapping";
    table[Index(StringId::kXiaomiKeymapNotMapped)] = "Not mapped (system default behavior)";
    table[Index(StringId::kXiaomiKeymapCapture)] = "Capture from keyboard";
    table[Index(StringId::kXiaomiKeymapCapturing)] = "Press a shortcut... (Esc to cancel)";
    table[Index(StringId::kXiaomiKeymapClear)] = "Clear mapping";
    table[Index(StringId::kXiaomiKeymapManualHint)] =
        "Or type a shortcut manually (e.g. ctrl+shift+v):";
    table[Index(StringId::kXiaomiKeymapApply)] = "Apply";
    table[Index(StringId::kXiaomiKeymapInvalid)] =
        "Invalid shortcut syntax (e.g. \"ctrl+shift+v\"); the mapping was not changed.";
    table[Index(StringId::kXiaomiKeymapMicNote)] =
        "The voice key is reserved for voice input. To customize the voice trigger hotkey, "
        "configure it in Settings -> Third-party Input Method.";
    table[Index(StringId::kXiaomiKeymapClickHint)] = "Click any button in the photo";
    table[Index(StringId::kXiaomiKeymapCaptureHintTitle)] = "Key capture";
    table[Index(StringId::kXiaomiKeymapCaptureHintBody)] =
        "No key press was detected, so compatibility capture mode is now active. Press the "
        "target key on your computer keyboard again (e.g. Backspace) — it is now recognized "
        "no matter which window has focus.\n"
        "Note: in this mode the key press also reaches the foreground window. If capture "
        "still does not respond, use manual input below (e.g. backspace or alt+left). The "
        "BACK key on some Xiaomi remote batches (RC003) is dropped by the Windows Bluetooth "
        "stack and never reaches the system, so it can only be bound via manual input.";
    table[Index(StringId::kXiaomiButtonPower)] = "Power";
    table[Index(StringId::kXiaomiButtonMic)] = "Microphone";
    table[Index(StringId::kXiaomiButtonUp)] = "Up";
    table[Index(StringId::kXiaomiButtonDown)] = "Down";
    table[Index(StringId::kXiaomiButtonLeft)] = "Left";
    table[Index(StringId::kXiaomiButtonRight)] = "Right";
    table[Index(StringId::kXiaomiButtonOk)] = "OK";
    table[Index(StringId::kXiaomiButtonBack)] = "Back";
    table[Index(StringId::kXiaomiButtonHome)] = "Home";
    table[Index(StringId::kXiaomiButtonVolumeUp)] = "Volume Up";
    table[Index(StringId::kXiaomiButtonVolumeDown)] = "Volume Down";
    table[Index(StringId::kXiaomiButtonMenu)] = "Menu";
    table[Index(StringId::kXiaomiButtonTv)] = "TV";
    // 热词分区管理（分类下拉）
    table[Index(StringId::kSettingsHotwordCategory)] = "Category";
    table[Index(StringId::kSettingsHotwordCategoryDefault)] = "Default";
    table[Index(StringId::kSettingsHotwordCategoryAddButton)] = "Add";
    table[Index(StringId::kSettingsHotwordCategoryDeleteButton)] = "Delete";
    table[Index(StringId::kSettingsHotwordCategoryAddTitle)] = "Add Hotword Category";
    table[Index(StringId::kSettingsHotwordCategoryNamePrompt)] = "Category name:";
    table[Index(StringId::kSettingsHotwordCategoryEmptyName)] = "Category name cannot be empty.";
    table[Index(StringId::kSettingsHotwordCategoryDuplicate)] = "This category already exists.";
    table[Index(StringId::kSettingsHotwordCategoryNameTooLong)] = "Category name is too long.";
    // {0}=分类名
    table[Index(StringId::kSettingsHotwordCategoryDeleteConfirm)] =
        "Delete category \"{0}\" and all its hotwords?";
    table[Index(StringId::kSettingsHotwordCategoryLastOne)] =
        "At least one category must be kept.";
    // {0}=保留数量 {1}=分类名
    table[Index(StringId::kSettingsHotwordCategoryTrimmed)] =
        "Category \"{1}\" reached the 25-hotword limit; only the first {0} were kept.";
    table[Index(StringId::kSelectionHotwordCategoryFullTitle)] = "Category Full";
    table[Index(StringId::kSelectionHotwordCategoryFullBody)] =
        "The active hotword category is full (25). Remove some hotwords or switch category first.";
    table[Index(StringId::kSmartHotwordSwitchedBodyPrefix)] = "Hotwords switched to \"";
    table[Index(StringId::kSmartHotwordSwitchedBodySuffix)] = "\"";
    table[Index(StringId::kSmartHotwordEvictedTitle)] = "Hotword auto-cleanup";
    table[Index(StringId::kSmartHotwordEvictedBodyPrefix)] = "Evicted cold hotword: ";
    table[Index(StringId::kSettingsSmartHotwordEnable)] =
        "Smart hotword management (auto-switch by context, evict cold words)";
    table[Index(StringId::kSettingsHotwordActivityButton)] = "Activity...";
    table[Index(StringId::kSettingsHotwordTrayTitle)] = "Hotword Tray";
    table[Index(StringId::kSettingsHotwordTrayRefresh)] = "Refresh";
    table[Index(StringId::kSettingsHotwordTrayHintPrefix)] =
        "Auto-aggregates active hotwords across categories (";
    table[Index(StringId::kSettingsHotwordTrayHintInfix)] = "/";
    table[Index(StringId::kSettingsHotwordTrayHintSuffix)] =
        "), matched with priority during recognition; updates with usage.";
    table[Index(StringId::kSettingsHotwordTrayEmpty)] = "No hot words in the tray yet.";
    table[Index(StringId::kHotwordTraySourceEvicted)] = "Evicted";
    table[Index(StringId::kHotwordActivityTitle)] = "Hotword Activity";
    table[Index(StringId::kHotwordActivityRefreshButton)] = "Refresh";
    table[Index(StringId::kHotwordActivityColWord)] = "Hotword";
    table[Index(StringId::kHotwordActivityColCategory)] = "Category";
    table[Index(StringId::kHotwordActivityColOrigCategory)] = "Original category";
    table[Index(StringId::kHotwordActivityColCount)] = "Uses";
    table[Index(StringId::kHotwordActivityColScore)] = "Activity";
    table[Index(StringId::kHotwordActivityColDaysSinceUse)] = "Idle days";
    table[Index(StringId::kHotwordActivityColEvictedDays)] = "Evicted days";
    table[Index(StringId::kHotwordActivityClearPoolButton)] = "Clear pool";
    table[Index(StringId::kHotwordActivityClearConfirmTitle)] = "Clear pool";
    table[Index(StringId::kHotwordActivityClearConfirmBodyPrefix)] = "Delete all ";
    table[Index(StringId::kHotwordActivityClearConfirmBodySuffix)] =
        " word(s) from the pool?";
    table[Index(StringId::kHotwordActivityActiveCategoryLabel)] = "Active category: ";
    table[Index(StringId::kHotwordActivityStatusMonitoring)] = "monitoring";
    table[Index(StringId::kHotwordActivityStatusNormal)] = "normal";
    table[Index(StringId::kHotwordActivityEvictedGroup)] =
        "Evicted pool (auto-reclaims on reuse)";
    table[Index(StringId::kXiaomiHidTapToggleLabel)] =
        "Enhanced keys (Back / Volume) — requires admin approval";
    table[Index(StringId::kXiaomiHidTapHint)] =
        "Enables the three keys the Windows Bluetooth stack drops, via a helper "
        "component injected into the system HID host. Re-approval is needed after "
        "the remote reconnects or the app updates.";
    table[Index(StringId::kXiaomiHidTapStateDisabled)] = "Enhanced keys: off";
    table[Index(StringId::kXiaomiGatewayRepeatLabel)] =
        "Long-press repeat interval";
    table[Index(StringId::kXiaomiHidTapStateNoHost)] =
        "Enhanced keys: waiting for the remote to connect";
    table[Index(StringId::kXiaomiHidTapStatePending)] =
        "Enhanced keys: waiting for administrator approval...";
    table[Index(StringId::kXiaomiHidTapStateConnected)] =
        "Enhanced keys: active";
    table[Index(StringId::kXiaomiHidTapStateStale)] =
        "Enhanced keys: link lost, reconnect the remote";
    table[Index(StringId::kSettingsLocalRefineEnable)] =
        "Local text refinement (filter filler words)";
    table[Index(StringId::kSettingsLocalRefineModelOk)] =
        "✓ Refine model ready (Qwen3 GGUF found)";
    table[Index(StringId::kSettingsLocalRefineModelMissing)] =
        "✗ Refine model not found; falls back to rule-based cleanup";
    table[Index(StringId::kSettingsLocalRefinePrompt)] = "Local refine prompt";
    table[Index(StringId::kSettingsLocalRefineCrossTurn)] =
        "Cross-turn context correction (Qwen3-4B)";
    table[Index(StringId::kSettingsLocalRefineCrossTurnOk)] =
        "✓ Cross-turn model ready (Qwen3-4B)";
    table[Index(StringId::kSettingsLocalRefineCrossTurnDegraded)] =
        "△ Qwen3-4B not found; cross-turn falls back to 1.7B (weaker)";
    table[Index(StringId::kSelectionHotwordCorrectButton)] = "✎ Correct";
    table[Index(StringId::kSelectionCorrectionTitle)] = "Fix Misrecognition";
    table[Index(StringId::kSelectionCorrectionWrongLabel)] = "Misrecognized:";
    table[Index(StringId::kSelectionCorrectionCandidatesLabel)] =
        "Candidates (click to use):";
    table[Index(StringId::kSelectionCorrectionLoading)] =
        "Generating candidates...";
    table[Index(StringId::kSelectionCorrectionNoCandidates)] =
        "No candidates; type the correct word below";
    table[Index(StringId::kSelectionCorrectionManualLabel)] = "Correct word:";
    table[Index(StringId::kLicenseSectionTitle)] = "License";
    table[Index(StringId::kLicenseStatusTrial)] = "Trial: %d days remaining";
    table[Index(StringId::kLicenseStatusActive)] = "Licensed until %s";
    table[Index(StringId::kLicenseStatusPerpetual)] = "Licensed (perpetual)";
    table[Index(StringId::kLicenseStatusExpired)] = "License expired";
    table[Index(StringId::kLicenseActivateButton)] = "Activate...";
    table[Index(StringId::kLicenseActivatePrompt)] = "Enter license key:";
    table[Index(StringId::kLicenseActivateSuccess)] = "License activated.";
    table[Index(StringId::kLicenseActivateFailFormat)] = "Invalid license key format.";
    table[Index(StringId::kLicenseActivateFailBinding)] =
        "This key is bound to another device/machine.";
    table[Index(StringId::kLicenseActivateFailExpired)] = "This license key has expired.";
    table[Index(StringId::kLicenseDeviceRequired)] =
        "Connect your paired voice device first.";
    table[Index(StringId::kLicenseLocalBlocked)] =
        "Local ASR requires an active license (trial expired).";
    table[Index(StringId::kStaleSessionTitle)] = "Voice input needs re-pairing";
    table[Index(StringId::kStaleSessionBody)] =
        "The Bluetooth session went stale, so voice input is unavailable. Open Windows "
        "Bluetooth settings, remove this VoiceStick device, then add it back and let the app "
        "reconnect. Remote control buttons keep working meanwhile.";
    table[Index(StringId::kPairOsBondOptionalFailed)] =
        "Windows Bluetooth pairing did not complete, so remote-control buttons may not reach "
        "this PC. Voice input still works. If buttons do nothing, remove this device in "
        "Windows Bluetooth settings and add it again.";
    table[Index(StringId::kVoiceEditSectionTitle)] = "Voice Editing";
    table[Index(StringId::kVoiceEditEnable)] =
        "Enable voice editing commands (say \"delete last two characters\", \"undo\")";
    table[Index(StringId::kVoiceEditDefaultChars)] =
        "Characters deleted when you say \"delete\" alone";
    table[Index(StringId::kVoiceEditHintRuntime)] =
        "By default \"replace/delete X\" searches the whole text field (the last "
        "dictation first); multiple matches will ask which one; say \"undo\" to revert "
        "the last voice edit.";
    table[Index(StringId::kVoiceEditHintMode)] =
        "Not available in subtitle or third-party input-method modes.";
    table[Index(StringId::kVoiceEditDeletedChars)] = "Deleted %d characters";
    table[Index(StringId::kVoiceEditDeletedSentence)] = "Deleted the last sentence";
    table[Index(StringId::kVoiceEditDeletedSentences)] = "Deleted the last %d sentences";
    table[Index(StringId::kVoiceEditDeletedAll)] = "Deleted this dictation";
    table[Index(StringId::kVoiceEditNoTarget)] = "No voice input to delete";
    table[Index(StringId::kVoiceEditWrongWindow)] =
        "App changed; nothing deleted. Select typed text first.";
    table[Index(StringId::kVoiceEditElevated)] = "Cannot delete in an elevated window";
    table[Index(StringId::kVoiceEditCursorMoved)] = "Cursor moved; nothing deleted";
    table[Index(StringId::kVoiceEditSelectionActive)] = "Clear the selection first";
    table[Index(StringId::kVoiceEditPassword)] =
        "Voice delete is not supported in password fields";
    table[Index(StringId::kVoiceEditTextChanged)] =
        "The last dictation was changed; nothing deleted";
    table[Index(StringId::kVoiceEditUnverifiedExpired)] =
        "Too late to verify the cursor; nothing deleted";
    table[Index(StringId::kVoiceEditUnreadable)] =
        "Cannot verify the cursor; nothing deleted";
    table[Index(StringId::kVoiceTargetedDeleted)] = "Deleted %d characters";
    table[Index(StringId::kVoiceTargetedReplaced)] = "Replaced %d characters";
    table[Index(StringId::kVoiceTargetedNotFound)] =
        "Not found in the last dictation; nothing changed";
    table[Index(StringId::kVoiceTargetedAmbiguous)] =
        "Multiple matches; say “the first one” or “the last one”";
    table[Index(StringId::kVoiceTargetedInvalid)] =
        "The command is incomplete; nothing changed";
    table[Index(StringId::kVoiceTargetedTextChanged)] =
        "The dictated text changed; nothing modified";
    table[Index(StringId::kVoiceTargetedUnconfirmed)] =
        "The edit could not be confirmed; please check the text field";
    table[Index(StringId::kVoiceEditDeleteAllNotSupported)] =
        "Deleting all content is not supported; please clear it manually";
    table[Index(StringId::kVoiceEditAnchorAmbiguous)] =
        "That dictation appears multiple times; move the cursor next to it and try again";
    table[Index(StringId::kVoiceEditCaretMoveFailed)] =
        "Couldn't move the cursor to the end of that dictation; move it there manually "
        "and try again";
    table[Index(StringId::kVoiceEditFieldTooLong)] =
        "The text field is too long to edit across the whole field";
    table[Index(StringId::kVoiceTargetedOrdinalRange)] =
        "There are only %d matches; say 1 to %d";
    table[Index(StringId::kVoiceTargetedClarifyPrompt)] =
        "Found %d matches for “%s”; say which one (e.g. “the second "
        "one”)";
    table[Index(StringId::kVoiceTargetedClarifyCancelled)] = "Edit cancelled";
    table[Index(StringId::kVoiceTargetedClarifyChanged)] =
        "The text changed; say the edit command again";
    table[Index(StringId::kVoiceTargetedUndoOk)] = "Edit undone";
    table[Index(StringId::kVoiceTargetedUndoChanged)] = "The text changed; cannot undo";
    table[Index(StringId::kPasteElevated)] = "The target window has elevated permissions. Run VoiceStick as administrator.";
    table[Index(StringId::kSettingsLocalMicModel)] = "Recognition Model";
    table[Index(StringId::kSettingsLocalModelSenseVoice)] = "SenseVoice (auto multi-language)";
    table[Index(StringId::kSettingsLocalModelCohere)] = "Cohere Transcribe 2.0 Nano (auto multi-language)";
    table[Index(StringId::kModelDownloadAsrItemCohere)] =
        "Speech recognition model (required, ~660 MB)";
    table[Index(StringId::kVoiceEditDeletedSelection)] = "Deleted the selected text";
    table[Index(StringId::kVoiceWinCommandCopy)] = "Copy shortcut sent";
    table[Index(StringId::kVoiceWinCommandPaste)] = "Paste shortcut sent";
    table[Index(StringId::kVoiceWinCommandCut)] = "Cut shortcut sent";
    table[Index(StringId::kSettingsTencentEngine)] = "Tencent Engine Model";
    table[Index(StringId::kSettingsTencentEngineHint)] =
        "Hy-ASR (large-model, the default) is the most accurate but uploads raw PCM (about "
        "8× the traffic of Opus) and needs the large-model real-time ASR service enabled on "
        "your Tencent Cloud account; if the server rejects it, the app falls back to 16k_zh "
        "automatically. 16k_zh / 16k_zh_en upload Opus. Set other engine names via "
        "tencent_engine_model_type in config.toml.";
    table[Index(StringId::kSettingsTencentEngineHy)] =
        "Hy-ASR (default, large-model 2.0, PCM)";
    table[Index(StringId::kSettingsTencentEngine16kZh)] =
        "16k_zh (general engine, Opus)";
    table[Index(StringId::kSettingsTencentEngine16kZhEn)] =
        "16k_zh_en (large-model 1.0, zh/yue/en)";
    table[Index(StringId::kSettingsTencentEngineUnset)] = "(not set)";
    table[Index(StringId::kMenuFeedback)] = "Send Feedback...";
    table[Index(StringId::kFeedbackTitle)] = "Send Feedback";
    table[Index(StringId::kFeedbackPrompt)] = "Describe the problem or suggestion:";
    table[Index(StringId::kFeedbackPrivacy)] =
        "App/firmware versions and device ID are included. Voice audio and dictated text are not.";
    table[Index(StringId::kFeedbackSubmit)] = "Submit";
    table[Index(StringId::kFeedbackSubmitting)] = "Submitting feedback...";
    table[Index(StringId::kFeedbackEmpty)] = "Please enter your feedback first.";
    table[Index(StringId::kFeedbackSuccess)] = "Feedback submitted. Thank you!";
    table[Index(StringId::kFeedbackFailed)] = "Could not submit feedback. Please try again later.";
    table[Index(StringId::kVoiceEnterCommandSent)] = "Enter key sent";
    return table;
}

constexpr StringTable ChineseStrings() {
    StringTable table{};
    table[Index(StringId::kOk)] = "确定";
    table[Index(StringId::kCancel)] = "取消";
    table[Index(StringId::kSave)] = "保存";
    table[Index(StringId::kClose)] = "关闭";
    table[Index(StringId::kSettingsTitle)] = "VoiceStick 设置";
    table[Index(StringId::kSettingsLanguage)] = "界面语言";
    table[Index(StringId::kSettingsLanguageSystem)] = "跟随系统";
    table[Index(StringId::kSettingsLanguageEnglish)] = "英文";
    table[Index(StringId::kSettingsLanguageChineseSimplified)] = "简体中文";
    table[Index(StringId::kSettingsProvider)] = "服务提供方";
    table[Index(StringId::kSettingsProviderLocal)] = "本地语音识别（离线，无需云端密钥）";
    table[Index(StringId::kSettingsApiKey)] = "API Key";
    table[Index(StringId::kSettingsResourceId)] = "资源 ID";
    table[Index(StringId::kSettingsHotwords)] = "热词";
    table[Index(StringId::kSettingsHotwordsHint)] =
        "使用逗号或换行分隔热词。每个分类最多 25 个，仅当前选中分类参与识别。";
    table[Index(StringId::kSettingsLlmBaseUrl)] = "Base URL";
    table[Index(StringId::kSettingsLlmApiKey)] = "API Key";
    table[Index(StringId::kSettingsLlmModel)] = "模型";
    table[Index(StringId::kSettingsRefineText)] = "精修文本（去除停顿空格、修正标点、清理口头语）";
    table[Index(StringId::kSettingsRefinePrompt)] = "精修提示词";
    table[Index(StringId::kSettingsLaunchAtLogin)] = "Windows 启动时自动运行 VoiceStick";
    table[Index(StringId::kSettingsSelectionHotword)] = "划选文本时显示\"添加到热词\"按钮";
    table[Index(StringId::kSettingsSelectionHotwordHint)] = "在任意应用中划选文本即可快速添加为热词。";
    table[Index(StringId::kSettingsSectionHotwordProcess)] = "热词处理";
    table[Index(StringId::kSettingsHotwordProcessEnable)] = "划词后用 LLM 提炼热词";
    table[Index(StringId::kSettingsHotwordProcessPrompt)] = "提炼提示词";
    table[Index(StringId::kSettingsDebugAudio)] = "保存调试音频文件";
    table[Index(StringId::kSettingsShowImuDebug)] = "显示加速度调试数值";
    table[Index(StringId::kSettingsImuWakeSensitivity)] = "拿起灵敏度";
    table[Index(StringId::kSettingsImuWakeSensitivityLow)] = "低";
    table[Index(StringId::kSettingsImuWakeSensitivityMedium)] = "中";
    table[Index(StringId::kSettingsImuWakeSensitivityHigh)] = "高";
    table[Index(StringId::kSettingsTapToArrow)] = "双击设备按下方向键↓";
    table[Index(StringId::kSettingsTapSensitivity)] = "敲击灵敏度";
    table[Index(StringId::kSettingsAirMouseSensitivityX)] = "左右灵敏度";
    table[Index(StringId::kSettingsAirMouseSensitivityY)] = "上下灵敏度";
    table[Index(StringId::kSettingsOutputTarget)] = "输出目标";
    table[Index(StringId::kSettingsOutputTargetFocusedApp)] = "当前应用";
    table[Index(StringId::kSettingsOutputTargetSubtitle)] = "字幕";
    table[Index(StringId::kSettingsOutputTargetWechatInputMethod)] = "第三方输入法";
    table[Index(StringId::kSettingsOutputTargetVirtualMic)] = "虚拟麦克风（应用内识别）";
    table[Index(StringId::kSettingsSubtitleFontSize)] = "字幕字号（20-120）";
    table[Index(StringId::kFeedbackSummarizing)] = "正在梳理反馈…";
    table[Index(StringId::kMenuWifiProvision)] = "Wi-Fi 配网...";
    table[Index(StringId::kMenuWifiOta)] = "通过 Wi-Fi 更新固件...";
    table[Index(StringId::kWifiProvisionTitle)] = "Wi-Fi 配网";
    table[Index(StringId::kWifiProvisionMessage)] = "输入 Stick S3 要连接的 Wi-Fi 名称和密码。凭据经 BLE 下发并保存在设备上，不会写入应用日志。";
    table[Index(StringId::kWifiSsidLabel)] = "Wi-Fi 名称";
    table[Index(StringId::kWifiPasswordLabel)] = "密码";
    table[Index(StringId::kWifiProvisionEmptySsid)] = "Wi-Fi 名称不能为空。";
    table[Index(StringId::kWifiProvisionInvalid)] = "Wi-Fi 名称必须为 1–32 字节，密码最多 63 字节。";
    table[Index(StringId::kWifiOtaConfirmTitle)] = "通过 Wi-Fi 更新固件";
    table[Index(StringId::kWifiOtaConfirmMessage)] = "Stick S3 将经 Wi-Fi 获取 COS 最新固件清单，下载并校验固件、写入后重启。升级期间请保持供电。";
    table[Index(StringId::kWifiProvisionSent)] = "Wi-Fi 配网已发送";
    table[Index(StringId::kWifiOtaStarted)] = "已开始通过 Wi-Fi 更新固件";
    table[Index(StringId::kVoiceEditDeletedLeadingSentenceOne)] = "已删除前面的一句";
    table[Index(StringId::kVoiceEditDeletedLeadingSentences)] = "已删除前面 %d 句";
    table[Index(StringId::kVoiceEditFieldClearConfirm)] = "将删除输入框里的全部内容，请说「确认」";
    table[Index(StringId::kVoiceEditFieldCleared)] = "已删除输入框里的全部内容";
    table[Index(StringId::kVoiceEditFieldClearCancelled)] = "已取消删除";
    table[Index(StringId::kSettingsWechatHotkey)] = "语音热键";
    table[Index(StringId::kSettingsWechatVirtualMic)] = "虚拟麦克风播放端名称";
    table[Index(StringId::kSettingsWechatAutoSwitch)] = "录音时自动切换默认录音设备";
    table[Index(StringId::kSettingsWechatVirtualMicCapture)] = "虚拟麦克风录音端名称";
    table[Index(StringId::kSettingsTriggerMode)] = "触发方式";
    table[Index(StringId::kSettingsTriggerModeHold)] = "长按式（微信输入法）";
    table[Index(StringId::kSettingsTriggerModeClick)] = "点按式（Typeless 等）";
    table[Index(StringId::kSettingsRenameVirtualMic)] = "虚拟麦克风";
    table[Index(StringId::kSettingsRenameVirtualMicButton)] = "显示为设备名";
    table[Index(StringId::kRenameVirtualMicConfirmTitle)] = "重命名虚拟麦克风";
    table[Index(StringId::kRenameVirtualMicConfirmBody)] =
        "将系统虚拟麦克风（如 CABLE Output）重命名为设备名（如 VS-091C），"
        "方便在应用的麦克风列表中找到它。需要管理员权限；VB-CABLE 重装后会恢复"
        "原名。是否继续？";
    table[Index(StringId::kRenameVirtualMicSuccess)] =
        "虚拟麦克风已重命名。若应用中仍显示旧名称，请重启该应用。";
    table[Index(StringId::kRenameVirtualMicFailed)] = "重命名虚拟麦克风失败。";
    table[Index(StringId::kRenameVirtualMicNotFound)] =
        "未找到虚拟麦克风设备。请先安装 VB-CABLE（https://vb-audio.com/Cable/）后重试。";
    table[Index(StringId::kRenameVirtualMicAlreadyNamed)] = "虚拟麦克风已是设备名，无需重命名。";
    table[Index(StringId::kSettingsDebugDir)] = "音频文件夹";
    table[Index(StringId::kSettingsChooseDir)] = "选择...";
    table[Index(StringId::kSettingsOpenConfigFolder)] = "打开配置文件夹";
    table[Index(StringId::kSettingsApplyTrial)] = "申请试用";
    table[Index(StringId::kSettingsApplyingTrial)] = "正在申请试用 API Key...";
    table[Index(StringId::kSettingsTrialApplied)] = "试用 API Key 已应用。";
    table[Index(StringId::kSettingsTrialPageOpened)] = "已打开试用申请页面。";
    table[Index(StringId::kSettingsTrialFailedTitle)] = "无法申请试用 API Key";
    table[Index(StringId::kSettingsTrialFailedMessage)] = "请稍后重试。";
    table[Index(StringId::kSettingsSaved)] = "设置已保存。";
    table[Index(StringId::kSettingsSaveFailed)] = "无法保存设置。";
    table[Index(StringId::kSettingsSectionGeneral)] = "通用";
    table[Index(StringId::kSettingsSectionAsr)] = "语音识别";
    table[Index(StringId::kSettingsSectionRefine)] = "文本精修";
    table[Index(StringId::kSettingsSectionOutput)] = "输出";
    table[Index(StringId::kSettingsSectionDevice)] = "设备交互";
    table[Index(StringId::kSettingsSectionSystem)] = "系统";
    table[Index(StringId::kSettingsSectionAudioFiles)] = "音频文件";
    table[Index(StringId::kSettingsOpenSpectrogram)] = "打开频谱查看器";
    table[Index(StringId::kSettingsSpectrogramNotFound)] =
        "无法启动频谱查看器。请确认已安装 Python，且仓库中存在 "
        "scripts/e2e_test/spectrogram_server.py。";
    table[Index(StringId::kSettingsDeveloperMode)] = "开发者模式（显示全部高级设置）";
    table[Index(StringId::kSettingsLocalMicModelsDir)] = "模型目录";
    table[Index(StringId::kSettingsLocalMicHotkey)] = "按住说话热键";
    table[Index(StringId::kSettingsLocalMicHotkeyHint)] =
        "示例：right ctrl / capslock / f9。按住说话，松开注入文本。";
    table[Index(StringId::kSettingsLocalMicBrowse)] = "浏览…";
    table[Index(StringId::kSettingsLocalMicCapture)] = "录入";
    table[Index(StringId::kSettingsLocalMicCapturing)] = "按下想要的键…（Esc 取消）";
    table[Index(StringId::kSettingsLocalMicHotkeyUnsupported)] =
        "该键不支持按住说话。可用：right/left ctrl|shift|alt、capslock、f1-f24 或字母/数字键。";
    table[Index(StringId::kSettingsLocalMicModelsOk)] = "✓ 模型就绪";
    table[Index(StringId::kSettingsLocalMicModelsMissing)] =
        "✗ 未找到模型文件（检查模型目录或点「下载模型…」）";
    table[Index(StringId::kSettingsLocalMicDownload)] = "下载模型…";
    table[Index(StringId::kModelDownloadTitle)] = "下载本地模型";
    table[Index(StringId::kModelDownloadIntro)] =
        "将本地识别与文本精修模型下载到用户目录：识别约 240 MB（必选）+ "
        "精修约 1.1 GB（可选）。";
    table[Index(StringId::kModelDownloadAsrItem)] =
        "语音识别模型（必选，约 240 MB）";
    table[Index(StringId::kModelDownloadRefineItem)] =
        "文本精修模型（可选，约 1.1 GB，跳过则仅规则精修）";
    table[Index(StringId::kModelDownloadDiskSpace)] = "需要磁盘空间：约 %s";
    table[Index(StringId::kModelDownloadStart)] = "开始下载";
    table[Index(StringId::kModelDownloadRunning)] = "正在下载…";
    table[Index(StringId::kModelDownloadDone)] =
        "下载完成。回到设置页点击“保存”即可启用本地语音识别。";
    table[Index(StringId::kModelDownloadDoneRefineMissing)] =
        "识别模型就绪。精修模型未下载，将使用规则精修（可稍后重新下载）。";
    table[Index(StringId::kModelDownloadFailed)] = "下载失败：";
    table[Index(StringId::kModelDownloadCancelled)] =
        "已取消。已下载部分会保留，下次继续（断点续传）。";
    table[Index(StringId::kMenuPairDevice)] = "配对设备...";
    table[Index(StringId::kMenuSettings)] = "设置...";
    table[Index(StringId::kMenuQuit)] = "退出";
    table[Index(StringId::kMenuRelaunchElevated)] = "以管理员身份重启";
    table[Index(StringId::kMenuWebsite)] = "官网";
    table[Index(StringId::kMenuCheckAppUpdates)] = "检查应用更新...";
    table[Index(StringId::kMenuFlashTool)] = "固件烧录工具…";
    table[Index(StringId::kMenuCorpusTool)] = "语料标记工具…";
    table[Index(StringId::kMenuRestoreLastInput)] = "恢复上次输入";
    table[Index(StringId::kMenuInteraction)] = "交互方式";
    table[Index(StringId::kMenuHoldToTalk)] = "按住说话";
    table[Index(StringId::kMenuClickToTalk)] = "点击说话";
    table[Index(StringId::kMenuAutoEnter)] = "粘贴后按回车";
    table[Index(StringId::kMenuLaunchAtLogin)] = "开机自启动";
    table[Index(StringId::kMenuSelectionHotword)] = "划词添加热词";
    table[Index(StringId::kMenuOutput)] = "输出";
    table[Index(StringId::kMenuOutputFocusedApp)] = "当前应用";
    table[Index(StringId::kMenuOutputSubtitle)] = "字幕";
    table[Index(StringId::kMenuTranslation)] = "翻译";
    table[Index(StringId::kMenuOriginal)] = "原文";
    table[Index(StringId::kMenuThemeColor)] = "主题颜色";
    table[Index(StringId::kMenuThemeSize)] = "主题大小";
    table[Index(StringId::kMenuOverlayPosition)] = "悬浮窗位置";
    table[Index(StringId::kMenuForgetDevice)] = "忘记设备";
    table[Index(StringId::kMenuUpdateFirmware)] = "更新固件...";
    table[Index(StringId::kMenuUpdateFirmwareFromFile)] = "从本地文件更新固件...";
    table[Index(StringId::kMenuHomeIconChange)] = "更换主页图标...";
    table[Index(StringId::kMenuHomeIconReset)] = "恢复默认主页图标";
    table[Index(StringId::kMenuFirmwareUpToDate)] = "固件已是最新";
    table[Index(StringId::kMenuHotkey)] = "热键";
    table[Index(StringId::kMenuHotkeyEnabled)] = "启用热键";
    table[Index(StringId::kMenuHotkeyCustom)] = "自定义热键...";
    table[Index(StringId::kMenuLocalMicHotkey)] = "按住说话热键...";
    table[Index(StringId::kMenuHotkeyConflictTitle)] = "热键注册失败";
    table[Index(StringId::kMenuHotkeyConflictBody)] = "所选热键已被其他程序占用，请在菜单中更换其他热键。";
    table[Index(StringId::kStatusNoPairedDevices)] = "没有已配对的 VoiceStick 设备";
    table[Index(StringId::kStatusScanning)] = "正在扫描...";
    table[Index(StringId::kStatusConnected)] = "已连接";
    table[Index(StringId::kStatusDisconnected)] = "未连接";
    table[Index(StringId::kStatusReady)] = "就绪";
    table[Index(StringId::kStatusAirMouseActive)] = "体感鼠标已开启（侧键退出）";
    table[Index(StringId::kPairTitle)] = "配对 VoiceStick";
    table[Index(StringId::kPairScanning)] = "正在扫描 VoiceStick 设备...";
    table[Index(StringId::kPairNoDevices)] = "未找到 VoiceStick 设备。";
    table[Index(StringId::kPairConnect)] = "连接";
    table[Index(StringId::kPairConnecting)] = "正在连接...";
    table[Index(StringId::kPairConnected)] = "已连接。";
    table[Index(StringId::kPairFailed)] = "配对失败。";
    table[Index(StringId::kPairSignal)] = "信号";
    table[Index(StringId::kPairBluetoothAddress)] = "蓝牙地址";
    table[Index(StringId::kPairManualIdHint)] = "找不到设备？请输入 Stick 屏幕显示的 4 位 ID：";
    table[Index(StringId::kPairButton)] = "配对";
    table[Index(StringId::kPairRetry)] = "重试";
    table[Index(StringId::kPairStillScanning)] = "仍在扫描...正在重试蓝牙扫描";
    table[Index(StringId::kPairScanFailed)] = "蓝牙扫描失败。";
    table[Index(StringId::kPairScanDeaf)] =
        "收不到任何蓝牙广播。请确认电脑蓝牙已开启；若已开启，请重启电脑，"
        "或在设备管理器中禁用再启用蓝牙适配器后重新打开本窗口。";
    table[Index(StringId::kPairAlreadyPaired)] = "该设备已配对，请先忘记设备或等待重新连接。";
    table[Index(StringId::kPairWaitingForName)] = "正在等待设备名。请将 Stick 靠近电脑，或在下方输入 ID。";
    table[Index(StringId::kPairSelectDeviceWithId)] = "请选择带设备 ID 的 VoiceStick";
    table[Index(StringId::kPairSelectDevice)] = "请选择设备";
    table[Index(StringId::kPairEnterManualId)] = "请输入 Stick 屏幕显示的 4 位 ID";
    table[Index(StringId::kPairSavedManualWaiting)] = "已保存 %s，正在等待设备广播...";
    table[Index(StringId::kPairPairingDevice)] = "正在配对 %s...";
    table[Index(StringId::kPairConnectedFinishing)] = "已连接 %s，正在完成配对...";
    table[Index(StringId::kPairPairedDevice)] = "已配对 %s";
    table[Index(StringId::kPairPairedDeviceFirmware)] = "已配对 %s，固件版本 %s";
    table[Index(StringId::kPairTimedOut)] = "配对超时";
    table[Index(StringId::kPairFoundCount)] = "找到 %s 个设备";
    table[Index(StringId::kPairScanningCount)] = "正在扫描（已收到 %s 条广播）";
    table[Index(StringId::kDeviceTypeVoiceStick)] = "语音棒";
    table[Index(StringId::kDeviceTypeXiaomiRemote)] = "小米遥控器";
    table[Index(StringId::kDeviceTypeXiaomiRemote2Pro)] = "小米遥控器2Pro";
    table[Index(StringId::kPairXiaomiOsPairing)] = "正在通过 Windows 蓝牙配对…";
    table[Index(StringId::kPairXiaomiBondFailed)] =
        "系统配对失败。请先在 Windows 蓝牙设置中删除并重新添加遥控器，然后重新扫描。";
    table[Index(StringId::kPairGatewayRelayedSuffix)] = "（由 StickS3 中转）";
    table[Index(StringId::kPairGatewayRelayedBlocked)] =
        "网关模式已开启：遥控器由 StickS3 中转，不应与本机配对。"
        "如需直连遥控器，请先在设备上关闭网关模式。";
    table[Index(StringId::kOnboardingTitle)] = "欢迎使用 VoiceStick";
    table[Index(StringId::kOnboardingSubtitle)] = "配对设备后，即可在任意位置使用语音输入。";
    table[Index(StringId::kOnboardingGetStarted)] = "开始使用";
    table[Index(StringId::kOnboardingSetupTitle)] = "设置 VoiceStick";
    table[Index(StringId::kOnboardingDeviceStep)] = "设备";
    table[Index(StringId::kOnboardingAsrStep)] = "语音识别";
    table[Index(StringId::kOnboardingReadyStep)] = "就绪";
    table[Index(StringId::kOnboardingBack)] = "上一步";
    table[Index(StringId::kOnboardingNext)] = "下一步";
    table[Index(StringId::kOnboardingFinish)] = "完成";
    table[Index(StringId::kOnboardingDevicePairedContinue)] = "设备已配对，请继续设置语音识别。";
    table[Index(StringId::kOnboardingPairDeviceTitle)] = "配对你的 VoiceStick 设备。";
    table[Index(StringId::kOnboardingPairDeviceDescription)] = "打开 StickS3，然后在配对窗口中选择它。";
    table[Index(StringId::kOnboardingPairDeviceInstruction)] = "按下设备正面按键，即可向当前应用进行语音输入。";
    table[Index(StringId::kOnboardingPairAnotherDevice)] = "配对其他设备...";
    table[Index(StringId::kOnboardingPairDeviceButton)] = "配对设备...";
    table[Index(StringId::kOnboardingChooseAsr)] = "选择语音识别服务。";
    table[Index(StringId::kOnboardingProvider)] = "服务方：";
    table[Index(StringId::kOnboardingApiKey)] = "API Key：";
    table[Index(StringId::kOnboardingResource)] = "资源：";
    table[Index(StringId::kOnboardingReadyTitle)] = "VoiceStick 已就绪。";
    table[Index(StringId::kOnboardingReadyInstruction)] = "按下设备正面按键，即可向当前应用进行语音输入。";
    table[Index(StringId::kOnboardingApplyingTrial)] = "正在申请试用 API Key...";
    table[Index(StringId::kOnboardingTrialApplied)] = "试用 API Key 已应用。";
    table[Index(StringId::kOnboardingTrialOpenFailed)] = "无法打开试用申请页面。";
    table[Index(StringId::kOnboardingTrialPageOpened)] = "已打开试用申请页面。";
    table[Index(StringId::kOnboardingTrialApplyFailed)] = "无法申请试用 API Key。";
    table[Index(StringId::kOnboardingPairDeviceFirst)] = "请先配对 VoiceStick 设备。";
    table[Index(StringId::kOnboardingSkipDeviceConfirm)] =
        "尚未配对设备。可以先完成设置，之后通过托盘菜单的「固件烧录工具…」烧写固件，"
        "再回来配对设备。\n\n是否暂不配对、继续下一步？";
    table[Index(StringId::kOnboardingEnterApiKey)] = "请输入 API Key 或申请试用 Key。";
    table[Index(StringId::kOnboardingDeviceNotPaired)] = "设备：未配对";
    table[Index(StringId::kOnboardingDeviceSummary)] = "设备：VS-%s";
    table[Index(StringId::kOnboardingAsrSummary)] = "语音识别：%s";
    table[Index(StringId::kFirmwareUpdateTitle)] = "固件更新";
    table[Index(StringId::kFirmwareUpdateAvailable)] = "有可用的固件更新。";
    table[Index(StringId::kFirmwareUpdateRequired)] = "需要更新固件。";
    table[Index(StringId::kFirmwareUpdateButton)] = "更新";
    table[Index(StringId::kFirmwareUpdateUpToDate)] = "固件已是最新。";
    table[Index(StringId::kFirmwareUpdating)] = "正在更新固件...";
    table[Index(StringId::kFirmwareUpdateSuccess)] = "固件更新成功。";
    table[Index(StringId::kFirmwareUpdateFailed)] = "固件更新失败。";
    table[Index(StringId::kFirmwareUpdateFinalizing)] = "正在完成固件更新...";
    table[Index(StringId::kFirmwareUpdateTransferring)] = "正在通过 BLE 传输固件...";
    table[Index(StringId::kFirmwareUpdatedTitle)] = "固件已更新";
    table[Index(StringId::kFirmwareUpdatedDetail)] = "设备正在重启到新固件。";
    table[Index(StringId::kFirmwareCancellingTitle)] = "正在取消固件更新";
    table[Index(StringId::kFirmwareCancellingDetail)] = "正在停止传输并通知设备中止。";
    table[Index(StringId::kFirmwareDownloading)] = "正在下载 OTA 固件 %s...";
    table[Index(StringId::kFirmwareCheckFailed)] = "固件检查失败";
    table[Index(StringId::kFirmwareChecking)] = "正在检查固件更新...";
    table[Index(StringId::kFirmwareUpdateAvailableMenu)] = "可更新版本：%s";
    table[Index(StringId::kFirmwareLatestMenu)] = "最新固件 %s";
    table[Index(StringId::kFirmwareUpdateTo)] = "更新到 %s...";
    table[Index(StringId::kFirmwareUpdatePromptTitleRequired)] = "建议更新固件";
    table[Index(StringId::kFirmwareUpdatePromptTitleAvailable)] = "有可用固件更新";
    table[Index(StringId::kFirmwareUpdatePromptBody)] = "VS-%s 当前运行固件 %s。\n\n最新固件为 %s。";
    table[Index(StringId::kFirmwareUpdateAdvancedComFlash)] = "高级… COM 口烧录";
    table[Index(StringId::kHotkeyTitle)] = "热键设置";
    table[Index(StringId::kHotkeyEnabled)] = "启用全局热键";
    table[Index(StringId::kHotkeyPreset)] = "预设";
    table[Index(StringId::kHotkeyCustomKey)] = "自定义按键";
    table[Index(StringId::kHotkeyCurrent)] = "当前快捷键：";
    table[Index(StringId::kHotkeyCaptureButton)] = "点击录制快捷键";
    table[Index(StringId::kHotkeyCapturePrompt)] = "请按下快捷键组合...";
    table[Index(StringId::kHotkeyHint)] = "提示：至少需要 1 个修饰键（Ctrl/Alt/Shift/Win）+ 1 个主键";
    table[Index(StringId::kHotkeyMissingModifier)] = "错误：至少需要 1 个修饰键（Ctrl/Alt/Shift/Win）";
    table[Index(StringId::kHotkeyConflictTitle)] = "热键冲突";
    table[Index(StringId::kHotkeyConflictMessage)] = "该快捷键已被其他程序占用，请选择其他组合。";
    table[Index(StringId::kHotkeyCaptureTimeoutTitle)] = "快捷键录入";
    table[Index(StringId::kHotkeyCaptureTimeoutBody)] =
        "几秒内未检测到按键，已自动切换为兼容录入模式。请再按一次目标快捷键：现在无论"
        "焦点在哪个窗口（包括管理员权限的窗口）都能识别。注意：兼容模式无法屏蔽按键"
        "透传，按下的键可能同时作用于当前前台窗口。";
    table[Index(StringId::kCloudNeedsAttentionTitle)] = "VoiceStick Cloud 需要处理";
    table[Index(StringId::kCloudOpenPageQuestion)] = "是否打开 VoiceStick Cloud 页面？";

    // 提权重启
    table[Index(StringId::kRelaunchFailedTitle)] = "提权重启失败";
    table[Index(StringId::kRelaunchFailedPath)] = "无法获取程序路径，请手动右键 VoiceStick.exe 以管理员身份运行。";
    table[Index(StringId::kRelaunchFailedUac)] = "UAC 未确认或失败，请手动右键 VoiceStick.exe 以管理员身份运行。";
    table[Index(StringId::kElevationNeededTitle)] = "需提权运行 VoiceStick";
    table[Index(StringId::kElevationNeededBody)] =
        "%s 以高权限运行，语音输入被系统拦截。右键托盘 -> 以管理员身份重启后重试。";

    table[Index(StringId::kNotificationPairedTitle)] = "VoiceStick 已配对";
    table[Index(StringId::kNotificationManualPairSavedTitle)] = "VoiceStick 配对已保存";
    table[Index(StringId::kNotificationManualPairSavedBody)] = "正在等待 VS-%s 广播。";
    table[Index(StringId::kNotificationFirmwareUpdatedTitle)] = "VoiceStick 固件已更新";
    table[Index(StringId::kNotificationFirmwareUpdatedBody)] = "设备正在重启到新固件。";
    table[Index(StringId::kNotificationHomeIconDone)] = "主页图标已更新";
    table[Index(StringId::kNotificationHomeIconReset)] = "主页图标已恢复默认";
    table[Index(StringId::kNotificationAppUpdateTitle)] = "发现 VoiceStick 新版本";
    table[Index(StringId::kNotificationAppUpdateBody)] = "点击此处查看更新内容。";
    table[Index(StringId::kOverlayListening)] = "正在聆听...";
    table[Index(StringId::kOverlayThinking)] = "正在思考...";
    table[Index(StringId::kOverlayError)] = "错误";
    table[Index(StringId::kOverlayAsrError)] = "识别错误";
    table[Index(StringId::kOverlayNoSpeech)] = "未检测到语音";
    table[Index(StringId::kNotificationHotkeyConflictTitle)] = "热键注册失败";
    table[Index(StringId::kNotificationHotkeyConflictBody)] = "所选热键已被其他程序占用，请在菜单中更换其他热键。";

    // 划词添加热词
    table[Index(StringId::kSelectionHotwordButton)] = "添加到热词";
    table[Index(StringId::kSelectionHotwordAddedTitle)] = "已添加热词";
    table[Index(StringId::kSelectionHotwordAddedBody)] = "已添加到热词：";
    table[Index(StringId::kSelectionHotwordDuplicateTitle)] = "热词已存在";
    table[Index(StringId::kSelectionHotwordDuplicateBody)] = "已在热词库中：";
    table[Index(StringId::kSelectionHotwordEmptyTitle)] = "未选中文本";
    table[Index(StringId::kSelectionHotwordEmptyBody)] = "未找到可划选的文本。";
    table[Index(StringId::kSelectionHotwordTooLongTitle)] = "选区过长";
    table[Index(StringId::kSelectionHotwordTooLongBody)] = "选区过长不适合作为热词，已忽略。";
    table[Index(StringId::kSelectionHotwordInvalidTitle)] = "非法热词";
    table[Index(StringId::kSelectionHotwordInvalidBody)] =
        "选区含不支持的字符或超出热词限制，已忽略：";
    table[Index(StringId::kGatewayDeviceRoutesLabel)] = "设备路由回执：";
    table[Index(StringId::kHotwordCandidateNotifyTitle)] = "热词候选建议";
    table[Index(StringId::kHotwordCandidateNotifyBodySuffix)] =
        " 反复被精修纠正，可在设置-热词中确认加入。";
    table[Index(StringId::kSettingsHotwordCandidatesLabel)] =
        "候选热词（从精修纠错中自动挖掘，确认后才会加入）：";
    table[Index(StringId::kSettingsHotwordCandidateAddButton)] = "加入";
    table[Index(StringId::kSettingsHotwordCandidateDismissButton)] = "忽略";

    // 热词纠错（划词纠错按钮 + 纠错对话框 + 保存反馈）
    table[Index(StringId::kSelectionCorrectionButton)] = "纠错";
    table[Index(StringId::kCorrectionDialogTitle)] = "热词纠错";
    table[Index(StringId::kCorrectionWrongLabel)] = "错误文本：";
    table[Index(StringId::kCorrectionRightLabel)] = "正确文本：";
    table[Index(StringId::kCorrectionSuggestLabel)] = "AI 建议词汇（点击即保存）：";
    table[Index(StringId::kCorrectionSuggestLoading)] = "正在获取 AI 建议…";
    table[Index(StringId::kCorrectionSuggestNone)] = "（暂无建议）";
    table[Index(StringId::kCorrectionSuggestFailed)] = "AI 建议获取失败";
    table[Index(StringId::kCorrectionNoKey)] = "未配置 LLM API Key，无法提供 AI 建议";
    table[Index(StringId::kCorrectionSaveButton)] = "保存纠错";
    table[Index(StringId::kCorrectionSavedTitle)] = "纠错已保存";
    table[Index(StringId::kCorrectionSavedBody)] = "已保存纠错规则：";
    table[Index(StringId::kCorrectionEmptyTitle)] = "无纠错文本";
    table[Index(StringId::kCorrectionEmptyBody)] = "请输入正确文本。";
    table[Index(StringId::kCorrectionDuplicateBody)] = "该错误文本已有纠错规则，已更新为：";

    // 热词处理（LLM 提炼）
    table[Index(StringId::kHotwordProcessExtracting)] = "热词提炼中…";
    table[Index(StringId::kHotwordProcessAdded)] = "已添加热词：";
    table[Index(StringId::kHotwordProcessAllDuplicate)] = "没有新热词（提炼结果均已存在）";
    table[Index(StringId::kHotwordProcessEmptyResult)] = "未提炼出热词";
    table[Index(StringId::kHotwordProcessFailed)] = "热词提炼失败";
    table[Index(StringId::kHotwordProcessNoKey)] = "未配置 LLM API Key，无法提炼热词";

    // 编码器设置节
    table[Index(StringId::kSettingsSectionEncoder)] = "编码器";
    table[Index(StringId::kSettingsEncoderToArrow)] = "旋转时注入按键";
    table[Index(StringId::kSettingsEncoderRotationInvert)] = "旋转方向翻转";
    table[Index(StringId::kSettingsEncoderRotateCwKey)] = "顺时针按键";
    table[Index(StringId::kSettingsEncoderRotateCcwKey)] = "逆时针按键";
    table[Index(StringId::kSettingsEncoderRotateFastThreshold)] = "快慢阈值（格/秒）";
    table[Index(StringId::kSettingsEncoderRotateCwFastKey)] = "快速顺时针按键";
    table[Index(StringId::kSettingsEncoderRotateCcwFastKey)] = "快速逆时针按键";
    table[Index(StringId::kSettingsEncoderLedColor)] = "录音灯颜色";
    table[Index(StringId::kSettingsEncoderPressAction)] = "单击动作";
    table[Index(StringId::kSettingsEncoderDoubleClickAction)] = "双击动作";
    table[Index(StringId::kSettingsEncoderActionRecording)] = "录音";
    table[Index(StringId::kSettingsEncoderActionKey)] = "自定义按键";
    table[Index(StringId::kSettingsEncoderLedRed)] = "红";
    table[Index(StringId::kSettingsEncoderLedGreen)] = "绿";
    table[Index(StringId::kSettingsEncoderLedBlue)] = "蓝";
    table[Index(StringId::kSettingsEncoderLedYellow)] = "黄";
    table[Index(StringId::kSettingsEncoderLedPurple)] = "紫";
    table[Index(StringId::kSettingsEncoderLedCyan)] = "青";
    table[Index(StringId::kSettingsEncoderLedWhite)] = "白";
    table[Index(StringId::kSettingsEncoderLedOff)] = "关";
    table[Index(StringId::kSettingsEncoderInvalidKey)] = "编码器按键语法无效（示例：down、ctrl+z），该字段未保存。";
    table[Index(StringId::kSettingsEncoderRotateDecideWindow)] = "判定窗口（毫秒）";
    table[Index(StringId::kSettingsEncoderPressKey)] = "单击按键";
    table[Index(StringId::kSettingsEncoderDoubleClickKey)] = "双击按键";
    table[Index(StringId::kMenuEncoderSettings)] = "编码器设置…";
    table[Index(StringId::kEncoderSettingsTitle)] = "编码器设置 - VS-{0}";
    table[Index(StringId::kEncoderSettingsRestoreDefaults)] = "恢复默认";
    table[Index(StringId::kMenuInteractionSettings)] = "设备交互设置…";
    table[Index(StringId::kInteractionSettingsTitle)] = "设备交互 - VS-{0}";
    table[Index(StringId::kMenuRemoteSettings)] = "遥控器设置…";
    table[Index(StringId::kRemoteSettingsTitle)] = "遥控器设置 - RC-{0}";
    table[Index(StringId::kSettingsRemoteGainDb)] = "增益（dB，-24~24）";
    table[Index(StringId::kSettingsRemoteDoubleClickMs)] = "双击窗口（ms，200~600）";
    table[Index(StringId::kRemoteSettingsEffectiveNextConnect)] = "设置将在下次连接时生效。";
    table[Index(StringId::kMenuBatteryMonitor)] = "电池电压监测…";
    table[Index(StringId::kBatteryMonitorTitle)] = "电池电压监测 - VS-{0}";
    table[Index(StringId::kBatteryMonitorStart)] = "开始监测";
    table[Index(StringId::kBatteryMonitorStop)] = "停止";
    table[Index(StringId::kBatteryMonitorExportCsv)] = "导出 CSV…";
    table[Index(StringId::kBatteryMonitorExportPng)] = "导出 PNG…";
    table[Index(StringId::kBatteryMonitorClose)] = "关闭";
    table[Index(StringId::kBatteryMonitorStatusIdle)] =
        "空闲。点击「开始监测」启动 {0} 分钟监测（每分钟 1 个采样点）。";
    table[Index(StringId::kBatteryMonitorStatusAnchoring)] = "正在同步时间锚点…";
    table[Index(StringId::kBatteryMonitorStatusProbing)] = "正在探测日志基线…";
    table[Index(StringId::kBatteryMonitorStatusMonitoring)] =
        "监测中：第 {0}/{3} 周期，{1} 个数据点，下次采集 {2}";
    table[Index(StringId::kBatteryMonitorStatusFinished)] =
        "监测完成：共 {0} 个数据点。";
    table[Index(StringId::kBatteryMonitorStatusError)] = "已中止：{0}";
    table[Index(StringId::kBatteryMonitorWarnUsbPower)] =
        "提示：建议监测期间保持设备 USB 供电；电池供电下设备空闲约 10 分钟会自动关机。";
    table[Index(StringId::kBatteryMonitorErrProbeTimeout)] = "日志基线探测超时（设备无响应）";
    table[Index(StringId::kBatteryMonitorErrDumpTimeout)] = "电压日志导出反复超时";
    table[Index(StringId::kBatteryMonitorErrRestart)] = "设备已重启（uptime 回退）";
    table[Index(StringId::kBatteryMonitorErrDisconnected)] = "设备连接已断开";
    table[Index(StringId::kBatteryMonitorStatusWaitingReconnect)] =
        "设备已断开，等待回连后自动继续（设备端持续记录数据）";
    table[Index(StringId::kBatteryMonitorErrCleared)] = "设备端日志被清空（总长度回退）";
    table[Index(StringId::kBatteryMonitorErrSaveFailed)] = "保存失败：{0}";
    table[Index(StringId::kBatteryMonitorSavedTo)] = "已保存：";
    table[Index(StringId::kBatteryMonitorAxisTime)] = "时间（分钟）";
    table[Index(StringId::kBatteryMonitorAxisVoltage)] = "电压（mV）";
    // {0}=设备ID {1}=点数
    table[Index(StringId::kBatteryMonitorChartTitle)] = "VS-{0} 电池电压监测（{1} 点）";
    table[Index(StringId::kBatteryMonitorUsbAutoOff)] = "供电时10分钟自动关机";
    table[Index(StringId::kBatteryMonitorDevMode)] = "开发者模式";
    table[Index(StringId::kBatteryMonitorStatusIdleDev)] =
        "开发者模式已启用：监测总时长缩短为 10 分钟（默认 60 分钟），用于快速验证链路。"
        "点击「开始监测」启动。";
    // {0}=预计充满分钟数
    table[Index(StringId::kBatteryMonitorCharging)] = "充电中: {0}分钟充满";
    table[Index(StringId::kBatteryMonitorChargingAlmostFull)] = "充电中: 即将充满";
    // {0}=预计可用时长（X分钟 / X小时Y分钟）
    table[Index(StringId::kBatteryMonitorOnBattery)] = "预计可用: {0}";
    table[Index(StringId::kHotwordTrimTitle)] = "热词预算裁剪";
    table[Index(StringId::kHotwordTrimBodyPrefix)] = "热词超出单次会话直传预算，已按使用频率优先保留 ";
    table[Index(StringId::kHotwordTrimBodySuffix)] = " 个，其余本次不参与识别（明细见日志）。";
    table[Index(StringId::kMenuXiaomiKeymap)] = "按键映射…";
    table[Index(StringId::kMenuMicMode)] = "麦克风模式";
    table[Index(StringId::kStatusMicModeEnabled)] = "麦克风模式已启用";
    table[Index(StringId::kNotificationMicModeOnBody)] =
        "该设备音频已输出到系统虚拟麦克风，请在应用的麦克风设置中选择该设备（如 CABLE Output）。";
    table[Index(StringId::kNotificationMicModeOffBody)] = "该设备已恢复语音识别。";
    table[Index(StringId::kXiaomiKeymapTitle)] = "按键映射 - RC-{0}";
    table[Index(StringId::kXiaomiKeymapCurrentMapping)] = "当前映射";
    table[Index(StringId::kXiaomiKeymapNotMapped)] = "未映射（系统原生行为）";
    table[Index(StringId::kXiaomiKeymapCapture)] = "按真实键盘录入";
    table[Index(StringId::kXiaomiKeymapCapturing)] = "请按下快捷键…（Esc 取消）";
    table[Index(StringId::kXiaomiKeymapClear)] = "清除映射";
    table[Index(StringId::kXiaomiKeymapManualHint)] = "或手动输入快捷键（如 ctrl+shift+v）：";
    table[Index(StringId::kXiaomiKeymapApply)] = "应用";
    table[Index(StringId::kXiaomiKeymapInvalid)] =
        "无效的快捷键语法（如 \"ctrl+shift+v\"），映射未修改。";
    table[Index(StringId::kXiaomiKeymapMicNote)] =
        "语音键为语音输入专用。要自定义语音触发热键，请在 设置 → 微信输入法模式 中配置。";
    table[Index(StringId::kXiaomiKeymapClickHint)] = "点击照片中的任意按键";
    table[Index(StringId::kXiaomiKeymapCaptureHintTitle)] = "按键录入";
    table[Index(StringId::kXiaomiKeymapCaptureHintBody)] =
        "几秒内未检测到按键，已自动切换为兼容录入模式。请再按一次要绑定的电脑键盘按键"
        "（如 Backspace）：现在无论焦点在哪个窗口都能识别。\n"
        "注意：兼容模式无法屏蔽按键透传，按下的键可能同时作用于当前前台窗口。若仍无"
        "反应，请使用下方手动输入（例如 backspace 或 alt+left）。部分批次遥控器"
        "（RC003）的返回键事件会被 Windows 蓝牙栈丢弃、系统永远收不到，只能手动输入绑定。";
    table[Index(StringId::kXiaomiButtonPower)] = "电源键";
    table[Index(StringId::kXiaomiButtonMic)] = "麦克风键";
    table[Index(StringId::kXiaomiButtonUp)] = "上";
    table[Index(StringId::kXiaomiButtonDown)] = "下";
    table[Index(StringId::kXiaomiButtonLeft)] = "左";
    table[Index(StringId::kXiaomiButtonRight)] = "右";
    table[Index(StringId::kXiaomiButtonOk)] = "确定";
    table[Index(StringId::kXiaomiButtonBack)] = "返回";
    table[Index(StringId::kXiaomiButtonHome)] = "主页";
    table[Index(StringId::kXiaomiButtonVolumeUp)] = "音量+";
    table[Index(StringId::kXiaomiButtonVolumeDown)] = "音量-";
    table[Index(StringId::kXiaomiButtonMenu)] = "菜单键";
    table[Index(StringId::kXiaomiButtonTv)] = "TV 键";
    // 热词分区管理（分类下拉）
    table[Index(StringId::kSettingsHotwordCategory)] = "分类";
    table[Index(StringId::kSettingsHotwordCategoryDefault)] = "默认";
    table[Index(StringId::kSettingsHotwordCategoryAddButton)] = "新增分类";
    table[Index(StringId::kSettingsHotwordCategoryDeleteButton)] = "删除分类";
    table[Index(StringId::kSettingsHotwordCategoryAddTitle)] = "新增热词分类";
    table[Index(StringId::kSettingsHotwordCategoryNamePrompt)] = "分类名称：";
    table[Index(StringId::kSettingsHotwordCategoryEmptyName)] = "分类名称不能为空。";
    table[Index(StringId::kSettingsHotwordCategoryDuplicate)] = "该分类已存在。";
    table[Index(StringId::kSettingsHotwordCategoryNameTooLong)] = "分类名称过长。";
    // {0}=分类名
    table[Index(StringId::kSettingsHotwordCategoryDeleteConfirm)] =
        "确定删除分类“{0}”及其全部热词？";
    table[Index(StringId::kSettingsHotwordCategoryLastOne)] = "至少需要保留一个分类。";
    // {0}=保留数量 {1}=分类名
    table[Index(StringId::kSettingsHotwordCategoryTrimmed)] =
        "分类“{1}”超出 25 个热词上限，仅保留前 {0} 个。";
    table[Index(StringId::kSelectionHotwordCategoryFullTitle)] = "分类已满";
    table[Index(StringId::kSelectionHotwordCategoryFullBody)] =
        "当前热词分类已满（25 个），请先删除部分热词或切换分类。";
    table[Index(StringId::kSmartHotwordSwitchedBodyPrefix)] = "已切换热词库：";
    table[Index(StringId::kSmartHotwordSwitchedBodySuffix)] = "。";
    table[Index(StringId::kSmartHotwordEvictedTitle)] = "热词自动清理";
    table[Index(StringId::kSmartHotwordEvictedBodyPrefix)] = "已移除低活跃度热词：";
    table[Index(StringId::kSettingsSmartHotwordEnable)] =
        "智能热词管理（按上下文自动切换，冷词自动清理）";
    table[Index(StringId::kSettingsHotwordActivityButton)] = "活跃度…";
    table[Index(StringId::kSettingsHotwordTrayTitle)] = "热词碟";
    table[Index(StringId::kSettingsHotwordTrayRefresh)] = "刷新";
    table[Index(StringId::kSettingsHotwordTrayHintPrefix)] =
        "按活跃度自动聚合各分类热词（";
    table[Index(StringId::kSettingsHotwordTrayHintInfix)] = "/";
    table[Index(StringId::kSettingsHotwordTrayHintSuffix)] =
        "），识别时优先匹配，随使用频率动态更新";
    table[Index(StringId::kSettingsHotwordTrayEmpty)] = "暂无入碟热词";
    table[Index(StringId::kHotwordTraySourceEvicted)] = "回收池";
    table[Index(StringId::kHotwordActivityTitle)] = "热词活跃度";
    table[Index(StringId::kHotwordActivityRefreshButton)] = "刷新";
    table[Index(StringId::kHotwordActivityColWord)] = "热词";
    table[Index(StringId::kHotwordActivityColCategory)] = "分类";
    table[Index(StringId::kHotwordActivityColOrigCategory)] = "原分类";
    table[Index(StringId::kHotwordActivityColCount)] = "使用次数";
    table[Index(StringId::kHotwordActivityColScore)] = "活跃度";
    table[Index(StringId::kHotwordActivityColDaysSinceUse)] = "闲置天数";
    table[Index(StringId::kHotwordActivityColEvictedDays)] = "逐出天数";
    table[Index(StringId::kHotwordActivityClearPoolButton)] = "清空回收池";
    table[Index(StringId::kHotwordActivityClearConfirmTitle)] = "清空回收池";
    table[Index(StringId::kHotwordActivityClearConfirmBodyPrefix)] = "回收池中的 ";
    table[Index(StringId::kHotwordActivityClearConfirmBodySuffix)] =
        " 个词将被全部删除，确定吗？";
    table[Index(StringId::kHotwordActivityActiveCategoryLabel)] = "活跃分类：";
    table[Index(StringId::kHotwordActivityStatusMonitoring)] = "监控中";
    table[Index(StringId::kHotwordActivityStatusNormal)] = "正常";
    table[Index(StringId::kHotwordActivityEvictedGroup)] = "回收池（活跃度回升自动回归）";
    table[Index(StringId::kXiaomiHidTapToggleLabel)] =
        "增强按键识别（返回 / 音量键）——需要管理员授权";
    table[Index(StringId::kXiaomiHidTapHint)] =
        "启用 Windows 蓝牙栈会丢弃的三个按键（返回 / 音量+ / 音量-），通过注入系统"
        " HID 宿主的辅助组件实现。遥控器重连或应用更新后需重新授权。";
    table[Index(StringId::kXiaomiHidTapStateDisabled)] = "增强按键识别：未启用";
    table[Index(StringId::kXiaomiGatewayRepeatLabel)] = "长按连发间隔";
    table[Index(StringId::kXiaomiHidTapStateNoHost)] =
        "增强按键识别：等待遥控器连接";
    table[Index(StringId::kXiaomiHidTapStatePending)] =
        "增强按键识别：等待管理员授权…";
    table[Index(StringId::kXiaomiHidTapStateConnected)] =
        "增强按键识别：工作正常";
    table[Index(StringId::kXiaomiHidTapStateStale)] =
        "增强按键识别：连接异常，请重新连接遥控器";
    table[Index(StringId::kSettingsLocalRefineEnable)] =
        "本地文本精修（过滤口水词）";
    table[Index(StringId::kSettingsLocalRefineModelOk)] =
        "✓ 精修模型就绪（已找到 Qwen3 GGUF）";
    table[Index(StringId::kSettingsLocalRefineModelMissing)] =
        "✗ 未找到精修模型，将退化为规则级清理";
    table[Index(StringId::kSettingsLocalRefinePrompt)] = "本地精修提示词";
    table[Index(StringId::kSettingsLocalRefineCrossTurn)] =
        "跨轮上下文纠错（Qwen3-4B）";
    table[Index(StringId::kSettingsLocalRefineCrossTurnOk)] =
        "✓ 跨轮纠错模型就绪（Qwen3-4B）";
    table[Index(StringId::kSettingsLocalRefineCrossTurnDegraded)] =
        "△ 未找到 Qwen3-4B，跨轮纠错降级 1.7B（纠正能力弱）";
    table[Index(StringId::kSelectionHotwordCorrectButton)] = "✎ 纠错";
    table[Index(StringId::kSelectionCorrectionTitle)] = "纠错";
    table[Index(StringId::kSelectionCorrectionWrongLabel)] = "识别错误：";
    table[Index(StringId::kSelectionCorrectionCandidatesLabel)] = "候选（点击选用）：";
    table[Index(StringId::kSelectionCorrectionLoading)] = "正在生成候选…";
    table[Index(StringId::kSelectionCorrectionNoCandidates)] =
        "无候选，请在下方输入正确词";
    table[Index(StringId::kSelectionCorrectionManualLabel)] = "正确词：";
    table[Index(StringId::kLicenseSectionTitle)] = "授权";
    table[Index(StringId::kLicenseStatusTrial)] = "试用剩余 %d 天";
    table[Index(StringId::kLicenseStatusActive)] = "已授权至 %s";
    table[Index(StringId::kLicenseStatusPerpetual)] = "已授权（买断）";
    table[Index(StringId::kLicenseStatusExpired)] = "授权已到期，请购买续期";
    table[Index(StringId::kLicenseActivateButton)] = "激活…";
    table[Index(StringId::kLicenseActivatePrompt)] = "请输入授权码：";
    table[Index(StringId::kLicenseActivateSuccess)] = "激活成功";
    table[Index(StringId::kLicenseActivateFailFormat)] = "授权码格式无效";
    table[Index(StringId::kLicenseActivateFailBinding)] = "该授权码绑定了其他设备/电脑";
    table[Index(StringId::kLicenseActivateFailExpired)] = "该授权码已过期";
    table[Index(StringId::kLicenseDeviceRequired)] = "请先连接已配对的语音设备";
    table[Index(StringId::kLicenseLocalBlocked)] = "本地语音识别需要有效授权（试用已到期）";
    table[Index(StringId::kStaleSessionTitle)] = "语音输入需要重新配对";
    table[Index(StringId::kStaleSessionBody)] =
        "蓝牙会话已失效，语音输入暂时不可用。请打开 Windows 蓝牙设置，删除本 VoiceStick "
        "设备后重新添加并等待应用自动连接。期间遥控器按键不受影响。";
    table[Index(StringId::kPairOsBondOptionalFailed)] =
        "Windows 蓝牙配对未完成，遥控器按键可能无法进入本机；语音输入仍可用。若按键无反应，"
        "请在 Windows 蓝牙设置中删除本设备后重新添加。";
    table[Index(StringId::kVoiceEditSectionTitle)] = "语音编辑";
    table[Index(StringId::kVoiceEditEnable)] =
        "启用语音编辑指令（说\"删除最后两个字\"、\"撤销\"等直接编辑刚输入的文本）";
    table[Index(StringId::kVoiceEditDefaultChars)] = "单独说\"删除\"时删除的字数";
    table[Index(StringId::kVoiceEditHintRuntime)] =
        "「替换/删除X」默认搜索整个输入框（刚说的内容优先）；多处匹配会追问第几个；说「撤销」可还原上一次语音修改。";
    table[Index(StringId::kVoiceEditHintMode)] = "字幕 / 第三方输入法模式不支持。";
    table[Index(StringId::kVoiceEditDeletedChars)] = "已删除 %d 个字";
    table[Index(StringId::kVoiceEditDeletedSentence)] = "已删除最后一句";
    table[Index(StringId::kVoiceEditDeletedSentences)] = "已删除最后 %d 句";
    table[Index(StringId::kVoiceEditDeletedAll)] = "已删除本次输入";
    table[Index(StringId::kVoiceEditNoTarget)] = "没有可删除的语音输入";
    table[Index(StringId::kVoiceEditWrongWindow)] = "前台窗口已变化，未删除；删除手打内容请先选中";
    table[Index(StringId::kVoiceEditElevated)] = "目标窗口权限较高，无法删除";
    table[Index(StringId::kVoiceEditCursorMoved)] = "光标位置已变化，未删除";
    table[Index(StringId::kVoiceEditSelectionActive)] = "请先取消选中";
    table[Index(StringId::kVoiceEditPassword)] = "密码框中不支持语音删除";
    table[Index(StringId::kVoiceEditTextChanged)] = "刚才的输入已被修改，未删除";
    table[Index(StringId::kVoiceEditUnverifiedExpired)] = "已超过可校验时间，未删除";
    table[Index(StringId::kVoiceEditUnreadable)] = "当前应用无法校验光标，未删除";
    table[Index(StringId::kVoiceTargetedDeleted)] = "已删除 %d 个字";
    table[Index(StringId::kVoiceTargetedReplaced)] = "已替换 %d 个字";
    table[Index(StringId::kVoiceTargetedNotFound)] = "刚才的输入里没有找到该内容，未修改";
    table[Index(StringId::kVoiceTargetedAmbiguous)] = "找到多处匹配，请说明第一个还是最后一个";
    table[Index(StringId::kVoiceTargetedInvalid)] = "指令不完整，未修改";
    table[Index(StringId::kVoiceTargetedTextChanged)] = "语音输入内容已变化，未修改";
    table[Index(StringId::kVoiceTargetedUnconfirmed)] = "修改结果未能确认，请检查输入框";
    table[Index(StringId::kVoiceEditDeleteAllNotSupported)] =
        "不支持删除全部内容，请手动清空";
    table[Index(StringId::kVoiceEditAnchorAmbiguous)] =
        "刚才的输入在文本里出现多次，请把光标移到它旁边再试";
    table[Index(StringId::kVoiceEditCaretMoveFailed)] =
        "无法把光标移到刚才输入的末尾，请手动移过去再试";
    table[Index(StringId::kVoiceEditFieldTooLong)] =
        "输入框文字过长，无法在整个输入框里修改";
    table[Index(StringId::kVoiceTargetedOrdinalRange)] = "只有 %d 处，请说第 1 到第 %d 个";
    table[Index(StringId::kVoiceTargetedClarifyPrompt)] =
        "找到 %d 处“%s”，请说第几个（如“第二个”）";
    table[Index(StringId::kVoiceTargetedClarifyCancelled)] = "已取消修改";
    table[Index(StringId::kVoiceTargetedClarifyChanged)] = "文本已变化，请重新说修改指令";
    table[Index(StringId::kVoiceTargetedUndoOk)] = "已撤销修改";
    table[Index(StringId::kVoiceTargetedUndoChanged)] = "文本已变化，无法撤销";
    table[Index(StringId::kPasteElevated)] = "目标窗口权限较高，无法输入；请以管理员身份运行 VoiceStick";
    table[Index(StringId::kSettingsLocalMicModel)] = "识别模型";
    table[Index(StringId::kSettingsLocalModelSenseVoice)] = "SenseVoice（多语种自动）";
    table[Index(StringId::kSettingsLocalModelCohere)] = "Cohere Transcribe 2.0 Nano（多语种自动）";
    table[Index(StringId::kModelDownloadAsrItemCohere)] =
        "语音识别模型（必选，约 660 MB）";
    table[Index(StringId::kVoiceEditDeletedSelection)] = "已删除选中的内容";
    table[Index(StringId::kVoiceWinCommandCopy)] = "已发送复制";
    table[Index(StringId::kVoiceWinCommandPaste)] = "已发送粘贴";
    table[Index(StringId::kVoiceWinCommandCut)] = "已发送剪切";
    table[Index(StringId::kSettingsTencentEngine)] = "腾讯引擎模型";
    table[Index(StringId::kSettingsTencentEngineHint)] =
        "默认 Hy-ASR（大模型）识别最准，但上行裸 PCM（流量约为 Opus 的 8 倍），且需在腾讯云"
        "控制台开通大模型实时识别；被服务端拒绝时自动回退 16k_zh。16k_zh / 16k_zh_en 上行 "
        "Opus。其他引擎名请在 config.toml 的 tencent_engine_model_type 里改。";
    table[Index(StringId::kSettingsTencentEngineHy)] =
        "Hy-ASR（默认，大模型 2.0，上行 PCM）";
    table[Index(StringId::kSettingsTencentEngine16kZh)] =
        "16k_zh（通用引擎，上行 Opus）";
    table[Index(StringId::kSettingsTencentEngine16kZhEn)] =
        "16k_zh_en（大模型 1.0：普/粤/英/方言）";
    table[Index(StringId::kSettingsTencentEngineUnset)] = "（未设置）";
    table[Index(StringId::kMenuFeedback)] = "我要反馈…";
    table[Index(StringId::kFeedbackTitle)] = "我要反馈";
    table[Index(StringId::kFeedbackPrompt)] = "请描述遇到的问题或建议：";
    table[Index(StringId::kFeedbackPrivacy)] =
        "将随附应用/固件版本和设备编号，不包含语音或识别文本。";
    table[Index(StringId::kFeedbackSubmit)] = "提交";
    table[Index(StringId::kFeedbackSubmitting)] = "正在提交反馈…";
    table[Index(StringId::kFeedbackEmpty)] = "请先输入反馈内容。";
    table[Index(StringId::kFeedbackSuccess)] = "反馈已提交，感谢您的反馈！";
    table[Index(StringId::kFeedbackFailed)] = "反馈提交失败，请稍后重试。";
    table[Index(StringId::kVoiceEnterCommandSent)] = "已发送回车";
    return table;
}

constexpr StringTable kEnglish = EnglishStrings();
constexpr StringTable kChinese = ChineseStrings();

std::wstring Utf16FromUtf8(std::string_view text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

} // namespace

std::string Tr(StringId id, UiLanguage language) {
    const auto index = Index(id);
    const auto& table = language == UiLanguage::kSimplifiedChinese ? kChinese : kEnglish;
    if (index < table.size() && !table[index].empty()) {
        return std::string(table[index]);
    }
    if (index < kEnglish.size()) return std::string(kEnglish[index]);
    return {};
}

std::wstring TrW(StringId id, UiLanguage language) {
    return Utf16FromUtf8(Tr(id, language));
}

std::string BatteryStatusText(int level_percent, bool charging, bool usb_powered, UiLanguage language) {
    std::string text = std::to_string(level_percent) + "%";
    if (charging) {
        text += language == UiLanguage::kSimplifiedChinese ? "，充电中" : ", charging";
    } else if (usb_powered) {
        text += language == UiLanguage::kSimplifiedChinese ? "，外接电源" : ", plugged in";
    }
    return text;
}

std::wstring DeviceTitleWithBattery(const std::wstring& title,
                                    int level_percent,
                                    bool charging,
                                    bool usb_powered,
                                    UiLanguage language) {
    return title + L" (" + Utf16FromUtf8(BatteryStatusText(level_percent, charging, usb_powered, language)) + L")";
}

bool LocalizationTablesAreComplete() {
    for (std::size_t i = 0; i < kStringCount; ++i) {
        if (kEnglish[i].empty() || kChinese[i].empty()) return false;
    }
    return true;
}

} // namespace voicestick
