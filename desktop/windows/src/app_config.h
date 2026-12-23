#pragma once

#include "air_mouse_kin.h"
#include "voice_edit_command.h"
#include "subtitle_font_size.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace voicestick {

enum class AsrProvider {
    kVoiceStickCloud,
    kVolcengine,
    kTencent,
};

enum class InteractionMode {
    kHoldToTalk,
    // wechat 模式运行期派生：按下即录音跳过 300ms 阈值。不暴露到配置文件/UI，
    // InteractionModeFromName 不解析（保持回退 hold_to_talk），仅 coordinator 在
    // wechat 模式 + hold_to_talk 时构造并下发给固件。
    kHoldToTalkInstant,
    kClickToTalk,
};

enum class ImuWakeSensitivity {
    kLow,
    kMedium,
    kHigh,
};

enum class UiLanguage {
    kSystem,
    kEnglish,
    kSimplifiedChinese,
};

enum class OverlayThemeColor {
    kWhite,
    kAuto,
    kBlack,
    kPink,
    kGreen,
    kYellow,
    kBlue,
    kPurple,
};

enum class OverlayPosition {
    kCenter,
    kBottomCenter,
    kTopLeft,
    kTopRight,
    kBottomLeft,
    kBottomRight,
};

enum class OverlayThemeSize {
    kBig,
    kMedium,
    kSmall,
};

enum class OutputTarget {
    kFocusedApp,
    kSubtitle,
    kWechatInputMethod,
    // 虚拟麦克风直通：音频只渲染到系统虚拟麦克风，由当前应用自行取音识别，
    // 不触发第三方输入法热键、不切默认录音设备（应用内需选择虚拟麦克风）。
    kVirtualMic,
};

enum class TextTransform {
    kOriginal,
    kTranslate,
};

enum class BluetoothAddressKind : std::uint8_t {
    kUnspecified = 0,
    kPublic = 1,
    kRandom = 2,
};

struct PairedDeviceEntry {
    std::string device_id;
    std::uint64_t bluetooth_address = 0;
    BluetoothAddressKind address_kind = BluetoothAddressKind::kUnspecified;
    std::string name;
    std::string hardware;
    std::string firmware_version;
};

struct OutputProfile {
    OutputTarget target = OutputTarget::kFocusedApp;
    TextTransform transform = TextTransform::kOriginal;
    std::string translation_target = "en";

    bool operator==(const OutputProfile& other) const = default;
};

// MiniEncoderC 编码器设置。全局默认值存于 AppConfig::default_encoder_settings
//（TOML 顶层 encoder_* 键），[device.<id>.encoder] 表按设备整体覆盖。
struct EncoderSettings {
    // 旋转注入方向键开关（顺时针→Down、逆时针→Up，每格一次）。默认开启。
    bool to_arrow = true;
    // 旋转方向翻转：true 时顺时针→Up、逆时针→Down。默认关闭。
    bool rotation_invert = false;
    // 旋转顺时针/逆时针注入的按键（key_spec 语法，如 "down"/"ctrl+pageup"）。
    std::string rotate_cw_key = "down";
    std::string rotate_ccw_key = "up";
    // 旋转快慢分档阈值（格/秒）：窗口格速 = steps * 100，>= 阈值判快速档。默认 200。
    int rotate_fast_threshold = 200;
    // 快速档顺时针/逆时针注入的按键（key_spec 语法），默认翻页键。
    std::string rotate_cw_fast_key = "pagedown";
    std::string rotate_ccw_fast_key = "pageup";
    // 慢速注入延迟判定窗（ms）：慢速事件先挂起，窗内判快则整段丢弃（快甩加速段），
    // 到期无快速事件才按累计格数补注。0 = 关闭延迟判定（立即注入，旧行为）。默认 80。
    int rotate_decide_window_ms = 80;
    // 录音灯颜色：red/green/blue/yellow/purple/cyan/white/off。下发固件 NVS 持久化。
    std::string led_color = "red";
    // 单击动作："recording"（同主键录音语义）或 "key"（注入 press_key）。
    std::string press_action = "recording";
    // 单击自定义按键（action=key 时生效；空 = 未配置）。
    std::string press_key;
    // 双击动作："key"（注入 double_click_key，默认 enter=现行为）
    // 或 "recording"（双击开始/停止录音，经 remote_button 通道）。
    std::string double_click_action = "key";
    std::string double_click_key = "enter";

    bool operator==(const EncoderSettings& other) const = default;
};

// 小米蓝牙遥控器 2 Pro 设置。全局默认值存于 AppConfig::default_xiaomi_settings
//（标量仅结构默认值；key_map 全局默认在顶层 [xiaomi.keys] 表），
// [device.<id>.xiaomi]（及 .keys 子表）按设备整体覆盖，结构镜像 [device.<id>.encoder]。
struct XiaomiSettings {
    // ADPCM 解码后增益（dB），消费侧 ±24 限幅。默认 12.0。
    double gain_db = 12.0;
    // 语音键双击时序窗（ms）：第一次短击释放后等待第二次按下的最大窗口。默认 350。
    int double_click_ms = 350;
    // usage tap 增强按键识别（Doc/Plan/xiaomi-remote-usage-tap.md）：启用
    // back/volume_up/volume_down 三键（系统蓝牙栈丢弃）的探针注入链路。
    // 涉及 UAC 提权注入，默认关闭，用户在按键映射对话框主动开启。
    bool hid_tap_enabled = false;
    // 90Hz 高通滤波开关（直连链路去爆破音，Doc/Plan/xiaomi-direct-desktop-hpf-agc.md）。
    // 默认开。
    bool hpf = true;
    // 软件 AGC 开关（含 0.8FS 瞬时限幅）。默认开。
    bool agc = true;
    // 按键映射：button_id（见 xiaomi_buttons.h，mic 除外）→ key_spec 字符串
    //（空串=显式取消该键映射，覆盖全局默认）。空 map = 全部保持系统原生行为。
    std::map<std::string, std::string> key_map;

    bool operator==(const XiaomiSettings& other) const = default;
};

// 设备交互设置（IMU/体感）。全局默认值存于 AppConfig::default_interaction_settings
//（TOML 顶层 imu_wake_sensitivity/tap_to_arrow/tap_sensitivity/air_mouse_sensitivity_x/y 键，
// 向后兼容旧配置），[device.<id>.interaction] 表按设备整体覆盖；消费点统一走
// InteractionSettingsForDevice()。tau/invert_y/曲线等进阶体感参数仍属全局配置。
struct InteractionSettings {
    // IMU 唤醒灵敏度档（低/中/高）：映射固件唤醒阈值，越高越易从深睡被体感唤醒。默认低。
    ImuWakeSensitivity imu_wake_sensitivity = ImuWakeSensitivity::kLow;
    // 敲击手势映射方向键：双击设备外壳注入下方向键，在候选/选项间向下切换。默认关闭。
    bool tap_to_arrow = false;
    // 敲击灵敏度 1~10 档：1=最不灵敏（需大力敲），10=最灵敏（轻触即发）。默认 5。
    int tap_sensitivity = 5;
    // 体感鼠标左右（yaw）灵敏度档 1~10，映射 gain_x=sensitivity_x×48。默认 5。
    int air_mouse_sensitivity_x = 5;
    // 体感鼠标上下（pitch）灵敏度档 1~10，映射 gain_y=sensitivity_y×48。默认 5。
    int air_mouse_sensitivity_y = 5;

    bool operator==(const InteractionSettings& other) const = default;
};

struct WechatInputMethodConfig {
    // 触发第三方输入法语音输入的快捷键字符串（legacy 字段，仅向后兼容加载旧配置；
    // 运行时按触发模式取 hotkey_hold/hotkey_click，不再使用此字段）。
    std::string hotkey = "ctrl+win";
    // 长按式（hold_to_talk）触发热键，例如微信输入法的 "ctrl+win"。
    std::string hotkey_hold = "ctrl+win";
    // 点按式（click_to_talk）触发热键，例如 Typeless 的 "ralt"。
    std::string hotkey_click = "ralt";
    // 第三方输入法专属触发模式：长按式（hold_to_talk）或点按式（click_to_talk）。
    // 与全局 interaction_mode 解耦：wechat 的触发方式只影响 wechat 模式，
    // 不污染 focused_app/字幕的全局 interaction_mode（切输出目标时不再互相影响）。
    // 旧配置迁移：加载时若缺此字段，从顶层 interaction_mode 继承并把顶层重置为 kHoldToTalk。
    InteractionMode trigger_mode = InteractionMode::kHoldToTalk;
    // 第三方输入法会话模型（与 trigger_mode 正交）：hold_to_talk=按住式（WeType：
    // 启动 SendDown+repeat 维持、停止 SendUp）/ click_to_talk=点按式（Typeless：
    // 启动/停止 SendClick）。nullopt=未显式配置，运行时按 trigger_mode 推导
    //（访问时经 EffectiveSessionModel()，设置热切 trigger 后语义同步跟随）。
    // 方案 A（Doc/Rfc/xiaomi-wechat-click-toggle-2026-09-12.md）组合 =
    // trigger_mode=click_to_talk + session_model="hold_to_talk"：用户点按 toggle、
    // 对输入法维持按住注入（规避物理 F5 流对 WeType 静默期的毒化）。
    std::optional<InteractionMode> session_model;

    // 本会话生效的输入法会话模型：显式配置优先，否则跟随 trigger_mode。
    InteractionMode EffectiveSessionModel() const {
        return session_model.value_or(trigger_mode);
    }
    // 虚拟麦克风播放端名称子串，例如 "CABLE Input (VB-Audio Virtual Cable)"。
    std::string virtual_mic_playback_name = "CABLE Input";
    // 虚拟麦克风录音端名称子串，例如 "CABLE Output (VB-Audio Virtual Cable)"。
    // 与播放端是不同设备：播放端是 VoiceStick 写入的 eRender 设备（CABLE Input），
    // 录音端是系统录音设备（CABLE Output），auto_switch 切默认录音设备指向此端。
    std::string virtual_mic_capture_name = "CABLE Output";
    // 是否在录音期间自动将默认录音设备切换为虚拟麦克风。
    bool auto_switch_default_recording_device = false;

    // 按当前交互模式返回应使用的热键。kHoldToTalkInstant 归入长按式。
    std::string ActiveHotkey(InteractionMode mode) const {
        return mode == InteractionMode::kClickToTalk ? hotkey_click : hotkey_hold;
    }

    bool operator==(const WechatInputMethodConfig& other) const = default;
};

// 热词分类（分区管理）：name 为空字符串表示"默认"分类（UI 本地化显示，
// 避免界面语言硬编码）；words 为该分类独立存储的热词，上限 25 个。
struct HotwordCategory {
    static constexpr std::size_t kMaxWords = 25;
    std::string name;
    std::vector<std::string> words;
};

// 热词碟容量钳位（6..24）。
inline int HotwordTraySizeClamp(int size) {
    return size < 6 ? 6 : (size > 24 ? 24 : size);
}

// 本机麦克风模式配置（[local_asr] 段，Windows 端）：本机麦克风采集 + SenseVoice
// 本地离线识别 + 按住热键说话，无 BLE 设备也可语音输入（P1 核心闭环并入产品）。
// 默认关闭：不改变现有设备链路行为。
struct LocalAsrConfig {
    // 模式总开关：false 时按住说话热键完全旁路。
    bool enabled = false;
    // SenseVoice 模型目录（须含 model.int8.onnx + tokens.txt）。空 = exe 同级 models/。
    std::string models_dir;
    // 本地识别模型族（[local_asr].model）："sense-voice"（多语种自动识别）或
    // "cohere-transcribe"（Cohere Transcribe 2.0 Nano，多语种自动识别）。
    // 空/未知回退 sense-voice。
    std::string model = "sense-voice";
    // 按住说话热键键名（right ctrl 等，见 push_to_talk_key.h 支持列表）。
    std::string push_to_talk_key = "right ctrl";
    // 本地文本精修开关（L1 规则 + 本地 LLM 三层防御，见
    // Doc/Plan/local-text-refinement.md）。默认开：选本地识别的用户目的就是
    // 干净文本；模型缺失自动降级纯规则层并在设置界面明示。
    bool refine_enabled = true;
    // 精修 GGUF 模型路径。空 = models_dir（或 exe 旁 models/）下
    // Qwen3-1.7B-Q4_K_M/Qwen3-1.7B-Q4_K_M.gguf（下载向导的缓存布局同名）。
    std::string refine_model;
    // 精修 CPU 推理线程数（默认 6：SenseVoice 2 线程 + UI/注入留余量）。
    int refine_num_threads = 6;
    // 本地精修 system prompt（含 few-shot 示例）。空 = 内置默认
    // （LocalRefinementClient::BuildSystemPrompt）；多行文本，不 Trim。
    std::string refine_prompt;
    // 跨轮上下文纠错（Doc/Plan/local-asr-accuracy-and-cross-turn-refinement.md）：
    // 开启后本地精修携带最近 5 轮历史走纠正指令管线（模型只出「错词→纠正词」
    // 指令，拼音守卫代码层执行），纠错模型口径 Qwen3-4B（M0 spike GO 判定；
    // 4B 缺失时回退 1.7B，纠正能力降级为安全弱档）。默认关：改写能力先以
    // 设置开关观察（对齐「守卫保底不劣化」原则）。
    bool refine_cross_turn = false;
    // partial 流式节流周期（ms）：worker 对「当前全量音频」滚动重解码时，相邻两轮
    // **解码起点**的最小间隔——0.5s 门控外直接影响流式上屏间隔。单次推理耗时超过
    // 该值时下一轮立即追赶（背压退避），故实际上屏间隔 gap ≈ max(该值, 单次推理耗时)，
    // 长句不被推理二次放大。默认 300（2026-12-10 由 600 下调）；见
    // Doc/Plan/local-asr-streaming-latency-optimization.md §6 P0/P1c。
    int partial_interval_ms = 300;

    bool operator==(const LocalAsrConfig& other) const = default;
};

// 离线授权配置（[license] 段，Windows 端）：串码激活 + 30 天试用锚点 +
// 防时钟回拨 last_seen。见 Doc/Plan/offline-license-activation.md。
struct LicenseConfigEntry {
    // 原文串码（含连字符）。空 = 未激活，走试用/过期判定。
    std::string serial;
    // 试用期起锚（自 2026-01-01 的天数）。nullopt = 未锚定，
    // 运行时在首次启用本地识别后立即写入并保存。
    std::optional<std::uint32_t> trial_anchor_days;
    // 见过的最大日期（同口径，单调不减），时钟回拨检测与 7 天宽限。
    std::optional<std::uint32_t> last_seen_days;

    bool operator==(const LicenseConfigEntry& other) const = default;
};

// 语音编辑指令（[voice_edit] 段，Doc/Plan/voice-edit-commands.md）：说“删除/删掉最后
// 两个字/撤销”等指令，编辑最近一次语音注入到 focused_app 的文本。默认开启（零配置可用）。
struct VoiceEditConfig {
    // 总开关；false = 完全回到现状（指令按普通文本上屏）。
    bool enabled = true;
    // 单独说“删除/删掉”时删除的字数（1..10）。
    int default_chars = 1;
    // 单条显式数量指令允许删除的最大字数（1..1000，2026-12-10 起「不限字数」：
    // 上限只作配置层防御，实际删除量仍被注入文本长度 clamp）；超限按普通文本处理。
    int max_chars = 20;
    // L0 作用域时间窗（秒，10..600）。**语音删除路径已不再使用**（2026-12-10
    // 「删除不要时限」：字段可验证即删，不看注入时长；本字段仅供 targeted 批次 1
    // 域与撤销的时间窗）。
    int scope_seconds = 120;
    // L1 校验模式：strict / auto / off（见 Doc §6.5）。默认 auto。
    VoiceEditVerifyMode verify_mode = VoiceEditVerifyMode::kAuto;
    // auto 模式下字段/光标不可验证时允许盲删的时间窗（秒，0..30）。
    // 2026-12-10 起默认 0 = **禁止盲删**（读不到字段一律拒绝，绝不盲退格）；
    // Load 时旧值 8（历史默认）迁移为 0。>0 为显式开启的兼容逃生舱。
    int unverified_seconds = 0;
    // 批次 2（整框搜索域）：true（默认）= 无位置限定的「把X改成Y/删除X」在最近
    // 一次语音输入唯一命中时优先改它，否则扩展到整个输入框；false = 完全回到批次 1
    // 行为（回归开关）。与 macOS [voice_edit].field_scope 同名同默认。
    bool field_scope = true;
    // targeted 搜索域优先级：whole_field（默认，始终在光标所在文本框全文检索，
    // 不构建最近注入域、无 scope_seconds 时间窗）/ recent_first（原行为：Tier 1
    // 优先「最近一次语音输入」）。与 macOS [voice_edit].domain_mode 同名同默认；
    // whole_field 时启动归一化强制 field_scope=true。见
    // Doc/Plan/voice-edit-whole-field-scope.md。
    VoiceEditDomainMode domain_mode = VoiceEditDomainMode::kWholeField;

    bool operator==(const VoiceEditConfig& other) const = default;
};

// [voice_edit] 数值范围（Load 钳位与设置 UI 共用；设置 UI 只暴露 enabled 与
// default_chars，其余字段供 config.toml 手改）。
constexpr int kVoiceEditDefaultCharsMin = 1;
constexpr int kVoiceEditDefaultCharsMax = 10;
constexpr int kVoiceEditMaxCharsMin = 1;
constexpr int kVoiceEditMaxCharsMax = 1000;
constexpr int kVoiceEditScopeSecondsMin = 10;
constexpr int kVoiceEditScopeSecondsMax = 600;
constexpr int kVoiceEditUnverifiedSecondsMin = 0;
constexpr int kVoiceEditUnverifiedSecondsMax = 30;

struct AppConfig {
    static constexpr std::string_view minimum_compatible_firmware_version = "0.3.0";

    AsrProvider asr_provider = AsrProvider::kVolcengine;
    std::string voicestick_api_key;
    std::string voicestick_cloud_url = "wss://api.xiaozhi.me/voicestick/asr/";
    std::string volcengine_api_key;
    // 火山自学习平台热词表 / 替换词表 ID（控制台创建）。corpus 热词直传只在流式
    // 第一遍生效，二遍（enable_nonstream）最终文本不吃直传；词表走服务端账户绑定，
    // 是官方备用机制。为空不发送。
    std::string volcengine_boosting_table_id;
    std::string volcengine_correct_table_id;
    std::string tencent_secret_id;
    std::string tencent_secret_key;
    std::string tencent_appid;
    // 默认引擎 Hy-ASR（2026-12-17 起；能力与回退见 tencent_asr_engine.h）。
    std::string tencent_engine_model_type = "Hy-ASR";
    std::string tencent_hotword_id;
    std::string llm_base_url = "https://api.openai.com/v1";
    std::string llm_api_key;
    std::string llm_model = "gpt-5.5";
    // 关闭推理型 LLM 的深度思考模式：请求体注入 enable_thinking:false 与
    // chat_template_kwargs.enable_thinking:false，加快精修/翻译输出。
    // 默认开启；对接严格校验未知字段的 OpenAI 官方 API 报 400 时可设 false。
    bool llm_disable_thinking = true;
    // ASR 文本精修：用 LLM 对识别文本去停顿空格 / 修标点 / 去口头语。默认关闭，best-effort。
    bool refine_enabled = false;
    // 精修 system prompt 覆盖；为空时使用内置默认 prompt。
    std::string refine_prompt;
    // 热词处理：划词加词时用 LLM 从选中长文中提炼热词，只把提炼结果写入热词表。
    // 复用 llm_base_url/llm_api_key/llm_model。默认关闭。
    bool hotword_process_enabled = false;
    // 热词候选挖掘：每次识别会话完成后异步让 LLM 从最终文本提炼候选热词，
    // 同一词达阈值后经托盘通知+设置-热词区人工确认入表。默认关闭（多一次 LLM 调用）。
    bool hotword_mining_enabled = false;
    // 智能热词管理：上下文识别自动切换活跃分类 + 热词容量动态管理（软限 5 词监控、
    // 25 词上限按活跃度逐出/回收）。默认开启；关闭后恢复纯手动分区管理。
    bool smart_hotword_enabled = true;
    // 热词碟：跨分类高活跃热词聚合视图，ASR corpus 与精修热词段碟词优先。
    // 默认开启；关闭恢复"仅活跃分类"现状行为（Doc/Plan/hotword-tray-and-domain-context.md）。
    bool hotword_tray_enabled = true;
    // 碟容量（钳位 6..24）。默认 12。
    int hotword_tray_size = 12;
    // 入碟活跃度门槛（HotwordScore ≥ 该值）。默认 0.5。
    double hotword_tray_min_score = 0.5;
    // 内置领域 → 用户分类映射（TOML [hotword_domain_map] 表：领域名 = 分类名）。
    // 上下文识别命中内置领域而该领域名不是现有分类时，经此映射解析切换目标；
    // 未映射或映射的分类不存在则不切换。
    std::map<std::string, std::string> hotword_domain_map;
    // 热词提炼 system prompt 覆盖；为空时使用内置默认 prompt。
    std::string hotword_process_prompt;
    InteractionMode interaction_mode = InteractionMode::kHoldToTalk;
    UiLanguage ui_language = UiLanguage::kSystem;
    std::string resource_id = "volc.seedasr.sauc.duration";
    std::vector<std::string> asr_hotwords;
    // 标点名进 ASR 热词（分层垫底，punctuation_hotwords.{h,cc}；对齐 macOS
    // punctuation_hotwords_enabled，默认开）：治 ASR 对低频标点名的语言模型
    // 漂移（破折号→或者好等，2026-12-18 采样实证热词可纠正）。关闭回落旧行为。
    bool punctuation_hotwords_enabled = true;
    // 热词分区存储（事实源）：所有分类独立保存于 config.toml 的
    // hotword_categories（JSON 编码）；asr_hotwords 始终等于活跃分类的 words
    // （投影，供 ASR/精修/统计等下游零改动消费，并保持老版本兼容）。
    std::vector<HotwordCategory> hotword_categories;
    // 当前活跃分类名（空字符串 = 默认分类）：ASR 识别仅使用该分类的热词。
    std::string active_hotword_category;
    // 热词纠错映射：错误文本 -> 正确文本（TOML [hotword_corrections] 表）。
    // 划词点"纠错"保存；ASR 最终文本输出前自动按此表替换（ApplyHotwordCorrections）。
    std::map<std::string, std::string> hotword_corrections;
    std::vector<std::string> paired_device_ids;
    std::vector<PairedDeviceEntry> paired_devices;
    std::map<std::string, OverlayThemeColor> device_theme_colors;
    std::map<std::string, OverlayThemeSize> device_theme_sizes;
    std::map<std::string, OverlayPosition> device_overlay_positions;
    OutputProfile default_output_profile;
    WechatInputMethodConfig wechat_input_method;
    LocalAsrConfig local_asr;
    LicenseConfigEntry license;
    VoiceEditConfig voice_edit;
    std::map<std::string, OutputProfile> device_output_profiles;
    // 粘贴文本后是否自动按回车确认。默认关闭（用户手动回车，避免误提交）。
    bool auto_enter = false;
    // 句中插入去句末句号（[output].midline_strip_period，批次 1；默认 true）：
    // 光标后同一逻辑行还有非空白字符时，去掉注入文本末尾一个句号（。/．/.（前
    // 字符非 ASCII 字母数字））；！？不去。读不到字段不处理（双端同名同默认）。
    bool midline_strip_period = true;
    bool global_hotkey_enabled = true;
    std::string global_hotkey = "Alt+X";
    bool show_imu_debug = false;
    // 字幕字号（subtitle_font_size）：字幕窗口首选字号，20~120，默认 64。
    int subtitle_font_size = kSubtitleFontSizeDefault;
    // 设备交互设置：default_interaction_settings 为全局默认（TOML 顶层 imu_wake_sensitivity/
    // tap_to_arrow/tap_sensitivity/air_mouse_sensitivity_x/y 键，向后兼容旧配置），
    // device_interaction_settings 为 [device.<id>.interaction] 按设备覆盖；消费点统一走
    // InteractionSettingsForDevice()。
    InteractionSettings default_interaction_settings;
    std::map<std::string, InteractionSettings> device_interaction_settings;
    // MiniEncoderC 编码器设置：default_encoder_settings 为全局默认（TOML 顶层
    // encoder_* 键，向后兼容旧配置），device_encoder_settings 为 [device.<id>.encoder]
    // 按设备覆盖；消费点统一走 EncoderSettingsForDevice()。
    EncoderSettings default_encoder_settings;
    std::map<std::string, EncoderSettings> device_encoder_settings;
    // 小米遥控器设置：default_xiaomi_settings 为全局默认（标量仅结构默认值，
    // key_map 走顶层 [xiaomi.keys] 表），device_xiaomi_settings 为
    // [device.<id>.xiaomi]（含 .keys 子表）按设备覆盖；消费点统一走
    // XiaomiSettingsForDevice()。xiaomi_suppress_f5 为全局 F5 抑制开关（Windows）。
    XiaomiSettings default_xiaomi_settings;
    std::map<std::string, XiaomiSettings> device_xiaomi_settings;
    bool xiaomi_suppress_f5 = true;
    // 网关软件路由键长按连发间隔（ms）：按键映射对话框滑块调整，钳位
    // [30, 300]（对话框/连发状态机双重钳位），默认 120ms（音量键直触发同款）。
    int xiaomi_gateway_repeat_interval_ms = 120;
    // 体感鼠标：速度环时间常数（秒），手停滑行 ≈ 3×tau，越大缓停越长。默认 0.05。
    double air_mouse_tau = 0.05;
    // 体感鼠标：是否反转 Y 轴（适配用户习惯）。默认不反转。
    bool air_mouse_invert_y = false;
    // 体感鼠标：三段线性增益曲线参数（运行期可变，热调参面板可调）。
    // 默认 100/333/0.25/4.0（P2：low_factor 由 0.15→0.25 补偿固件死区 3.0→1.5dps 下调；
    // 阈值单位为固件缩放角速率 dps×REPORT_GAIN=4，对应物理特征点约 25/83 dps），
    // 详见 air_mouse_kin.h AirMouseCurveParams。曲线为平滑 sigmoid（无折角）。
    // 运行期组装时经 AirMouseCurveClamp 钳位（low<high 不变式、界限 [1,200]/[50,800]/factor[0.05,0.5]/[2,6]），配置文件可存原值。
    double air_mouse_curve_low_thresh = 100.0;
    double air_mouse_curve_high_thresh = 333.0;
    double air_mouse_curve_low_factor = 0.25;
    double air_mouse_curve_high_factor = 4.0;
    // 体感鼠标：控制模式。"angle" = 角度控制（theta 直接映射速度，回中即停）；
    // "rate" = 飞行摇杆/变化率控制（theta 映射加速度，回中后速度保持）。默认 "rate"。
    std::string air_mouse_control_mode = "rate";
    // 体感鼠标：方向锁中立区死区（角度），|theta| 小于此值时光标停并释放方向锁。默认 3.0，范围 1.0~10.0。
    double air_mouse_neutral_deadzone = 3.0;
    // 飞行摇杆模式参数：theta → 加速度增益。默认 80.0，范围 10.0~500.0。
    double air_mouse_rate_gain = 80.0;
    // 飞行摇杆模式参数：速度摩擦系数（1/s）。默认 0.05，范围 0.0~0.5。
    double air_mouse_rate_friction = 0.05;
    // 飞行摇杆模式参数：速度上限（像素/秒）。默认 4000.0，范围 500.0~8000.0。
    double air_mouse_rate_max_speed = 4000.0;
    // 开机自启动：默认开启（随系统登录启动，进入托盘）。
    bool launch_at_login = true;
    // 划词添加热词：启用全局鼠标钩子，划选文本后在选区附近弹出"添加到热词"按钮。
    // 默认关闭以避免常驻低级鼠标钩子。
    bool selection_hotword_enabled = false;
    bool debug_audio_cache = false;
    std::filesystem::path debug_audio_directory;
    // RNNoise 人声增强/降噪（ASR 前；PoC，默认关；仅主输入路径，字幕/微信路径不覆盖）。
    bool audio_noise_suppression = false;
    // 便携模式：当 exe 同级目录存在 config.toml 时自动激活，
    // 所有数据（配置/日志/调试音频）存储在 exe 目录而非 %APPDATA%。
    bool portable_mode = false;
    // 开发者模式：true 时设置对话框放出全部高级功能（API Key/资源 ID/LLM 凭据/
    // 输出目标/系统区/调试开关等）；false（默认，普通模式）只保留必要功能。
    // config.toml 手改依然生效，仅影响设置页可见性。
    bool developer_mode = false;

    // 返回 exe 所在目录，便携模式下所有数据的根目录。
    static std::filesystem::path PortableBaseDirectory();
    // 检测是否为便携模式：exe 同级目录存在 config.toml 文件。
    static bool IsPortableMode();
    static std::filesystem::path ConfigDirectory();
    static std::filesystem::path ConfigPath();
    // 首启种子配置：若 target 不存在且 template 存在，则复制 template 到 target。
    // 返回是否执行了复制。target 已存在不覆盖；template 不存在或复制失败均返回 false，不抛异常。
    static bool SeedConfigFromTemplate(const std::filesystem::path& template_path,
                                       const std::filesystem::path& target_path);
    static std::filesystem::path DefaultDebugAudioDirectory();
    static AppConfig Defaults();
    static AppConfig Load();
    static AppConfig Load(const std::filesystem::path& path);
    static const std::vector<std::string>& SupportedResourceIds();

    void Save() const;
    void Save(const std::filesystem::path& path) const;
    // 实际写入器（B9）：序列化到同目录 .tmp 后 MoveFileExW 原子替换，不处理
    // [license] 重取（Save 包装器负责）。一般不直接调用，测试可用。
    void WriteTo(const std::filesystem::path& path) const;
    // 运行时 Save：先重读磁盘最新凭据覆盖到副本再写回，避免内存过期凭据覆盖用户手改的 key。
    // onboarding/设置对话框保存仍用普通 Save()（需写入用户刚输入的 key）。
    void SavePreservingDiskCredentials() const;
    void SavePreservingDiskCredentials(const std::filesystem::path& path) const;
    // 设置/Onboarding 对话框专用 Save：合并磁盘凭据时，优先保留本对象内存中"用户刚输入"
    // 的非空值，磁盘值仅兜底空字段。等价于"普通 Save + 把内存里已过期的空凭据用磁盘值补回"。
    // 修复路径 B：切 provider 时普通 Save() 用内存空/旧凭据覆盖磁盘 key（如腾讯密钥丢失）。
    void SaveSettingsDialog() const;
    void SaveSettingsDialog(const std::filesystem::path& path) const;
    void SavePairedDevice(const PairedDeviceEntry& entry);
    void SavePairedDeviceInfo(const std::string& device_id,
                              const std::string& hardware,
                              const std::string& firmware_version);
    // 测试/工具用：同 SavePairedDeviceInfo，但写指定路径而非 ConfigPath()。
    void SavePairedDeviceInfo(const std::filesystem::path& path,
                              const std::string& device_id,
                              const std::string& hardware,
                              const std::string& firmware_version);
    // 用磁盘上的 [license] 覆盖本对象内存值。license 段由 LicenseRuntime 在 win32_app
    // 内存中维护，而协调器等组件持有的是更早的 config 快照；快照落盘前须调用本方法，
    // 否则会把磁盘上更新的试用锚点/last_seen/串码抹掉（见 SavePairedDeviceInfo）。
    void ReloadLicenseFromDisk(const std::filesystem::path& path);
    void RemovePairedDevice(const std::string& device_id);
    std::string ActiveApiKey() const;
    // 腾讯云 ASR 凭据：配置空则回退编译期内置值（预配置 MSI 分发用；不落盘）。
    std::string ActiveTencentSecretId() const;
    std::string ActiveTencentSecretKey() const;
    std::string ActiveTencentAppid() const;
    // DeepSeek LLM 凭据：配置空则回退编译期内置值（翻译/精修/热词提炼复用；不落盘）。
    std::string ActiveLlmApiKey() const;
    std::string ActiveLlmBaseUrl() const;
    std::string ActiveLlmModel() const;
    std::string ActiveWebsocketUrl() const;
    // Volcengine ASR resource_id：配置空则回退 SupportedResourceIds().front()
    // （volc.seedasr.sauc.duration）。修复首启 template resource_id="" 致 volcengine ASR
    // 缺 X-Api-Resource-Id 失败、需进设置切换一次供应商才可用的问题。
    std::string ActiveResourceId() const;
    OutputProfile OutputProfileForDevice(const std::optional<std::string>& device_id) const;
    // 返回设备有效编码器设置：有 [device.<id>.encoder] 覆盖时返回覆盖（加载时已用
    // 全局默认填平所有字段），否则返回全局默认。const 引用返回，旋转热路径零拷贝。
    const EncoderSettings& EncoderSettingsForDevice(const std::optional<std::string>& device_id) const;
    // 返回设备有效交互设置：有 [device.<id>.interaction] 覆盖时返回覆盖（加载时已用
    // 全局默认填平所有字段），否则返回全局默认。const 引用返回，体感热路径零拷贝。
    const InteractionSettings& InteractionSettingsForDevice(const std::optional<std::string>& device_id) const;
    // 返回设备有效小米遥控器设置：有 [device.<id>.xiaomi] 覆盖时返回覆盖（加载时已用
    // 全局默认填平所有字段），否则返回全局默认。
    const XiaomiSettings& XiaomiSettingsForDevice(const std::optional<std::string>& device_id) const;
};

// 内置 key（ActiveApiKey 非空）时向导跳过 kAsr 步；公开版无 key 仍需用户填写。
bool NeedsAsrStep(const AppConfig& config);

// 返回编译期内置凭据（预配置 MSI 分发用；公开构建为空）。
// 来源：CMake VOICESTICK_BUILTIN_* cache 变量 -> builtin_secrets.h 编译期常量。
std::string BuiltinApiKey();
std::string BuiltinTencentSecretId();
std::string BuiltinTencentSecretKey();
std::string BuiltinTencentAppid();
std::string BuiltinLlmApiKey();
std::string BuiltinLlmBaseUrl();
std::string BuiltinLlmModel();

// 通用回退纯函数：配置值优先，空则回退内置值。供腾讯云 SecretKey/AppId 与 LLM
// base_url/api_key/model 字段复用（这些字段不参与 ActiveApiKey 的 provider 分发）。
std::string ResolveActiveString(std::string_view config_value, std::string_view builtin_value);

// 解析当前生效的 ASR API Key：配置值优先；volcengine/tencent 模式空则回退内置 key。
// 抽成纯函数便于单元测试（不依赖编译期常量）。
// cloud 模式不回退内置 key（voicestick_api_key 无内置回退）。
std::string ResolveActiveApiKey(AsrProvider provider,
                                std::string_view voicestick_key,
                                std::string_view volcengine_key,
                                std::string_view tencent_id,
                                std::string_view builtin_volcengine_key,
                                std::string_view builtin_tencent_id);

std::string AsrProviderName(AsrProvider provider);
AsrProvider AsrProviderFromName(std::string_view name);
std::string InteractionModeName(InteractionMode mode);
InteractionMode InteractionModeFromName(std::string_view name);
std::string UiLanguageName(UiLanguage language);
UiLanguage UiLanguageFromName(std::string_view name);
UiLanguage UiLanguageFromLocaleName(std::wstring_view locale_name);
UiLanguage EffectiveUiLanguage(UiLanguage configured);
OverlayThemeColor DefaultOverlayThemeColor();
OverlayPosition DefaultOverlayPosition();
std::string OverlayThemeColorName(OverlayThemeColor color);
OverlayThemeColor OverlayThemeColorFromName(std::string_view name);
std::string OverlayThemeColorDisplayName(OverlayThemeColor color);
std::string OverlayThemeSizeName(OverlayThemeSize size);
OverlayThemeSize OverlayThemeSizeFromName(std::string_view name);
std::string OverlayThemeSizeDisplayName(OverlayThemeSize size);
std::string OverlayPositionName(OverlayPosition position);
OverlayPosition OverlayPositionFromName(std::string_view name);
std::string OverlayPositionDisplayName(OverlayPosition position);
std::string OutputTargetName(OutputTarget target);
OutputTarget OutputTargetFromName(std::string_view name);
std::string OutputTargetDisplayName(OutputTarget target);
std::string TextTransformName(TextTransform transform);
TextTransform TextTransformFromName(std::string_view name);
std::string TextTransformDisplayName(TextTransform transform);
std::vector<std::string> ParseDeviceIdList(std::string_view text);
std::vector<std::string> ParseHotwordList(std::string_view text);
// ===== 热词分区管理 =====
// 首次使用（无分区数据）时的预置分类：默认（空名）+ 语文/数学/程序/AI。
std::vector<HotwordCategory> DefaultHotwordCategories();
// 分区数据的 JSON 编解码（config.toml 单字段存储）：
// [{"name":"语文","words":"词1,词2"},...]；words 复用 ParseHotwordList 切分语法。
std::string EncodeHotwordCategories(const std::vector<HotwordCategory>& categories);
std::vector<HotwordCategory> ParseHotwordCategories(std::string_view json);
// 按名查找分类（空名 = 默认分类）；未找到返回 nullptr。
HotwordCategory* FindHotwordCategory(AppConfig& config, const std::string& name);
const HotwordCategory* FindHotwordCategory(const AppConfig& config, const std::string& name);
// 切换活跃分类并同步 asr_hotwords 投影；name 无效时回退第一个分类。
void SetActiveHotwordCategory(AppConfig& config, const std::string& name);
// 向活跃分类添加热词：分类内去重 + kMaxWords 上限，成功时同步 asr_hotwords。
// 返回 false = 重复或已满（调用方需区分时先自行查重）。
bool AddHotwordToActiveCategory(AppConfig& config, const std::string& word);
// Load 后对齐：无分区数据则预置（旧 asr_hotwords 迁入默认分类），活跃分类
// 无效则回退第一个，最后强制 asr_hotwords = 活跃分类 words。
void NormalizeHotwordCategories(AppConfig& config);
// 热词纠错自动替换（可单测纯函数）：在 text 中从左到右扫描，凡命中 corrections
// 键（错误文本）的位置用对应正确文本替换；替换结果不参与二次匹配（防 A->B、
// B->C 链式循环）。UTF-8 字节流按子串匹配，中文/英文均可。
std::string ApplyHotwordCorrections(
    const std::string& text,
    const std::map<std::string, std::string>& corrections);
std::string ImuWakeSensitivityName(ImuWakeSensitivity sensitivity);
ImuWakeSensitivity ImuWakeSensitivityFromName(std::string_view name);
std::string ImuWakeSensitivityDisplayName(ImuWakeSensitivity sensitivity);
int ImuWakeSensitivityThresholdLsb(ImuWakeSensitivity sensitivity);
// 将敲击灵敏度钳位到 1..10，越界或非法值返回默认档 5。
int TapSensitivityClamp(int level);
int AirMouseSensitivityClamp(int level);
double AirMouseTauClamp(double tau);
double AirMouseNeutralDeadzoneClamp(double deadzone);
// 飞行摇杆/变化率控制参数钳位。
double AirMouseRateGainClamp(double gain);
double AirMouseRateFrictionClamp(double friction);
double AirMouseRateMaxSpeedClamp(double max_speed);

} // namespace voicestick
