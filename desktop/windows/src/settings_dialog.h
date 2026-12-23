#pragma once

#include "app_config.h"
#include "hotword_activity.h"
#include "model_download_session.h"
#include "provider_combo.h"

#include <Windows.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace voicestick {

class ModelDownloadDialog;

class SettingsDialog {
public:
    // connected_device_ids/machine_guid 为打开时刻的快照（Win32App 每次重建本
    // 对话框，快照即最新值），供授权状态显示与激活验签的绑定键计算。
    SettingsDialog(HINSTANCE instance, HWND parent, AppConfig config,
                   std::vector<std::string> connected_device_ids = {},
                   std::string machine_guid = {});
    ~SettingsDialog();

    void Show();

    std::function<void(AppConfig)> on_config_changed;
    // 「活跃度…」按钮：打开热词活跃度可视化对话框（外壳接线协调器快照）。
    std::function<void()> on_open_hotword_activity;
    // 热词碟数据源（外壳接线 VoiceStickCoordinator::TakeHotwordTraySnapshot）：
    // 面板创建与「刷新」按钮时各取一次快照；未接线时显示空态。
    std::function<std::vector<HotwordTrayEntry>()> on_get_hotword_tray;

    // 外部配置变更同步（协调器智能热词自动切换/逐出/回收落盘后由外壳转发）：
    // 设置页打开期间活跃分类在后台被切换时，刷新分类下拉选中项、热词编辑框与热词碟，
    // 避免界面停留在旧分类（对话框持有 config 快照，不自动感知外部变更）。
    void SyncExternalHotwordConfig(const AppConfig& cfg);

    // 激活输入模态框内控件（独立小对话框，ID 仅在其内有效）。
    static constexpr UINT kIdLicensePromptLabel = 2050;
    static constexpr UINT kIdLicensePromptEdit = 2051;

private:
    static INT_PTR CALLBACK DialogProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param);
    INT_PTR HandleMessage(UINT message, WPARAM w_param, LPARAM l_param);
    LPCDLGTEMPLATE BuildDialogTemplate();
    void RebuildUi();
    void DestroyControls();
    void BuildControls();
    void LoadConfigIntoControls();
    void SaveSettings();
    void UpdateOutputTargetVisibility();
    void OnTriggerModeChanged();
    void UpdateProviderVisibility();
    void UpdateRefinePromptVisibility();
    void UpdateHotwordProcessPromptVisibility();
    // 开发者模式复选框切换：更新 developer_mode_ 并重新布局显隐高级功能。
    void OnDeveloperModeToggled();
    // 候选热词：从存储文件刷新待确认列表，并重填候选列表控件。
    void RefreshHotwordCandidates();
    void OnHotwordCandidateAdd();
    void OnHotwordCandidateDismiss();
    // 热词碟：取快照重填只读面板（chips 文本 + 提示行 n/容量）。
    void RefreshHotwordTray();
    // ===== 热词分区管理 =====
    // 重填分类下拉（显示 "名称 (n/25)"，默认分类本地化显示）并选中当前分类。
    void RefreshHotwordCategoryCombo();
    // 切换分类：编辑框内容存回旧分类，加载新分类热词。
    void OnHotwordCategoryChanged();
    // 新增分类（输入框校验后插入空分类并选中）。
    void OnHotwordCategoryAdd();
    // 删除当前分类（至少保留一个；删活跃分类则切换到剩余第一个）。
    void OnHotwordCategoryDelete();
    // 编辑框内容（ParseHotwordList + 25 上限截断）写回 loaded_hotword_category_ 分类。
    void StoreCurrentCategoryWords();
    void ApplyTrialApiKey();
    // 授权（离线激活）：刷新状态行（EvaluateLicense 纯函数，不依赖协调器）。
    void RefreshLicenseStatus();
    // 「激活…」：模态输入串码 → 归一化设备 + MachineGuid 验签 → 落盘 + 热更。
    void OnActivateLicense();
    // 激活输入模态框（内存 DLGTEMPLATE + edit + OK/Cancel）；取消返回 false。
    bool PromptLicenseSerial(std::wstring* serial, UiLanguage language);
    static INT_PTR CALLBACK LicensePromptDialogProc(HWND hwnd, UINT message,
                                                    WPARAM w_param, LPARAM l_param);
    void ChooseDebugDirectory();
    // 通用文件夹选择（IFileDialog FOS_PICKFOLDERS）：选定路径写入目标编辑框，
    // ChooseDebugDirectory 与本地识别模型目录共用。
    void ChooseFolderInto(HWND target_edit);
    // 本地语音识别：模型目录浏览 + 即时有效性回显（与启动校验同一口径）。
    void ChooseLocalMicModelsDir();
    void UpdateLocalMicModelsStatus();
    // 拉起本地模型下载向导；ASR 成功后回填模型目录编辑框并刷新状态回显。
    void OpenModelDownloadDialog();
    // 本地文本精修：复选框勾选态与模型在位状态回显（与外壳装配同一解析口径）。
    bool IsLocalRefineChecked() const;
    bool IsLocalRefineCrossChecked() const;
    void UpdateLocalRefineStatus();
    // 虚拟麦克风改名：把录音端设备显示名改为设备名（如 VS-091C），提权子进程执行。
    void OnRenameVirtualMicButton();
    // 启动频谱查看器（scripts/e2e_test/spectrogram_server.py，经 py/python 启动）。
    void OpenSpectrogramViewer();
    bool IsLabelControl(HWND control) const;
    // 说明文字悬浮提示：更新 ⓘ 图标绑定的 Tooltip 文案。
    void UpdateInfoTipText(HWND icon, const std::wstring& text);
    // 自绘 ⓘ 图标（圆环 + 居中 i；颜色随系统热链接色）。
    void DrawInfoIcon(const DRAWITEMSTRUCT& draw) const;
    int Dp(int px) const;
    // 按声明式布局表重新定位所有控件并按可见行数动态调整窗口高度。
    void Relayout();
    // 按客户区高度调整窗口尺寸（顶部固定，底部伸缩）。
    void ResizeWindow(int client_h);
    // 行内条件：apply_trial_button 显隐 + api_key_edit 宽度，在 Relayout 末尾调用。
    void ApplyApiKeyLayout();
    // 提供方下拉框当前是否选中「本地语音识别」末位虚拟项（索引映射见 provider_combo.h）。
    bool ProviderComboLocalSelected() const;
    // 提供方下拉框当前云端项对应的提供方（选中本地虚项时回退 config_.asr_provider；
    // 调用方判断云端行显隐时须先排除本地项）。
    AsrProvider SelectedCloudProvider() const;
    // 重填「腾讯引擎模型」下拉：可选引擎 + 配置了列表外引擎时追加的原值
    //（对齐 macOS rebuildTencentEnginePopupItems），并选中当前配置值。
    void RebuildTencentEngineCombo();
    // 识别模型族下拉当前选中项（索引 0=SenseVoice、1=Cohere；无控件时回退 SenseVoice）。
    LocalAsrModel SelectedLocalModel() const;

    // 布局模型：把每行/块抽象为可独立显隐的条目，Relayout 统一应用定位。
    struct LayoutPart {
        HWND control;
        int x;
        int y_off;  // 相对行基线 y 的偏移
        int w;
        int h;
        // true=仅参与定位，显隐交给外部（如 apply_trial_button 行内条件按钮），
        // 避免 Relayout 在可见行上 ShowWindow(SW_SHOW) 覆盖外部隐藏。
        bool defer_visibility = false;
    };
    struct LayoutEntry {
        int advance;                         // 该项可见时推进的 y（Dp 换算后）
        std::vector<LayoutPart> parts;       // 该项的控件
        std::function<bool()> visible;       // 空 = 始终可见
    };

    HINSTANCE instance_;
    HWND parent_;
    HWND hwnd_ = nullptr;
    AppConfig config_;
    // 授权区块（离线激活）输入快照：打开时刻的已连接设备 ID 与本机 MachineGuid。
    std::vector<std::string> connected_device_ids_;
    std::string machine_guid_;
    UINT dpi_ = 96;
    // 开发者模式：true 时设置页放出全部高级功能。从 config_.developer_mode 加载，
    // 切换复选框时实时更新并 Relayout，无需重建控件。
    bool developer_mode_ = false;

    HWND language_combo_ = nullptr;
    HWND developer_mode_check_ = nullptr;
    HWND provider_combo_ = nullptr;
    // 当前配置为 voicestick_cloud 时，下拉框 0 号位临时插入 "VoiceStick Cloud"（老配置兼容）。
    bool provider_combo_has_cloud_ = false;
    HWND api_key_edit_ = nullptr;
    HWND apply_trial_button_ = nullptr;
    HWND resource_combo_ = nullptr;
    // 腾讯引擎模型下拉（选腾讯云时显示，对所有用户可见；对齐 macOS 设置页）。
    HWND tencent_engine_combo_ = nullptr;
    // 下拉各项对应的引擎 ID（显示文案随语言/翻译变化，保存时按索引映射回 ID）。
    std::vector<std::string> tencent_engine_ids_;
    HWND hotwords_edit_ = nullptr;
    // 热词分区管理：分类下拉 + 新增/删除按钮；编辑框始终显示 loaded_hotword_category_
    // 分类的内容。分类增删改仅驻内存，随"保存"落盘，取消丢弃。
    HWND hotword_category_combo_ = nullptr;
    HWND hotword_category_add_button_ = nullptr;
    HWND hotword_category_delete_button_ = nullptr;
    std::string loaded_hotword_category_;
    // 智能热词管理：开关（上下文自动切换 + 冷词自动清理）+ 活跃度对话框入口。
    HWND smart_hotword_check_ = nullptr;
    HWND hotword_activity_button_ = nullptr;
    // 热词碟块（只读面板）：标题 + 刷新按钮 + chips 只读编辑框 + 提示行。
    HWND tray_label_ = nullptr;
    HWND tray_refresh_button_ = nullptr;
    HWND tray_edit_ = nullptr;
    HWND tray_info_ = nullptr;
    // 说明文字改悬浮提示后，各 ⓘ 图标与 Tooltip 文案存储（Tooltip 注册期间的稳定指针）。
    HWND tooltip_hwnd_ = nullptr;
    // 实际生效的 TOOLINFO 大小：无 comctl32 v6 清单时 v5 控件只接受 V1 大小。
    UINT tooltip_toolinfo_size_ = 0;
    std::vector<HWND> info_icon_controls_;
    HWND voice_edit_info_ = nullptr;
    HWND tencent_engine_info_ = nullptr;
    HWND hotwords_info_ = nullptr;
    std::wstring voice_edit_info_text_;
    std::wstring tencent_engine_info_text_;
    std::wstring hotwords_info_text_;
    std::wstring tray_info_text_;
    HWND candidates_label_ = nullptr;
    HWND candidates_list_ = nullptr;
    HWND candidate_add_button_ = nullptr;
    HWND candidate_dismiss_button_ = nullptr;
    // 当前待确认的候选热词（与 candidates_list_ 行序一一对应）。
    std::vector<std::string> candidate_words_;
    HWND llm_base_url_edit_ = nullptr;
    HWND llm_api_key_edit_ = nullptr;
    HWND llm_model_edit_ = nullptr;
    HWND refine_check_ = nullptr;
    HWND refine_prompt_label_ = nullptr;
    HWND refine_prompt_edit_ = nullptr;
    HWND hotword_process_check_ = nullptr;
    HWND hotword_process_prompt_label_ = nullptr;
    HWND hotword_process_prompt_edit_ = nullptr;
    HWND launch_at_login_check_ = nullptr;
    HWND selection_hotword_check_ = nullptr;
    HWND debug_audio_check_ = nullptr;
    HWND show_imu_debug_check_ = nullptr;
    HWND output_target_combo_ = nullptr;
    HWND subtitle_font_size_combo_ = nullptr;
    std::vector<int> subtitle_font_size_choices_;
    HWND wechat_hotkey_edit_ = nullptr;
    HWND wechat_hotkey_label_ = nullptr;
    HWND trigger_mode_label_ = nullptr;
    HWND trigger_mode_hold_radio_ = nullptr;
    HWND trigger_mode_click_radio_ = nullptr;
    // 编辑框当前显示的热键所属触发模式（切换 radio 时据此存回对应模式字段）。
    InteractionMode loaded_hotkey_mode_ = InteractionMode::kHoldToTalk;
    HWND debug_dir_edit_ = nullptr;
    HWND resource_label_ = nullptr;
    // 本地语音识别（原「本机麦克风」区合并进「语音识别」，见
    // Doc/Plan/asr-settings-local-provider-merge.md）：模型目录 + 有效性回显，
    // 选中提供方下拉框「本地语音识别」时显示；按住说话热键移托管盘菜单。
    // 识别模型族（[local_asr].model）：SenseVoice 或 Cohere Transcribe 2.0 Nano
    //（均多语种自动识别）。
    HWND local_model_combo_ = nullptr;
    HWND local_mic_models_dir_edit_ = nullptr;
    HWND local_mic_models_dir_browse_button_ = nullptr;
    // 模型目录有效性回显（✓ 就绪 / ✗ 缺文件），与 Resolve+Validate 同口径。
    HWND local_mic_models_status_label_ = nullptr;
    // 「下载模型…」：拉起 ModelDownloadDialog（本地模型按需下载向导）。
    HWND local_mic_download_button_ = nullptr;
    std::unique_ptr<ModelDownloadDialog> model_download_dialog_;
    // 本地文本精修（Doc/Plan/local-text-refinement.md）：复选框 + 精修 GGUF
    // 模型状态回显（✓ Qwen3-1.7B 在位 / ✗ 缺模型仅规则精修）。
    HWND local_refine_check_ = nullptr;
    HWND local_refine_status_label_ = nullptr;
    HWND local_refine_prompt_label_ = nullptr;
    HWND local_refine_prompt_edit_ = nullptr;
    // 跨轮上下文纠错（refine_cross_turn）：勾选后携带最近 5 轮历史走纠正
    // 指令管线，模型档位切 Qwen3-4B 优先（M3）。
    HWND local_refine_cross_check_ = nullptr;
    // 授权（离线激活）：状态行 + 「激活…」按钮（Doc/Plan/offline-license-activation.md）。
    HWND license_status_label_ = nullptr;
    HWND license_activate_button_ = nullptr;
    // 语音编辑指令（Doc/Plan/voice-edit-commands.md）：开关 + 单独说“删除”时删除字数。
    HWND voice_edit_enable_check_ = nullptr;
    HWND voice_edit_default_chars_combo_ = nullptr;
    HWND save_button_ = nullptr;
    HWND cancel_button_ = nullptr;
    HFONT ui_font_ = nullptr;
    HFONT title_font_ = nullptr;
    int scroll_pos_ = 0;  // 垂直滚动位置（像素，Dp 换算后）
    std::vector<BYTE> dialog_template_;
    std::vector<HWND> all_controls_;
    std::vector<HWND> label_controls_;
    std::vector<HWND> title_controls_;
    std::vector<LayoutEntry> layout_;

    static constexpr int kClientWidth = 580;
    // 编码器区块与设备交互区块已迁出到设备级对话框（编码器 13 行 + 设备交互 6 行）。
    static constexpr int kClientHeight = 780;
    static constexpr UINT kIdLanguageCombo = 2000;
    static constexpr UINT kIdProviderCombo = 2001;
    static constexpr UINT kIdApiKeyEdit = 2002;
    static constexpr UINT kIdResourceCombo = 2003;
    static constexpr UINT kIdHotwordsEdit = 2004;
    static constexpr UINT kIdLlmBaseUrlEdit = 2005;
    static constexpr UINT kIdLlmApiKeyEdit = 2006;
    static constexpr UINT kIdLlmModelEdit = 2007;
    static constexpr UINT kIdRefineText = 2016;
    static constexpr UINT kIdLaunchAtLogin = 2009;
    static constexpr UINT kIdDebugAudio = 2010;
    static constexpr UINT kIdShowImuDebug = 2017;
    static constexpr UINT kIdDebugDirEdit = 2011;
    static constexpr UINT kIdChooseDir = 2012;
    static constexpr UINT kIdSave = 2013;
    static constexpr UINT kIdCancel = 2014;
    static constexpr UINT kIdApplyTrialApiKey = 2015;
    static constexpr UINT kIdRefinePromptEdit = 2022;
    static constexpr UINT kIdOutputTarget = 2026;
    static constexpr UINT kIdWechatHotkey = 2027;
    static constexpr UINT kIdWechatVirtualMic = 2028;
    static constexpr UINT kIdWechatAutoSwitch = 2029;
    static constexpr UINT kIdWechatVirtualMicCapture = 2030;
    static constexpr UINT kIdTriggerModeHold = 2031;
    static constexpr UINT kIdTriggerModeClick = 2032;
    static constexpr UINT kIdSelectionHotword = 2033;
    static constexpr UINT kIdHotwordProcessEnable = 2034;
    static constexpr UINT kIdHotwordProcessPromptEdit = 2035;
    static constexpr UINT kIdHotwordCandidateList = 2036;
    static constexpr UINT kIdHotwordCandidateAdd = 2037;
    static constexpr UINT kIdHotwordCandidateDismiss = 2038;
    static constexpr UINT kIdDeveloperMode = 2039;
    static constexpr UINT kIdOpenSpectrogram = 2040;
    static constexpr UINT kIdRenameVirtualMic = 2041;
    static constexpr UINT kIdLocalMicModelsDirEdit = 2042;
    static constexpr UINT kIdLocalMicModelsDirBrowse = 2044;
    static constexpr UINT kIdLocalRefineCheck = 2045;
    static constexpr UINT kIdLocalRefinePromptEdit = 2046;
    static constexpr UINT kIdLocalMicModelsDownload = 2047;
    static constexpr UINT kIdLocalRefineCrossCheck = 2048;
    static constexpr UINT kIdLicenseActivate = 2049;
    // 语音编辑指令（Doc/Plan/voice-edit-commands.md）：设置区块控件 ID。
    static constexpr UINT kIdVoiceEditEnable = 2052;
    static constexpr UINT kIdVoiceEditDefaultChars = 2053;
    // 热词分类/智能热词/活跃度/热词碟（本地热词功能）：合并分支时原 2042-2048
    // 与本地精修/许可控件 ID 冲突，重编号为 2054-2060（引用处均为符号名）。
    static constexpr UINT kIdHotwordCategoryCombo = 2054;
    static constexpr UINT kIdHotwordCategoryAdd = 2055;
    static constexpr UINT kIdHotwordCategoryDelete = 2056;
    static constexpr UINT kIdSmartHotwordEnable = 2057;
    static constexpr UINT kIdHotwordActivity = 2058;
    static constexpr UINT kIdHotwordTrayRefresh = 2059;
    static constexpr UINT kIdHotwordTrayEdit = 2060;
    // 识别模型族下拉（本地语音识别区，选中「本地语音识别」时可见）。
    static constexpr UINT kIdLocalModelCombo = 2061;
    // 腾讯引擎模型下拉（选腾讯云时显示；对齐 macOS 设置页）。
    static constexpr UINT kIdTencentEngineCombo = 2062;
    // 字幕字号下拉（输出目标=字幕时显示，20~120）。
    static constexpr UINT kIdSubtitleFontSize = 2063;
};

} // namespace voicestick
