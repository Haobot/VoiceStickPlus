#pragma once

#include "air_mouse_kin.h"
#include "app_config.h"
#include "asr_protocol.h"
#include "audio_enhancer.h"
#include "audio_opus_decoder.h"
#include "audio_opus_encoder.h"
#include "ble_protocol.h"
#include "clipboard_field_reader.h"
#include "remote_desktop_field_probe.h"
#include "correction_pairs.h"
#include "session_history.h"
#include "default_audio_device_controller.h"
#include "debug_audio_recorder.h"
#include "device_switch_state.h"
#include "encoder_speed.h"
#include "firmware_manifest.h"
#include "focus_text_reader.h"
#include "hotword_activity.h"
#include "hotword_candidate_miner.h"
#include "hotword_context.h"
#include "hotword_selector.h"
#include "key_spec.h"
#include "llm_translation_client.h"
#include "llm_refinement_client.h"
#include "local_refinement_client.h"
#include "mic_capture.h"
#include "ogg_opus_muxer.h"
#include "pcm_ring_buffer.h"
#include "virtual_mic_renderer.h"
#include "voice_targeted_edit.h"
#include "voice_targeted_domain.h"
#include "wasapi_virtual_mic_renderer.h"
#include "wechat_input_method_hotkey.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace voicestick {

enum class RemoteButtonAction {
    kDown,
    kUp,
};

struct ConnectedDevice {
    std::string id;
    std::string name;
    // 设备类标识（kHardwareXiaomiRemote2Pro 等；StickS3 在拿到 device_info 前为空）。
    std::string hardware;

    bool operator==(const ConnectedDevice& other) const = default;
};

struct DeviceInfo {
    std::string device_id;
    std::string hardware;
    std::string firmware_version;
    // MiniEncoderC 编码器是否在线（来自 encoder_status 事件）。
    // 默认 true：老固件/尚未收到 encoder_status 时保持编码器设置可见，避免误隐藏。
    bool encoder_present = true;
    // 固件是否处于网关模式（来自 gateway_status 事件）。默认 false=未知：
    // 老固件不上报该事件，此时不得抑制直连遥控器 ATVV（见
    // Doc/Plan/xiaomi-gateway-direct-atvv-suppression.md）。
    bool gateway_mode = false;
};

struct FirmwareUpdateProgress {
    int written_bytes = 0;
    int total_bytes = 0;
    bool is_device_confirmed = false;
};

class BleCentral {
public:
    virtual ~BleCentral() = default;
    virtual void Start() = 0;
    virtual void UpdatePairedDeviceIds(const std::vector<std::string>& ids) = 0;
    virtual void ConnectPairedDevice(const std::string& device_id,
                                     std::uint64_t bluetooth_address,
                                     BluetoothAddressKind address_kind,
                                     const std::string& name,
                                     DeviceClass device_class) = 0;
    virtual void SendUiState(const std::string& state,
                               const std::string& text,
                               const std::optional<std::string>& device_id) = 0;
    virtual void SendInteractionMode(InteractionMode mode,
                                     const std::optional<std::string>& device_id) = 0;
    virtual void SendShowImuDebug(bool enabled,
                                  const std::optional<std::string>& device_id) = 0;
    // D9：桌面端协议版本上报（proto_negotiate，见 protocol.md「Protocol version &
    // negotiation」）；设备恒以 proto_info 应答，出界即双方告警。
    virtual void SendProtoNegotiate(const std::optional<std::string>& device_id) = 0;
    virtual void SendTapEnabled(bool enabled,
                                const std::optional<std::string>& device_id) = 0;
    virtual void SendTapSensitivity(int level,
                                    const std::optional<std::string>& device_id) = 0;
    // 编码器录音灯颜色（预设名 red/green/.../off）：固件侧 NVS 持久化，录音亮灯时使用。
    virtual void SendEncoderLedColor(const std::string& color,
                                     const std::optional<std::string>& device_id) = 0;
    // 编码器录音门控：enabled=false 时固件对编码器按下只发按键事件不启动录音
    // （桌面端把单击配为自定义按键时下发 false，从 encoder_press_action 派生）。
    virtual void SendEncoderRecordingGate(bool enabled,
                                          const std::optional<std::string>& device_id) = 0;
    // 网关按键路由（P1 隧道融合）：key 为固件协议键名，software=true 设软件路由
    //（gateway_key 事件上报桌面端）、false 恢复 HOGP 直通。仅对 StickS3 设备生效。
    virtual void SendGatewayKeymapSet(const std::string& key, bool software,
                                      const std::optional<std::string>& device_id) = 0;
    // D10b：拉取当前路由表——回执经 gateway_keymap 分片回流，coordinator 攒全表。
    virtual void SendGatewayKeymapGet(const std::optional<std::string>& device_id) = 0;
    // Wi-Fi 配网 + Wi-Fi OTA（protocol.md「Wi-Fi Provisioning & COS OTA」）：凭据只在
    // 内存拼进 control_rx 的 wifi_provision JSON，由调用方保证不写日志。
    virtual void SendWifiProvision(const std::string& ssid, const std::string& password,
                                   const std::optional<std::string>& device_id) = 0;
    virtual void SendWifiOta(const std::string& manifest_url,
                             const std::optional<std::string>& device_id) = 0;
    // 原始控制帧下发（调试/自动化入口，见 cmd_line.h --control）。
    virtual void SendRawControl(const std::string& json,
                                const std::optional<std::string>& device_id) = 0;
    // 开关体感鼠标模式：enabled=true 时固件校准陀螺仪零偏并开始上报 motion 帧。
    virtual void SendAirMouseEnabled(bool enabled,
                                     const std::optional<std::string>& device_id) = 0;
    virtual void SendImuWakeSensitivity(int threshold_lsb,
                                        const std::optional<std::string>& device_id) = 0;
    virtual void RequestBatteryStatus(const std::optional<std::string>& device_id) = 0;
    // 电池电压监测：向指定设备转发 power_log 控制命令（BleProtocol::PowerLog*Payload
    // 产物，dump/time_anchor）。默认空实现，测试 Fake 无需覆盖。
    virtual void SendPowerLogCommand(const std::string& device_id, ByteVector payload) {}
    // 运行时主页图标替换（Windows 托盘「更换设备图标」）：把 VSI1 blob 推送到设备
    //（home_icon_begin → ota_rx 裸写分块 → home_icon_end，等 home_icon_status 回执）。
    // 默认空实现，测试 Fake 无需覆盖。
    virtual void SendHomeIcon(const std::string& device_id, ByteVector blob,
                              std::function<void(bool, std::string)> completion) {}
    // 恢复默认主页图标（home_icon_reset 控制帧 + 回执）。默认空实现。
    virtual void SendHomeIconReset(const std::string& device_id,
                                   std::function<void(bool, std::string)> completion) {}
    virtual void SendRemoteButton(RemoteButtonAction action,
                                  const std::string& button,
                                  const std::optional<std::string>& device_id,
                                  std::uint32_t request_id) = 0;
    virtual void UpdateFirmware(ByteVector image,
                                const std::string& device_id,
                                std::function<void(FirmwareUpdateProgress)> progress,
                                std::function<void(bool, std::string)> completion) = 0;
    virtual void CancelFirmwareUpdate() = 0;
    virtual bool IsConnected(const std::string& device_id) const = 0;
    virtual void CancelPendingConnect(const std::string& device_id) {}
    virtual void Shutdown() {}

    std::function<void(std::vector<ConnectedDevice>)> on_connection_change;
    std::function<void(std::string, std::string)> on_connection_error;
    std::function<void(std::string)> on_scan_error;
    std::function<void(std::string, StateEvent)> on_state_event;
    std::function<void(std::string, AudioFrame)> on_audio_frame;
    // 体感鼠标运动帧回调：(device_id, MotionEvent)。
    std::function<void(std::string, MotionEvent)> on_motion_event;
    // power_log 导出分片回调：(device_id, fragment)。UI 线程派发，电池电压监测窗口消费。
    std::function<void(std::string, PowerLogFragment)> on_power_log_fragment;
    // 供电态（USB）自动关机开关状态回调：(device_id, usb_auto_off)。UI 线程派发。
    std::function<void(std::string, bool)> on_power_mgmt_state;
    // 僵尸会话自愈失败回调：(device_id)。心跳或连接期活性证明发现链路仍报
    // Connected 却零入站——订阅与写入全部「假成功」但设备侧从未登记（state_sub=0），
    // 录音必然被拒。BleCentralWin 会先自行按地址重连（A）与全量修复（B）；只有两级
    // 都用满仍失败才回调此处，提示用户到系统蓝牙设置删除并重新配对。
    // UI 线程派发，同一设备在一次会话内只报一次。
    std::function<void(std::string)> on_session_zombie;
};

class AsrClient {
public:
    virtual ~AsrClient() = default;
    virtual bool Start(AsrSessionOptions options = {}) = 0;
    virtual void SendOggOpusChunk(std::span<const std::uint8_t> data, bool is_last) = 0;
    virtual void Cancel() = 0;
    virtual std::string LastStartError() const { return {}; }
    // 系统休眠/恢复后调用：标记底层 WebSocket 已失效，下次 Start 强制重新握手。
    // 默认空实现--仅保活长连接的子类（AsrClientWin）需覆盖。
    virtual void InvalidateConnection() {}

    std::function<void(std::string)> on_partial;
    std::function<void(AsrSegment)> on_segment;
    std::function<void(std::string)> on_final;
    std::function<void(std::string)> on_error;
    std::function<void(std::string, std::string)> on_upgrade_url;
};

class VoiceStickUi {
public:
    virtual ~VoiceStickUi() = default;
    virtual void SetStatus(const std::string& status) = 0;
    virtual void SetConnectedDevices(const std::vector<ConnectedDevice>& devices) = 0;
    virtual void SetDeviceInfo(const DeviceInfo& info) = 0;
    // 编码器在线状态（encoder_status 事件）：驱动设置对话框编码器区块显隐。
    virtual void SetDeviceEncoderPresent(const std::string& device_id, bool present) = 0;
    // 网关模式上报（gateway_status）：网关模式下不得直连遥控器 ATVV。
    virtual void SetDeviceGatewayMode(const std::string& device_id, bool gateway) = 0;
    // D10b：完整路由回执到达（gateway_keymap 分片攒全表）——现开的键位映射对话框
    // 据此回显设备侧真实路由表。默认空实现保护既有实现者。
    virtual void OnGatewayKeymapReport(
        const std::vector<StateEvent::KeyRoute>&) {}
    virtual void SetDeviceBattery(const std::string& device_id, int level_percent,
                                   bool charging, bool usb_powered) = 0;
    virtual void SetFirmwareInfo(const std::map<std::string, DeviceFirmwareInfo>& info_by_device_id) = 0;
    virtual void SetPairingError(const std::string& device_id, const std::string& message) = 0;
    virtual void ShowFirmwareUpdatePrompt(const std::string& device_id,
                                          const std::string& current_version,
                                          const std::string& latest_version,
                                          bool is_below_minimum) = 0;
    virtual void SetPairedDeviceIds(const std::vector<std::string>& ids) = 0;
    virtual void SetHasRecoverableInput(bool has_recoverable_input) = 0;
    virtual void ShowListening(const std::optional<std::string>& device_id) = 0;
    virtual void ShowPartial(const std::string& text, const std::optional<std::string>& device_id) = 0;
    // 流式精修追加：与 ShowPartial 类似但不触发文字滚动过渡动画，供流式 token 高频追加使用。
    virtual void AppendPartial(const std::string& text, const std::optional<std::string>& device_id) = 0;
    // 进入精修态：切到 kRefining 模式并立即显示 ASR 原文（带闪烁光标），让用户在 LLM
    // 首 token 到达前就能看到识别结果，消除"卡住空白"感。精修流式 token 随后经 AppendPartial 覆盖。
    virtual void ShowRefining(const std::string& text, const std::optional<std::string>& device_id) = 0;
    virtual void ShowFinalCountdown(const std::string& text,
                                    const std::optional<std::string>& device_id,
                                    std::function<void()> on_complete) = 0;
    virtual void ShowPausedFinal(const std::string& text, const std::optional<std::string>& device_id) = 0;
    virtual void ShowError(const std::string& text,
                           const std::optional<std::string>& device_id,
                           std::function<void()> on_complete) = 0;
    virtual void ShowCloudUpgrade(const std::string& message,
                                  const std::string& url,
                                  const std::optional<std::string>& device_id) = 0;
    virtual void HideOverlay(std::function<void()> on_hidden = {}) = 0;
    virtual void ShowSubtitle(const std::string& text,
                              const std::string& device_id,
                              OverlayThemeColor color) = 0;
    virtual void HideSubtitles() = 0;
    virtual void ShowNotification(const std::string& title, const std::string& body) = 0;
    // 固件更新托盘气泡（周期检查/连接后发现已连接设备固件落后时）：
    // 与 ShowFirmwareUpdatePrompt（配对后模态询问）互补，不打断当前操作。
    // 默认空实现便于测试与轻量 UI 接入。
    virtual void ShowFirmwareUpdateBalloon(const std::string& device_id,
                                           const std::string& current_version,
                                           const std::string& latest_version,
                                           bool is_below_minimum) {}
    // 悬浮窗临时消息（duration_ms 后自动隐藏）：托盘气球可能被系统勿扰/通知设置
    // 静默拦截且无返回值可查，需要用户必现的提示（如热词候选建议）走这条。
    // 实现方负责：会话活跃（浮窗被状态机占用）时回退托盘气泡、UI 线程封送。
    virtual void ShowTimedMessage(const std::string& message, int duration_ms) = 0;
    // 语音「我要反馈」唤醒：raw_content 已去掉唤醒词、保留整段口述原文。
    // 外壳负责用现有 LLM 配置梳理摘要并预填反馈窗口输入框（失败回退原文）。
    // 默认空实现保护既有 Fake/轻量 UI。
    virtual void ShowFeedbackDraft(const std::string& raw_content,
                                   const std::string& device_id) {
        (void)raw_content;
        (void)device_id;
    }
};

class InputInjector {
public:
    virtual ~InputInjector() = default;
    virtual void Paste(const std::string& text, bool press_enter) = 0;
    // 全选粘贴整框替换：写剪贴板 text → Ctrl+A → Ctrl+V → 还原剪贴板快照
    // （targeted 整框替换兜底；Ctrl+A 语义固定=全选，无光标算术无错位）。
    virtual void ReplaceAllWithPaste(const std::string& text) = 0;
    virtual void SendEnter() = 0;
    // 注入一次下方向键，用于敲击手势在候选/选项间向下切换。
    virtual void SendArrowDown() = 0;
    // 注入一次上方向键，用于编码器逆时针旋转在候选/选项间向上切换。
    virtual void SendArrowUp() = 0;
    // 注入一次按键组合：修饰键按下 → 主键（带 scan code）→ 逆序全释放。
    // 单键（无修饰键）退化为一次按键。供编码器自定义按键动作使用。
    virtual void SendKeyCombo(const KeySpec& spec) = 0;
    // 体感鼠标：相对移动光标 (dx 右为正, dy 下为正)。
    virtual void MoveMouse(int dx, int dy) = 0;
    // 体感鼠标：模拟鼠标左键单击（按下+抬起）。
    virtual void ClickLeftButton() = 0;
};

// 探测前台窗口所属进程是否高于本进程完整性。高权限前台时 SendInput 注入会被 UIPI 静默丢弃，
// 协调器据此提醒用户提权运行。接口在 core，平台实现（Win32 OpenProcess）由外壳注入。
class IForegroundProcessProbe {
public:
    virtual ~IForegroundProcessProbe() = default;
    // 前台进程高于本进程完整性时返回 true，并填入其可执行文件名（如 "Weixin.exe"）供提醒文案。
    virtual bool IsForegroundHigherIntegrity(std::wstring& process_name) = 0;
    // 语音编辑（Doc/Plan/voice-edit-commands.md §6.1/§6.2）：前台窗口身份。
    // 默认实现返回 0 / 空——既有测试 Fake 无需改动；语音编辑在缺失时 fail-closed
    //（L0 判前台窗口不一致 → 不注入任何按键）。Win32 实现由外壳注入。
    virtual std::uintptr_t ForegroundWindow() { return 0; }
    virtual std::string ForegroundProcessName() { return {}; }
};

// 热词活跃度快照 HotwordActivitySnapshot 定义在 hotword_activity.h。

class VoiceStickCoordinator {
public:
    VoiceStickCoordinator(AppConfig config,
                          std::unique_ptr<BleCentral> ble,
                          std::unique_ptr<AsrClient> asr,
                          VoiceStickUi* ui,
                          InputInjector* input_injector,
                          std::function<std::unique_ptr<AsrClient>(const AppConfig&)> asr_factory = {},
                          std::function<std::unique_ptr<IVirtualMicRenderer>(const IVirtualMicRenderer::Options&)> wechat_renderer_factory = {},
                          std::function<std::unique_ptr<IWechatInputMethodHotkey>(const std::string&)> wechat_hotkey_factory = {},
                          std::function<std::unique_ptr<IDefaultAudioDeviceController>()> wechat_device_switcher_factory = {},
                          std::filesystem::path device_switch_state_path = {},
                          std::chrono::milliseconds recording_hard_timeout = kRecordingHardTimeout,
                          std::chrono::milliseconds finalizing_timeout = kFinalizingWatchdogTimeout,
                          std::chrono::milliseconds audio_stall_timeout = kAudioStallTimeout);
    ~VoiceStickCoordinator();

    void Start();
    void Shutdown();
    // 注入前台进程完整性探测实现。未注入（nullptr）时跳过 UIPI 提权提醒。须在 Start 前调用。
    // 语音编辑（Doc/Plan/voice-edit-commands.md）复用同一探针的 ForegroundWindow /
    // ForegroundProcessName 做 L0 前台窗口一致性校验；未注入时语音编辑 fail-closed。
    void SetForegroundProbe(std::unique_ptr<IForegroundProcessProbe> probe);
    // 注入焦点输入框读取实现（UIA TextPattern，须在 UI 线程/COM STA 调用；测试注入
    // Fake）。未注入时 L1 不可验证，按 verify_mode 走 auto 短窗/拒绝。须在 Start 前调用。
    void SetFocusTextReader(std::unique_ptr<IFocusTextReader> reader);
    // 注入 targeted 编辑平台出口（UIA TextRange 精确选区 + 读回 + 末尾光标；测试注入
    // Fake）。未注入时 targeted 一律按不可验证拒绝（targeted 恒 verified，严禁盲改）。
    void SetTargetedFieldEditor(std::unique_ptr<ITargetedFieldEditor> editor);
    // 注入剪贴板回读通道（微信 4.x MMUI 等不暴露 UIA TextPattern 的自绘编辑框
    // 兜底读通道；测试注入 Fake）。未注入 = 不启用（UIA 不可用时直接拒绝，既有
    // 行为逐字节不变）。须在 Start 前调用。设计见
    // Doc/Plan/wechat-clipboard-readback.md。
    void SetClipboardFieldReader(std::unique_ptr<IClipboardFieldReader> reader);
    // 2026-12-24：ToDesk 等远控窗口字段探针（外壳注入；UIA 读不到被控端字段时
    // 用 Ctrl+C / Ctrl+A / Ctrl+C / Ctrl+End + 剪贴板读回）。须在 Start 前调用。
    void SetRemoteDesktopFieldProbe(std::unique_ptr<IRemoteDesktopFieldProbe> probe);
    // 注入本机麦克风模式运行件（local-mic 会话，须在 Start 前调用，对齐
    // SetForegroundProbe 的注入模式）：采集器 + 本地 ASR 客户端。二者缺一或
    // config [local_asr] enabled=false 时按住说话热键完全旁路。
    void SetLocalMicRuntime(std::unique_ptr<IMicCapture> capture,
                            std::unique_ptr<AsrClient> local_asr);
    // 本地引擎授权闸（app shell 注入；空 = 放行，默认空不影响既有行为）：
    // 会话将路由本地引擎（local-mic 或 [local_asr].enabled 的设备会话）且闸返回
    // false 时，通知用户并放弃本次会话。见 Doc/Plan/offline-license-activation.md。
    void SetLicenseGate(std::function<bool()> allow_local_asr);
    // P0-3：UI 线程封送器（app shell 注入；空 = 在当前线程同步执行，测试保持原行为）。
    // ASR / 精修 / 翻译的完成回调从各自 worker 线程到达，必须先回到 UI 线程再进入
    // 状态机，否则会与 UI 线程并发读写 pending_paste_state_ / active_session_id_ /
    // buffered_ogg_chunks_ / subtitle_cycles_ 等字段（数据竞争 = UB）。
    // 见 Doc/Plan/architecture-review-and-optimization-2026-09-22.md P0-3。
    void SetUiDispatcher(std::function<void(std::function<void()>)> dispatcher);
    // 方案 A 停止宽限：keyup 先于采集停止发出后，保留音频流至多这么久再停采
    // （模拟物理松开时麦克风仍在供电的语义，WeType finalize/commit 依赖）。
    // 须在 Start 前调用；测试注入 0 以免拖慢单测，生产默认见成员定义。
    void SetWechatStopAudioGrace(std::chrono::milliseconds grace) {
        wechat_stop_audio_grace_ = grace;
    }
    // 点按折叠（click/hold）按住流自动松开延迟：按住只为满足 WeType 长按检测
    // 弹框，面板弹出后必须松开——持续 repeats 会让任何关闭动作（鼠标 detach/VAD
    // 收尾/超时）被下一个 keydown 立即重新弹开面板（「浮窗点关又弹出」真机复验）；
    // 松开后会话仍存活，文字提交由停止击的「新按住提交」保证，不依赖松开时机。
    // 须在 Start 前调用；测试注入 0 或长值以免干扰计数。
    void SetWechatClickHoldRelease(std::chrono::milliseconds delay) {
        wechat_click_hold_release_ = delay;
    }
    // 点按折叠停止击的 detach 点击延迟/间隔（见 SetWechatDetachClickDelay）。
    // 生产 1500ms：detach 从请求到完成约 1.8s，按此间隔连点两次（末次加倍等待）
    // 保证浮窗关闭（2026-09-12 真机复验）。须在 Start 前调用；测试注入 0。
    void SetWechatDetachClickDelay(std::chrono::milliseconds delay) {
        wechat_detach_click_delay_ = delay;
    }
    // 注入本地文本精修客户端（本地识别会话的 final 文本走 L1 规则 → L2 本地
    // LLM → L3 守卫三层防御，内部逐层回退，Doc/Plan/local-text-refinement.md）。
    // nullptr 允许：本地会话退化为纯规则精修。与 SetLocalMicRuntime 同为外壳
    // 注入件；config [local_asr] refine_enabled=false 时外壳不注入。
    void SetLocalRefiner(std::unique_ptr<LocalRefinementClient> refiner);
    // 划词纠错候选生成（S1）：委托本地精修客户端（引擎互斥内与精修串行）。
    // hotwords 注入候选 prompt（触类旁通）。refiner 未注入回调 (false, {})，
    // 调用方退化为纯手输。
    void GenerateCorrectionCandidates(
        const std::string& wrong_text, const std::string& context_text,
        const std::vector<std::string>& hotwords,
        LocalRefinementClient::CandidatesComplete on_done);
    // 最近跨轮精修上文（划词纠错候选生成的上下文源，空串=无上文）。
    std::string RecentRefineContextText() const;
    // 按住说话热键按下（外壳 LL 钩子转发）：以 kLocalMicDeviceId 建立主会话并
    // 启动采集。释放：停采（join 采集线程）、尾帧补零冲刷、发空 END 帧复用主会话
    // audio_end 收尾路径（短按丢弃/最终块发送/finalizing 全部既有逻辑）。
    void HandleLocalMicHotkeyPressed();
    void HandleLocalMicHotkeyReleased();
    // 方案 A（Doc/Rfc/xiaomi-wechat-click-toggle-2026-09-12.md，2026-09-11 修订）：
    // 小米设备 + click/hold 组合的会话由 WeType 直接采集默认录音设备（真实麦克风），
    // 本端跳过 auto_switch/虚拟麦渲染/本机麦采集——CABLE 绕行在 keyup 后被拆除会
    // 卡死 WeType finalize（真机定案，见 Doc/Expe/ 同日新文）。
    bool WechatSessionUsesDefaultMicDirectly(const std::string& device_id);
    void UpdateConfig(AppConfig config);
    // D10b：最近一次完整路由回执（打开键位映射对话框时回显）。
    const std::vector<StateEvent::KeyRoute>& LastGatewayKeymapReport() const {
        return keymap_report_routes_;
    }
    // D10b：向设备请求当前路由表（打开对话框时拉取；回执分片回流）。
    void RequestGatewayKeymapReport();
private:
    // 网关按键路由下发（P1）：对该设备逐键同步软件路由/直通（见 .cc 注释）。
    void PushGatewayKeymapRoutesFor(const std::string& device_id);
    // A15：gateway_keymap 分片回执的未完成累计（seq0 起攒，more=false 收口）。
    std::vector<StateEvent::KeyRoute> keymap_report_pending_;
    // D10b：收口后的完整表**留存**（打开对话框回显；原攒完即清 UI 无从取）。
    std::vector<StateEvent::KeyRoute> keymap_report_routes_;
public:
    // 热调参：仅更新运行期某设备的 air_mouse 参数（轻量，不存盘不重建 LLM）。调参窗口即时调。
    void UpdateAirMouseParams(const std::string& device_id, const AirMouseParams& params);
    // 取某设备当前运行期 air_mouse 参数（调参窗口初始值）。无运行期覆盖时回退配置派生值。
    AirMouseParams GetAirMouseParamsForTuning(const std::string& device_id) const;
    // 系统休眠/恢复后由平台层调用：丢弃 ASR 保活连接，下次录音重新握手。
    void InvalidateAsrConnection();
    void ReconnectPairedDevices();
    // 原始控制帧下发（桌面端 --control 入口调用）。
    void SendRawControl(const std::string& json);
    void ConnectPairedDevice(const std::string& device_id,
                             std::uint64_t bluetooth_address,
                             BluetoothAddressKind address_kind,
                             const std::string& name,
                             DeviceClass device_class);
    void ConfirmPairedDeviceIds(const std::vector<std::string>& device_ids);
    void RemovePairedDevice(const std::string& device_id);
    void CancelPendingConnect(const std::string& device_id);
    bool RestoreLastInputConfirmation();
    void CheckFirmwareUpdatesNow();
    // 周期静默检查（平台层 12h 定时器驱动）：缓存期内复用上次 manifest 不真拉，
    // 与 Now()（force+显示错误）互补，供已连接设备的固件落后气泡提醒。
    void CheckFirmwareUpdatesPeriodically() { CheckFirmwareUpdatesIfNeeded(false, false); }
    void CheckFirmwareAfterPairing(const std::string& device_id);
    void UpdateFirmwareFromLatest(const std::string& device_id,
                                  std::function<void(FirmwareUpdateProgress)> progress,
                                  std::function<void(bool, std::string)> completion);
    // 从本地 bin 文件更新固件：读文件为字节流直接喂底层 BLE OTA，跳过远程 manifest 下载。
    void UpdateFirmwareFromFile(const std::string& file_path,
                               const std::string& device_id,
                               std::function<void(FirmwareUpdateProgress)> progress,
                               std::function<void(bool, std::string)> completion);
    // Wi-Fi 配网（BLE 下发 SSID/密码；不打印凭据）与经 Wi-Fi 的固件更新命令。
    void ProvisionWifi(const std::string& device_id, const std::string& ssid,
                       const std::string& password);
    void UpdateFirmwareViaWifi(const std::string& device_id,
                               std::string_view manifest_url =
                                   BleProtocol::kDefaultWifiManifestUrl);
    void CancelFirmwareUpdate();
    // 当前已连接设备 ID 列表（on_connection_change 时刷新；只读访问，
    // 供 app shell 侧装配授权绑定键等设备相关查询）。
    const std::vector<std::string>& ConnectedDeviceIds() const { return connected_device_ids_; }

    static OverlayThemeColor ThemeColorForConfig(const AppConfig& config, const std::string& device_id);

    void HandleGlobalHotkeyPressed();
    void HandleGlobalHotkeyReleased();
    // 体感鼠标 60Hz tick：由平台层定时器驱动，对每个激活设备做速度环 step 并注入光标位移。
    void AirMouseTick();
    // 编码器慢速注入延迟判定 tick：由平台层定时器驱动，判定窗到期且无快速事件时
    // 冲刷挂起的慢速 pending（按累计格数补注普通按键）。新旋转事件到达时也会内部检查。
    void EncoderRotateTick();
    // 编码器慢速 pending 有无变化通知（true=有挂起，false=已清空）。平台层据此启停定时器。
    std::function<void(bool)> on_encoder_rotate_pending_changed;
    // 网关按键沿（P1 隧道融合）：网关模式软件路由键的 gateway_key 事件
    //（key 为协议键名，pressed 为按下沿）。UI 线程派发，keymap hook 消费。
    std::function<void(const std::string& key, bool pressed)> on_gateway_key;
    // 体感鼠标激活态变化通知（true=有设备进入体感，false=全部退出）。平台层据此启停定时器。
    std::function<void(bool)> on_air_mouse_active_changed;
    // 查询某设备是否处于体感鼠标模式（供托盘菜单提示，避免用户不知情下主键变鼠标左键）。
    bool IsAirMouseActive(const std::string& device_id) const;
    // 切换某设备的体感鼠标模式。返回切换后的状态（true=进入，false=退出）。
    bool ToggleAirMouse(const std::string& device_id);
    // 电池电压监测：转发 power_log 命令到指定设备。
    void SendPowerLogCommand(const std::string& device_id, ByteVector payload);
    // 运行时主页图标替换：转发 VSI1 blob 到指定设备（Windows 托盘「更换设备图标」）。
    void SendHomeIcon(const std::string& device_id, ByteVector blob,
                      std::function<void(bool, std::string)> completion);
    // 恢复默认主页图标（home_icon_reset 控制帧）。
    void SendHomeIconReset(const std::string& device_id,
                           std::function<void(bool, std::string)> completion);
    // power_log 导出分片透传（ble 回调 → 电池电压监测窗口）。
    std::function<void(std::string, PowerLogFragment)> on_power_log_fragment;
    // 供电态（USB）自动关机开关状态透传（ble 回调 → 电池监测窗口勾选框）。
    std::function<void(std::string, bool)> on_power_mgmt_state;
    // 智能热词管理在后台线程修改了 config_ 的热词字段（自动切换分类/逐出/回收）
    // 并已落盘后回调，参数为最新配置拷贝。外壳用它同步自己的 config_ 副本；
    // 严禁在回调里调 UpdateConfig/ApplyUpdatedConfig（会取消活跃会话）。
    std::function<void(AppConfig)> on_config_mutated;
    // 是否有活跃会话（录音/识别/确认中等）。会话期间浮窗被状态机占用，
    // 热词处理等旁路反馈应改走托盘气泡，避免踩掉确认倒计时。
    bool HasActiveSession() const { return session_state_ != SessionState::kReady; }

    // ===== 智能热词管理（smart_hotword_enabled） =====
    // 智能加词：活跃分类已满 25 时先按活跃度逐出最冷词（移入回收池）再添加；
    // 成功返回更新后的配置拷贝（协调器已落盘并同步 asr_hotwords 投影，调用方
    // 只需用返回值覆盖自己的 config_ 副本，不要再走 UpdateConfig）；
    // 重复/空词/仍无法腾位返回 nullopt。
    std::optional<AppConfig> AddHotwordWithEviction(const std::string& word);
    // 活跃度快照（设置-热词活跃度对话框展示用）。
    HotwordActivitySnapshot TakeHotwordActivitySnapshot();
    // 热词碟快照（设置页只读面板展示）：锁内重建并拷贝，调用方可安全离线使用。
    std::vector<HotwordTrayEntry> TakeHotwordTraySnapshot();
    // 从回收池删除指定词（活跃度对话框勾选删除/清空入口；words 空则不动）。
    void RemoveEvictedWords(const std::vector<std::string>& words);

private:
    enum class PendingPasteKind {
        kIdle,
        kWaitingToPaste,
        kPaused,
    };

    enum class SessionState {
        kReady,
        kRecording,
        kFinalizing,
        kPendingConfirmation,
        kPausedConfirmation,
        kError,
    };

    struct PendingPasteState {
        PendingPasteKind kind = PendingPasteKind::kIdle;
        std::string text;

        bool IsIdle() const { return kind == PendingPasteKind::kIdle; }
    };

    struct SubtitleCycle {
        std::string device_id;
        std::uint32_t session_id = 0;
        std::chrono::steady_clock::time_point started_at;
        std::unique_ptr<AsrClient> asr;
        OggOpusMuxer ogg_muxer{16000, 1};
        DebugAudioRecorder debug_audio_recorder{false, {}};
        int received_audio_frames = 0;
        std::optional<std::uint32_t> last_audio_seq;
        std::vector<ByteVector> buffered_ogg_chunks;
        bool asr_started = false;
        bool sent_final_audio_chunk = false;
        bool finished_final_text = false;
        bool waiting_for_audio_end = false;
        std::uint64_t audio_end_wait_generation = 0;
    };

    void ConfigureAsrCallbacks();
    void WireAsrClientCallbacks(AsrClient* client);
    // 主会话当前应使用的 ASR 客户端：会话建立时钉住（local-mic→local_asr_，其余→
    // 云端 asr_），EnterReady/UpdateConfig/Shutdown 解除。final 块发送前会话 id 已被
    // 重置，路由不能按会话身份现算。调用方须持有 audio_mutex_。
    AsrClient* SessionAsrClient();
    // 会话级 ASR 路由钉住指针（生命周期见 SessionAsrClient；所有权在外部成员）。
    AsrClient* session_asr_ = nullptr;
    // 会话级精修路由钉住：本会话 final 文本是否走本地精修（本地 ASR 路由 &&
    // refine_enabled && 已注入 refiner）。与 session_asr_ 同生命周期同复位点；
    // 翻译 profile（kTranslate）仍优先走云端翻译，不经本地精修。
    bool session_uses_local_refine_ = false;
    // 取消全部主会话 ASR 客户端（云端 + 本地）。会话取消/收尾路径使用，避免在
    // 会话归属已重置时漏取消。调用方须持有 audio_mutex_。
    void CancelAsrClients();
    void ConfigureSubtitleAsrCallbacks(SubtitleCycle* cycle);
    void HandleStateEvent(const StateEvent& event, const std::string& device_id);
    void HandleButtonDown(const StateEvent& event, const std::string& device_id);
    void HandleButtonUp(const StateEvent& event, const std::string& device_id);
    void HandleButtonClick(const StateEvent& event, const std::string& device_id);
    void HandleButtonDoubleClick(const StateEvent& event, const std::string& device_id);
    void HandleEncoderButtonDown(const StateEvent& event, const std::string& device_id);
    void HandleEncoderButtonUp(const StateEvent& event, const std::string& device_id);
    void HandleEncoderButtonClick(const StateEvent& event, const std::string& device_id);
    void HandleEncoderButtonDoubleClick(const StateEvent& event, const std::string& device_id);
    // 双击取消结构：取消活跃录音（wechat/主路径）与字幕会话，供物理主键双击与
    // 编码器双击 key 动作共用。
    void CancelActiveSessionsForDoubleClick(const std::string& device_id);
    void HandleTapEvent(const StateEvent& event, const std::string& device_id);
    void HandleEncoderRotate(const StateEvent& event, const std::string& device_id);
    void HandleMotionEvent(const MotionEvent& event, const std::string& device_id);
    void HandleSecondaryButtonClick(const std::string& device_id);
    void HandlePrimaryButtonDown(std::optional<std::uint32_t> session_id, const std::string& device_id);
    void HandlePrimaryButtonUp(const std::string& device_id);
    void HandleAudioFrame(const AudioFrame& frame, const std::string& device_id);
    // 采集线程回调：PCM 切帧编码为 Opus，以 local-mic 会话身份喂 HandleAudioFrame
    //（复用主会话全部帧处理：seq 校验/stall 刷新/ogg 组包/ASR 发送）。
    // slicer/encoder/seq 仅采集线程与其后 join 的释放线程访问，无锁。
    void FeedLocalMicPcm(std::span<const std::int16_t> pcm);
    // local-mic 会话是否活跃（须持有 audio_mutex_）。
    bool LocalMicSessionActiveLocked() const;
    void HandleWechatInputMethodPrimaryButtonDown(std::optional<std::uint32_t> session_id,
                                                   const std::string& device_id);
    void HandleWechatInputMethodPrimaryButtonUp(const std::string& device_id);
    void HandleWechatInputMethodAudioFrame(const AudioFrame& frame, const std::string& device_id);
    bool StartWechatInputMethodSession(std::optional<std::uint32_t> session_id,
                                       const std::string& device_id);
    void StopWechatInputMethodSession();
    // B3：把 auto_switch 切走的默认录音设备切回并清落盘状态（幂等；未切过为 no-op）。
    // 启动失败路径与 Stop 共用——失败不回滚会让默认麦长期停在 CABLE（静音），且下次
    // 会话把 CABLE 当"原设备"存回（毒化后续会话）。
    void RestoreDefaultCaptureDevice();
    // 检测前台是否高权限进程，若是则气泡提醒（按进程名去重防打扰）。返回 true 表示已检测到高权限
    // 前台、调用方应跳过本次会话启动（SendInput 必被 UIPI 丢弃，启动无意义且会留空转残留）。
    bool MaybeWarnForegroundElevated(const std::string& device_id);
    // 兜底落盘本次 wechat 会话的调试音频：未收到 audio_end 则补 EOS 页再 Finish。
    void FinishWechatInputMethodRecording();
    bool IsWechatInputMethodActive() const;
    // 点按式停止时 audio_end 帧可能抢跑 button_click：audio_end 先停会话后，迟到的
    // 停止 button_click（同 session_id、窗口内）应忽略，不启动新会话。
    bool IsStaleWechatStopClick(std::optional<std::uint32_t> session_id) const;
    void HandleSubtitlePrimaryButtonDown(std::optional<std::uint32_t> session_id, const std::string& device_id);
    void HandleSubtitlePrimaryButtonUp(const std::string& device_id);
    void HandleSubtitleAudioFrame(const AudioFrame& frame, const std::string& device_id);
    void BeginWaitingForSubtitleAudioEnd(SubtitleCycle* cycle, std::string_view reason);
    void ScheduleSubtitleAudioEndTimeout(const std::string& device_id, std::uint32_t session_id);
    void CancelSubtitleAudioEndTimeout(SubtitleCycle* cycle);
    void FinishSubtitleAudioInput(SubtitleCycle* cycle);
    void SendSubtitleFinalOggChunkIfNeeded(const std::string& device_id, std::uint32_t session_id);
    void SendOrBufferSubtitleOggChunk(SubtitleCycle* cycle, const ByteVector& chunk,
                                      bool is_last, bool can_start_asr);
    bool StartSubtitleAsrAndFlushBufferedChunks(SubtitleCycle* cycle, bool last_chunk_is_final);
    void HandleDefiniteSegment(const AsrSegment& segment);
    void HandleSubtitleDefiniteSegment(const AsrSegment& segment, const std::string& device_id);
    void FinishSubtitleCycleWithFinalText(const std::string& device_id, std::uint32_t session_id,
                                          const std::string& text);
    void FinishSubtitleCycleWithError(const std::string& device_id, std::uint32_t session_id,
                                      const std::string& message);
    void CancelSubtitleCycle(const std::string& device_id, std::string_view reason);
    void FinishSubtitleCycle(const std::string& device_id, std::uint32_t session_id, bool hide_overlay);
    bool ShouldHideOverlayForFinishedSubtitleCycle(const std::string& device_id, std::uint32_t session_id) const;
    bool CanUpdateOverlayForSubtitleCycle(const std::string& device_id, std::uint32_t session_id) const;
    bool ShouldSendPartialToDevice() const;
    bool ShouldSendSubtitlePartialToDevice(const SubtitleCycle* cycle) const;
    SubtitleCycle* FindSubtitleCycle(const std::string& device_id, std::uint32_t session_id);
    SubtitleCycle* FindActiveSubtitleCycle(const std::string& device_id);
    bool IsActiveSubtitleCycle(const std::string& device_id, std::uint32_t session_id) const;
    bool HasActiveSubtitleSession(const std::string& device_id) const;
    void ClearActiveSubtitleSession(const std::string& device_id, std::uint32_t session_id);
    void CancelSubtitleCyclesForDevice(const std::string& device_id, std::string_view reason);
    void ShowSubtitleText(const std::string& text, const OutputProfile& profile, const std::string& device_id,
                          std::function<void(bool)> completion = {});
    void TransformText(const std::string& text, const OutputProfile& profile,
                       std::function<void(bool, std::string)> completion);
    // 精修完成后的纠错对挖掘：把 refined 中新出现的标识符样式词记入候选存储
    // （%APPDATA%\VoiceStick\hotword_candidates.json），累计达到阈值时弹托盘通知，
    // 由用户在设置-热词区确认后才真正入表。
    void MineHotwordCandidatesFromRefinement(const std::string& original,
                                             const std::string& refined);
    // 精修完成后的纠错对挖掘（用户数据飞轮 P0-1）：original→refined 提取最小替换
    // 片段对，经 B13 单写入口落盘 correction_pairs.json（与 config.toml 同目录）。
    void MineCorrectionPairsFromRefinement(const std::string& original,
                                           const std::string& refined);
    // 精修 prompt 纠错 few-shot 段候选（按 count/新近度 top-kCorrectionPromptMaxPairs，
    // 每次精修从磁盘现读，不做内存缓存——文件小且写点分散）。
    std::vector<CorrectionPair> CorrectionPairsForLlmPrompts();
    // 会话历史（用户数据飞轮 P0-3，typeless 方案）：懒打开（首次落库时）、
    // 打开/迁移失败降级停用；raw 在 TransformText 建立、final 在 wrapped 落库。
    void BeginSessionHistory(const std::string& raw_text);
    void CompleteSessionHistory(const std::string& final_text);
    // 会话历史 provider 字符串（session_history.db provider 列；远程 tail.cc 定义）。
    std::string SessionHistoryProviderName() const;
    // 前台应用分桶（App 场景分域，doubao §3.4）：前台窗口进程 exe 名（UTF-8）；
    // 取不到为空=全局桶。只取进程名，不读窗口内容。
    std::string ForegroundAppBucket();
    // 改写对全句精确命中应用（doubao 方案 §3.1 应用位置 1）：命中即返回替换文本并
    // 落 use_count；未命中/库停用返回 nullopt 走既有精修管线。
    std::optional<std::string> ExactMatchCorrectionPairFromDisk(const std::string& text);
    // LLM 主动提炼挖掘（hotword_mining_enabled）：识别会话完成后异步让 LLM 从
    // 最终文本提炼候选热词，覆盖 diff 挖掘够不到的场景（ASR 本来就识别对、或
    // LLM 不认识的全新词无法被纠错引入）。不阻塞粘贴。
    void MaybeExtractHotwordCandidates(const std::string& final_text);
    // 两个挖掘通道共用的记录+通知：懒加载存储、计数、达阈值弹托盘通知。
    void RecordAndNotifyHotwordCandidates(const std::vector<std::string>& words);
    // 高频优先热词（评分裁剪后）：ASR 直传用。懒加载 hotword_usage.json 统计，
    // 按频率×新近度×手动加权排序后装入 kHotwordCorpusTokenBudget；超裁时首次提示。
    std::vector<std::string> RankedHotwordsForAsr();
    // 精修/翻译 prompt 热词段（评分 top-kHotwordPromptMaxWords，防大库稀释 LLM）。
    // 碟开启时碟词在前（跨分类高分），活跃分类词补足后截断。
    std::vector<std::string> HotwordsForLlmPrompts();
    // 记录最终文本中出现的热词使用统计（计数+刷新最近使用时间），落盘 best-effort。
    void RecordHotwordUsageFromText(const std::string& text);
    // ===== 智能热词管理 =====
    // 会话收尾统一挂点（TransformText wrapped 内，统计刷新后调用）：上下文识别
    // 自动切换活跃分类 + 回收池词回归 + 活跃分类超上限防御性逐出 + 软限监控日志。
    // 全程持 smart_hotword_mutex_；UI 反馈与 on_config_mutated 在锁外发出。
    void MaybeSmartHotwordUpdate(const std::string& text);
    // 把 word 从 category.words 移入回收池（记录逐出时间与当时的使用统计）。
    // 调用方需已持 smart_hotword_mutex_ 且持有 category 有效引用。
    void EvictWordToPool(HotwordCategory& category, const std::string& word, std::int64_t now_s);
    // 回收池路径（%APPDATA%\VoiceStick\hotword_evicted.json）。
    std::filesystem::path EvictedPoolPath() const;
    // 懒加载回收池（调用方需已持 smart_hotword_mutex_）。
    void EnsureEvictedPoolLoadedLocked();
    // 懒加载使用统计（调用方需已持 hotword_usage_mutex_）。
    void EnsureHotwordUsageLoadedLocked();
    // 重建热词碟缓存（调用方需已持 smart_hotword_mutex_；重建按 smart→usage 锁序
    // 取统计）。碟是 <1ms 级投影视图，取用前即时重建，无脏标记（重构成本 > 缓存收益）。
    void EnsureHotwordTrayLocked();
    void BeginWaitingForAudioEnd(std::string_view reason);
    void ScheduleAudioEndTimeout(std::optional<std::uint32_t> session_id,
                                 std::optional<std::string> device_id);
    void CancelAudioEndTimeout();
    // recording 硬超时兜底：button_down 进 recording 时启动，button_up/audio_end/断连/取消时取消。
    // 超时未收到结束信号则 CancelShortRecording 回 ready，覆盖 button_up 与 audio_end 同时丢失的卡死。
    void ScheduleRecordingHardTimeout();
    void CancelRecordingHardTimeout();
    // 点按折叠（click/hold）按住流自动松开：SendDown 后延迟 wechat_click_hold_release_
    // 自动 SendUp（见 SetWechatClickHoldRelease 注释）。停止路径/新会话 bump
    // wechat_click_hold_generation_ 取消未触发的释放。
    void ScheduleWechatClickHoldRelease();
    // 录音音频流停滞 watchdog：focused_app 进 kRecording 时启动，每帧音频刷新时间戳。
    // 正常录音固件 25fps 持续发帧，超过 audio_stall_timeout_ 无任何帧说明 button_up 与
    // audio_end 双丢（或链路卡死），按 audio_stall 走 audio_end 等待路径收尾，
    // 不再干等 120s 硬超时。仅 focused_app 主会话使用（wechat/字幕走各自路径）。
    void ScheduleRecordingStallWatchdog();
    // finalizing 闲置 watchdog：进入 kFinalizing（等 ASR final / LLM 翻译或精修）时启动，
    // ASR partial/segment 与精修 token 到达时经 TouchFinalizingWatchdog 刷新活动时间；
    // 超过 finalizing_timeout_ 无任何进展则兜底退出——已拿到 ASR 原文则回退粘贴原文，
    // 否则报错进 error 态。覆盖 ASR 服务端不回 SessionFinished 或 LLM 无响应导致的
    // 永久卡 Processing（asr_client_win 对 receive 超时静默重等，链路层无兜底）。
    void ScheduleFinalizingWatchdog();
    void TouchFinalizingWatchdog();
    // focused_app 时序探针汇总：打印 button_up -> ready 各阶段耗时，定位松开后
    // Thinking 状态延迟消除的根因（audio_end 等待 / ASR final 返回 / 其他）。各探针
    // 时间戳由 button_down 重置、关键点填充，CompletePendingPaste 调本方法收尾。
    void LogLatencyProbeBreakdown(std::string_view tag);
    // 首字延迟诊断：打印 stage 相对 wechat_latency_anchor_ 的累计毫秒。无活跃会话时跳过。
    void LogWechatLatency(std::string_view stage);
    void SendFinalOggChunkIfNeeded(double recording_duration_seconds);
    void SendOrBufferOggChunk(const ByteVector& chunk, bool is_last, bool can_start_asr);
    bool StartAsrAndFlushBufferedChunks(bool last_chunk_is_final);
    void CancelShortRecording();
    void FinishWithFinalText(const std::string& text);
    void FinishWithAsrError(const std::string& message);
    void RecoverFromAsrError(bool hide_overlay = true);
    void CommitPendingPaste(const std::string& text, bool manual);
    // 负信号采集（用户数据飞轮 P1-1）：事件文件路径与埋点（usage_events.jsonl）。
    std::filesystem::path UsageEventsPath();
    void RecordUsageEvent(const std::string& kind, const std::string& text,
                          std::optional<double> dwell_seconds = std::nullopt);
    // 取消结果文本中命中的热词负样本记分（评分负项，P1-1 采集的消费端）。
    void RecordHotwordNegativeFromText(const std::string& text);
    // 暂停确认态进入时刻（GetTickCount64；停留时长疑惑度信号，0=不在暂停态）。
    ULONGLONG pending_paste_entered_at_ms_ = 0;
    // P3 反馈环锚点：本会话精确命中应用的改写对（确认保留 → recall+1，取消清空）。
    std::optional<CorrectionPair> applied_correction_pair_;
    void CompletePendingPaste(const std::string& text, bool manual);
    // 批次 1（字段内定位）：句中句号剥离（CompletePendingPaste 入口；须在 UI 线程
    // 调用——内部经 focus_text_reader_ 读 UIA）。返回 possibly-stripped 文本。
    std::string ApplyMidlinePeriodStrip(const std::string& text);
    bool RestoreLastInputConfirmation(std::optional<std::string> device_id);
    bool HandleFrontButtonDuringPendingPaste(const std::string& device_id);
    void CancelPendingPaste(const std::string& device_id);
    void CancelRecognitionInProgress();
    void CancelActiveCycleIfDeviceDisconnected();
    void FinishRecognitionCycle();
    void CancelStreamingRefinement();
    // ---- 语音编辑指令（Doc/Plan/voice-edit-commands.md）----
    // 最近一次语音注入记录（方案 §6.1；唯一写点 CompletePendingPaste 的 Paste 之后）。
    struct LastInjection {
        std::string text;                 // 实际注入的最终文本
        std::string remaining_text;       // 理论上仍留在输入框中的剩余文本
        std::chrono::steady_clock::time_point injected_at{};  // 注入完成时刻（monotonic）
        bool pressed_enter = false;       // 注入时 auto_enter 的实际值
        std::uintptr_t foreground_window = 0;  // 注入目标前台窗口（L0 一致性校验）
        std::string foreground_process;   // 目标窗口所属进程 exe 名（UTF-8）
    };
    // 批次 2（交付 B/E）嵌套状态类型前置声明（方法签名引用；定义见下方成员区）。
    struct PendingVoiceEditClarification;
    struct LastVoiceEditRecord;

    // 命中指令并接管本轮返回 true（调用方不得继续精修/翻译/粘贴）；非指令返回 false。
    bool HandleVoiceEditIfMatched(const std::string& text);
    // WIN命令（2026-12-10 F13）：整句「复制/粘贴/剪切」→ 前台应用 Ctrl+C/V/X。
    // 与语音编辑同一道闸（finalizing + focused_app + voice_edit.enabled）；不读文本，
    // 前台提权时提示提权而非假装成功。命中接管本轮，非指令返回 false。
    bool HandleWinCommandIfMatched(const std::string& text);
    // 回车命令（2026-12-22）：整句「回车/换行」→ 前台应用一次 Return（多行文本
    // 换到下一行；聊天/提示词输入触发发送执行）。与 WIN命令同一道闸；不读文本。
    bool HandleEnterCommandIfMatched(const std::string& text);
    // 语音「我要反馈」唤醒：转写按顺序出现「我→要→反→馈」四个字即接管本轮，
    // 整段口述（去唤醒词）交给外壳梳理并预填反馈窗口；不受 voice_edit 开关/输出目标限制。
    bool HandleFeedbackWakeIfMatched(const std::string& text);
    // targeted 编辑（删除/替换最近一次输入中的指定词；旧解析器优先、targeted 其次）。
    // 同样只在 finalizing 内接受；命中（含结构非法）即吞掉本轮并接管。
    bool HandleVoiceTargetedEditIfMatched(const std::string& text);
    // 光标结构化删除（Doc/Plan/voice-edit-structural-delete.md）：「删掉这句话/
    // 这一段/这一行」——按光标位置找边界删除，与语音输入记录解耦。
    // 微信等无光标目标明确拒绝（不降级为删最后一句）。
    bool HandleCaretDeleteIfMatched(const std::string& text);
    // targeted 接管主体（批次 2：直命中与整框门控命中两条入口共用；对齐 macOS
    // performTargetedTakeover——field_scope 开走域解析，关走批次 1 原路径）。
    // reread_attempt：全文读冷态重试轮次（微信 MMUI a11y 树按需激活，2026-11-04
    // 实锤：闲置后树被回收，首次查询触发异步构建——按 100/200/400/800ms 重入等
    // 树建好；耗尽仍不可读才拒绝，验证语义零放宽）。
    bool TakeOverTargetedCommand(const std::string& text,
                                 const VoiceTargetedParseResult& parse_result,
                                 std::shared_ptr<const AppConfig> config,
                                 int reread_attempt = 0);
    // targeted 执行（UI 线程内同步完成选区+读回+单次动作；延时终验经 worker +
    // RunOnUiThread 回收，generation 防 stale 回调覆盖新记录）。终验小步轮询重试
    // （动作在部分目标异步落地），窗末按「未落地→记录保留 / 真不符→记录失效」分类。
    // 批次 2（交付 C）：exec 携带域/光标/记录维护上下文；absolute_coords=true 时
    // 选区与终验用文档绝对坐标（整框域全文读取）。
    struct TargetedExecutionContext {
        VoiceTargetedDomainKind domain = VoiceTargetedDomainKind::kLastInjection;
        bool absolute_coords = false;      // 整框域/全文坐标（绝对选区 + 全文终验）
        // 批量（kAll/kRange，Doc/Plan/voice-edit-batch-replace.md）：批量区间列表；
        // is_batch=true 时走整框批量粘贴（单点 plan/选区无关）。
        bool is_batch = false;
        std::vector<VoiceTargetedOccurrence> batch;
        // 允许结果为空串（结构化删除「删掉这句话」整段只有一句时 = 清空输入框）；
        // 批量「全部删掉」保持 false → 删空拒绝（防高频词误伤）。
        bool allow_empty_result = false;
        std::size_t original_caret_utf16 = 0;
        enum class RecordAction { kNone, kUpdate, kKeep, kInvalidate };
        RecordAction record_action = RecordAction::kNone;
        std::string record_update_remaining;         // kUpdate 的新 remaining
        std::optional<std::string> pre_edit_remaining_text;  // 撤销恢复用
        std::string pre_action_text;                // 动作前字段全文（still_old 分类用）
    };
    void ExecuteVoiceTargetedEdit(const VoiceTargetedCommand& command,
                                  const VoiceTargetedPlan& plan,
                                  std::size_t tail_utf16_length,
                                  const TargetedExecutionContext& exec);
    // 选区读回轮询确认后执行动作（对齐 macOS verifyTargetedSelectionThenAct，
    // Doc/Expe/targeted-replace-chromium-ax-async-write-2026-10-29）：Chromium 系
    // 目标（Electron/浏览器）UIA 选区写经 renderer 异步生效，写后立即读回必拿旧
    // 值——按 kVoiceTargetedReadbackPollDelays 小步轮询 ReadSelectedText（只追加
    // 读操作，绝不重写选区），命中才执行单次动作。入口代际守卫，重入每拍再核
    // （新注入即失效）。读回耗尽 → 降级全选粘贴整框替换（2026-11-04 二次实锤：
    // ZCode 上 Select() 与 GetSelection 全死，键盘注入是唯一活着的写通道）。
    void VerifyTargetedSelectionThenAct(const VoiceTargetedCommand& command,
                                        const VoiceTargetedPlan& plan,
                                        const TargetedExecutionContext& exec,
                                        std::uint64_t generation, int attempt);
    // 全文读取统一入口（批次 2 整框域）：UIA 优先；UIA 不可用（微信 4.x MMUI
    // 自绘窗口不暴露 TextPattern，2026-11-04 路线 A 已真机证伪）时走剪贴板回读
    // 通道。剪贴板通道拿不到光标/选区 → caret 双哨兵、selection_collapsed /
    // caret_at_end 置 true（读后右方向键取消选区、光标落末尾）。全通道不可用
    // 返回 false，out 保持不可读。须在 UI 线程调用（内部 SendInput）。
    bool ReadFieldFullTextWithFallback(VoiceEditFieldState* out);
    // 远控窗口字段探针：只在当前前台是远控主控端且已注入 probe 时尝试探测；
    // 成功写入 out 并打 `voice_edit remote_probe=1 ...` 日志。
    bool TryProbeRemoteDesktopFieldState(VoiceEditFieldState* out);
    // 前台进程名是否命中远控主控端词表（ToDesk / AnyDesk / ...）。
    bool IsForegroundRemoteDesktopViewer() const;
    // 用剪贴板回读通道填充整框域字段状态（UIA 不可用时的兜底；读取后光标落
    // 末尾、caret 双哨兵）。未注入 clipboard_field_reader_ 或读取失败返回 false。
    // 须在 UI 线程调用（内部 SendInput）。
    bool FillFieldStateFromClipboard(VoiceEditFieldState* out);
    // 整框替换兜底（第二层）：读全文 → 全文定位替换构造（BuildWholeFieldReplacement）
    // → ReplaceAllWithPaste（Ctrl+A 全选 + Ctrl+V 粘贴，语义固定无光标算术、失败
    // 无损）→ 全文终验——不依赖选区通道，即「对整个输入框内容进行编辑，判断不
    // 依赖语音输入内容变化」的用户语义。
    void TryWholeFieldPasteRewrite(const VoiceTargetedCommand& command,
                                   const VoiceTargetedPlan& plan,
                                   const TargetedExecutionContext& exec,
                                   std::uint64_t generation);
    // 单次动作执行 + 延时终验（UIA 读回命中与兜底读回命中两条路共用）。
    void ExecuteTargetedActionAndVerify(const VoiceTargetedCommand& command,
                                        const VoiceTargetedPlan& plan,
                                        const TargetedExecutionContext& exec,
                                        std::uint64_t generation);
    // 兜底失败出口：Ctrl+End 恢复安全光标 + fieldMismatch toast（零改动、记录
    // 保留——安全模型：验证不过绝不盲改）。须 UI 线程调用。
    void RestoreCaretAndRejectFieldMismatch();
    void FinalizeVoiceTargetedEdit(std::uint64_t generation, const VoiceTargetedPlan& plan,
                                   std::string expected_tail, std::string pre_action_tail,
                                   const VoiceTargetedCommand& command,
                                   const TargetedExecutionContext& exec, int attempt);
    // 批次 2（交付 B）：追问「第几个」——pending 存在且有效（20 秒 + 同前台 + 同
    // 代际）且本句是序数应答 → 吞轮执行；非应答清 pending 放行正常链路。
    bool HandlePendingClarificationIfMatched(const std::string& text);
    // 2026-12-23：「删除全部」→ 挂起等「确认」；确认/取消/其它话的应答分派。
    bool HandlePendingFieldClearIfMatched(const std::string& text);
    void ExecuteClarifiedReply(const VoiceEditOrdinalReply& reply,
                               const PendingVoiceEditClarification& pending);
    // 尾删撤销素材（计划时刻算好；对齐 macOS TailUndoIngredients）。
    struct TailUndoIngredients {
        std::string deleted_text;
        std::size_t edit_start_utf16 = 0;
        std::string pre_edit_remaining_text;
    };
    std::optional<TailUndoIngredients> ComputeTailUndoIngredients(
        const VoiceEditPlan& plan, const VoiceEditFieldState& field) const;
    void RecordTailDeletionUndo(std::optional<TailUndoIngredients> ingredients,
                                std::uint64_t generation);
    void RecordTargetedUndo(const VoiceTargetedCommand& command,
                            const VoiceTargetedPlan& plan,
                            const TargetedExecutionContext& exec,
                            const std::string& post_edit_text);
    // 终验成功后的注入记录维护（交付 C 三情形；lastInjection 域写新 remaining）。
    void ApplyTargetedRecordMaintenance(const VoiceTargetedPlan& plan,
                                        const TargetedExecutionContext& exec);
    // 批次 2（交付 E）：上下文撤销——「撤销/撤回(刚才的)」优先还原上一次语音
    // 修改；不可用（无记录/超时/换应用/字段不可读）返回 false 落回原 deleteAll。
    bool TryHandleVoiceEditUndo(const std::string& text);
    void ExecuteVoiceEditUndo(const LastVoiceEditRecord& record);
    void FinalizeVoiceEditUndo(std::uint64_t generation, const LastVoiceEditRecord record,
                               std::string expected_text, std::size_t restore_caret_utf16,
                               int attempt);
    // 唯一粘贴 chokepoint 记录本次注入（Paste 之后调用；无回执仍记录，靠 L1 兜底）。
    void RecordLastInjection(const std::string& text, bool pressed_enter);
    // 异步退格执行：std::thread 逐次 SendKeyCombo(backspace)（约 12ms 节拍），完成后
    // RunOnUiThread 更新记录并提示；不得阻塞 UI 线程。
    void StartVoiceEditBackspaces(int count, std::uint64_t generation, std::string message,
                                  std::string new_remaining_text, bool new_pressed_enter,
                                  std::optional<TailUndoIngredients> undo_ingredients = std::nullopt);
    // 选区删除（2026-12-10）：一次退格删掉整段选区；完成后重读字段决定注入记录
    // 去留（记录文本仍在框内保留，否则作废）。须在 UI 线程发起（读字段回 UI 线程）。
    void StartVoiceEditSelectionDelete(std::uint64_t generation, std::string message);
    // 2026-12-23 键盘平替：field_scope 下不依赖 lastInjection 的字段级删除。
    // backspace_count>0 直接连续退格；=0（删开头 N 句）全选 + 粘贴新全文 + 读回终验。
    void ExecuteVoiceEditFieldScopePlan(const VoiceEditFieldScopePlan& plan,
                                        const VoiceEditCommand& command,
                                        std::uint64_t generation);
    void StartVoiceEditFieldScopeBackspaces(int count, const VoiceEditCommand& command,
                                            int char_count, std::uint64_t generation,
                                            std::string message);
    void ExecuteVoiceEditFieldRewrite(const VoiceEditFieldScopePlan& plan,
                                      const VoiceEditCommand& command,
                                      std::uint64_t generation);
    void FinalizeVoiceEditFieldRewrite(const VoiceEditFieldScopePlan& plan,
                                       const VoiceEditCommand& command,
                                       std::uint64_t generation, int attempt);
    void ExecuteFieldClearAll(std::uint64_t generation);
    std::string VoiceEditFieldScopeSuccessMessage(const VoiceEditCommand& command,
                                                   int char_count, UiLanguage language) const;
    // 批次 1（字段内定位）：尾删前置光标移动——MoveCaretTo(anchor_end) + 按读回
    // 节拍轮询确认（UIA 读取须在 UI 线程，经 RunOnUiThread 重入）；到位后转正常
    // 退格；耗尽 → caret_move_failed（零退格、记录保留）。须在 UI 线程调用。
    // TODO(win): 待 Windows 机编译+CTest 验证。
    void MoveCaretForVoiceEditDeletion(const VoiceEditPlan& plan,
                                       const VoiceEditCommand& command,
                                       std::optional<TailUndoIngredients> undo_ingredients,
                                       std::uint64_t generation, int attempt);
    // 语音编辑失败日志（一行，只在失败路径打）：fail_stage 对应读取链失败环节；
    // bundle 用前台进程名（无 bundle id 概念，nil → unknown）。
    void LogVoiceEditFailure(std::string_view stage, std::string_view code);
    // 失败码 → 读取链环节（stage ∈ focused_element/field_text/selected_range/
    // selected_text/anchor/caret_move）。
    static std::string_view VoiceEditFailureStage(VoiceEditRejectReason reason);
    static std::string_view VoiceTargetedFailureStage(VoiceTargetedFailure failure);
    void UpdateDeviceFirmwareInfo(const StateEvent& event, const std::string& device_id);
    void CheckFirmwareUpdatesIfNeeded(bool force, bool show_errors);
    void RefreshFirmwareAvailability();
    void SetFirmwareChecking(bool is_checking);
    bool ShouldShowFirmwareUpdatePromptAfterPairing(const std::string& device_id,
                                                    const DeviceFirmwareInfo& info);
    bool IsWaitingForFinalText() const;
    void SetSessionState(SessionState state, std::string_view reason);
    void EnterReady(std::string_view reason, bool hide_overlay = true);
    void EnterFinalizing(std::string_view reason);
    void EnterPendingConfirmation(const std::string& text, std::string_view reason);
    void EnterPausedConfirmation(const std::string& text, std::string_view reason);
    void EnterError(const std::string& message, std::string_view reason);
    void RefreshDeviceUiState(const std::string& device_id);
    void SendUiStateForActiveDevice(const std::string& state, const std::string& text = "");
    // 小米遥控器 2 Pro 判定（hardware==kHardwareXiaomiRemote2Pro）：知识来源为
    // device_info 事件（UpdateDeviceFirmwareInfo）与配对配置种子（ConfirmPairedDeviceIds/
    // config_.paired_devices）。用于门控不适用小米设备的下发与固件更新路径。
    // 内部取 firmware_mutex_，调用方不得持有该锁。
    bool IsXiaomiRemoteDevice(const std::string& device_id);
    OutputProfile OutputProfileForDevice(const std::optional<std::string>& device_id) const;
    // 返回要下发给固件的交互模式：wechat 模式（含麦克风模式设备级覆盖）+ hold_to_talk
    // 时派生为 kHoldToTalkInstant（按下即录音，跳过 300ms 阈值，降低按下到弹框延迟），
    // 其余按用户配置原样下发。device_id 为 nullopt 时取全局默认输出目标（广播场景）。
    InteractionMode InteractionModeToSend(
        const std::optional<std::string>& device_id = std::nullopt) const;
    OverlayThemeColor ThemeColorForDevice(const std::string& device_id) const;
    bool ShouldUseDefiniteSegments(const OutputProfile& profile) const;
    double CurrentRecordingDurationSeconds() const;
    // wechat 路径是否应丢弃本次调试录音：零帧或时长 < kMinimumRecordingDurationSeconds。
    // 与 focused_app/subtitle 路径对齐，避免无意点按 / button_up 抢跑产生极小 ogg 文件。
    bool ShouldDiscardWechatRecording() const;
    std::optional<std::string> ResolveHotkeyTargetDevice() const;
    // 把 fn 投递到 UI 线程执行；未注入 dispatcher 时在当前线程同步执行。
    void RunOnUiThread(std::function<void()> fn);

    // B8 配置快照：整份值语义原子换入——后台线程（ASR/LLM/热词回调）读取不再与
    // UI 线程 UpdateConfig/配对写入构成数据竞争（原裸成员跨线程读写 = UB）。读方
    // 经 ConfigSnapshot() 拿 shared_ptr 快照（活到所在完整表达式结束；同一逻辑需
    // 多次读取时先取局部快照）；写方在 config_write_mutex_ 下 copy-mutate-store。
    // 禁止保存 config_ 的引用/指针（换入即悬垂）。
    std::atomic<std::shared_ptr<const AppConfig>> config_;
    std::mutex config_write_mutex_;
    std::shared_ptr<const AppConfig> ConfigSnapshot() const { return config_.load(); }
    std::unique_ptr<BleCentral> ble_;
    std::unique_ptr<AsrClient> asr_;
    std::function<std::unique_ptr<AsrClient>(const AppConfig&)> asr_factory_;
    LLMTranslationClient translator_;
    LLMRefinementClient refiner_;
    VoiceStickUi* ui_;
    // UI 线程封送器（见 SetUiDispatcher）；空时 RunOnUiThread 同步执行。
    std::function<void(std::function<void()>)> ui_dispatcher_;
    InputInjector* input_injector_;
    std::mutex audio_mutex_;
    OggOpusMuxer ogg_muxer_{16000, 1};
    DebugAudioRecorder debug_audio_recorder_;
    // RNNoise 人声增强（主输入路径，按会话创建；audio_noise_suppression 开关，
    // 默认关）。创建/处理失败回退透传原始帧，后者每会话只记一次日志。
    std::unique_ptr<AudioEnhancer> audio_enhancer_;
    bool audio_enhancer_fallback_logged_ = false;
    SessionState session_state_ = SessionState::kReady;
    std::optional<std::uint32_t> active_session_id_;
    std::optional<std::string> active_device_id_;
    std::chrono::steady_clock::time_point active_session_started_at_;
    // 会话历史进行态草稿（用户数据飞轮 P0-3）。
    struct PendingSessionHistory {
        std::string id;
        std::int64_t created_at = 0;
        std::string device;
        std::string provider;
        std::string mode;
        std::string raw;
        std::optional<double> duration;
        std::string hotwords;
    };
    std::unique_ptr<SessionHistoryStore> session_history_;
    std::optional<PendingSessionHistory> pending_session_history_;
    // wrapped 回调可能在 worker 线程（翻译/精修完成），Begin 在 ASR final 线程：
    // 懒打开与草稿读写都经此互斥。
    std::mutex session_history_mutex_;
    // 敲击注入方向键的节流时间戳：两次注入最短间隔 500ms，避免连击导致光标连续下移。
    std::chrono::steady_clock::time_point last_tap_inject_at_{};
    // 编码器快速手势后的停转锁定：快甩注入一次快速键后进入锁定，屏蔽所有旋转输出
    // （含减速段慢速事件与换向事件），直到无旋转事件静默超过停转窗口判定停稳，
    // 才恢复慢/快识别。
    bool encoder_rotate_lockout_ = false;
    std::optional<std::chrono::steady_clock::time_point> last_encoder_rotate_event_at_;
    // 编码器旋转测速估计器（EWMA 平滑单窗口格速，见 encoder_speed.h）：消除单窗口
    // 100 格/秒量化导致的阈值附近非线性跳变。锁定屏蔽期间不喂样本，新手势自动冷启动。
    EncoderRotateSpeedEstimator encoder_speed_estimator_;
    // 编码器慢速注入延迟判定的挂起缓冲：慢速事件先累计在此，判定窗内判快则整段
    // 丢弃（快甩加速段），到期由 EncoderRotateTick 或新事件检查冲刷。
    bool encoder_pending_active_ = false;
    bool encoder_pending_ccw_ = false;
    std::uint32_t encoder_pending_steps_ = 0;
    std::chrono::steady_clock::time_point encoder_pending_started_at_{};
    // 挂起 pending 的来源设备：EncoderRotateTick 到期冲刷时据此取该设备的覆盖配置
    // （decide_window_ms 与旋转键），避免误用全局默认。
    std::string encoder_pending_device_id_;
    // 最近一次旋转事件的来源设备：多设备交替旋转时测速估计器（全局单例）重置冷启动，
    // 避免跨设备手势互相污染 EWMA 估计。
    std::string last_encoder_rotate_device_id_;
    // 冲刷慢速 pending：按累计格数逐格注入普通按键（非法回退方向键），并通知平台层。
    void FlushEncoderRotatePending(std::string device_id);
    // 按格数注入按键组合（key_spec 非法时回退方向键）。慢速立即路径与 pending 冲刷共用。
    void InjectEncoderRotateSteps(bool ccw, std::uint32_t steps,
                                  const std::string& key_text, const std::string& device_id);
    // 体感鼠标当前处于激活态的设备集合（按 device_id）。空表示无设备在体感态。
    std::set<std::string> air_mouse_active_devices_;
    // 体感鼠标每设备运动学状态（速度 v + 相对角度 theta + 最近 omega 采样与时间戳）。
    struct AirMouseDeviceState {
        AirMouseKinState kin;
        std::int16_t last_omega_x = 0;
        std::int16_t last_omega_y = 0;
        std::chrono::steady_clock::time_point last_omega_t;
        double theta_x = 0.0;  // 相对中立姿态的偏转角（角速度积分）
        double theta_y = 0.0;
    };
    std::map<std::string, AirMouseDeviceState> air_mouse_states_;
    // 运行期 air_mouse 参数表（AirMouseTick 用，热调参面板经 UpdateAirMouseParams 按设备即时改）。
    // 同一时刻可有多个设备在体感态，故需按 device_id 分别保存；未命中时回退 AirMouseParamsForDevice。
    std::map<std::string, AirMouseParams> live_air_mouse_params_;
    AirMouseParams AirMouseParamsForDevice(const std::string& device_id) const;
    static constexpr std::chrono::milliseconds kAirMouseTickInterval{16};   // ~60Hz
    // omega 超龄视为静止。固件约 50Hz（20ms/帧），桌面 60Hz（16.7ms）；
    // 取 ≥3× 帧周期（60ms）以容忍 50/60Hz 抖动与偶发丢帧，绝不误触发归零（P1 时间基准统一）。
    static constexpr std::chrono::milliseconds kAirMouseOmegaStaleAge{80};
    // 角度控制模型常量：相对角度限幅与中立死区。
    static constexpr double kAirMouseMaxTheta = 100.0;      // theta 上限，防积分异常累积
    static constexpr double kAirMouseAngleDeadzone = 0.5;   // |theta| 与 |omega| 均小于此值时归零
    static constexpr double kAirMouseOmegaDeadzone = 2.0;   // omega 死区（固件 REPORT_GAIN=4 单位，≈0.5dps）
    int received_audio_frames_ = 0;
    std::optional<std::uint32_t> last_audio_seq_;
    std::vector<ByteVector> buffered_ogg_chunks_;
    bool asr_started_ = false;
    bool sent_final_audio_chunk_ = false;
    bool pasted_final_text_ = false;
    // 语音编辑：最近一次注入记录 + 代际（新注入/配置更新使旧异步回调只更新同代记录）。
    // last_injection_ 仅 UI 线程读写（注入执行 worker 经 RunOnUiThread 回收）。
    std::optional<LastInjection> last_injection_;
    std::uint64_t voice_edit_generation_ = 0;
    // ---- 批次 2 交付 B：追问「第几个」pending（20 秒有效；UI 线程读写）----
    struct PendingVoiceEditClarification {
        VoiceTargetedCommand command;
        VoiceTargetedDomainKind domain = VoiceTargetedDomainKind::kLastInjection;
        int occurrence_count = 0;
        std::uintptr_t foreground_window = 0;
        std::string foreground_process;
        std::chrono::steady_clock::time_point created_at{};
        std::uint64_t generation = 0;
    };
    std::optional<PendingVoiceEditClarification> pending_clarification_;
    // 2026-12-23：「删除全部」挂起等「确认」（20 秒 + 同前台窗口/进程 + 同代际）。
    struct PendingVoiceEditFieldClear {
        std::uintptr_t foreground_window = 0;
        std::string foreground_process;
        std::chrono::steady_clock::time_point created_at{};
        std::uint64_t generation = 0;
    };
    std::optional<PendingVoiceEditFieldClear> pending_field_clear_;
    // ---- 批次 2 交付 E：上下文撤销记录（最近一次成功语音编辑；UI 线程读写）----
    struct LastVoiceEditRecord {
        std::string post_edit_field_text;   // 编辑终验通过时的字段全文（LF 归一化）
        std::size_t edit_start_utf16 = 0;   // 编辑后区间起点（删除类=折叠点）
        std::size_t edit_length_utf16 = 0;  // 插入文本长度（删除类 0）
        std::string inserted_text;          // 替换类=替换词（读回确认用）
        std::string original_text;          // 还原时粘贴的原文本
        std::optional<std::string> pre_edit_remaining_text;  // 撤销恢复 remaining
        std::uintptr_t foreground_window = 0;
        std::string foreground_process;
        std::chrono::steady_clock::time_point created_at{};
        std::uint64_t generation = 0;
    };
    std::optional<LastVoiceEditRecord> last_voice_edit_;
    // 焦点输入框读取实现（外壳注入；nullptr = L1 不可验证）。
    std::unique_ptr<IFocusTextReader> focus_text_reader_;
    // targeted 编辑平台实现（外壳注入；nullptr = targeted 一律不可验证拒绝）。
    std::unique_ptr<ITargetedFieldEditor> targeted_field_editor_;
    // 剪贴板回读通道（外壳注入；nullptr = 不启用）。
    std::unique_ptr<IClipboardFieldReader> clipboard_field_reader_;
    // 远控窗口字段探针（外壳注入；nullptr = 不启用）。
    std::unique_ptr<IRemoteDesktopFieldProbe> remote_desktop_field_probe_;
    std::atomic_bool waiting_for_audio_end_{false};
    std::atomic_uint64_t audio_end_wait_generation_{0};
    // recording 硬超时兜底（可经构造注入，测试用短值；默认 kRecordingHardTimeout）。
    std::chrono::milliseconds recording_hard_timeout_{kRecordingHardTimeout};
    // 方案 A 停止宽限（keyup 先行，音频流保留窗口）。生产 600ms：覆盖 WeType
    // 收到 keyup 后 finalize 起步的最短存活需求；经验文档 2026-09-11 追加节。
    std::chrono::milliseconds wechat_stop_audio_grace_{600};
    // 点按折叠按住流自动松开延迟（见 SetWechatClickHoldRelease）。生产 2500ms：
    // 覆盖 WeType 弹框静默期 0.53~1.4s（偶发更慢）实测分布。
    std::chrono::milliseconds wechat_click_hold_release_{2500};
    std::atomic_uint64_t wechat_click_hold_generation_{0};
    // 点按折叠停止击的 detach 点击延迟/间隔（见 SetWechatDetachClickDelay）。
    // 生产 1500ms（末次点击加倍等待，覆盖 detach 链 ~1.8s）。
    std::chrono::milliseconds wechat_detach_click_delay_{1500};
    std::atomic_uint64_t recording_hard_timeout_generation_{0};
    // 录音音频流停滞 watchdog（可经构造注入，测试用短值；默认 kAudioStallTimeout）。
    std::chrono::milliseconds audio_stall_timeout_{kAudioStallTimeout};
    std::atomic_uint64_t recording_stall_generation_{0};
    // 最后一帧音频（含 END 帧）到达时间戳，steady_clock ms；停滞 watchdog 据此判活。
    std::atomic_int64_t last_audio_frame_ms_{0};
    // finalizing 闲置 watchdog（可经构造注入，测试用短值；默认 kFinalizingWatchdogTimeout）。
    std::chrono::milliseconds finalizing_timeout_{kFinalizingWatchdogTimeout};
    std::atomic_uint64_t finalizing_watchdog_generation_{0};
    // finalizing 阶段最后一次有进展（ASR partial/segment、精修 token）的时间戳，steady_clock ms。
    std::atomic_int64_t finalizing_last_activity_ms_{0};
    // 时序探针：focused_app 模式下 button_up -> ready 各阶段时间戳，steady_clock ms。
    // button_down 重置为 0，各关键点填 SteadyNowMs，EnterReady(paste_complete) 经
    // LogLatencyProbeBreakdown 汇总打印。0 表示该阶段未触发。
    std::atomic_int64_t probe_button_up_ms_{0};
    std::atomic_int64_t probe_audio_end_done_ms_{0};   // audio_end 帧到达或 kAudioEndTimeout 超时
    std::atomic_int64_t probe_final_chunk_ms_{0};       // 最后 ogg chunk 发给 ASR
    std::atomic_int64_t probe_first_partial_ms_{0};     // 首个 ASR partial
    std::atomic_int64_t probe_asr_final_ms_{0};         // ASR final 到达
    // ASR final 原文（进入 translate/refine 异步阶段前保存）：watchdog 超时时回退粘贴原文，
    // 保证 LLM 无响应也不丢本次输入。FinishRecognitionCycle 时清空。
    std::string finalizing_fallback_text_;
    PendingPasteState pending_paste_state_;
    std::optional<std::string> last_recoverable_text_;
    std::optional<std::string> last_recoverable_device_id_;
    std::vector<std::string> paired_device_ids_;
    std::vector<std::string> connected_device_ids_;
    bool hotkey_is_down_ = false;
    std::optional<std::string> hotkey_active_device_id_;
    std::uint32_t next_hotkey_request_id_ = 1;
    std::map<std::string, DeviceFirmwareInfo> firmware_info_by_device_id_;
    std::optional<FirmwareManifest> latest_firmware_manifest_;
    std::chrono::steady_clock::time_point last_firmware_manifest_check_at_{};
    bool has_last_firmware_manifest_check_at_ = false;
    bool firmware_manifest_check_in_flight_ = false;
    std::set<std::string> pending_firmware_update_prompt_device_ids_;
    // 固件更新气泡去重（device_id@latest_version）：同一设备同一目标版本
    // 每个进程会话只提醒一次，避免周期检查反复打扰。
    std::set<std::string> firmware_update_balloon_sent_keys_;
    // 僵尸会话提示去重：同一设备在一次故障期间只弹一次气泡，避免心跳每轮重复
    // 打扰；设备重新连上（on_connection_change 中出现）即清除，允许下次再提示。
    std::set<std::string> stale_session_notified_devices_;
    FirmwareManifestClient firmware_manifest_client_;
    std::mutex firmware_mutex_;
    std::shared_ptr<std::atomic_bool> alive_{std::make_shared<std::atomic_bool>(true)};
    std::shared_ptr<std::atomic_bool> refinement_cancel_token_;
    // 热词候选挖掘存储（懒加载，见 RecordAndNotifyHotwordCandidates）。
    // 精修回调与 LLM 提炼回调都可能落在后台线程，用互斥锁串行化。
    // B13：候选文件不再在协调器里缓存——统一走 hotword_candidate_miner 的唯一写入口
    //（进程级互斥 + 每次重读磁盘），原 load-once 缓存是「用户忽略的词反复弹回」的根因。
    // 热词使用统计存储（懒加载，见 RankedHotwordsForAsr/RecordHotwordUsageFromText）。
    // TransformText 完成回调可能落在 LLM 后台线程，用互斥锁串行化。
    HotwordUsageStore hotword_usage_;
    bool hotword_usage_loaded_ = false;
    std::mutex hotword_usage_mutex_;
    // 热词超预算裁剪提示：每次运行只提示一次，避免每次会话刷屏。
    std::atomic_bool hotword_trim_notified_{false};
    // ===== 智能热词管理状态 =====
    // 上下文识别状态机（连续计数 + 冷却时间戳）。读取/推进均在
    // smart_hotword_mutex_ 内（DecideCategory 自带状态）。
    HotwordContextClassifier ctx_classifier_{HotwordContextClassifier::DefaultRules()};
    // 回收池（懒加载，见 EnsureEvictedPoolLoadedLocked）。
    EvictedPool evicted_pool_;
    bool evicted_pool_loaded_ = false;
    // 热词碟缓存（投影视图，动态计算不落盘）：EnsureHotwordTrayLocked 重建，
    // 守卫 smart_hotword_mutex_。
    std::vector<HotwordTrayEntry> hotword_tray_;
    // 智能热词管理状态锁：保护 config_ 的热词字段（hotword_categories/
    // active_hotword_category/asr_hotwords）、分类器状态与回收池。
    // 锁序：smart_hotword_mutex_ → hotword_usage_mutex_（不得反序嵌套）。
    std::mutex smart_hotword_mutex_;
    // 逐出托盘通知节流时间戳（steady ms）：两次通知最短间隔 5 分钟。
    std::atomic_int64_t last_evict_notify_ms_{0};
    // 软限监控日志去重：记录上次的监控态（词数 > kHotwordCtxSoftLimit），
    // 状态翻转时打一条日志。
    bool hotword_monitoring_active_ = false;
    std::thread firmware_manifest_thread_;
    bool is_showing_asr_error_ = false;
    bool is_shutdown_ = false;
    // ===== 本机麦克风模式（local-mic，Doc/Plan/local-mic-mode.md）=====
    // 设备 ID：非 BLE 设备，不进 connected 列表；会话走主会话状态机，
    // 下发 ui_state 由 BleCentral 对未知设备静默跳过。
    static constexpr std::string_view kLocalMicDeviceId = "local-mic";
    // 运行件（外壳注入）：采集器 + 本地 ASR。hotkey 回调入口做存在性门控。
    std::unique_ptr<IMicCapture> local_mic_capture_;
    std::unique_ptr<AsrClient> local_asr_;
    // 本地文本精修客户端（外壳注入，本地识别会话专用）。
    std::unique_ptr<LocalRefinementClient> local_refiner_;
    // 本地引擎授权闸（外壳注入；空 = 放行）。见 SetLicenseGate。
    std::function<bool()> allow_local_asr_;
    // 跨轮上下文纠错历史（refine_cross_turn 开关，方案 §3.4）：全局单缓冲
    // 最近 5 轮 + 2 分钟 TTL；Turns() 供引擎续写重放，Add 由精修完成回调
    // 写入（取消轮不写入）。线程安全（会话线程读/精修后台线程写）。
    RefineHistory refine_history_;
    // PCM 切帧（640 采样=40ms，对齐固件帧规格）+ Opus 编码器。
    // 生命周期：会话建立时 Reset；采集线程写；释放线程 Stop join 后读余量。
    OpusFrameSlicer local_mic_slicer_;
    AudioOpusEncoder local_mic_encoder_;
    // 采集线程快速门控：非 0 = local-mic 会话进行中（音频帧路径的实际会话校验
    // 仍在 HandleAudioFrame 的锁内完成，这里只做无锁早退）。
    std::atomic_uint32_t local_mic_active_session_id_{0};
    std::uint32_t local_mic_next_seq_ = 1;
    std::uint32_t next_local_mic_session_id_ = 1;
    bool local_mic_hotkey_down_ = false;
    std::map<std::pair<std::string, std::uint32_t>, std::unique_ptr<SubtitleCycle>> subtitle_cycles_;
    std::map<std::string, std::uint32_t> active_subtitle_sessions_;
    // wechat_input_method 模式下的当前会话资源。
    std::unique_ptr<AudioOpusDecoder> wechat_decoder_;
    std::unique_ptr<PcmRingBuffer> wechat_ring_buffer_;
    std::unique_ptr<IVirtualMicRenderer> wechat_renderer_;
    std::unique_ptr<IWechatInputMethodHotkey> wechat_hotkey_;
    // 前台进程完整性探测（外壳注入；nullptr 时跳过 UIPI 提权提醒）。
    std::unique_ptr<IForegroundProcessProbe> foreground_probe_;
    // 已提醒过提权的前台进程名（按进程名去重，避免同一高权限程序重复弹气泡）。
    std::optional<std::wstring> elevation_warned_process_;
    bool wechat_input_method_active_ = false;
    // 本次虚拟麦会话是否触发第三方输入法热键：wechat_input_method 模式 true；
    // virtual_mic 直通模式 false（不 SendDown/不 auto_switch，由应用自行取音识别）。
    bool wechat_session_uses_hotkey_ = false;
    // 是否已收到本次 wechat 会话的 audio_end 帧；用于 Stop 时判断是否需补 EOS 页。
    bool wechat_audio_end_received_ = false;
    // 是否已对本次会话发送 SendDown（首帧 Opus 解码成功才发送）；决定 Stop 是否配对 SendUp。
    bool wechat_hotkey_sent_down_ = false;
    // 当前 wechat 会话是否直连默认麦克风（方案 A 修订）：true 时停止路径跳过
    // 本端采集/渲染/设备切换拆除段（无管道可拆，WeType 自行停采）。
    bool wechat_session_direct_mic_ = false;
    // 本会话是否已打首帧延迟日志（wechat/直通两模式共用，每会话一次）。
    bool wechat_first_frame_logged_ = false;
    // 最近一次停止的 wechat 会话 session_id 与时刻：点按式 audio_end 抢跑 button_click
    // 时，用于识别并忽略迟到的停止 click，避免误启动新会话。
    std::optional<std::uint32_t> last_stopped_wechat_session_id_;
    std::optional<std::chrono::steady_clock::time_point> last_stopped_wechat_at_;
    // 首字延迟诊断锚点：HandleWechatInputMethodPrimaryButtonDown 入口记 now，各环节打印相对毫秒。
    // 纯观测用，不影响行为；用 optional 区分“无活跃会话”与“刚启动尚未到首帧”。
    std::optional<std::chrono::steady_clock::time_point> wechat_latency_anchor_;
    // 工厂注入（测试用 fake 解耦真实 WASAPI/SendInput）；默认空→make_unique 真实实现。
    std::function<std::unique_ptr<IVirtualMicRenderer>(const IVirtualMicRenderer::Options&)> wechat_renderer_factory_;
    std::function<std::unique_ptr<IWechatInputMethodHotkey>(const std::string&)> wechat_hotkey_factory_;
    // 自动切换默认录音设备：录音期切 eConsole 到 CABLE Output，松开切回。角色分离只切 eConsole，
    // eCommunications 保持真实麦不动。factory 为空时生产 COM 实现后续接入（暂 nullptr 降级）。
    std::function<std::unique_ptr<IDefaultAudioDeviceController>()> wechat_device_switcher_factory_;
    std::unique_ptr<IDefaultAudioDeviceController> wechat_device_switcher_;
    // Start 时记录的原 eConsole 默认设备 ID（有值=当前已切到 CABLE，Stop 切回此 ID）。
    std::optional<std::wstring> saved_default_capture_id_;
    // 持久化切换状态供崩溃自愈；空时用 config 目录推导。Start 检测残留 Restore，
    // 切换成功后 Save，切回后 Clear。
    std::filesystem::path device_switch_state_path_;
    std::filesystem::path DeviceSwitchStatePath() const;
    void RecoverDeviceSwitchStateIfNeeded();
    static constexpr double kMinimumRecordingDurationSeconds = 0.5;
    // button_up 后等 audio_end 的上限：固件 drain 完才发 END 再发 button_up，正常 END 先到；
    // 该窗口只覆盖 END notify 丢失或固件 stop 等待超时后尾帧仍在途的边角，给足 2s 余量。
    static constexpr std::chrono::milliseconds kAudioEndTimeout{2000};
    // recording 硬上限：button_up 与 audio_end 都丢失时的兜底，避免永久卡 listening。
    static constexpr std::chrono::seconds kRecordingHardTimeout{120};
    // 录音中音频帧停滞上限：正常 25fps 持续有帧，超过即判定链路卡死（button_up/audio_end 双丢）。
    static constexpr std::chrono::seconds kAudioStallTimeout{5};
    // finalizing 闲置上限：等 ASR final / LLM 精修期间无任何进展超过该时长则兜底退出。
    static constexpr std::chrono::seconds kFinalizingWatchdogTimeout{15};
    // manifest 缓存时长 = 周期检查间隔：桌面端每 12h 静默拉一次 manifest，
    // 连接/配对触发的检查在缓存期内直接复用，跨过缓存期才会真拉。
    static constexpr std::chrono::hours kFirmwareManifestCacheDuration{12};
};

} // namespace voicestick
