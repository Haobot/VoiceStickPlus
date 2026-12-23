#include "settings_dialog.h"
#include "ble_protocol.h"
#include "dpi_util.h"
#include "default_audio_device_controller.h"
#include "hotword_candidate_miner.h"
#include "hotword_extractor.h"
#include "key_spec.h"
#include "license.h"
#include "llm_refinement_client.h"
#include "localization.h"
#include "local_asr_client_win.h"
#include "local_refinement_client.h"
#include "log.h"
#include "model_download_dialog.h"
#include "model_manifest.h"
#include "serial_base32.h"
#include "tencent_asr_engine.h"
#include "voice_stick_cloud_api_win.h"
#include "virtual_mic_renamer.h"

#include <ShlObj.h>
#include <CommCtrl.h>
#include <Shellapi.h>

#include <algorithm>
#include <cwctype>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace voicestick {

namespace {

// 字幕字号下拉候选（20~120；当前配置不在表内时 Load 会补一项）。
constexpr int kSubtitleFontSizeChoices[] = {
    20, 24, 28, 32, 36, 40, 44, 48, 52, 56, 60, 64, 72, 80, 96, 112, 120,
};

std::wstring Utf16(std::string_view text) {
    if (text.empty()) return {};
    const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                        static_cast<int>(text.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        wide.data(), len);
    return wide;
}

std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), len, nullptr, nullptr);
    return out;
}

void AlignDialogData(std::vector<BYTE>* buffer, std::size_t alignment) {
    while (buffer->size() % alignment != 0) buffer->push_back(0);
}

void AppendDialogData(std::vector<BYTE>* buffer, const void* data, std::size_t size) {
    const auto* bytes = static_cast<const BYTE*>(data);
    buffer->insert(buffer->end(), bytes, bytes + size);
}

void AppendDialogWord(std::vector<BYTE>* buffer, WORD value) {
    AppendDialogData(buffer, &value, sizeof(value));
}

void AppendDialogWideString(std::vector<BYTE>* buffer, const wchar_t* text) {
    if (!text) {
        AppendDialogWord(buffer, 0);
        return;
    }
    while (*text) {
        AppendDialogWord(buffer, static_cast<WORD>(*text));
        ++text;
    }
    AppendDialogWord(buffer, 0);
}

std::wstring GetWindowText(HWND hwnd) {
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring text(static_cast<std::size_t>(len) + 1, L'\0');
    GetWindowTextW(hwnd, text.data(), len + 1);
    text.resize(static_cast<std::size_t>(len));
    return text;
}

std::string JoinHotwords(const std::vector<std::string>& hotwords) {
    std::string text;
    for (const auto& hotword : hotwords) {
        if (!text.empty()) text += "\r\n";
        text += hotword;
    }
    return text;
}

HWND CreateLabel(HWND parent, const wchar_t* text, int x, int y, int w, int h, HINSTANCE inst) {
    return CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_RIGHT,
                           x, y, w, h, parent, nullptr, inst, nullptr);
}

HWND CreateLeftLabel(HWND parent, const wchar_t* text, int x, int y, int w, int h, HINSTANCE inst) {
    return CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                           x, y, w, h, parent, nullptr, inst, nullptr);
}

HWND CreateEdit(HWND parent, int x, int y, int w, int h, UINT id, HINSTANCE inst,
                DWORD extra_style = 0) {
    return CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                           WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | extra_style,
                           x, y, w, h, parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
                           inst, nullptr);
}

HWND CreateMultilineEdit(HWND parent, int x, int y, int w, int h, UINT id, HINSTANCE inst) {
    return CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                           WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE |
                               ES_AUTOVSCROLL | ES_WANTRETURN,
                           x, y, w, h, parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
                           inst, nullptr);
}

// 多行编辑控件返回 CRLF，LLM 提示词用 LF：保存前统一归一化。
std::string NormalizeEditNewlines(std::string_view text) {
    std::string normalized;
    normalized.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
            normalized.push_back('\n');
            ++i;
        } else if (text[i] == '\r') {
            normalized.push_back('\n');
        } else {
            normalized.push_back(text[i]);
        }
    }
    return normalized;
}

// 候选热词列表：LISTBOX，LBS_NOTIFY 使选区变化以 WM_COMMAND 上报父窗口。
HWND CreateListBox(HWND parent, int x, int y, int w, int h, UINT id, HINSTANCE inst) {
    return CreateWindowExW(0, L"LISTBOX", L"",
                           WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | LBS_NOTIFY,
                           x, y, w, h, parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
                           inst, nullptr);
}

HWND CreateButton(HWND parent, const wchar_t* text, int x, int y, int w, int h,
                  UINT id, HINSTANCE inst, DWORD style = BS_PUSHBUTTON) {
    return CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | style,
                           x, y, w, h, parent,
                           reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), inst, nullptr);
}

HWND CreateCombo(HWND parent, int x, int y, int w, int h, UINT id, HINSTANCE inst) {
    return CreateWindowExW(0, L"COMBOBOX", L"",
                           WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                           x, y, w, h, parent,
                           reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), inst, nullptr);
}

HWND CreateTrackbar(HWND parent, int x, int y, int w, int h, UINT id, HINSTANCE inst) {
    return CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                           WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_AUTOTICKS,
                           x, y, w, h, parent,
                           reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), inst, nullptr);
}

// 分组标题：左对齐静态文本，由调用方记入 title_controls_ 套用加粗字体。
HWND CreateSectionTitle(HWND parent, const wchar_t* text, int x, int y, int w, int h, HINSTANCE inst) {
    return CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                           x, y, w, h, parent, nullptr, inst, nullptr);
}

// 组间水平分隔线：SS_ETCHEDHORZ 自绘背景，不应被 WM_CTLCOLORSTATIC 设为透明。
HWND CreateSeparator(HWND parent, int x, int y, int w, int h, HINSTANCE inst) {
    return CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_ETCHEDHORZ,
                           x, y, w, h, parent, nullptr, inst, nullptr);
}

// 量测文本像素宽（按当前 DPI 字体）：把 ⓘ 图标紧贴行标签/小节标题文字放置。
int MeasureTextWidthPx(HWND hwnd, HFONT font, const std::wstring& text) {
    if (!hwnd || !font || text.empty()) return 0;
    HDC dc = GetDC(hwnd);
    if (!dc) return 0;
    HGDIOBJ old_font = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
    SelectObject(dc, old_font);
    ReleaseDC(hwnd, dc);
    return size.cx;
}

// 文案占位符替换："{0}"/"{1}"... 依序替换为 values。
std::wstring FormatText(std::wstring text, std::initializer_list<std::wstring> values) {
    int index = 0;
    for (const auto& value : values) {
        const std::wstring placeholder = L"{" + std::to_wstring(index++) + L"}";
        std::size_t pos = 0;
        while ((pos = text.find(placeholder, pos)) != std::wstring::npos) {
            text.replace(pos, placeholder.size(), value);
            pos += value.size();
        }
    }
    return text;
}

// ===== 模态文本输入框（内存 DLGTEMPLATE，无资源依赖）=====
// 用于热词分类名输入：确定返回输入文本（宽字符，未 Trim），取消返回空。
constexpr WORD kPromptForTextEditId = 2100;

struct PromptForTextState {
    std::wstring result;
};

INT_PTR CALLBACK PromptForTextProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param) {
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(hwnd, DWLP_USER, l_param);
        HWND parent = GetParent(hwnd);
        if (parent) {
            RECT parent_rect{}, dialog_rect{};
            GetWindowRect(parent, &parent_rect);
            GetWindowRect(hwnd, &dialog_rect);
            SetWindowPos(hwnd, nullptr,
                         parent_rect.left + ((parent_rect.right - parent_rect.left) -
                                             (dialog_rect.right - dialog_rect.left)) / 2,
                         parent_rect.top + ((parent_rect.bottom - parent_rect.top) -
                                            (dialog_rect.bottom - dialog_rect.top)) / 3,
                         0, 0, SWP_NOSIZE | SWP_NOZORDER);
        }
        return TRUE;
    }
    if (message == WM_COMMAND) {
        const int id = LOWORD(w_param);
        if (id == IDOK) {
            auto* state = reinterpret_cast<PromptForTextState*>(
                GetWindowLongPtrW(hwnd, DWLP_USER));
            if (state) {
                HWND edit = GetDlgItem(hwnd, kPromptForTextEditId);
                const int len = GetWindowTextLengthW(edit);
                state->result.resize(static_cast<std::size_t>(len));
                GetWindowTextW(edit, state->result.data(), len + 1);
            }
            EndDialog(hwnd, 1);
            return TRUE;
        }
        if (id == IDCANCEL) {
            EndDialog(hwnd, 0);
            return TRUE;
        }
    }
    return FALSE;
}

// 弹出文本输入模态框；确定返回输入内容，取消/关闭返回空串。
std::wstring PromptForText(HWND parent, const std::wstring& title, const std::wstring& prompt,
                           const std::wstring& ok_text, const std::wstring& cancel_text) {
    std::vector<BYTE> buffer;
    AlignDialogData(&buffer, 4);
    DLGTEMPLATE dialog{};
    dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT;
    dialog.cdit = 4;
    dialog.cx = 182;
    dialog.cy = 64;
    AppendDialogData(&buffer, &dialog, sizeof(dialog));
    AppendDialogWord(&buffer, 0);  // menu
    AppendDialogWord(&buffer, 0);  // class
    AppendDialogWideString(&buffer, title.c_str());
    AppendDialogWord(&buffer, 9);  // font size
    AppendDialogWideString(&buffer, L"Segoe UI");

    auto append_item = [&buffer](DWORD style, short x, short y, short cx, short cy,
                                 WORD id, WORD class_atom, const wchar_t* title_text) {
        AlignDialogData(&buffer, 4);
        DLGITEMTEMPLATE item{};
        item.style = style;
        item.x = x;
        item.y = y;
        item.cx = cx;
        item.cy = cy;
        item.id = id;
        AppendDialogData(&buffer, &item, sizeof(item));
        AppendDialogWord(&buffer, 0xFFFF);  // 预定义类
        AppendDialogWord(&buffer, class_atom);
        AppendDialogWideString(&buffer, title_text);
        AppendDialogWord(&buffer, 0);  // creation data
    };
    constexpr WORD kStaticAtom = 0x0082;
    constexpr WORD kEditAtom = 0x0081;
    constexpr WORD kButtonAtom = 0x0080;
    append_item(WS_CHILD | WS_VISIBLE, 10, 10, 162, 8, static_cast<WORD>(-1),
                kStaticAtom, prompt.c_str());
    append_item(WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | WS_BORDER,
                10, 22, 162, 14, kPromptForTextEditId, kEditAtom, L"");
    append_item(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                64, 42, 45, 14, IDOK, kButtonAtom, ok_text.c_str());
    append_item(WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                118, 42, 45, 14, IDCANCEL, kButtonAtom, cancel_text.c_str());

    PromptForTextState state;
    INT_PTR ok = DialogBoxIndirectParamW(GetModuleHandleW(nullptr),
                                         reinterpret_cast<LPCDLGTEMPLATE>(buffer.data()),
                                         parent, PromptForTextProc,
                                         reinterpret_cast<LPARAM>(&state));
    return ok ? state.result : std::wstring();
}

// days（自 2026-01-01）→ "YYYY-MM-DD"（Howard Hinnant civil_from_days 逆变换，
// 与 license.cc DateToDays 互逆）。
std::string LicenseDateString(std::uint32_t days_since_epoch) {
    const std::int64_t z =
        static_cast<std::int64_t>(days_since_epoch) + 719468 + kLicenseEpochDays;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    const int year =
        static_cast<int>(yoe) + static_cast<int>(era) * 400 + (m <= 2 ? 1 : 0);
    char buffer[16] = {};
    snprintf(buffer, sizeof(buffer), "%04d-%02u-%02u", year, m, d);
    return buffer;
}

// 本地化模板里的首个占位符替换（"%d"/"%s" 调用点替换，仿 kModelDownloadDiskSpace）。
std::string ReplaceFirst(std::string text, std::string_view token, const std::string& value) {
    const auto pos = text.find(token);
    if (pos == std::string::npos) return text;
    text.replace(pos, token.size(), value);
    return text;
}

// 激活输入模态框的内存模板：static 提示 + edit + OK/Cancel（DS_SETFONT，
// 文本运行时填充——提示/标题/按钮均走本地化）。
LPCDLGTEMPLATE BuildLicensePromptTemplate(std::vector<BYTE>* storage) {
    storage->clear();
    AlignDialogData(storage, 4);
    DLGTEMPLATE dialog{};
    dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT;
    dialog.dwExtendedStyle = WS_EX_DLGMODALFRAME;
    dialog.cdit = 4;
    dialog.x = 0;
    dialog.y = 0;
    dialog.cx = 260;
    dialog.cy = 96;
    AppendDialogData(storage, &dialog, sizeof(dialog));
    AppendDialogWord(storage, 0);            // menu
    AppendDialogWord(storage, 0);            // class
    AppendDialogWideString(storage, L"");    // 标题运行时设置
    AppendDialogWord(storage, 9);            // 字号
    AppendDialogWideString(storage, L"Segoe UI");
    auto item = [&](DWORD style, int x, int y, int cx, int cy, WORD id,
                    WORD class_ordinal, const wchar_t* title) {
        AlignDialogData(storage, 4);
        const DWORD ex_style = 0;
        const short coords[4] = {static_cast<short>(x), static_cast<short>(y),
                                 static_cast<short>(cx), static_cast<short>(cy)};
        AppendDialogData(storage, &style, sizeof(style));
        AppendDialogData(storage, &ex_style, sizeof(ex_style));
        AppendDialogData(storage, coords, sizeof(coords));
        AppendDialogWord(storage, id);
        AppendDialogWord(storage, 0xFFFF);   // 0xFFFF 前缀 = 序数类名
        AppendDialogWord(storage, class_ordinal);
        AppendDialogWideString(storage, title);
        AppendDialogWord(storage, 0);        // 无额外数据
    };
    item(WS_CHILD | WS_VISIBLE | SS_LEFT, 8, 8, 244, 14,
         SettingsDialog::kIdLicensePromptLabel, 0x0082, L"");
    item(WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL,
         8, 26, 244, 16, SettingsDialog::kIdLicensePromptEdit, 0x0081, L"");
    item(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
         92, 56, 76, 18, IDOK, 0x0080, L"OK");
    item(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
         176, 56, 76, 18, IDCANCEL, 0x0080, L"Cancel");
    return reinterpret_cast<LPCDLGTEMPLATE>(storage->data());
}

// 激活输入模态框运行期状态（DWLP_USER 挂载）。
struct LicensePromptState {
    std::wstring title;
    std::wstring prompt;
    std::wstring ok_text;
    std::wstring cancel_text;
    std::wstring serial;
};

} // namespace

SettingsDialog::SettingsDialog(HINSTANCE instance, HWND parent, AppConfig config,
                               std::vector<std::string> connected_device_ids,
                               std::string machine_guid)
    : instance_(instance),
      parent_(parent),
      config_(std::move(config)),
      connected_device_ids_(std::move(connected_device_ids)),
      machine_guid_(std::move(machine_guid)) {}

SettingsDialog::~SettingsDialog() {
    if (hwnd_) DestroyWindow(hwnd_);
    if (ui_font_) {
        DeleteObject(ui_font_);
        ui_font_ = nullptr;
    }
    if (title_font_) {
        DeleteObject(title_font_);
        title_font_ = nullptr;
    }
}

void SettingsDialog::Show() {
    config_ = AppConfig::Load();

    if (hwnd_) {
        LoadConfigIntoControls();
        ShowWindow(hwnd_, SW_SHOW);
        SetForegroundWindow(hwnd_);
        return;
    }

    DialogBoxIndirectParamW(instance_, BuildDialogTemplate(), parent_,
                            SettingsDialog::DialogProc, reinterpret_cast<LPARAM>(this));
}

INT_PTR CALLBACK SettingsDialog::DialogProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param) {
    auto* dialog = reinterpret_cast<SettingsDialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (message == WM_INITDIALOG) {
        dialog = reinterpret_cast<SettingsDialog*>(l_param);
        SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(dialog));
        dialog->hwnd_ = hwnd;
        dialog->dpi_ = GetDpiForHwnd(hwnd);

        dialog->RebuildUi();

        RECT window_rect{};
        GetWindowRect(hwnd, &window_rect);
        const int window_width = window_rect.right - window_rect.left;
        const int window_height = window_rect.bottom - window_rect.top;
        RECT work_area = GetWorkAreaForWindow(hwnd);
        const int x = work_area.left + ((work_area.right - work_area.left) - window_width) / 2;
        const int y = work_area.top + ((work_area.bottom - work_area.top) - window_height) / 2;
        SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        return TRUE;
    }
    return dialog ? dialog->HandleMessage(message, w_param, l_param) : FALSE;
}

INT_PTR SettingsDialog::HandleMessage(UINT message, WPARAM w_param, LPARAM l_param) {
    switch (message) {
    case WM_COMMAND:
        switch (LOWORD(w_param)) {
        case kIdSave:
            SaveSettings();
            return TRUE;
        case kIdCancel:
            EndDialog(hwnd_, IDCANCEL);
            return TRUE;
        case kIdChooseDir:
            ChooseDebugDirectory();
            return TRUE;
        case kIdLocalMicModelsDirBrowse:
            ChooseLocalMicModelsDir();
            return TRUE;
        case kIdLocalMicModelsDownload:
            OpenModelDownloadDialog();
            return TRUE;
        case kIdLocalMicModelsDirEdit:
            // 离开编辑框即时重估模型有效性（与浏览/加载共用同一回显口径）。
            if (HIWORD(w_param) == EN_KILLFOCUS) UpdateLocalMicModelsStatus();
            return TRUE;
        case kIdLocalRefineCheck:
            // 勾选态切换即刷新精修模型状态行（可见性回调依赖勾选态）。
            if (HIWORD(w_param) == BN_CLICKED) UpdateLocalRefineStatus();
            return TRUE;
        case kIdLocalRefineCrossCheck:
            // 跨轮勾选切换模型探测口径（4B 优先/1.7B），状态行联动刷新。
            if (HIWORD(w_param) == BN_CLICKED) UpdateLocalRefineStatus();
            return TRUE;
        case kIdApplyTrialApiKey:
            ApplyTrialApiKey();
            return TRUE;
        case kIdLicenseActivate:
            OnActivateLicense();
            return TRUE;
        case kIdVoiceEditEnable:
            // 语音编辑开关：关闭时禁用默认删除字数下拉（保存仍按控件值回写）。
            if (HIWORD(w_param) == BN_CLICKED) {
                EnableWindow(voice_edit_default_chars_combo_,
                             SendMessageW(voice_edit_enable_check_, BM_GETCHECK, 0, 0) ==
                                     BST_CHECKED
                                 ? TRUE
                                 : FALSE);
            }
            return TRUE;
        case kIdProviderCombo:
            if (HIWORD(w_param) == CBN_SELCHANGE) {
                int idx = static_cast<int>(SendMessageW(provider_combo_, CB_GETCURSEL, 0, 0));
                // 本地虚拟项无 API Key 概念；切回云端项时把对应密钥回填编辑框。
                if (!ProviderComboIsLocal(idx, provider_combo_has_cloud_)) {
                    const std::string& key = [&]() -> const std::string& {
                        switch (ProviderComboCloudAt(idx, provider_combo_has_cloud_)) {
                            case AsrProvider::kVoiceStickCloud: return config_.voicestick_api_key;
                            case AsrProvider::kTencent: return config_.tencent_secret_id;
                            default: return config_.volcengine_api_key;
                        }
                    }();
                    SetWindowTextW(api_key_edit_, Utf16(key).c_str());
                }
                UpdateProviderVisibility();
            }
            return TRUE;
        case kIdLocalModelCombo:
            if (HIWORD(w_param) == CBN_SELCHANGE) {
                // 模型族切换：状态回显口径变化（两模型均自动识别语言）。
                UpdateLocalMicModelsStatus();
            }
            return TRUE;
        case kIdApiKeyEdit:
            if (HIWORD(w_param) == EN_CHANGE) UpdateProviderVisibility();
            return TRUE;
        case kIdRefineText:
            if (HIWORD(w_param) == BN_CLICKED) UpdateRefinePromptVisibility();
            return TRUE;
        case kIdHotwordProcessEnable:
            if (HIWORD(w_param) == BN_CLICKED) UpdateHotwordProcessPromptVisibility();
            return TRUE;
        case kIdOutputTarget:
            if (HIWORD(w_param) == CBN_SELCHANGE) UpdateOutputTargetVisibility();
            return TRUE;
        case kIdTriggerModeHold:
        case kIdTriggerModeClick:
            if (HIWORD(w_param) == BN_CLICKED) OnTriggerModeChanged();
            return TRUE;
        case kIdHotwordCandidateList:
            // 选区变化：无选中时禁用加入/忽略按钮。
            if (HIWORD(w_param) == LBN_SELCHANGE) {
                const bool has_sel =
                    SendMessageW(candidates_list_, LB_GETCURSEL, 0, 0) != LB_ERR;
                EnableWindow(candidate_add_button_, has_sel ? TRUE : FALSE);
                EnableWindow(candidate_dismiss_button_, has_sel ? TRUE : FALSE);
            }
            return TRUE;
        case kIdHotwordCandidateAdd:
            OnHotwordCandidateAdd();
            return TRUE;
        case kIdHotwordCandidateDismiss:
            OnHotwordCandidateDismiss();
            return TRUE;
        case kIdHotwordCategoryCombo:
            if (HIWORD(w_param) == CBN_SELCHANGE) OnHotwordCategoryChanged();
            return TRUE;
        case kIdHotwordCategoryAdd:
            if (HIWORD(w_param) == BN_CLICKED) OnHotwordCategoryAdd();
            return TRUE;
        case kIdHotwordCategoryDelete:
            if (HIWORD(w_param) == BN_CLICKED) OnHotwordCategoryDelete();
            return TRUE;
        case kIdHotwordActivity:
            if (HIWORD(w_param) == BN_CLICKED && on_open_hotword_activity) {
                on_open_hotword_activity();
            }
            return TRUE;
        case kIdHotwordTrayRefresh:
            if (HIWORD(w_param) == BN_CLICKED) RefreshHotwordTray();
            return TRUE;
        case kIdDeveloperMode:
            if (HIWORD(w_param) == BN_CLICKED) OnDeveloperModeToggled();
            return TRUE;
        case kIdRenameVirtualMic:
            if (HIWORD(w_param) == BN_CLICKED) OnRenameVirtualMicButton();
            return TRUE;
        case kIdOpenSpectrogram:
            OpenSpectrogramViewer();
            return TRUE;
        }
        break;
    case WM_VSCROLL: {
        // 垂直滚动条/滚轮：更新 scroll_pos 后重定位所有控件。
        SCROLLINFO si{};
        si.cbSize = sizeof(si);
        si.fMask = SIF_ALL;
        GetScrollInfo(hwnd_, SB_VERT, &si);
        const int prev = si.nPos;
        switch (LOWORD(w_param)) {
            case SB_LINEUP:         si.nPos -= Dp(20); break;
            case SB_LINEDOWN:       si.nPos += Dp(20); break;
            case SB_PAGEUP:         si.nPos -= static_cast<int>(si.nPage); break;
            case SB_PAGEDOWN:       si.nPos += static_cast<int>(si.nPage); break;
            case SB_THUMBTRACK:
            case SB_THUMBPOSITION:  si.nPos = si.nTrackPos; break;
            case SB_TOP:            si.nPos = si.nMin; break;
            case SB_BOTTOM:         si.nPos = si.nMax; break;
        }
        si.fMask = SIF_POS;
        SetScrollInfo(hwnd_, SB_VERT, &si, TRUE);
        GetScrollInfo(hwnd_, SB_VERT, &si);
        if (si.nPos != prev) {
            scroll_pos_ = si.nPos;
            Relayout();
        }
        return TRUE;
    }
    case WM_MOUSEWHEEL: {
        // 滚轮：delta 转像素，正值=向前滚=内容上移=scroll_pos 减少。
        const int delta = GET_WHEEL_DELTA_WPARAM(w_param);
        UINT wheel_lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &wheel_lines, 0);
        const int dy = (delta * static_cast<int>(wheel_lines) * Dp(38)) / WHEEL_DELTA;
        SCROLLINFO si{};
        si.cbSize = sizeof(si);
        si.fMask = SIF_POS;
        GetScrollInfo(hwnd_, SB_VERT, &si);
        const int prev = si.nPos;
        si.nPos -= dy;
        SetScrollInfo(hwnd_, SB_VERT, &si, TRUE);
        GetScrollInfo(hwnd_, SB_VERT, &si);
        if (si.nPos != prev) {
            scroll_pos_ = si.nPos;
            Relayout();
        }
        return TRUE;
    }
    case WM_CLOSE:
        EndDialog(hwnd_, IDCANCEL);
        return TRUE;
    case WM_DPICHANGED: {
        UINT new_dpi = HIWORD(w_param);
        if (new_dpi != 0 && new_dpi != dpi_) {
            dpi_ = new_dpi;
            auto* rect = reinterpret_cast<const RECT*>(l_param);
            SetWindowPos(hwnd_, nullptr, rect->left, rect->top,
                         rect->right - rect->left, rect->bottom - rect->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            RebuildUi();
        }
        return TRUE;
    }
    case WM_DRAWITEM: {
        const auto* draw = reinterpret_cast<const DRAWITEMSTRUCT*>(l_param);
        if (draw && std::find(info_icon_controls_.begin(), info_icon_controls_.end(),
                              draw->hwndItem) != info_icon_controls_.end()) {
            DrawInfoIcon(*draw);
            return TRUE;
        }
        break;
    }
    case WM_CTLCOLORSTATIC: {
        const auto control = reinterpret_cast<HWND>(l_param);
        if (IsLabelControl(control)) {
            auto dc = reinterpret_cast<HDC>(w_param);
            // 不透明 BTNFACE 背景：标签自擦除旧位置，滚动 SetWindowPos 重定位时
            // 无透明 STATIC 文本残留，无需全量 RedrawWindow。
            SetBkMode(dc, OPAQUE);
            SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
            SetTextColor(dc, GetSysColor(COLOR_BTNTEXT));
            return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_BTNFACE));
        }
        break;
    }
    case WM_DESTROY:
        hwnd_ = nullptr;
        developer_mode_check_ = nullptr;
        provider_combo_ = nullptr;
        api_key_edit_ = nullptr;
        apply_trial_button_ = nullptr;
        resource_combo_ = nullptr;
        tencent_engine_combo_ = nullptr;
        tencent_engine_ids_.clear();
        hotwords_edit_ = nullptr;
        hotword_category_combo_ = nullptr;
        hotword_category_add_button_ = nullptr;
        hotword_category_delete_button_ = nullptr;
        tray_label_ = nullptr;
        tray_refresh_button_ = nullptr;
        tray_edit_ = nullptr;
        tray_info_ = nullptr;
        tooltip_hwnd_ = nullptr;
        tooltip_toolinfo_size_ = 0;
        info_icon_controls_.clear();
        voice_edit_info_ = nullptr;
        tencent_engine_info_ = nullptr;
        hotwords_info_ = nullptr;
        candidates_label_ = nullptr;
        candidates_list_ = nullptr;
        candidate_add_button_ = nullptr;
        candidate_dismiss_button_ = nullptr;
        llm_base_url_edit_ = nullptr;
        llm_api_key_edit_ = nullptr;
        llm_model_edit_ = nullptr;
        launch_at_login_check_ = nullptr;
        selection_hotword_check_ = nullptr;
        refine_prompt_label_ = nullptr;
        refine_prompt_edit_ = nullptr;
        debug_audio_check_ = nullptr;
        show_imu_debug_check_ = nullptr;
        debug_dir_edit_ = nullptr;
        local_mic_models_dir_edit_ = nullptr;
        local_mic_models_dir_browse_button_ = nullptr;
        local_mic_models_status_label_ = nullptr;
        local_mic_download_button_ = nullptr;
        local_refine_check_ = nullptr;
        local_refine_status_label_ = nullptr;
        local_refine_prompt_label_ = nullptr;
        local_refine_prompt_edit_ = nullptr;
        resource_label_ = nullptr;
        output_target_combo_ = nullptr;
        subtitle_font_size_combo_ = nullptr;
        subtitle_font_size_choices_.clear();
        wechat_hotkey_edit_ = nullptr;
        wechat_hotkey_label_ = nullptr;
        trigger_mode_label_ = nullptr;
        trigger_mode_hold_radio_ = nullptr;
        trigger_mode_click_radio_ = nullptr;
        license_status_label_ = nullptr;
        license_activate_button_ = nullptr;
        all_controls_.clear();
        label_controls_.clear();
        title_controls_.clear();
        layout_.clear();
        return TRUE;
    default:
        break;
    }
    return FALSE;
}

LPCDLGTEMPLATE SettingsDialog::BuildDialogTemplate() {
    dialog_template_.clear();
    AlignDialogData(&dialog_template_, 4);

    DLGTEMPLATE dialog_template{};
    // WS_CLIPCHILDREN：父窗口重绘时排除子窗口区域，避免擦除背景覆盖按钮等子控件
    // （DWM 合成下缺该项时滚动会令按钮区域被对话框背景覆盖且按钮不重绘，表现为按钮消失）。
    dialog_template.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT | WS_VSCROLL | WS_CLIPCHILDREN;
    dialog_template.dwExtendedStyle = WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE;
    dialog_template.cdit = 0;
    dialog_template.x = 0;
    dialog_template.y = 0;
    dialog_template.cx = 300;
    dialog_template.cy = 210;

    AppendDialogData(&dialog_template_, &dialog_template, sizeof(dialog_template));
    AppendDialogWord(&dialog_template_, 0);
    AppendDialogWord(&dialog_template_, 0);
    AppendDialogWideString(&dialog_template_, L"VoiceStick Settings");
    AppendDialogWord(&dialog_template_, 9);
    AppendDialogWideString(&dialog_template_, L"Segoe UI");
    return reinterpret_cast<LPCDLGTEMPLATE>(dialog_template_.data());
}

void SettingsDialog::RebuildUi() {
    DestroyControls();
    // 重新创建控件时滚动位置归零，从顶部开始。
    scroll_pos_ = 0;

    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD ex_style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    RECT desired{0, 0, Dp(kClientWidth), Dp(kClientHeight)};
    AdjustWindowRectExForDpi(&desired, style, FALSE, ex_style, dpi_);
    SetWindowPos(hwnd_, nullptr, 0, 0, desired.right - desired.left,
                 desired.bottom - desired.top, SWP_NOMOVE | SWP_NOZORDER);

    BuildControls();
    LoadConfigIntoControls();
    RefreshHotwordCandidates();
    RefreshHotwordTray();
}

void SettingsDialog::DestroyControls() {
    // Tooltip 控件是弹出窗口（非子窗口），须在销毁 ⓘ 图标前显式销毁并解绑。
    if (tooltip_hwnd_ && IsWindow(tooltip_hwnd_)) DestroyWindow(tooltip_hwnd_);
    tooltip_hwnd_ = nullptr;
    tooltip_toolinfo_size_ = 0;
    info_icon_controls_.clear();
    for (HWND control : all_controls_) {
        if (control && IsWindow(control)) DestroyWindow(control);
    }
    all_controls_.clear();
    label_controls_.clear();
    title_controls_.clear();
    layout_.clear();
    developer_mode_check_ = nullptr;
    provider_combo_ = nullptr;
    api_key_edit_ = nullptr;
    apply_trial_button_ = nullptr;
    resource_combo_ = nullptr;
    tencent_engine_combo_ = nullptr;
    tencent_engine_ids_.clear();
    hotwords_edit_ = nullptr;
    hotword_category_combo_ = nullptr;
    hotword_category_add_button_ = nullptr;
    hotword_category_delete_button_ = nullptr;
    tray_label_ = nullptr;
    tray_refresh_button_ = nullptr;
    tray_edit_ = nullptr;
    tray_info_ = nullptr;
    voice_edit_info_ = nullptr;
    tencent_engine_info_ = nullptr;
    hotwords_info_ = nullptr;
    candidates_label_ = nullptr;
    candidates_list_ = nullptr;
    candidate_add_button_ = nullptr;
    candidate_dismiss_button_ = nullptr;
    llm_base_url_edit_ = nullptr;
    llm_api_key_edit_ = nullptr;
    llm_model_edit_ = nullptr;
    refine_prompt_label_ = nullptr;
    refine_prompt_edit_ = nullptr;
    debug_audio_check_ = nullptr;
    selection_hotword_check_ = nullptr;
    show_imu_debug_check_ = nullptr;
    debug_dir_edit_ = nullptr;
    local_mic_models_dir_edit_ = nullptr;
    local_mic_models_dir_browse_button_ = nullptr;
    local_mic_models_status_label_ = nullptr;
    local_mic_download_button_ = nullptr;
    local_refine_check_ = nullptr;
    local_refine_status_label_ = nullptr;
    local_refine_prompt_label_ = nullptr;
    local_refine_prompt_edit_ = nullptr;
    resource_label_ = nullptr;
    output_target_combo_ = nullptr;
    subtitle_font_size_combo_ = nullptr;
    subtitle_font_size_choices_.clear();
    wechat_hotkey_edit_ = nullptr;
    wechat_hotkey_label_ = nullptr;
    trigger_mode_label_ = nullptr;
    trigger_mode_hold_radio_ = nullptr;
    trigger_mode_click_radio_ = nullptr;
    license_status_label_ = nullptr;
    license_activate_button_ = nullptr;
    voice_edit_enable_check_ = nullptr;
    voice_edit_default_chars_combo_ = nullptr;
    save_button_ = nullptr;
    cancel_button_ = nullptr;
    if (ui_font_) {
        DeleteObject(ui_font_);
        ui_font_ = nullptr;
    }
    if (title_font_) {
        DeleteObject(title_font_);
        title_font_ = nullptr;
    }
}

void SettingsDialog::BuildControls() {
    // 注册 trackbar（滑块）与 Tooltip 公共控件类。
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_BAR_CLASSES | ICC_WIN95_CLASSES;
    InitCommonControlsEx(&icc);
    // 从已加载的 config_ 同步开发者模式，使本函数末尾的 Relayout 首次即用正确值布局。
    developer_mode_ = config_.developer_mode;

    ui_font_ = CreateUiFont(dpi_);
    title_font_ = CreateUiFontBold(dpi_);
    const HFONT font = ui_font_;
    const HFONT title_font = title_font_;

    auto remember = [&](HWND control) {
        if (control) all_controls_.push_back(control);
        return control;
    };
    auto remember_label = [&](HWND control) {
        if (control) label_controls_.push_back(control);
        return remember(control);
    };
    // 分组标题同时记入 title_controls_，在字体应用阶段套用加粗字体。
    auto remember_title = [&](HWND control) {
        if (control) title_controls_.push_back(control);
        return remember_label(control);
    };

    // 标签列缩窄到 180 Dp：删去体感鼠标/灵敏度描述后最长标签（语音热键 / Voice
    // Hotkey）约 142 Dp，180 留余量。控件左移到 ctrl_x=200、ctrl_w 加宽到 kClientWidth-230=350，
    // 减少复选框行左侧空白；内容右边界 x=550（右边距 30）。
    const int label_w = Dp(180);
    const int ctrl_x = Dp(200);
    const int ctrl_w = Dp(kClientWidth - 230);
    const int row_h = Dp(28);
    const int title_h = Dp(20);
    const int sep_h = Dp(2);
    const UiLanguage language = EffectiveUiLanguage(config_.ui_language);
    SetWindowTextW(hwnd_, TrW(StringId::kSettingsTitle, language).c_str());

    auto label_text = [&](StringId id) {
        return TrW(id, language) + L":";
    };

    // 注册一个布局条目（一行或一个多行块），含可见性谓词（空=始终可见）。
    auto add = [&](int advance, std::vector<LayoutPart> parts,
                   std::function<bool()> vis = std::function<bool()>()) {
        layout_.push_back({advance, std::move(parts), std::move(vis)});
    };

    // 高级/调试设置总开关：developer_mode_=false（普通模式）时 API Key/资源 ID/LLM
    // 凭据/输出目标/系统区/调试开关等不显示（控件仍创建，保存时按加载值回写，
    // config.toml 手改依然生效）；true（开发者模式）放出全部功能。复选框切换时 Relayout。
    // 热词处理（整段提炼关键词）区块始终可见。
    constexpr bool kShowHotwordProcessSettings = true;
    // 分组标题：左对齐加粗文本，宽度与“标签+控件”区域对齐。
    auto section_title = [&](StringId id, std::function<bool()> vis = std::function<bool()>()) {
        HWND t = remember_title(CreateSectionTitle(hwnd_, TrW(id, language).c_str(),
                                                    0, 0, ctrl_x + ctrl_w - Dp(10), title_h, instance_));
        add(title_h + Dp(4), {{t, Dp(10), 0, ctrl_x + ctrl_w - Dp(10), title_h}}, std::move(vis));
    };
    // 组间分隔线：宽度同标题，推进为线高 + 下方间距；可带可见性谓词（空=始终可见）。
    auto separator = [&](std::function<bool()> vis = std::function<bool()>()) {
        HWND s = remember(CreateSeparator(hwnd_, 0, 0, ctrl_x + ctrl_w - Dp(10), sep_h, instance_));
        add(sep_h + Dp(12), {{s, Dp(10), 0, ctrl_x + ctrl_w - Dp(10), sep_h}}, std::move(vis));
    };

    // ===== 说明文字悬浮提示基础设施 =====
    // 长说明不再直接铺在设置页面上，而是挂在行标签/小节标题旁的 ⓘ 图标上，
    // 光标移入时用公共 Tooltip 控件弹出（最大宽度 420 Dp 自动换行，停留 30s）。
    tooltip_hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, hwnd_, nullptr, instance_, nullptr);
    if (tooltip_hwnd_) {
        SendMessageW(tooltip_hwnd_, TTM_SETMAXTIPWIDTH, 0, Dp(420));
        SendMessageW(tooltip_hwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
        SendMessageW(tooltip_hwnd_, TTM_SETDELAYTIME, TTDT_INITIAL, 250);
        SendMessageW(tooltip_hwnd_, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
    }
    const int info_icon_size = Dp(16);
    const int info_icon_gap = Dp(4);
    // 说明文案存入成员串，保证 Tooltip 注册/更新期间指针稳定。
    auto make_info_icon = [&](std::wstring* text_storage, const std::wstring& text) -> HWND {
        if (text_storage) *text_storage = text;
        HWND icon = CreateWindowExW(
            0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW | SS_NOTIFY,
            0, 0, info_icon_size, info_icon_size, hwnd_, nullptr, instance_, nullptr);
        if (!icon) return nullptr;
        remember(icon);
        info_icon_controls_.push_back(icon);
        if (tooltip_hwnd_) {
            TOOLINFOW ti{};
            ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
            ti.hwnd = hwnd_;
            ti.uId = reinterpret_cast<UINT_PTR>(icon);
            ti.lpszText = text_storage ? text_storage->data() : nullptr;
            ti.cbSize = sizeof(ti);
            if (SendMessageW(tooltip_hwnd_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti))) {
                tooltip_toolinfo_size_ = sizeof(ti);
            } else {
                // 应用未声明 comctl32 v6 清单时运行在 v5 控件：只接受 V1 大小，否则注册被拒。
                ti.cbSize = TTTOOLINFOW_V1_SIZE;
                if (SendMessageW(tooltip_hwnd_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti))) {
                    tooltip_toolinfo_size_ = TTTOOLINFOW_V1_SIZE;
                }
            }
        }
        return icon;
    };
    // 右对齐标签列（文字右边缘 x=Dp(10)+label_w）：ⓘ 贴在标签文字左侧。
    auto right_label_info_x = [&](const std::wstring& label) {
        return Dp(10) + label_w - MeasureTextWidthPx(hwnd_, ui_font_, label) -
               info_icon_gap - info_icon_size;
    };
    // 左对齐文本（小节标题/热词碟标题）：ⓘ 贴在文字右侧。
    auto left_info_x = [&](int left, HFONT text_font, const std::wstring& text) {
        return left + MeasureTextWidthPx(hwnd_, text_font, text) + Dp(6);
    };

    // ===== 通用 =====
    section_title(StringId::kSettingsSectionGeneral);
    {
        // 开发者模式：勾选后放出全部高级功能（API Key/资源 ID/LLM 凭据/输出目标/
        // 系统区/调试开关），实时 Relayout；取消勾选回到普通模式（仅必要功能）。
        // 始终可见，状态持久化到 config_.developer_mode。
        HWND dm_label = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        developer_mode_check_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsDeveloperMode, language).c_str(),
            0, 0, ctrl_w, Dp(22), kIdDeveloperMode, instance_, BS_AUTOCHECKBOX));
        add(row_h + Dp(10), {
            {dm_label, Dp(10), Dp(3), label_w, Dp(20)},
            {developer_mode_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        });
    }
    {
        HWND lang_label = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsLanguage).c_str(),
                                                     0, 0, label_w, Dp(20), instance_));
        language_combo_ = remember(CreateCombo(hwnd_, 0, 0, ctrl_w, Dp(140),
                                                kIdLanguageCombo, instance_));
        SendMessageW(language_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(TrW(StringId::kSettingsLanguageSystem, language).c_str()));
        SendMessageW(language_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(TrW(StringId::kSettingsLanguageEnglish, language).c_str()));
        SendMessageW(language_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(TrW(StringId::kSettingsLanguageChineseSimplified, language).c_str()));
        add(row_h + Dp(10), {
            {lang_label, Dp(10), Dp(3), label_w, Dp(20)},
            {language_combo_, ctrl_x, 0, ctrl_w, Dp(140)},
        });
    }
    separator();

    // ===== 语音编辑（Doc/Plan/voice-edit-commands.md）=====
    // 功能默认开启、面向所有用户，区块始终可见（不受开发者模式门槛）；max_chars/
    // scope_seconds/verify_mode 属高级项，只由 config.toml 手改（见配置模板）。
    {
        // 小节标题 + ⓘ 悬浮说明（运行时作用域与不支持模式合并为一条提示）。
        const std::wstring title_text = TrW(StringId::kVoiceEditSectionTitle, language);
        HWND title = remember_title(CreateSectionTitle(hwnd_, title_text.c_str(), 0, 0,
                                                       ctrl_x + ctrl_w - Dp(10), title_h,
                                                       instance_));
        const std::wstring tip = TrW(StringId::kVoiceEditHintRuntime, language) + L"\n\n" +
                                 TrW(StringId::kVoiceEditHintMode, language);
        voice_edit_info_ = make_info_icon(&voice_edit_info_text_, tip);
        add(title_h + Dp(4), {
            {title, Dp(10), 0, ctrl_x + ctrl_w - Dp(10), title_h},
            {voice_edit_info_, left_info_x(Dp(10), title_font_, title_text), Dp(2),
             info_icon_size, info_icon_size},
        });
    }
    {
        HWND ve_label = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        voice_edit_enable_check_ = remember(CreateButton(
            hwnd_, TrW(StringId::kVoiceEditEnable, language).c_str(),
            0, 0, ctrl_w, Dp(22), kIdVoiceEditEnable, instance_, BS_AUTOCHECKBOX));
        add(row_h + Dp(10), {
            {ve_label, Dp(10), Dp(3), label_w, Dp(20)},
            {voice_edit_enable_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        });
    }
    {
        HWND vd_label = remember_label(CreateLabel(
            hwnd_, label_text(StringId::kVoiceEditDefaultChars).c_str(),
            0, 0, label_w, Dp(20), instance_));
        voice_edit_default_chars_combo_ = remember(CreateCombo(
            hwnd_, 0, 0, Dp(80), Dp(160), kIdVoiceEditDefaultChars, instance_));
        for (int count = kVoiceEditDefaultCharsMin; count <= kVoiceEditDefaultCharsMax; ++count) {
            const std::wstring text = std::to_wstring(count);
            SendMessageW(voice_edit_default_chars_combo_, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(text.c_str()));
        }
        add(row_h + Dp(10), {
            {vd_label, Dp(10), Dp(3), label_w, Dp(20)},
            {voice_edit_default_chars_combo_, ctrl_x, 0, Dp(80), Dp(160)},
        });
    }
    separator();

#ifdef VOICESTICK_LICENSE_ENABLED
    // ===== 授权（本地识别离线授权：30 天试用 + 串码激活，
    // Doc/Plan/offline-license-activation.md）=====
    // 默认不编译（VOICESTICK_ENABLE_LICENSE=OFF）：不创建状态行/激活按钮，
    // RefreshLicenseStatus 按空指针直接返回。保留上一条 separator 作为
    // 语言区块与语音识别区块之间的分隔。
    section_title(StringId::kLicenseSectionTitle);
    {
        HWND lic_label = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        license_status_label_ = lic_label;
        const int activate_w = Dp(110);
        license_activate_button_ = remember(CreateButton(
            hwnd_, TrW(StringId::kLicenseActivateButton, language).c_str(),
            0, 0, activate_w, Dp(24), kIdLicenseActivate, instance_));
        add(row_h + Dp(10), {
            {lic_label, Dp(10), Dp(3), label_w, Dp(20)},
            {license_activate_button_, ctrl_x, 0, activate_w, Dp(24)},
        });
    }
    separator();
#endif

    // ===== 语音识别 =====
    section_title(StringId::kSettingsSectionAsr);
    {
        HWND prov_label = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsProvider).c_str(),
                                                     0, 0, label_w, Dp(20), instance_));
        provider_combo_ = remember(CreateCombo(hwnd_, 0, 0, ctrl_w, Dp(200),
                                               kIdProviderCombo, instance_));
        // VoiceStick Cloud 已从下拉框下线；仅老配置仍为 cloud 时临时插入该项（0 号位）。
        // 末位「本地语音识别」为虚拟项（provider_combo.h）：映射 [local_asr].enabled，
        // 选中时显示模型目录、隐藏 API Key/资源 ID，asr_provider 保留云端值。
        provider_combo_has_cloud_ = (config_.asr_provider == AsrProvider::kVoiceStickCloud);
        if (provider_combo_has_cloud_) {
            SendMessageW(provider_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"VoiceStick Cloud"));
        }
        SendMessageW(provider_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Volcengine"));
        SendMessageW(provider_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Tencent Cloud ASR"));
        SendMessageW(provider_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(TrW(StringId::kSettingsProviderLocal, language).c_str()));
        add(row_h + Dp(10), {
            {prov_label, Dp(10), Dp(3), label_w, Dp(20)},
            {provider_combo_, ctrl_x, 0, ctrl_w, Dp(200)},
        });
    }
    {
        // API Key 行：普通模式或选中本地识别时隐藏，开发者模式 + 云端项才显示。
        // apply_trial_button 显隐由 ApplyApiKeyLayout 行内条件控制（defer_visibility=true），
        // 不被 Relayout 强制 show。
        HWND api_label = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsApiKey).c_str(),
                                                    0, 0, label_w, Dp(20), instance_));
        const int apply_btn_w = Dp(102);
        api_key_edit_ = remember(CreateEdit(hwnd_, 0, 0, ctrl_w, Dp(24),
                                            kIdApiKeyEdit, instance_, ES_PASSWORD));
        apply_trial_button_ = remember(CreateButton(hwnd_, TrW(StringId::kSettingsApplyTrial, language).c_str(),
                                                    0, 0, apply_btn_w, Dp(24),
                                                    kIdApplyTrialApiKey, instance_));
        add(row_h + Dp(10), {
            {api_label, Dp(10), Dp(3), label_w, Dp(20)},
            {api_key_edit_, ctrl_x, 0, ctrl_w, Dp(24)},
            {apply_trial_button_, ctrl_x + ctrl_w - apply_btn_w, 0, apply_btn_w, Dp(24), true},
        }, [this]() { return developer_mode_ && !ProviderComboLocalSelected(); });
    }
    {
        // 资源 ID 行：仅火山引擎使用（对齐 macOS settings dialog：开发者模式 + 火山引擎
        // 且非本地识别时显示；选腾讯云时由下方「腾讯引擎模型」替代）。
        resource_label_ = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsResourceId).c_str(),
                                                     0, 0, label_w, Dp(20), instance_));
        resource_combo_ = remember(CreateCombo(hwnd_, 0, 0, ctrl_w, Dp(200),
                                               kIdResourceCombo, instance_));
        for (const auto& id : AppConfig::SupportedResourceIds()) {
            SendMessageW(resource_combo_, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(Utf16(id).c_str()));
        }
        add(row_h + Dp(10), {
            {resource_label_, Dp(10), Dp(3), label_w, Dp(20)},
            {resource_combo_, ctrl_x, 0, ctrl_w, Dp(200)},
        }, [this]() {
            return developer_mode_ && !ProviderComboLocalSelected() &&
                   SelectedCloudProvider() == AsrProvider::kVolcengine;
        });
    }
    {
        // 腾讯引擎模型行：选腾讯云时显示（对所有用户可见，不限开发者模式——默认
        // Hy-ASR 被拒时普通用户要能改回通用引擎，对齐 macOS 设置页）；本地虚项隐藏。
        // 引擎说明改由标签旁 ⓘ 悬停显示，不再占用页面行。
        const std::wstring te_label_text = label_text(StringId::kSettingsTencentEngine);
        HWND te_label = remember_label(CreateLabel(hwnd_, te_label_text.c_str(),
                                                   0, 0, label_w, Dp(20), instance_));
        tencent_engine_combo_ = remember(CreateCombo(hwnd_, 0, 0, ctrl_w, Dp(200),
                                                     kIdTencentEngineCombo, instance_));
        tencent_engine_info_ = make_info_icon(
            &tencent_engine_info_text_,
            TrW(StringId::kSettingsTencentEngineHint, language));
        add(row_h + Dp(10), {
            {te_label, Dp(10), Dp(3), label_w, Dp(20)},
            {tencent_engine_info_, right_label_info_x(te_label_text), Dp(5),
             info_icon_size, info_icon_size},
            {tencent_engine_combo_, ctrl_x, 0, ctrl_w, Dp(200)},
        }, [this]() {
            return !ProviderComboLocalSelected() &&
                   SelectedCloudProvider() == AsrProvider::kTencent;
        });
    }
    {
        // 识别模型族（[local_asr].model）：SenseVoice（多语种自动）或 Cohere
        // Transcribe 2.0 Nano（多语种自动）；选中「本地语音识别」时显示。
        HWND model_label = remember_label(CreateLabel(
            hwnd_, label_text(StringId::kSettingsLocalMicModel).c_str(),
            0, 0, label_w, Dp(20), instance_));
        local_model_combo_ = remember(CreateCombo(hwnd_, 0, 0, ctrl_w, Dp(200),
                                                  kIdLocalModelCombo, instance_));
        SendMessageW(local_model_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(
                         TrW(StringId::kSettingsLocalModelSenseVoice, language).c_str()));
        SendMessageW(local_model_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(
                         TrW(StringId::kSettingsLocalModelCohere, language).c_str()));
        add(row_h + Dp(10), {
            {model_label, Dp(10), Dp(3), label_w, Dp(20)},
            {local_model_combo_, ctrl_x, 0, ctrl_w, Dp(200)},
        }, [this]() { return ProviderComboLocalSelected(); });
    }
    {
        // 本地语音识别模型目录（原「本机麦克风」区并入）：仅提供方选中本地时显示，
        // 不再受开发者模式门槛。保存热更即时重建本地识别运行件。
        HWND md_label = remember_label(CreateLabel(
            hwnd_, label_text(StringId::kSettingsLocalMicModelsDir).c_str(),
            0, 0, label_w, Dp(20), instance_));
        const int browse_w = Dp(78);
        local_mic_models_dir_edit_ = remember(CreateEdit(hwnd_, 0, 0, ctrl_w - browse_w - Dp(6),
                                                         Dp(24), kIdLocalMicModelsDirEdit, instance_));
        local_mic_models_dir_browse_button_ = remember(CreateButton(
            hwnd_, TrW(StringId::kSettingsLocalMicBrowse, language).c_str(),
            0, 0, browse_w, Dp(24), kIdLocalMicModelsDirBrowse, instance_));
        add(row_h + Dp(6), {
            {md_label, Dp(10), Dp(3), label_w, Dp(20)},
            {local_mic_models_dir_edit_, ctrl_x, 0, ctrl_w - browse_w - Dp(6), Dp(24)},
            {local_mic_models_dir_browse_button_, ctrl_x + ctrl_w - browse_w, 0, browse_w, Dp(24)},
        }, [this]() { return ProviderComboLocalSelected(); });
        // 模型目录有效性回显行（✓/✗ + 说明，Resolve+Validate 与启动校验同口径）
        // 右端挂「下载模型…」入口：本地模型缺失时一键按需下载（迭代二）。
        const int download_w = Dp(110);
        local_mic_models_status_label_ = remember_label(CreateLabel(
            hwnd_, L"", 0, 0, ctrl_x + ctrl_w - Dp(10) - download_w - Dp(8), Dp(18), instance_));
        local_mic_download_button_ = remember(CreateButton(
            hwnd_, TrW(StringId::kSettingsLocalMicDownload, language).c_str(),
            0, 0, download_w, Dp(22), kIdLocalMicModelsDownload, instance_));
        add(Dp(20), {
            {local_mic_models_status_label_, Dp(10), 0,
             ctrl_x + ctrl_w - Dp(10) - download_w - Dp(8), Dp(18)},
            {local_mic_download_button_, ctrl_x + ctrl_w - download_w, 0, download_w, Dp(22)},
        }, [this]() { return ProviderComboLocalSelected(); });
    }
    {
        // 本地文本精修（Doc/Plan/local-text-refinement.md）：final 文本过
        // 规则 → 本地 LLM → 守卫三层；缺模型自动降级纯规则，勾选项仍可开。
        local_refine_check_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsLocalRefineEnable, language).c_str(),
            0, 0, ctrl_w, Dp(22), kIdLocalRefineCheck, instance_,
            BS_AUTOCHECKBOX));
        add(row_h + Dp(6), {
            {local_refine_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        }, [this]() { return ProviderComboLocalSelected(); });
        // 精修模型状态回显（✓ Qwen3-1.7B 在位 / ✗ 仅规则精修），勾选时显示。
        local_refine_status_label_ = remember_label(CreateLabel(
            hwnd_, L"", 0, 0, ctrl_x + ctrl_w - Dp(10), Dp(18), instance_));
        add(Dp(20), {
            {local_refine_status_label_, Dp(10), 0, ctrl_x + ctrl_w - Dp(10), Dp(18)},
        }, [this]() { return ProviderComboLocalSelected() && IsLocalRefineChecked(); });
        // 跨轮上下文纠错（M3，Doc/Plan/local-asr-accuracy-and-cross-turn-refinement.md）：
        // 勾选后本地精修携带最近 5 轮历史，纠正指令管线 + 拼音守卫；模型档位
        // 切 Qwen3-4B 优先（状态行探测口径联动）。
        local_refine_cross_check_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsLocalRefineCrossTurn, language).c_str(),
            0, 0, ctrl_w, Dp(22), kIdLocalRefineCrossCheck, instance_,
            BS_AUTOCHECKBOX));
        add(row_h + Dp(6), {
            {local_refine_cross_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        }, [this]() { return ProviderComboLocalSelected() && IsLocalRefineChecked(); });
    }
    {
        // 本地精修提示词块（对齐云端 refine_prompt 块模式）：编辑框初始显示
        // 当前生效提示词（空配置填内置 few-shot 默认）；保存时与默认等值归
        // 空（空 = 默认），清空编辑框即恢复默认。
        local_refine_prompt_label_ = remember_label(CreateLabel(hwnd_,
            label_text(StringId::kSettingsLocalRefinePrompt).c_str(),
            0, 0, label_w, Dp(20), instance_));
        local_refine_prompt_edit_ = remember(CreateMultilineEdit(hwnd_, 0, 0, ctrl_w, Dp(64),
                                                                 kIdLocalRefinePromptEdit,
                                                                 instance_));
        add(Dp(70), {
            {local_refine_prompt_label_, Dp(10), Dp(3), label_w, Dp(20)},
            {local_refine_prompt_edit_, ctrl_x, 0, ctrl_w, Dp(64)},
        }, [this]() { return ProviderComboLocalSelected() && IsLocalRefineChecked(); });
    }
    {
        // 热词块：分类行 + label + 多行 edit + 智能管理行，作为一个整体推进。
        // 分类行：下拉选择当前分区（仅内存切换，随"保存"落盘），新增/删除分类按钮。
        HWND cat_label = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsHotwordCategory).c_str(),
                                                    0, 0, label_w, Dp(20), instance_));
        const int cat_btn_w = Dp(78);
        hotword_category_combo_ = remember(CreateCombo(hwnd_, 0, 0,
                                                       ctrl_w - 2 * (cat_btn_w + Dp(8)),
                                                       Dp(200), kIdHotwordCategoryCombo, instance_));
        hotword_category_add_button_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsHotwordCategoryAddButton, language).c_str(),
            0, 0, cat_btn_w, Dp(24), kIdHotwordCategoryAdd, instance_));
        hotword_category_delete_button_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsHotwordCategoryDeleteButton, language).c_str(),
            0, 0, cat_btn_w, Dp(24), kIdHotwordCategoryDelete, instance_));
        const std::wstring hot_label_text = label_text(StringId::kSettingsHotwords);
        HWND hot_label = remember_label(CreateLabel(hwnd_, hot_label_text.c_str(),
                                                    0, 0, label_w, Dp(20), instance_));
        hotwords_edit_ = remember(CreateMultilineEdit(hwnd_, 0, 0, ctrl_w, Dp(74),
                                                      kIdHotwordsEdit, instance_));
        // 智能热词管理行：开关（上下文自动切换 + 冷词自动清理）+ 活跃度对话框入口。
        const int activity_btn_w = Dp(78);
        smart_hotword_check_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsSmartHotwordEnable, language).c_str(),
            0, 0, ctrl_w - activity_btn_w - Dp(8), Dp(22), kIdSmartHotwordEnable,
            instance_, BS_AUTOCHECKBOX));
        hotword_activity_button_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsHotwordActivityButton, language).c_str(),
            0, 0, activity_btn_w, Dp(24), kIdHotwordActivity, instance_));
        hotwords_info_ = make_info_icon(&hotwords_info_text_,
                                        TrW(StringId::kSettingsHotwordsHint, language));
        const int cat_combo_w = ctrl_w - 2 * (cat_btn_w + Dp(8));
        // 原底部说明行（20 Dp）改悬浮提示后推进同步收回 20 Dp。
        add(Dp(184), {
            {cat_label, Dp(10), Dp(3), label_w, Dp(20)},
            {hotword_category_combo_, ctrl_x, 0, cat_combo_w, Dp(200)},
            {hotword_category_add_button_, ctrl_x + cat_combo_w + Dp(8), 0, cat_btn_w, Dp(24)},
            {hotword_category_delete_button_, ctrl_x + cat_combo_w + cat_btn_w + Dp(16), 0, cat_btn_w, Dp(24)},
            {hot_label, Dp(10), Dp(34), label_w, Dp(20)},
            {hotwords_info_, right_label_info_x(hot_label_text), Dp(36),
             info_icon_size, info_icon_size},
            {hotwords_edit_, ctrl_x, Dp(34), ctrl_w, Dp(74)},
            {smart_hotword_check_, ctrl_x, Dp(114), ctrl_w - activity_btn_w - Dp(8), Dp(22)},
            {hotword_activity_button_, ctrl_x + ctrl_w - activity_btn_w, Dp(113), activity_btn_w, Dp(24)},
        });
    }
    {
        // 候选热词块：说明行 + 列表 + 加入/忽略按钮，仅存在待确认候选时显示，隐藏时不占位。
        candidates_label_ = remember_label(CreateLeftLabel(hwnd_,
            TrW(StringId::kSettingsHotwordCandidatesLabel, language).c_str(),
            0, 0, ctrl_w, Dp(16), instance_));
        candidates_list_ = remember(CreateListBox(hwnd_, 0, 0, ctrl_w, Dp(56),
                                                  kIdHotwordCandidateList, instance_));
        const int cand_btn_w = Dp(75);
        candidate_add_button_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsHotwordCandidateAddButton, language).c_str(),
            0, 0, cand_btn_w, Dp(24), kIdHotwordCandidateAdd, instance_));
        candidate_dismiss_button_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsHotwordCandidateDismissButton, language).c_str(),
            0, 0, cand_btn_w, Dp(24), kIdHotwordCandidateDismiss, instance_));
        add(Dp(110), {
            {candidates_label_, ctrl_x, 0, ctrl_w, Dp(16)},
            {candidates_list_, ctrl_x, Dp(20), ctrl_w, Dp(56)},
            {candidate_add_button_, ctrl_x, Dp(80), cand_btn_w, Dp(24)},
            {candidate_dismiss_button_, ctrl_x + cand_btn_w + Dp(10), Dp(80), cand_btn_w, Dp(24)},
        }, [this]() {
            return !candidate_words_.empty();
        });
    }
    {
        // 热词碟块（Doc/Plan/hotword-tray-and-domain-context.md）：标题 + 刷新按钮 +
        // 只读 chips 面板；原提示行（n/容量）改为标题旁 ⓘ 悬停显示。仅
        // hotword_tray_enabled 开启时显示，隐藏不占位（同候选块模式）。
        const int tray_btn_w = Dp(78);
        const std::wstring tray_title_text = TrW(StringId::kSettingsHotwordTrayTitle, language);
        tray_label_ = remember_label(CreateLeftLabel(hwnd_, tray_title_text.c_str(),
                                                     0, 0, ctrl_w - tray_btn_w - Dp(8), Dp(16), instance_));
        tray_refresh_button_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsHotwordTrayRefresh, language).c_str(),
            0, 0, tray_btn_w, Dp(24), kIdHotwordTrayRefresh, instance_));
        tray_edit_ = remember(CreateMultilineEdit(hwnd_, 0, 0, ctrl_w, Dp(40),
                                                  kIdHotwordTrayEdit, instance_));
        SendMessageW(tray_edit_, EM_SETREADONLY, TRUE, 0);
        tray_info_ = make_info_icon(&tray_info_text_, L"");
        // 原提示行（20 Dp）改悬浮提示后推进同步收回 20 Dp。
        add(Dp(68), {
            {tray_label_, ctrl_x, Dp(4), ctrl_w - tray_btn_w - Dp(8), Dp(16)},
            {tray_info_, left_info_x(ctrl_x, ui_font_, tray_title_text), Dp(4),
             info_icon_size, info_icon_size},
            {tray_refresh_button_, ctrl_x + ctrl_w - tray_btn_w, 0, tray_btn_w, Dp(24)},
            {tray_edit_, ctrl_x, Dp(24), ctrl_w, Dp(40)},
        }, [this]() { return config_.hotword_tray_enabled; });
    }
    separator();

    // ===== 文本精修 =====
    section_title(StringId::kSettingsSectionRefine);
    {
        // LLM Base URL 行：普通模式隐藏，开发者模式显示。
        HWND bu_label = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsLlmBaseUrl).c_str(),
                                                   0, 0, label_w, Dp(20), instance_));
        llm_base_url_edit_ = remember(CreateEdit(hwnd_, 0, 0, ctrl_w, Dp(24),
                                                 kIdLlmBaseUrlEdit, instance_));
        add(row_h + Dp(10), {
            {bu_label, Dp(10), Dp(3), label_w, Dp(20)},
            {llm_base_url_edit_, ctrl_x, 0, ctrl_w, Dp(24)},
        }, [this]() { return developer_mode_; });
    }
    {
        // LLM API Key 行：普通模式隐藏，开发者模式显示。
        HWND lak_label = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsLlmApiKey).c_str(),
                                                    0, 0, label_w, Dp(20), instance_));
        llm_api_key_edit_ = remember(CreateEdit(hwnd_, 0, 0, ctrl_w, Dp(24),
                                                kIdLlmApiKeyEdit, instance_, ES_PASSWORD));
        add(row_h + Dp(10), {
            {lak_label, Dp(10), Dp(3), label_w, Dp(20)},
            {llm_api_key_edit_, ctrl_x, 0, ctrl_w, Dp(24)},
        }, [this]() { return developer_mode_; });
    }
    {
        // LLM 模型行：普通模式隐藏，开发者模式显示。
        HWND lm_label = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsLlmModel).c_str(),
                                                   0, 0, label_w, Dp(20), instance_));
        llm_model_edit_ = remember(CreateEdit(hwnd_, 0, 0, ctrl_w, Dp(24),
                                              kIdLlmModelEdit, instance_));
        add(row_h + Dp(10), {
            {lm_label, Dp(10), Dp(3), label_w, Dp(20)},
            {llm_model_edit_, ctrl_x, 0, ctrl_w, Dp(24)},
        }, [this]() { return developer_mode_; });
    }
    {
        HWND refine_lbl = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        refine_check_ = remember(CreateButton(hwnd_, TrW(StringId::kSettingsRefineText, language).c_str(),
                                               0, 0, ctrl_w, Dp(22), kIdRefineText, instance_,
                                               BS_AUTOCHECKBOX));
        add(row_h + Dp(10), {
            {refine_lbl, Dp(10), Dp(3), label_w, Dp(20)},
            {refine_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        });
    }
    {
        // 精修提示词块：仅 refine_check 勾选时显示，隐藏时不占位。
        refine_prompt_label_ = remember_label(CreateLabel(hwnd_,
            label_text(StringId::kSettingsRefinePrompt).c_str(),
            0, 0, label_w, Dp(20), instance_));
        refine_prompt_edit_ = remember(CreateMultilineEdit(hwnd_, 0, 0, ctrl_w, Dp(64),
                                                           kIdRefinePromptEdit, instance_));
        add(Dp(70), {
            {refine_prompt_label_, Dp(10), Dp(3), label_w, Dp(20)},
            {refine_prompt_edit_, ctrl_x, 0, ctrl_w, Dp(64)},
        }, [this]() {
            return SendMessageW(refine_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        });
    }

    // ===== 热词处理 =====
    if (kShowHotwordProcessSettings) section_title(StringId::kSettingsSectionHotwordProcess);
    {
        HWND hp_lbl = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        hotword_process_check_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsHotwordProcessEnable, language).c_str(),
            0, 0, ctrl_w, Dp(22), kIdHotwordProcessEnable, instance_,
            BS_AUTOCHECKBOX));
        if (kShowHotwordProcessSettings) add(row_h + Dp(10), {
            {hp_lbl, Dp(10), Dp(3), label_w, Dp(20)},
            {hotword_process_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        });
    }
    {
        // 提炼提示词块：仅 hotword_process_check 勾选时显示，隐藏时不占位。
        hotword_process_prompt_label_ = remember_label(CreateLabel(hwnd_,
            label_text(StringId::kSettingsHotwordProcessPrompt).c_str(),
            0, 0, label_w, Dp(20), instance_));
        hotword_process_prompt_edit_ = remember(CreateMultilineEdit(hwnd_, 0, 0, ctrl_w, Dp(64),
                                                                    kIdHotwordProcessPromptEdit, instance_));
        if (kShowHotwordProcessSettings) add(Dp(70), {
            {hotword_process_prompt_label_, Dp(10), Dp(3), label_w, Dp(20)},
            {hotword_process_prompt_edit_, ctrl_x, 0, ctrl_w, Dp(64)},
        }, [this]() {
            return SendMessageW(hotword_process_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        });
    }
    if (kShowHotwordProcessSettings) separator();

    // ===== 输出 =====
    // 无分区标题：普通模式下输出目标行隐藏（developer_mode_ 控），wechat 热键/触发
    // 方式行按 output_target==第三方输入法条件显示；开发者模式下输出目标行可见。
    {
        // 输出目标：当前应用 / 字幕 / 第三方输入法。
        HWND ot_label = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsOutputTarget).c_str(),
                                                   0, 0, label_w, Dp(20), instance_));
        output_target_combo_ = remember(CreateCombo(hwnd_, 0, 0, ctrl_w, Dp(200),
                                                    kIdOutputTarget, instance_));
        SendMessageW(output_target_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(TrW(StringId::kSettingsOutputTargetFocusedApp, language).c_str()));
        SendMessageW(output_target_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(TrW(StringId::kSettingsOutputTargetSubtitle, language).c_str()));
        SendMessageW(output_target_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(TrW(StringId::kSettingsOutputTargetWechatInputMethod, language).c_str()));
        SendMessageW(output_target_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(TrW(StringId::kSettingsOutputTargetVirtualMic, language).c_str()));
        add(row_h + Dp(10), {
            {ot_label, Dp(10), Dp(3), label_w, Dp(20)},
            {output_target_combo_, ctrl_x, 0, ctrl_w, Dp(200)},
        }, [this]() { return developer_mode_; });
    }
    {
        // 字幕字号（subtitle_font_size）：输出目标=字幕时显示；缺省 64（既有版式）。
        HWND sf_label = remember_label(CreateLabel(hwnd_,
            label_text(StringId::kSettingsSubtitleFontSize).c_str(),
            0, 0, label_w, Dp(20), instance_));
        subtitle_font_size_combo_ = remember(CreateCombo(
            hwnd_, 0, 0, Dp(90), Dp(120), kIdSubtitleFontSize, instance_));
        subtitle_font_size_choices_.assign(
            std::begin(kSubtitleFontSizeChoices), std::end(kSubtitleFontSizeChoices));
        for (const int size : subtitle_font_size_choices_) {
            SendMessageW(subtitle_font_size_combo_, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(std::to_wstring(size).c_str()));
        }
        add(row_h + Dp(10), {
            {sf_label, Dp(10), Dp(3), label_w, Dp(20)},
            {subtitle_font_size_combo_, ctrl_x, 0, Dp(90), Dp(120)},
        }, [this]() {
            return developer_mode_ &&
                   static_cast<int>(SendMessageW(output_target_combo_, CB_GETCURSEL, 0, 0)) == 1;
        });
    }
    {
        // 第三方输入法：语音热键（与第三方输入法设置中保持一致，如 ctrl+win）。
        // 仅输出目标=第三方输入法时显示，隐藏时不占位。
        wechat_hotkey_label_ = remember_label(CreateLabel(hwnd_,
            label_text(StringId::kSettingsWechatHotkey).c_str(),
            0, 0, label_w, Dp(20), instance_));
        wechat_hotkey_edit_ = remember(CreateEdit(hwnd_, 0, 0, ctrl_w, Dp(24),
                                                  kIdWechatHotkey, instance_));
        add(row_h + Dp(10), {
            {wechat_hotkey_label_, Dp(10), Dp(3), label_w, Dp(20)},
            {wechat_hotkey_edit_, ctrl_x, 0, ctrl_w, Dp(24)},
        }, [this]() {
            int idx = static_cast<int>(SendMessageW(output_target_combo_, CB_GETCURSEL, 0, 0));
            return idx == 2;  // 第三方输入法
        });
    }
    {
        // 触发方式：长按式=hold_to_talk，点按式联动全局 interaction_mode=click_to_talk。
        // Typeless 等点按式输入法靠右ALT(ralt)单键 toggle 录音开关，仅第三方输入法模式显示。
        trigger_mode_label_ = remember_label(CreateLabel(hwnd_,
            label_text(StringId::kSettingsTriggerMode).c_str(),
            0, 0, label_w, Dp(20), instance_));
        const int hold_w = Dp(180);
        const int click_w = Dp(160);
        trigger_mode_hold_radio_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsTriggerModeHold, language).c_str(),
            0, 0, hold_w, Dp(20), kIdTriggerModeHold, instance_,
            BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP));
        trigger_mode_click_radio_ = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsTriggerModeClick, language).c_str(),
            0, 0, click_w, Dp(20), kIdTriggerModeClick, instance_,
            BS_AUTORADIOBUTTON));
        add(row_h + Dp(10), {
            {trigger_mode_label_, Dp(10), Dp(3), label_w, Dp(20)},
            {trigger_mode_hold_radio_, ctrl_x, 0, hold_w, Dp(20)},
            {trigger_mode_click_radio_, ctrl_x + hold_w + Dp(10), 0, click_w, Dp(20)},
        }, [this]() {
            int idx = static_cast<int>(SendMessageW(output_target_combo_, CB_GETCURSEL, 0, 0));
            return idx == 2 || idx == 3;  // 第三方输入法 / 虚拟麦克风（都按 trigger_mode 触发）
        });
    }
    {
        // 虚拟麦克风改名：把录音端设备显示名改为设备名（如 VS-091C），应用麦克风列表
        // 直接可见可认。提权操作（UAC），与第三方输入法/虚拟麦克风两模式都相关。
        HWND rm_label = remember_label(CreateLabel(hwnd_,
            label_text(StringId::kSettingsRenameVirtualMic).c_str(),
            0, 0, label_w, Dp(20), instance_));
        HWND rm_button = remember(CreateButton(hwnd_,
            TrW(StringId::kSettingsRenameVirtualMicButton, language).c_str(),
            0, 0, Dp(180), Dp(24), kIdRenameVirtualMic, instance_));
        add(row_h + Dp(10), {
            {rm_label, Dp(10), Dp(3), label_w, Dp(20)},
            {rm_button, ctrl_x, 0, Dp(180), Dp(24)},
        }, [this]() {
            int idx = static_cast<int>(SendMessageW(output_target_combo_, CB_GETCURSEL, 0, 0));
            return idx == 2 || idx == 3;  // 第三方输入法 / 虚拟麦克风
        });
    }
    // 分隔线与上面 wechat 两行同显隐：非 wechat 模式本分区块内容全隐藏，
    // 始终可见会与热词处理区块的尾部分隔线连成双分隔线。
    separator([this]() {
        int idx = static_cast<int>(SendMessageW(output_target_combo_, CB_GETCURSEL, 0, 0));
        return idx == 2 || idx == 3;  // 第三方输入法 / 虚拟麦克风
    });

    // 设备交互设置已迁出：全局设置对话框不再含设备交互区块（IMU 唤醒灵敏度、敲击映射
    // 方向键、敲击灵敏度、体感鼠标 X/Y 灵敏度），改为托盘设备子菜单「设备交互设置…」
    // 打开 InteractionSettingsDialog（见 win32_app.cc），按设备单独配置。
    // 编码器设置已迁出：全局设置对话框不再含编码器区块，设备级编码器设置由
    // 托盘设备子菜单「编码器设置…」打开 EncoderSettingsDialog（见 win32_app.cc）。
    // 系统区：开机自启/划词热词与托盘右键菜单重复，调试开关属高级功能；普通模式
    // 整区隐藏，开发者模式整区显示（vis 谓词统一 developer_mode_）。
    // 音频相关的调试项（保存调试音频、音频文件夹、频谱查看器）独立为下方「音频文件」区。
    separator([this]() { return developer_mode_; });

    // ===== 系统 =====
    section_title(StringId::kSettingsSectionSystem, [this]() { return developer_mode_; });
    {
        HWND lal_label = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        launch_at_login_check_ = remember(CreateButton(hwnd_, TrW(StringId::kSettingsLaunchAtLogin, language).c_str(),
                                                       0, 0, ctrl_w, Dp(22), kIdLaunchAtLogin, instance_,
                                                       BS_AUTOCHECKBOX));
        add(row_h + Dp(10), {
            {lal_label, Dp(10), Dp(3), label_w, Dp(20)},
            {launch_at_login_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        }, [this]() { return developer_mode_; });
    }
    {
        HWND sh_label = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        selection_hotword_check_ = remember(CreateButton(
            hwnd_, TrW(StringId::kSettingsSelectionHotword, language).c_str(),
            0, 0, ctrl_w, Dp(22), kIdSelectionHotword, instance_, BS_AUTOCHECKBOX));
        add(row_h + Dp(10), {
            {sh_label, Dp(10), Dp(3), label_w, Dp(20)},
            {selection_hotword_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        }, [this]() { return developer_mode_; });
    }
    {
        HWND sid_label = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        show_imu_debug_check_ = remember(CreateButton(hwnd_, TrW(StringId::kSettingsShowImuDebug, language).c_str(),
                                                      0, 0, ctrl_w, Dp(22), kIdShowImuDebug, instance_,
                                                      BS_AUTOCHECKBOX));
        add(row_h + Dp(10), {
            {sid_label, Dp(10), Dp(3), label_w, Dp(20)},
            {show_imu_debug_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        }, [this]() { return developer_mode_; });
    }

    // ===== 音频文件 =====
    separator([this]() { return developer_mode_; });
    section_title(StringId::kSettingsSectionAudioFiles, [this]() { return developer_mode_; });
    {
        HWND da_label = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        debug_audio_check_ = remember(CreateButton(hwnd_, TrW(StringId::kSettingsDebugAudio, language).c_str(),
                                                   0, 0, ctrl_w, Dp(22), kIdDebugAudio, instance_,
                                                   BS_AUTOCHECKBOX));
        add(row_h + Dp(10), {
            {da_label, Dp(10), Dp(3), label_w, Dp(20)},
            {debug_audio_check_, ctrl_x, 0, ctrl_w, Dp(22)},
        }, [this]() { return developer_mode_; });
    }
    {
        HWND dd_label = remember_label(CreateLabel(hwnd_, label_text(StringId::kSettingsDebugDir).c_str(),
                                                    0, 0, label_w, Dp(20), instance_));
        debug_dir_edit_ = remember(CreateEdit(hwnd_, 0, 0, ctrl_w - Dp(80),
                                             Dp(24), kIdDebugDirEdit, instance_, ES_READONLY));
        HWND choose_btn = remember(CreateButton(hwnd_, TrW(StringId::kSettingsChooseDir, language).c_str(),
                                                0, 0, Dp(75), Dp(24), kIdChooseDir, instance_));
        add(row_h + Dp(20), {
            {dd_label, Dp(10), Dp(3), label_w, Dp(20)},
            {debug_dir_edit_, ctrl_x, 0, ctrl_w - Dp(80), Dp(24)},
            {choose_btn, ctrl_x + ctrl_w - Dp(75), 0, Dp(75), Dp(24)},
        }, [this]() { return developer_mode_; });
    }
    {
        // 频谱查看器入口：启动 scripts/e2e_test/spectrogram_server.py 调试音频会话。
        HWND sv_label = remember_label(CreateLabel(hwnd_, L"", 0, 0, label_w, Dp(20), instance_));
        HWND spectrogram_btn = remember(CreateButton(
            hwnd_, TrW(StringId::kSettingsOpenSpectrogram, language).c_str(),
            0, 0, ctrl_w, Dp(24), kIdOpenSpectrogram, instance_));
        add(row_h + Dp(10), {
            {sv_label, Dp(10), Dp(3), label_w, Dp(20)},
            {spectrogram_btn, ctrl_x, 0, ctrl_w, Dp(24)},
        }, [this]() { return developer_mode_; });
    }

    // 所有控件均已加入布局表（高级区块带 developer_mode_ vis 谓词），Relayout 统一
    // 处理显隐。此处保留安全网：万一有控件未注册，统一隐藏避免残留显示在 (0,0)。
    // 保存/取消按钮在此之后才创建，不在本循环范围内。
    {
        std::vector<HWND> laid_out;
        for (const auto& entry : layout_) {
            for (const auto& part : entry.parts) laid_out.push_back(part.control);
        }
        for (HWND control : all_controls_) {
            if (std::find(laid_out.begin(), laid_out.end(), control) == laid_out.end()) {
                ShowWindow(control, SW_HIDE);
            }
        }
    }

    const int btn_w = Dp(80);
    const int btn_h = Dp(30);
    save_button_ = remember(CreateButton(hwnd_, TrW(StringId::kSave, language).c_str(),
                                         0, 0, btn_w, btn_h, kIdSave, instance_));
    cancel_button_ = remember(CreateButton(hwnd_, TrW(StringId::kCancel, language).c_str(),
                                           0, 0, btn_w, btn_h, kIdCancel, instance_));

    for (HWND control : all_controls_) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    // 分组标题套用加粗字体，覆盖上面的普通字体设置。
    for (HWND control : title_controls_) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(title_font), TRUE);
    }
    // 按声明式布局表应用定位并按可见行数动态调整窗口高度。
    Relayout();
}

void SettingsDialog::Relayout() {
    if (!hwnd_) return;

    // 1. 累加可见条目得到逻辑内容高度（不含按钮区）。
    int content_h = Dp(20);  // 顶部起始
    for (const auto& entry : layout_) {
        if (!entry.visible || entry.visible()) content_h += entry.advance;
    }

    // 2. 按钮区高度（顶部间距 + 按钮 + 底部间距）。
    const int btn_h = Dp(30);
    const int btn_area = Dp(20) + btn_h + Dp(20);  // Dp(70)

    // 3. 窗口高度上限 = 屏幕工作区高度 - 边距；自然高度 = 内容 + 按钮区。
    RECT work = GetWorkAreaForWindow(hwnd_);
    const int max_visible = (work.bottom - work.top) - Dp(40);
    const int natural_h = content_h + btn_area;
    const int client_h = std::min(natural_h, max_visible);

    // 4. 内容可视高度 = 客户区 - 按钮区；滚动范围。
    const int content_area_h = client_h - btn_area;
    const int scroll_range = std::max(0, content_h - content_area_h);
    scroll_pos_ = std::clamp(scroll_pos_, 0, scroll_range);

    // 5. 设置滚动条：nPage>=nMax+1 时滚动条自动禁用，SIF_DISABLENOSCROLL 保持占位。
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    si.nMin = 0;
    si.nMax = content_h - 1;
    si.nPage = static_cast<UINT>(content_area_h);
    si.nPos = scroll_pos_;
    SetScrollInfo(hwnd_, SB_VERT, &si, TRUE);

    // 6. 窗口高度。
    ResizeWindow(client_h);

    // 7. 内容控件按滚动偏移定位。起始 y >= content_area_h（按钮区）的条目整体隐藏，
    //    避免内容溢出按钮区与保存/取消重叠（替代不透明背景遮挡，更稳健）。
    int y = Dp(20) - scroll_pos_;
    for (const auto& entry : layout_) {
        const bool vis = !entry.visible || entry.visible();
        const bool in_view = vis && (y + entry.advance > Dp(0)) && (y < content_area_h);
        for (const auto& p : entry.parts) {
            if (!p.control) continue;
            if (in_view) {
                SetWindowPos(p.control, nullptr, p.x, y + p.y_off, p.w, p.h,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                if (!p.defer_visibility) ShowWindow(p.control, SW_SHOW);
            } else if (!p.defer_visibility) {
                ShowWindow(p.control, SW_HIDE);
            }
        }
        if (vis) y += entry.advance;
    }

    // 8. 按钮钉底：y = client_h - btn_h - Dp(20)。
    //    不超高时 client_h=natural_h，代入得 y=content_h+Dp(20)（紧跟内容下方）；
    //    超高时钉在窗口底部。两种情况统一。
    //    用 SWP_NOZORDER 保持创建顺序的 z 序（取消在保存之上），避免反复 HWND_TOP
    //    在 DWM 下间歇触发按钮合成异常。
    const int btn_w = Dp(80);
    const int btn_y = client_h - btn_h - Dp(20);
    if (save_button_) {
        SetWindowPos(save_button_, nullptr, Dp(kClientWidth - 200), btn_y, btn_w, btn_h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(save_button_, SW_SHOW);
    }
    if (cancel_button_) {
        SetWindowPos(cancel_button_, nullptr, Dp(kClientWidth - 105), btn_y, btn_w, btn_h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(cancel_button_, SW_SHOW);
    }
    // 行内条件：apply_trial_button 显隐 + api_key_edit 宽度，需在 Relayout 定位后修正。
    ApplyApiKeyLayout();

    // 全量 invalidate + 擦除背景 + 重绘所有子窗口：WS_CLIPCHILDREN 下父窗口擦除排除
    // 子窗口区域，按钮等子控件不被擦除覆盖；重绘让按钮保持可见。标签已用不透明 BTNFACE
    // 背景自擦除，滚动无残留。
    RedrawWindow(hwnd_, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void SettingsDialog::ResizeWindow(int client_h) {
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD ex_style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    RECT desired{0, 0, Dp(kClientWidth), client_h};
    AdjustWindowRectExForDpi(&desired, style, FALSE, ex_style, dpi_);
    SetWindowPos(hwnd_, nullptr, 0, 0, desired.right - desired.left, desired.bottom - desired.top,
                 SWP_NOMOVE | SWP_NOZORDER);
}

bool SettingsDialog::ProviderComboLocalSelected() const {
    if (provider_combo_ == nullptr) return false;
    const int idx = static_cast<int>(SendMessageW(provider_combo_, CB_GETCURSEL, 0, 0));
    return ProviderComboIsLocal(idx, provider_combo_has_cloud_);
}

AsrProvider SettingsDialog::SelectedCloudProvider() const {
    if (provider_combo_ == nullptr) return config_.asr_provider;
    const int idx = static_cast<int>(SendMessageW(provider_combo_, CB_GETCURSEL, 0, 0));
    if (ProviderComboIsLocal(idx, provider_combo_has_cloud_)) return config_.asr_provider;
    return ProviderComboCloudAt(idx, provider_combo_has_cloud_);
}

void SettingsDialog::RebuildTencentEngineCombo() {
    if (tencent_engine_combo_ == nullptr) return;
    const UiLanguage language = EffectiveUiLanguage(config_.ui_language);
    SendMessageW(tencent_engine_combo_, CB_RESETCONTENT, 0, 0);
    tencent_engine_ids_.clear();
    const auto append = [&](const std::string& id, const std::wstring& label) {
        tencent_engine_ids_.push_back(id);
        SendMessageW(tencent_engine_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(label.c_str()));
    };
    for (const std::string_view engine : SelectableTencentAsrEngines()) {
        std::wstring label = Utf16(engine);
        if (engine == kTencentHyAsrEngine) {
            label = TrW(StringId::kSettingsTencentEngineHy, language);
        } else if (engine == kTencentAsrFallbackEngine) {
            label = TrW(StringId::kSettingsTencentEngine16kZh, language);
        } else if (engine == "16k_zh_en") {
            label = TrW(StringId::kSettingsTencentEngine16kZhEn, language);
        }
        append(std::string(engine), label);
    }
    // 配置了列表外的引擎名时原样保留为一项（对齐 macOS rebuildTencentEnginePopupItems）：
    // 保存时不被悄悄改写成别的引擎；空值显示「（未设置）」。
    const std::string& configured = config_.tencent_engine_model_type;
    const auto existing = std::find(tencent_engine_ids_.begin(), tencent_engine_ids_.end(),
                                    configured);
    int selected = 0;
    if (existing == tencent_engine_ids_.end()) {
        append(configured, configured.empty()
                               ? TrW(StringId::kSettingsTencentEngineUnset, language)
                               : Utf16(configured));
        selected = static_cast<int>(tencent_engine_ids_.size()) - 1;
    } else {
        selected = static_cast<int>(existing - tencent_engine_ids_.begin());
    }
    SendMessageW(tencent_engine_combo_, CB_SETCURSEL, selected, 0);
}

LocalAsrModel SettingsDialog::SelectedLocalModel() const {
    if (local_model_combo_ == nullptr) return LocalAsrModel::kSenseVoice;
    const int idx = static_cast<int>(SendMessageW(local_model_combo_, CB_GETCURSEL, 0, 0));
    return idx == 1 ? LocalAsrModel::kCohereTranscribe : LocalAsrModel::kSenseVoice;
}

void SettingsDialog::ApplyApiKeyLayout() {
    if (!api_key_edit_ || !apply_trial_button_ || !provider_combo_) return;
    // 普通模式或选中本地识别时 API Key 行整体隐藏（developer_mode_/ProviderComboLocalSelected
    // 控），试用按钮必须随之隐藏，否则会因未被 Relayout 定位而残留显示在 (0,0)。
    if (!developer_mode_ || ProviderComboLocalSelected()) {
        ShowWindow(apply_trial_button_, SW_HIDE);
        return;
    }
    int idx = static_cast<int>(SendMessageW(provider_combo_, CB_GETCURSEL, 0, 0));
    const bool is_cloud =
        (ProviderComboCloudAt(idx, provider_combo_has_cloud_) == AsrProvider::kVoiceStickCloud);
    const bool api_key_empty = GetWindowText(api_key_edit_).empty();
    const bool show_trial = is_cloud && api_key_empty;
    ShowWindow(apply_trial_button_, show_trial ? SW_SHOW : SW_HIDE);
    const int ctrl_w = Dp(kClientWidth - 230);
    const int apply_btn_w = Dp(102);
    const int api_key_w = show_trial ? ctrl_w - apply_btn_w - Dp(8) : ctrl_w;
    SetWindowPos(api_key_edit_, nullptr, 0, 0, api_key_w, Dp(24),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void SettingsDialog::LoadConfigIntoControls() {
    developer_mode_ = config_.developer_mode;
    SendMessageW(developer_mode_check_, BM_SETCHECK,
                 developer_mode_ ? BST_CHECKED : BST_UNCHECKED, 0);

    // 语音编辑（Doc/Plan/voice-edit-commands.md）：开关 + 单独说“删除”时删除字数。
    SendMessageW(voice_edit_enable_check_, BM_SETCHECK,
                 config_.voice_edit.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    {
        const int index = std::clamp(config_.voice_edit.default_chars,
                                     kVoiceEditDefaultCharsMin,
                                     kVoiceEditDefaultCharsMax) -
                          kVoiceEditDefaultCharsMin;
        SendMessageW(voice_edit_default_chars_combo_, CB_SETCURSEL, index, 0);
        EnableWindow(voice_edit_default_chars_combo_,
                     config_.voice_edit.enabled ? TRUE : FALSE);
    }

    int language_index = 0;
    if (config_.ui_language == UiLanguage::kEnglish) language_index = 1;
    if (config_.ui_language == UiLanguage::kSimplifiedChinese) language_index = 2;
    SendMessageW(language_combo_, CB_SETCURSEL, language_index, 0);

    // 提供方下拉框：[local_asr].enabled=true → 末位「本地语音识别」虚拟项；
    // 否则按 asr_provider 定位云端项（索引映射见 provider_combo.h）。
    const int provider_idx = config_.local_asr.enabled
                                  ? ProviderComboLocalIndex(provider_combo_has_cloud_)
                                  : ProviderComboCloudIndexOf(config_.asr_provider,
                                                              provider_combo_has_cloud_);
    SendMessageW(provider_combo_, CB_SETCURSEL, provider_idx, 0);

    const auto& key = [&]() -> const std::string& {
        switch (config_.asr_provider) {
            case AsrProvider::kVoiceStickCloud: return config_.voicestick_api_key;
            case AsrProvider::kVolcengine: return config_.volcengine_api_key;
            case AsrProvider::kTencent: return config_.tencent_secret_id;
        }
        return config_.voicestick_api_key;
    }();
    SetWindowTextW(api_key_edit_, Utf16(key).c_str());

    auto resource_wide = Utf16(config_.resource_id);
    int idx = static_cast<int>(SendMessageW(resource_combo_, CB_FINDSTRINGEXACT, -1,
                                            reinterpret_cast<LPARAM>(resource_wide.c_str())));
    SendMessageW(resource_combo_, CB_SETCURSEL, idx >= 0 ? idx : 0, 0);

    // 腾讯引擎模型下拉：重填候选并选中当前配置（默认 Hy-ASR）。
    RebuildTencentEngineCombo();

    // 热词分区：确保分类数据已归一化（Load 已做，这里兜底对话框持有的旧副本），
    // 初始化下拉与编辑框为活跃分类视图。
    NormalizeHotwordCategories(config_);
    loaded_hotword_category_ = config_.active_hotword_category;
    RefreshHotwordCategoryCombo();
    SetWindowTextW(hotwords_edit_,
                   Utf16(JoinHotwords(config_.asr_hotwords)).c_str());
    SendMessageW(smart_hotword_check_, BM_SETCHECK,
                 config_.smart_hotword_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(llm_base_url_edit_, Utf16(config_.llm_base_url).c_str());
    SetWindowTextW(llm_api_key_edit_, Utf16(config_.llm_api_key).c_str());
    SetWindowTextW(llm_model_edit_, Utf16(config_.llm_model).c_str());

    SendMessageW(refine_check_, BM_SETCHECK, config_.refine_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    {
        std::string src = config_.refine_prompt.empty()
            ? LLMRefinementClient::BuildRefinePrompt("")
            : config_.refine_prompt;
        SetWindowTextW(refine_prompt_edit_, Utf16(src).c_str());
    }
    UpdateRefinePromptVisibility();

    SendMessageW(hotword_process_check_, BM_SETCHECK,
                 config_.hotword_process_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    {
        std::string src = config_.hotword_process_prompt.empty()
            ? HotwordExtractor::BuildExtractPrompt("")
            : config_.hotword_process_prompt;
        SetWindowTextW(hotword_process_prompt_edit_, Utf16(src).c_str());
    }
    UpdateHotwordProcessPromptVisibility();

    SendMessageW(launch_at_login_check_, BM_SETCHECK, config_.launch_at_login ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(selection_hotword_check_, BM_SETCHECK, config_.selection_hotword_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(debug_audio_check_, BM_SETCHECK, config_.debug_audio_cache ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(show_imu_debug_check_, BM_SETCHECK, config_.show_imu_debug ? BST_CHECKED : BST_UNCHECKED, 0);
    // 设备交互设置（IMU 唤醒灵敏度/敲击映射/敲击灵敏度/体感鼠标 X-Y 灵敏度）已迁出到设备级
    // InteractionSettingsDialog，设置对话框不再加载/保存这些字段。

    SetWindowTextW(debug_dir_edit_, config_.debug_audio_directory.c_str());

    // 本地语音识别：模型目录为空显示默认值提示（留空 = exe 目录下 models/）。
    SetWindowTextW(local_mic_models_dir_edit_, Utf16(config_.local_asr.models_dir).c_str());
    // 识别模型族（[local_asr].model）：下拉选中当前配置。模型非法/未知回退
    // SenseVoice（索引 0）。两模型均自动识别语言，无 language 键。
    SendMessageW(local_model_combo_, CB_SETCURSEL,
                 LocalAsrModelFromConfig(config_.local_asr.model) ==
                         LocalAsrModel::kCohereTranscribe
                     ? 1
                     : 0,
                 0);
    UpdateLocalMicModelsStatus();
    // 本地文本精修：勾选态 + 模型在位状态回显 + 当前生效提示词（空配置填
    // 内置 few-shot 默认，让用户看得见、改得动）。
    SendMessageW(local_refine_check_, BM_SETCHECK,
                 config_.local_asr.refine_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(local_refine_cross_check_, BM_SETCHECK,
                 config_.local_asr.refine_cross_turn ? BST_CHECKED : BST_UNCHECKED,
                 0);
    UpdateLocalRefineStatus();
    SetWindowTextW(local_refine_prompt_edit_, Utf16(
        config_.local_asr.refine_prompt.empty()
            ? LocalRefinementClient::BuildSystemPrompt()
            : config_.local_asr.refine_prompt).c_str());

    int output_target_idx = 0;
    if (config_.default_output_profile.target == OutputTarget::kSubtitle) output_target_idx = 1;
    if (config_.default_output_profile.target == OutputTarget::kWechatInputMethod) output_target_idx = 2;
    if (config_.default_output_profile.target == OutputTarget::kVirtualMic) output_target_idx = 3;
    SendMessageW(output_target_combo_, CB_SETCURSEL, output_target_idx, 0);
    {
        // 字幕字号：优先选中预置候选；配置值不在候选表内则补一项原值。
        const int font_size = SubtitleFontSizeClamp(config_.subtitle_font_size);
        int font_idx = -1;
        for (std::size_t i = 0; i < subtitle_font_size_choices_.size(); ++i) {
            if (subtitle_font_size_choices_[i] == font_size) {
                font_idx = static_cast<int>(i);
                break;
            }
        }
        if (font_idx < 0) {
            subtitle_font_size_choices_.push_back(font_size);
            SendMessageW(subtitle_font_size_combo_, CB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>(std::to_wstring(font_size).c_str()));
            font_idx = static_cast<int>(subtitle_font_size_choices_.size()) - 1;
        }
        SendMessageW(subtitle_font_size_combo_, CB_SETCURSEL, font_idx, 0);
    }
    // 热键编辑框显示当前触发模式对应的热键（长按式/点按式各自记忆）。
    loaded_hotkey_mode_ = config_.wechat_input_method.trigger_mode;
    SetWindowTextW(wechat_hotkey_edit_,
                   Utf16(config_.wechat_input_method.ActiveHotkey(loaded_hotkey_mode_)).c_str());
    // 触发方式读写 wechat 专属 trigger_mode（与全局 interaction_mode 解耦，不污染 focused_app/字幕）。
    const bool click_trigger = config_.wechat_input_method.trigger_mode == InteractionMode::kClickToTalk;
    SendMessageW(trigger_mode_hold_radio_, BM_SETCHECK,
                 click_trigger ? BST_UNCHECKED : BST_CHECKED, 0);
    SendMessageW(trigger_mode_click_radio_, BM_SETCHECK,
                 click_trigger ? BST_CHECKED : BST_UNCHECKED, 0);
    UpdateOutputTargetVisibility();

    UpdateProviderVisibility();

    RefreshHotwordCandidates();
    RefreshLicenseStatus();
}

void SettingsDialog::SaveSettings() {
    config_.developer_mode = SendMessageW(developer_mode_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;

    int language_idx = static_cast<int>(SendMessageW(language_combo_, CB_GETCURSEL, 0, 0));
    if (language_idx == 1) {
        config_.ui_language = UiLanguage::kEnglish;
    } else if (language_idx == 2) {
        config_.ui_language = UiLanguage::kSimplifiedChinese;
    } else {
        config_.ui_language = UiLanguage::kSystem;
    }

    // 语音识别提供方：选中本地虚拟项 → [local_asr].enabled=true 且 asr_provider
    // 保留云端值（设备会话继续云端识别）；选中云端项 → 关本地、切 asr_provider。
    // 保存后经 on_config_changed → ApplyUpdatedConfig 热更（重建采集器/本地 ASR）。
    int provider_idx = static_cast<int>(SendMessageW(provider_combo_, CB_GETCURSEL, 0, 0));
    const bool local_selected = ProviderComboIsLocal(provider_idx, provider_combo_has_cloud_);
    if (!local_selected) {
        AsrProvider new_provider = ProviderComboCloudAt(provider_idx, provider_combo_has_cloud_);
        auto api_key = Utf8(GetWindowText(api_key_edit_));
        switch (new_provider) {
            case AsrProvider::kVoiceStickCloud: config_.voicestick_api_key = api_key; break;
            case AsrProvider::kVolcengine: config_.volcengine_api_key = api_key; break;
            case AsrProvider::kTencent: config_.tencent_secret_id = api_key; break;
        }
        config_.asr_provider = new_provider;
    }
    config_.local_asr.enabled = local_selected;
    // 按住说话热键不再由设置页编辑（移托管盘菜单「热键 → 按住说话热键」），保留原值。
    config_.local_asr.models_dir = Utf8(GetWindowText(local_mic_models_dir_edit_));
    // 识别模型族：下拉选中项写回配置（模型 0=SenseVoice / 1=Cohere）。
    {
        int model_idx = static_cast<int>(SendMessageW(local_model_combo_, CB_GETCURSEL, 0, 0));
        config_.local_asr.model =
            LocalAsrModelConfigName(model_idx == 1 ? LocalAsrModel::kCohereTranscribe
                                                   : LocalAsrModel::kSenseVoice);
    }
    config_.local_asr.refine_enabled =
        SendMessageW(local_refine_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    config_.local_asr.refine_cross_turn =
        SendMessageW(local_refine_cross_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    {   // 与默认等值归空（空 = 默认），清空编辑框即恢复默认
        const std::string normalized = NormalizeEditNewlines(
            Utf8(GetWindowText(local_refine_prompt_edit_)));
        config_.local_asr.refine_prompt =
            (normalized == LocalRefinementClient::BuildSystemPrompt())
                ? std::string()
                : normalized;
    }
    config_.llm_base_url = Utf8(GetWindowText(llm_base_url_edit_));
    config_.llm_api_key = Utf8(GetWindowText(llm_api_key_edit_));
    config_.llm_model = Utf8(GetWindowText(llm_model_edit_));
    config_.refine_enabled = SendMessageW(refine_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    {
        auto prompt = Utf8(GetWindowText(refine_prompt_edit_));
        auto default_prompt = LLMRefinementClient::BuildRefinePrompt("");
        config_.refine_prompt =
            (NormalizeEditNewlines(prompt) == default_prompt) ? std::string()
                                                              : NormalizeEditNewlines(prompt);
    }
    config_.hotword_process_enabled =
        SendMessageW(hotword_process_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    config_.smart_hotword_enabled =
        SendMessageW(smart_hotword_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    {
        auto prompt = Utf8(GetWindowText(hotword_process_prompt_edit_));
        // 归一化 \r\n → \n（编辑控件返回 CRLF，LLM 用 LF）。
        std::string normalized;
        normalized.reserve(prompt.size());
        for (std::size_t i = 0; i < prompt.size(); ++i) {
            if (prompt[i] == '\r' && i + 1 < prompt.size() && prompt[i + 1] == '\n') {
                normalized.push_back('\n');
                ++i;
            } else if (prompt[i] == '\r') {
                normalized.push_back('\n');
            } else {
                normalized.push_back(prompt[i]);
            }
        }
        auto default_prompt = HotwordExtractor::BuildExtractPrompt("");
        config_.hotword_process_prompt = (normalized == default_prompt) ? std::string() : normalized;
    }
    // 热词分区：编辑框内容写回当前分类（含 25 上限截断提示），活跃分类与投影同步。
    StoreCurrentCategoryWords();
    config_.active_hotword_category = loaded_hotword_category_;
    if (const auto* active = FindHotwordCategory(config_, loaded_hotword_category_)) {
        config_.asr_hotwords = active->words;
    }

    wchar_t resource_buf[256]{};
    int res_idx = static_cast<int>(SendMessageW(resource_combo_, CB_GETCURSEL, 0, 0));
    if (res_idx >= 0) {
        SendMessageW(resource_combo_, CB_GETLBTEXT, res_idx,
                     reinterpret_cast<LPARAM>(resource_buf));
        config_.resource_id = Utf8(resource_buf);
    }

    // 腾讯引擎模型：下拉选中项按索引映射回引擎 ID 写回配置（显示文案随语言变化）。
    if (tencent_engine_combo_ != nullptr && !tencent_engine_ids_.empty()) {
        const int engine_idx = static_cast<int>(
            SendMessageW(tencent_engine_combo_, CB_GETCURSEL, 0, 0));
        if (engine_idx >= 0 &&
            engine_idx < static_cast<int>(tencent_engine_ids_.size())) {
            const std::string& engine = tencent_engine_ids_[engine_idx];
            if (engine != config_.tencent_engine_model_type &&
                engine == kTencentHyAsrEngine) {
                // 重新选了 Hy-ASR：清掉它被拒后的冷却期，下一次识别立刻重试（对齐 macOS）。
                ClearTencentHyAsrSuppression();
            }
            config_.tencent_engine_model_type = engine;
        }
    }

    config_.launch_at_login = SendMessageW(launch_at_login_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    config_.selection_hotword_enabled = SendMessageW(selection_hotword_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    config_.debug_audio_cache = SendMessageW(debug_audio_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    config_.show_imu_debug = SendMessageW(show_imu_debug_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    // 设备交互设置（IMU 唤醒灵敏度/敲击映射/敲击灵敏度/体感鼠标 X-Y 灵敏度）已迁出到设备级
    // InteractionSettingsDialog，设置对话框保存时不再写入这些字段（避免覆盖按设备配置）。

    auto dir = GetWindowText(debug_dir_edit_);
    if (!dir.empty()) config_.debug_audio_directory = dir;

    int output_target_idx = static_cast<int>(SendMessageW(output_target_combo_, CB_GETCURSEL, 0, 0));
    if (output_target_idx == 1) {
        config_.default_output_profile.target = OutputTarget::kSubtitle;
    } else if (output_target_idx == 2) {
        config_.default_output_profile.target = OutputTarget::kWechatInputMethod;
    } else if (output_target_idx == 3) {
        config_.default_output_profile.target = OutputTarget::kVirtualMic;
    } else {
        config_.default_output_profile.target = OutputTarget::kFocusedApp;
    }
    {
        const int font_idx = static_cast<int>(
            SendMessageW(subtitle_font_size_combo_, CB_GETCURSEL, 0, 0));
        if (font_idx >= 0 &&
            font_idx < static_cast<int>(subtitle_font_size_choices_.size())) {
            config_.subtitle_font_size =
                SubtitleFontSizeClamp(subtitle_font_size_choices_[font_idx]);
        }
    }
    // 热键编辑框值存回当前显示模式对应的字段（长按式/点按式各自记忆）。
    const std::string edited_hotkey = Utf8(GetWindowText(wechat_hotkey_edit_));
    if (loaded_hotkey_mode_ == InteractionMode::kClickToTalk) {
        config_.wechat_input_method.hotkey_click = edited_hotkey;
    } else {
        config_.wechat_input_method.hotkey_hold = edited_hotkey;
    }
    // 触发方式写入 wechat 专属 trigger_mode（不影响全局 interaction_mode，focused_app/字幕
    // 的触发方式由托盘菜单的全局 interaction_mode 控制）。
    const bool click_trigger =
        SendMessageW(trigger_mode_click_radio_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    config_.wechat_input_method.trigger_mode =
        click_trigger ? InteractionMode::kClickToTalk : InteractionMode::kHoldToTalk;

    // 语音编辑（Doc/Plan/voice-edit-commands.md）：开关 + 默认删除字数写入 [voice_edit]，
    // 经 on_config_changed → SaveInputOptions → ApplyUpdatedConfig 热更到协调器。
    config_.voice_edit.enabled =
        SendMessageW(voice_edit_enable_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    {
        const int index = static_cast<int>(
            SendMessageW(voice_edit_default_chars_combo_, CB_GETCURSEL, 0, 0));
        config_.voice_edit.default_chars = std::clamp(
            kVoiceEditDefaultCharsMin + (index >= 0 ? index : 0),
            kVoiceEditDefaultCharsMin, kVoiceEditDefaultCharsMax);
    }

    // config_.SaveSettingsDialog() 可能在 config.toml 被其他进程占用（如 OneDrive 同步/杀毒扫描）
    // 时抛 runtime_error，或路径含 ACP 无法表示字符时抛 system_error。此处无 try-catch
    // 会直接 std::terminate 闪退。捕获后提示用户，保留对话框不关闭，便于重试。
    // SaveSettingsDialog 会保留磁盘上本对话框未编辑的凭据（非当前 provider 的 key、
    // 腾讯 secret_key/appid、LLM 三件套等），避免内存过期/空值覆盖（路径 B 根因修复）。
    try {
        config_.SaveSettingsDialog();
    } catch (const std::exception& e) {
        LogApp(std::string("SaveSettings: config_.Save failed: ") + e.what());
        const auto language = EffectiveUiLanguage(config_.ui_language);
        MessageBoxW(hwnd_, TrW(StringId::kSettingsSaveFailed, language).c_str(),
                    TrW(StringId::kSettingsTitle, language).c_str(), MB_OK | MB_ICONWARNING);
        return;
    }
    EndDialog(hwnd_, IDOK);
    if (on_config_changed) on_config_changed(config_);
}

void SettingsDialog::UpdateOutputTargetVisibility() {
    // 微信两行的显隐与定位交由 Relayout 统一处理。
    Relayout();
}

void SettingsDialog::OnTriggerModeChanged() {
    // 切换触发方式时，把编辑框当前值存回旧模式字段，再填入新模式对应的热键。
    const InteractionMode new_mode =
        (SendMessageW(trigger_mode_click_radio_, BM_GETCHECK, 0, 0) == BST_CHECKED)
            ? InteractionMode::kClickToTalk
            : InteractionMode::kHoldToTalk;
    if (new_mode == loaded_hotkey_mode_) return;
    const std::string edited = Utf8(GetWindowText(wechat_hotkey_edit_));
    if (loaded_hotkey_mode_ == InteractionMode::kClickToTalk) {
        config_.wechat_input_method.hotkey_click = edited;
    } else {
        config_.wechat_input_method.hotkey_hold = edited;
    }
    loaded_hotkey_mode_ = new_mode;
    SetWindowTextW(wechat_hotkey_edit_,
                   Utf16(config_.wechat_input_method.ActiveHotkey(new_mode)).c_str());
}

void SettingsDialog::UpdateProviderVisibility() {
    // 资源 ID 行显隐、apply_trial_button 显隐与 api_key_edit 宽度均由 Relayout 统一处理。
    Relayout();
}

void SettingsDialog::OnDeveloperModeToggled() {
    // 复选框切换：更新 developer_mode_ 并重新布局。所有高级区块的 vis 谓词读取此字段，
    // Relayout 自动显隐对应行、重算窗口高度并 clamp 滚动位置，无需重建控件。
    developer_mode_ = SendMessageW(developer_mode_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    Relayout();
}

void SettingsDialog::ApplyTrialApiKey() {
    int idx = static_cast<int>(SendMessageW(provider_combo_, CB_GETCURSEL, 0, 0));
    if (ProviderComboCloudAt(idx, provider_combo_has_cloud_) != AsrProvider::kVoiceStickCloud) {
        return;
    }
    const UiLanguage language = EffectiveUiLanguage(config_.ui_language);

    EnableWindow(apply_trial_button_, FALSE);
    SetWindowTextW(apply_trial_button_, TrW(StringId::kSettingsApplyingTrial, language).c_str());
    UpdateWindow(apply_trial_button_);

    const std::string device_id = config_.paired_device_ids.empty()
                                      ? std::string()
                                      : config_.paired_device_ids.front();
    auto result = ApplyVoiceStickCloudTrialApiKey(config_.voicestick_cloud_url, device_id);

    SetWindowTextW(apply_trial_button_, TrW(StringId::kSettingsApplyTrial, language).c_str());
    EnableWindow(apply_trial_button_, TRUE);

    if (!result.api_key.empty()) {
        SetWindowTextW(api_key_edit_, Utf16(result.api_key).c_str());
        UpdateProviderVisibility();
        return;
    }

    if (!result.url.empty()) {
        const auto wide_url = Utf16(result.url);
        auto* shell_result = ShellExecuteW(hwnd_, L"open", wide_url.c_str(),
                                           nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(shell_result) <= 32) {
            MessageBoxW(hwnd_, TrW(StringId::kSettingsTrialFailedMessage, language).c_str(),
                        TrW(StringId::kSettingsTrialFailedTitle, language).c_str(), MB_ICONERROR | MB_OK);
        }
        UpdateProviderVisibility();
        return;
    }

    MessageBoxW(hwnd_, Utf16(result.error.empty()
                             ? Tr(StringId::kSettingsTrialFailedMessage, language)
                             : result.error).c_str(),
                TrW(StringId::kSettingsTrialFailedTitle, language).c_str(), MB_ICONERROR | MB_OK);
    UpdateProviderVisibility();
}

void SettingsDialog::RefreshLicenseStatus() {
    if (license_status_label_ == nullptr) return;
    const UiLanguage language = EffectiveUiLanguage(config_.ui_language);
    LicenseConfig cfg;
    cfg.serial = config_.license.serial;
    cfg.trial_anchor_days = config_.license.trial_anchor_days;
    cfg.last_seen_days = config_.license.last_seen_days;
    const auto status = EvaluateLicense(cfg, LicenseBindingDevices(connected_device_ids_, config_.paired_device_ids),
                                        machine_guid_, DaysSinceEpochTodayUtc());
    std::string text;
    switch (status.state) {
        case LicenseState::kTrial:
            // 无锚点时 EvaluateLicense 返回满试用期（30 天），锚点由运行时落盘。
            text = ReplaceFirst(Tr(StringId::kLicenseStatusTrial, language), "%d",
                                std::to_string(status.days_remaining));
            break;
        case LicenseState::kActive:
            text = status.perpetual
                       ? Tr(StringId::kLicenseStatusPerpetual, language)
                       : ReplaceFirst(Tr(StringId::kLicenseStatusActive, language), "%s",
                                      LicenseDateString(status.expiry_days));
            break;
        case LicenseState::kExpired:
            text = Tr(StringId::kLicenseStatusExpired, language);
            break;
    }
    SetWindowTextW(license_status_label_, Utf16(text).c_str());
}

bool SettingsDialog::PromptLicenseSerial(std::wstring* serial, UiLanguage language) {
    LicensePromptState state;
    state.title = TrW(StringId::kLicenseSectionTitle, language);
    state.prompt = TrW(StringId::kLicenseActivatePrompt, language);
    state.ok_text = TrW(StringId::kOk, language);
    state.cancel_text = TrW(StringId::kCancel, language);
    std::vector<BYTE> template_storage;
    const INT_PTR result = DialogBoxIndirectParamW(
        instance_, BuildLicensePromptTemplate(&template_storage), hwnd_,
        SettingsDialog::LicensePromptDialogProc, reinterpret_cast<LPARAM>(&state));
    if (result != IDOK) return false;
    *serial = state.serial;
    return true;
}

INT_PTR CALLBACK SettingsDialog::LicensePromptDialogProc(HWND hwnd, UINT message,
                                                         WPARAM w_param, LPARAM l_param) {
    auto* state = reinterpret_cast<LicensePromptState*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    switch (message) {
    case WM_INITDIALOG:
        state = reinterpret_cast<LicensePromptState*>(l_param);
        SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
        SetWindowTextW(hwnd, state->title.c_str());
        SetDlgItemTextW(hwnd, kIdLicensePromptLabel, state->prompt.c_str());
        SetDlgItemTextW(hwnd, IDOK, state->ok_text.c_str());
        SetDlgItemTextW(hwnd, IDCANCEL, state->cancel_text.c_str());
        SetFocus(GetDlgItem(hwnd, kIdLicensePromptEdit));
        return FALSE;  // 已显式设置焦点
    case WM_COMMAND:
        if (LOWORD(w_param) == IDOK) {
            wchar_t buffer[256] = {};
            GetDlgItemTextW(hwnd, kIdLicensePromptEdit, buffer, 256);
            state->serial = buffer;
            EndDialog(hwnd, IDOK);
            return TRUE;
        }
        if (LOWORD(w_param) == IDCANCEL) {
            EndDialog(hwnd, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

void SettingsDialog::OnActivateLicense() {
    const UiLanguage language = EffectiveUiLanguage(config_.ui_language);
    const auto title = TrW(StringId::kLicenseSectionTitle, language);
    const auto devices = LicenseBindingDevices(connected_device_ids_, config_.paired_device_ids);
    if (devices.empty()) {
        MessageBoxW(hwnd_, TrW(StringId::kLicenseDeviceRequired, language).c_str(),
                    title.c_str(), MB_ICONWARNING | MB_OK);
        return;
    }
    std::wstring serial_wide;
    if (!PromptLicenseSerial(&serial_wide, language)) return;
    const std::string serial = Utf8(serial_wide);
    // 串码 = Crockford Base32(payload 15B || sig 64B) = 定长 79 字节。
    constexpr std::size_t kSerialBytes = 79;
    const auto decoded = SerialBase32Decode(serial);
    if (!decoded.has_value() || decoded->size() != kSerialBytes) {
        MessageBoxW(hwnd_, TrW(StringId::kLicenseActivateFailFormat, language).c_str(),
                    title.c_str(), MB_ICONWARNING | MB_OK);
        return;
    }
    const auto result = VerifyLicenseSerial(serial, devices, machine_guid_);
    if (!result.ok) {
        const StringId message_id =
            result.reason == LicenseError::kWrongBinding
                ? StringId::kLicenseActivateFailBinding
                : result.reason == LicenseError::kExpired
                      ? StringId::kLicenseActivateFailExpired
                      : StringId::kLicenseActivateFailFormat;
        MessageBoxW(hwnd_, TrW(message_id, language).c_str(), title.c_str(),
                    MB_ICONWARNING | MB_OK);
        return;
    }
    config_.license.serial = serial;
    try {
        config_.SaveSettingsDialog();
    } catch (const std::exception& error) {
        LogApp(std::string("OnActivateLicense: config save failed: ") + error.what());
        MessageBoxW(hwnd_, TrW(StringId::kSettingsSaveFailed, language).c_str(),
                    title.c_str(), MB_OK | MB_ICONWARNING);
        return;
    }
    MessageBoxW(hwnd_, TrW(StringId::kLicenseActivateSuccess, language).c_str(),
                title.c_str(), MB_OK | MB_ICONINFORMATION);
    // 热更：外壳侧重建运行件（SetLicenseGate 等）并刷新托盘提示。
    if (on_config_changed) on_config_changed(config_);
    RefreshLicenseStatus();}

void SettingsDialog::OnRenameVirtualMicButton() {
    const auto language = EffectiveUiLanguage(config_.ui_language);
    // 1. 定位虚拟麦克风录音端：优先按配置名匹配；已改名但配置未同步时按
    //    "CABLE"（VB-CABLE 特征子串）兜底。
    DefaultAudioDeviceController controller;
    auto device = controller.FindCaptureByName(
        Utf16(config_.wechat_input_method.virtual_mic_capture_name));
    if (!device) device = controller.FindCaptureByName(L"CABLE");
    if (!device) {
        MessageBoxW(hwnd_, TrW(StringId::kRenameVirtualMicNotFound, language).c_str(),
                    TrW(StringId::kRenameVirtualMicConfirmTitle, language).c_str(),
                    MB_OK | MB_ICONWARNING);
        return;
    }
    // 2. 目标名：第一台 StickS3 配对设备名（如 VS-091C）。
    const std::wstring new_name = PickVirtualMicDisplayName(config_);
    if (device->friendly_name == new_name) {
        MessageBoxW(hwnd_, TrW(StringId::kRenameVirtualMicAlreadyNamed, language).c_str(),
                    TrW(StringId::kRenameVirtualMicConfirmTitle, language).c_str(),
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    // 3. 确认后提权执行（UAC 由系统弹出）。
    if (MessageBoxW(hwnd_, TrW(StringId::kRenameVirtualMicConfirmBody, language).c_str(),
                    TrW(StringId::kRenameVirtualMicConfirmTitle, language).c_str(),
                    MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) {
        return;
    }
    wchar_t exe_path[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, exe_path, MAX_PATH) == 0) {
        MessageBoxW(hwnd_, TrW(StringId::kRenameVirtualMicFailed, language).c_str(),
                    TrW(StringId::kRenameVirtualMicConfirmTitle, language).c_str(),
                    MB_OK | MB_ICONERROR);
        return;
    }
    std::string error;
    if (!LaunchRenameVirtualMicElevated(exe_path, device->id, new_name, &error)) {
        LogApp("Settings: rename virtual mic failed: " + error);
        MessageBoxW(hwnd_, TrW(StringId::kRenameVirtualMicFailed, language).c_str(),
                    TrW(StringId::kRenameVirtualMicConfirmTitle, language).c_str(),
                    MB_OK | MB_ICONERROR);
        return;
    }
    // 4. 同步配置：auto_switch 按名字找录音端设备，改名后必须更新为设备名。
    //    磁盘直接改（避免对话框内未保存的其他 UI 编辑被连带写入），副本同步
    //    （防止后续 SaveSettings 用旧名覆盖磁盘）。
    {
        AppConfig disk = AppConfig::Load();
        disk.wechat_input_method.virtual_mic_capture_name = Utf8(new_name);
        disk.SavePreservingDiskCredentials();
    }
    config_.wechat_input_method.virtual_mic_capture_name = Utf8(new_name);
    MessageBoxW(hwnd_, TrW(StringId::kRenameVirtualMicSuccess, language).c_str(),
                TrW(StringId::kRenameVirtualMicConfirmTitle, language).c_str(),
                MB_OK | MB_ICONINFORMATION);}

void SettingsDialog::ChooseDebugDirectory() {
    ChooseFolderInto(debug_dir_edit_);
}

void SettingsDialog::ChooseFolderInto(HWND target_edit) {
    if (target_edit == nullptr) return;
    IFileDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                                IID_IFileDialog, reinterpret_cast<void**>(&dialog)))) {
        return;
    }
    dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);

    auto current_dir = GetWindowText(target_edit);
    if (!current_dir.empty()) {
        IShellItem* folder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(current_dir.c_str(), nullptr,
                                                  IID_IShellItem, reinterpret_cast<void**>(&folder)))) {
            dialog->SetFolder(folder);
            folder->Release();
        }
    }

    if (SUCCEEDED(dialog->Show(hwnd_))) {
        IShellItem* result = nullptr;
        if (SUCCEEDED(dialog->GetResult(&result))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(result->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                SetWindowTextW(target_edit, path);
                CoTaskMemFree(path);
            }
            result->Release();
        }
    }
    dialog->Release();
}

void SettingsDialog::ChooseLocalMicModelsDir() {
    ChooseFolderInto(local_mic_models_dir_edit_);
    UpdateLocalMicModelsStatus();
}

void SettingsDialog::UpdateLocalMicModelsStatus() {
#ifndef VOICESTICK_LOCAL_ASR_ENABLED
    // 本地识别未编译（-DVOICESTICK_ENABLE_LOCAL_ASR=OFF）：三个解析函数在
    // local_asr_client_win.cc 内随 sherpa 一起被裁剪，引用即链接失败（CI 首次实锤）。
    // 状态行留空，其余 UI 行为不变。
    if (local_mic_models_status_label_ != nullptr) {
        SetWindowTextW(local_mic_models_status_label_, L"");
    }
    return;
#else
    if (local_mic_models_status_label_ == nullptr || local_mic_models_dir_edit_ == nullptr) {
        return;
    }
    const UiLanguage language = EffectiveUiLanguage(config_.ui_language);
    // 与启动接线（SyncLocalMicRuntime）同一解析口径：空 = exe/models，相对锚 exe。
    const std::string configured = Utf8(GetWindowText(local_mic_models_dir_edit_));
    const std::string exe_dir = [&]() {
        std::wstring exe_path(MAX_PATH, L'\0');
        DWORD length = GetModuleFileNameW(nullptr, exe_path.data(),
                                          static_cast<DWORD>(exe_path.size()));
        while (length == exe_path.size()) {
            exe_path.resize(exe_path.size() * 2);
            length = GetModuleFileNameW(nullptr, exe_path.data(),
                                        static_cast<DWORD>(exe_path.size()));
        }
        if (length == 0) return std::string();
        exe_path.resize(length);
        return std::filesystem::path(exe_path).parent_path().string();
    }();
    const std::string resolved = ResolveLocalMicModelsDir(configured, exe_dir);
    // 校验口径随所选模型族（SenseVoice 需 model.int8.onnx+tokens.txt；Cohere 需
    // encoder/decoder.onnx（各带 .data）+ tokens.txt）。
    const bool ready = !ValidateLocalAsrModelsDir(resolved, SelectedLocalModel()).has_value();
    SetWindowTextW(local_mic_models_status_label_,
                   TrW(ready ? StringId::kSettingsLocalMicModelsOk
                             : StringId::kSettingsLocalMicModelsMissing,
                       language)
                       .c_str());
    // 精修模型探测锚同一 models_dir（编辑框当前值）：目录变化联动刷新精修状态。
    UpdateLocalRefineStatus();
#endif
}

void SettingsDialog::OpenModelDownloadDialog() {
    if (model_download_dialog_) {
        // 向导已打开：置前即可（重复点击不并发起两个下载）。
        model_download_dialog_->Show();
        return;
    }
    const LocalAsrModel model = SelectedLocalModel();
    model_download_dialog_ = std::make_unique<ModelDownloadDialog>(
        instance_, hwnd_, EffectiveUiLanguage(config_.ui_language), model);
    // ASR 成功即回填缓存目录到编辑框（用户仍可改，点保存才落盘）并刷新回显。
    model_download_dialog_->on_complete = [this, model](const ModelDownloadSummary& summary) {
        if (summary.asr_ok && local_mic_models_dir_edit_) {
            SetWindowTextW(local_mic_models_dir_edit_,
                           Utf16(LocalModelCacheModelsDir(model).string()).c_str());
            UpdateLocalMicModelsStatus();
        }
    };
    model_download_dialog_->Show();
}

bool SettingsDialog::IsLocalRefineChecked() const {
    return local_refine_check_ != nullptr &&
           SendMessageW(local_refine_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

bool SettingsDialog::IsLocalRefineCrossChecked() const {
    return local_refine_cross_check_ != nullptr &&
           SendMessageW(local_refine_cross_check_, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void SettingsDialog::UpdateLocalRefineStatus() {
#ifndef VOICESTICK_LOCAL_ASR_ENABLED
    // 同 UpdateLocalMicModelsStatus：瘦构建下解析符号被裁剪，状态行留空。
    if (local_refine_status_label_ != nullptr) {
        SetWindowTextW(local_refine_status_label_, L"");
    }
    return;
#else
    if (local_refine_status_label_ == nullptr || local_mic_models_dir_edit_ == nullptr) {
        return;
    }
    const UiLanguage language = EffectiveUiLanguage(config_.ui_language);
    // 与外壳装配（SyncLocalRefiner）同一解析口径：模型目录取编辑框当前值
    //（未保存也能即时反馈），refine_model 尚无编辑入口走默认档位探测。
    const std::string configured = Utf8(GetWindowText(local_mic_models_dir_edit_));
    const std::string exe_dir = []() {
        std::wstring exe_path(MAX_PATH, L'\0');
        DWORD length = GetModuleFileNameW(nullptr, exe_path.data(),
                                          static_cast<DWORD>(exe_path.size()));
        while (length == exe_path.size()) {
            exe_path.resize(exe_path.size() * 2);
            length = GetModuleFileNameW(nullptr, exe_path.data(),
                                        static_cast<DWORD>(exe_path.size()));
        }
        if (length == 0) return std::string();
        exe_path.resize(length);
        return std::filesystem::path(exe_path).parent_path().string();
    }();
    const std::string models_dir = ResolveLocalMicModelsDir(configured, exe_dir);
    // 与外壳装配（SyncLocalRefiner）同一解析口径：跨轮勾选时优先 4B 探测
    //（未保存也能即时反馈），refine_model 尚无编辑入口走默认档位探测。
    const bool cross = IsLocalRefineCrossChecked();
    const std::string model = ResolveLocalRefineModelPath(
        models_dir, config_.local_asr.refine_model, cross);
    // 跨轮勾选时明确档位：4B 就绪 / 缺 4B 降级 1.7B（弱档必须可见——曾因
    // 笼统显示「模型就绪」掩盖降级，用户以为在跑 4B 实为 NO-GO 的 1.7B）。
    if (cross) {
        const bool four_b = model.find("Qwen3-4B") != std::string::npos;
        SetWindowTextW(local_refine_status_label_,
                       TrW(model.empty()
                               ? StringId::kSettingsLocalRefineModelMissing
                               : (four_b
                                      ? StringId::kSettingsLocalRefineCrossTurnOk
                                      : StringId::kSettingsLocalRefineCrossTurnDegraded),
                           language)
                           .c_str());
        return;
    }
    SetWindowTextW(local_refine_status_label_,
                   TrW(model.empty() ? StringId::kSettingsLocalRefineModelMissing
                                     : StringId::kSettingsLocalRefineModelOk,
                       language)
                       .c_str());
#endif
}

void SettingsDialog::OpenSpectrogramViewer() {
    const UiLanguage language = EffectiveUiLanguage(config_.ui_language);
    // 脚本路径解析：1) exe 同目录（MSI 已随包分发，装包后命中此支）；2) 从 exe 目录
    // 向上逐级找 scripts/e2e_test/spectrogram_server.py（开发构建 build-x64 向上 3 级即仓库根）。
    std::wstring exe_path(MAX_PATH, L'\0');
    DWORD length = GetModuleFileNameW(nullptr, exe_path.data(), static_cast<DWORD>(exe_path.size()));
    while (length == exe_path.size()) {
        exe_path.resize(exe_path.size() * 2);
        length = GetModuleFileNameW(nullptr, exe_path.data(), static_cast<DWORD>(exe_path.size()));
    }
    std::filesystem::path script;
    std::error_code ec;
    if (length != 0) {
        exe_path.resize(length);
        const auto exe_dir = std::filesystem::path(exe_path).parent_path();
        const auto sibling = exe_dir / L"spectrogram_server.py";
        if (std::filesystem::exists(sibling, ec)) {
            script = sibling;
        } else {
            auto dir = exe_dir;
            for (int i = 0; i < 6 && dir.has_parent_path(); ++i, dir = dir.parent_path()) {
                const auto candidate = dir / L"scripts" / L"e2e_test" / L"spectrogram_server.py";
                if (std::filesystem::exists(candidate, ec)) {
                    script = candidate;
                    break;
                }
            }
        }
    }
    if (script.empty()) {
        MessageBoxW(hwnd_, TrW(StringId::kSettingsSpectrogramNotFound, language).c_str(),
                    TrW(StringId::kSettingsTitle, language).c_str(), MB_ICONWARNING | MB_OK);
        return;
    }

    // --dir 传当前编辑框内容：未保存的目录修改也对本次查看生效；为空则由脚本读 config.toml。
    std::wstring args = L"-3 \"" + script.wstring() + L"\"";
    const auto dir_text = GetWindowText(debug_dir_edit_);
    if (!dir_text.empty()) args += L" --dir \"" + dir_text + L"\"";

    auto* result = ShellExecuteW(hwnd_, L"open", L"py.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        // 无 py launcher 时回退 python（参数去掉 -3）。
        const auto fallback_args = args.substr(3);
        result = ShellExecuteW(hwnd_, L"open", L"python.exe", fallback_args.c_str(), nullptr, SW_SHOWNORMAL);
    }
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        MessageBoxW(hwnd_, TrW(StringId::kSettingsSpectrogramNotFound, language).c_str(),
                    TrW(StringId::kSettingsTitle, language).c_str(), MB_ICONWARNING | MB_OK);
    }
}

bool SettingsDialog::IsLabelControl(HWND control) const {
    return std::find(label_controls_.begin(), label_controls_.end(), control) !=
           label_controls_.end();
}

void SettingsDialog::UpdateRefinePromptVisibility() {
    // 精修提示词块的显隐与定位交由 Relayout 统一处理。
    Relayout();
}

void SettingsDialog::UpdateHotwordProcessPromptVisibility() {
    // 提炼提示词块的显隐与定位交由 Relayout 统一处理。
    Relayout();
}

void SettingsDialog::RefreshHotwordCandidates() {
    if (!candidates_list_) return;
    const auto path = HotwordCandidatesPath(AppConfig::ConfigPath());
    const auto store = LoadHotwordCandidates(path);
    candidate_words_ = PendingHotwordSuggestions(store);
    SendMessageW(candidates_list_, LB_RESETCONTENT, 0, 0);
    for (const auto& word : candidate_words_) {
        const auto wide = Utf16(word);
        SendMessageW(candidates_list_, LB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(wide.c_str()));
    }
    // 重填后无选中，禁用加入/忽略按钮；整块显隐由布局 lambda 按 candidate_words_ 判定。
    EnableWindow(candidate_add_button_, FALSE);
    EnableWindow(candidate_dismiss_button_, FALSE);
    Relayout();
}

void SettingsDialog::OnHotwordCandidateAdd() {
    if (!candidates_list_ || !hotwords_edit_) return;
    const int sel = static_cast<int>(SendMessageW(candidates_list_, LB_GETCURSEL, 0, 0));
    if (sel < 0 || sel >= static_cast<int>(candidate_words_.size())) return;
    const std::string word = candidate_words_[static_cast<std::size_t>(sel)];
    // 追加到热词编辑框：已有内容则 `,词` 接上（ParseHotwordList 按逗号/换行切分），空则直接写入。
    // 热词表本身只在用户点「保存」时经 SaveSettings() 持久化，此处不改 config_。
    const std::wstring current = GetWindowText(hotwords_edit_);
    const std::wstring wide_word = Utf16(word);
    SetWindowTextW(hotwords_edit_,
                   current.empty() ? wide_word.c_str() : (current + L"," + wide_word).c_str());
    // 候选已入表，从存储中移除（notified 一并清掉，避免残留状态）。
    const auto path = HotwordCandidatesPath(AppConfig::ConfigPath());
    ConsumeHotwordCandidateOnDisk(path, word);  // B13：唯一写入口（互斥 + 重读后改写）
    RefreshHotwordCandidates();
}

void SettingsDialog::OnHotwordCandidateDismiss() {
    if (!candidates_list_) return;
    const int sel = static_cast<int>(SendMessageW(candidates_list_, LB_GETCURSEL, 0, 0));
    if (sel < 0 || sel >= static_cast<int>(candidate_words_.size())) return;
    const std::string word = candidate_words_[static_cast<std::size_t>(sel)];
    // 忽略：记入 dismissed（永不建议），并从 counts/notified 移除。
    const auto path = HotwordCandidatesPath(AppConfig::ConfigPath());
    DismissHotwordCandidateOnDisk(path, word);  // B13：唯一写入口（互斥 + 重读后改写）
    RefreshHotwordCandidates();
}

// ===== 热词分区管理 =====

void SettingsDialog::RefreshHotwordCategoryCombo() {
    if (!hotword_category_combo_) return;
    const auto language = EffectiveUiLanguage(config_.ui_language);
    SendMessageW(hotword_category_combo_, CB_RESETCONTENT, 0, 0);
    int select = -1;
    for (std::size_t i = 0; i < config_.hotword_categories.size(); ++i) {
        const auto& category = config_.hotword_categories[i];
        std::string display = category.name.empty()
                                  ? Tr(StringId::kSettingsHotwordCategoryDefault, language)
                                  : category.name;
        display += " (" + std::to_string(category.words.size()) + "/" +
                   std::to_string(HotwordCategory::kMaxWords) + ")";
        SendMessageW(hotword_category_combo_, CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(Utf16(display).c_str()));
        if (category.name == loaded_hotword_category_) select = static_cast<int>(i);
    }
    if (select >= 0) SendMessageW(hotword_category_combo_, CB_SETCURSEL, select, 0);
}

void SettingsDialog::RefreshHotwordTray() {
    if (!tray_edit_) return;
    const auto language = EffectiveUiLanguage(config_.ui_language);
    const auto entries =
        on_get_hotword_tray ? on_get_hotword_tray() : std::vector<HotwordTrayEntry>{};
    if (entries.empty()) {
        SetWindowTextW(tray_edit_,
                       Utf16(Tr(StringId::kSettingsHotwordTrayEmpty, language)).c_str());
    } else {
        // chips 文本：[词 ★档位·来源分类]，活跃度三档（≥3 高活跃 / ≥1 活跃 / 其余观察）。
        std::string text;
        for (const auto& entry : entries) {
            if (!text.empty()) text += "  ";
            text += "[";
            text += entry.word;
            text += " ";
            text += entry.score >= 3.0 ? "★★★" : (entry.score >= 1.0 ? "★★☆" : "★☆☆");
            text += "·";
            if (entry.category == kHotwordTrayEvictedSource) {
                text += Tr(StringId::kHotwordTraySourceEvicted, language);
            } else if (entry.category.empty()) {
                text += Tr(StringId::kSettingsHotwordCategoryDefault, language);
            } else {
                text += entry.category;
            }
            text += "]";
        }
        SetWindowTextW(tray_edit_, Utf16(text).c_str());
    }
    // 说明文案改由热词碟标题旁 ⓘ 悬停提示展示（含已入碟数 / 碟容量）。
    std::string hint = Tr(StringId::kSettingsHotwordTrayHintPrefix, language);
    hint += std::to_string(entries.size());
    hint += Tr(StringId::kSettingsHotwordTrayHintInfix, language);
    hint += std::to_string(HotwordTraySizeClamp(config_.hotword_tray_size));
    hint += Tr(StringId::kSettingsHotwordTrayHintSuffix, language);
    tray_info_text_ = Utf16(hint);
    UpdateInfoTipText(tray_info_, tray_info_text_);
}

void SettingsDialog::UpdateInfoTipText(HWND icon, const std::wstring& text) {
    if (!tooltip_hwnd_ || !hwnd_ || !icon) return;
    TOOLINFOW ti{};
    ti.cbSize = tooltip_toolinfo_size_ != 0 ? tooltip_toolinfo_size_ : sizeof(ti);
    ti.hwnd = hwnd_;
    ti.uId = reinterpret_cast<UINT_PTR>(icon);
    ti.lpszText = const_cast<wchar_t*>(text.c_str());
    SendMessageW(tooltip_hwnd_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
}

void SettingsDialog::DrawInfoIcon(const DRAWITEMSTRUCT& draw) const {
    HDC dc = draw.hDC;
    if (!dc) return;
    RECT rc = draw.rcItem;
    FillRect(dc, &rc, GetSysColorBrush(COLOR_BTNFACE));
    const COLORREF color = GetSysColor(COLOR_HOTLIGHT);
    const int stroke = std::max(1, Dp(1));
    const int inset = stroke / 2;
    HPEN pen = CreatePen(PS_SOLID, stroke, color);
    HGDIOBJ old_pen = SelectObject(dc, pen);
    HGDIOBJ old_brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, rc.left + inset, rc.top + inset, rc.right - inset, rc.bottom - inset);
    SelectObject(dc, old_pen);
    SelectObject(dc, old_brush);
    DeleteObject(pen);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    HFONT glyph_font = title_font_ ? title_font_ : ui_font_;
    HGDIOBJ old_font = glyph_font ? SelectObject(dc, glyph_font) : nullptr;
    const wchar_t glyph[] = L"i";
    DrawTextW(dc, glyph, 1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    if (old_font) SelectObject(dc, old_font);
}

void SettingsDialog::SyncExternalHotwordConfig(const AppConfig& cfg) {
    if (!hwnd_ || !IsWindow(hwnd_) || !hotword_category_combo_) return;
    // 用户可能有未保存的热词编辑：先暂存（截断不弹窗，与 StoreCurrentCategoryWords
    // 的截断语义一致，但同步路径不打扰用户），覆盖分类结构后回写同名分类。
    const std::string editing_category = loaded_hotword_category_;
    std::vector<std::string> editing_words;
    bool has_editing = false;
    if (hotwords_edit_) {
        editing_words = ParseHotwordList(Utf8(GetWindowText(hotwords_edit_)));
        if (editing_words.size() > HotwordCategory::kMaxWords) {
            editing_words.resize(HotwordCategory::kMaxWords);
        }
        if (const auto* category = FindHotwordCategory(config_, editing_category)) {
            has_editing = editing_words != category->words;
        }
    }
    // 以协调器落盘为权威更新热词相关字段（自动切换/逐出/回收/碟配置的结果）。
    config_.hotword_categories = cfg.hotword_categories;
    config_.active_hotword_category = cfg.active_hotword_category;
    config_.asr_hotwords = cfg.asr_hotwords;
    config_.hotword_tray_enabled = cfg.hotword_tray_enabled;
    config_.hotword_tray_size = cfg.hotword_tray_size;
    config_.hotword_tray_min_score = cfg.hotword_tray_min_score;
    config_.hotword_domain_map = cfg.hotword_domain_map;
    // 回写用户未保存的编辑到新结构同名分类（编辑不属于外部变更目标时保留）。
    if (has_editing) {
        if (auto* category = FindHotwordCategory(config_, editing_category)) {
            category->words = editing_words;
        }
    }
    // 切到新活跃分类：刷新下拉选中项并重载编辑框词表；碟随统计变化一并刷新。
    loaded_hotword_category_ = config_.active_hotword_category;
    RefreshHotwordCategoryCombo();
    if (hotwords_edit_) {
        const auto* category = FindHotwordCategory(config_, loaded_hotword_category_);
        SetWindowTextW(hotwords_edit_,
                       Utf16(JoinHotwords(category ? category->words
                                                   : std::vector<std::string>{}))
                           .c_str());
    }
    RefreshHotwordTray();
}

void SettingsDialog::StoreCurrentCategoryWords() {
    if (!hotwords_edit_) return;
    auto* category = FindHotwordCategory(config_, loaded_hotword_category_);
    if (!category) return;
    auto words = ParseHotwordList(Utf8(GetWindowText(hotwords_edit_)));
    if (words.size() > HotwordCategory::kMaxWords) {
        words.resize(HotwordCategory::kMaxWords);
        const auto language = EffectiveUiLanguage(config_.ui_language);
        std::string display = category->name.empty()
                                  ? Tr(StringId::kSettingsHotwordCategoryDefault, language)
                                  : category->name;
        const std::wstring message = FormatText(
            TrW(StringId::kSettingsHotwordCategoryTrimmed, language),
            {Utf16(std::to_string(HotwordCategory::kMaxWords)), Utf16(display)});
        MessageBoxW(hwnd_, message.c_str(),
                    TrW(StringId::kSettingsTitle, language).c_str(), MB_OK | MB_ICONWARNING);
    }
    category->words = std::move(words);
}

void SettingsDialog::OnHotwordCategoryChanged() {
    if (!hotword_category_combo_ || !hotwords_edit_) return;
    const int sel = static_cast<int>(SendMessageW(hotword_category_combo_, CB_GETCURSEL, 0, 0));
    if (sel < 0 || sel >= static_cast<int>(config_.hotword_categories.size())) return;
    const std::string new_category = config_.hotword_categories[static_cast<std::size_t>(sel)].name;
    if (new_category == loaded_hotword_category_) return;
    // 旧分类内容存回（含 25 上限截断提示），再加载新分类。
    StoreCurrentCategoryWords();
    loaded_hotword_category_ = new_category;
    const auto* category = FindHotwordCategory(config_, loaded_hotword_category_);
    SetWindowTextW(hotwords_edit_,
                   Utf16(JoinHotwords(category ? category->words
                                               : std::vector<std::string>{})).c_str());
    RefreshHotwordCategoryCombo();
}

void SettingsDialog::OnHotwordCategoryAdd() {
    if (!hotword_category_combo_ || !hotwords_edit_) return;
    const auto language = EffectiveUiLanguage(config_.ui_language);
    const std::wstring input = PromptForText(
        hwnd_, TrW(StringId::kSettingsHotwordCategoryAddTitle, language),
        TrW(StringId::kSettingsHotwordCategoryNamePrompt, language),
        TrW(StringId::kOk, language), TrW(StringId::kCancel, language));
    if (input.empty()) return;
    // 宽字符空白 Trim（分类名两端去空格）。
    std::size_t begin = 0;
    std::size_t end = input.size();
    while (begin < end && iswspace(input[begin])) ++begin;
    while (end > begin && iswspace(input[end - 1])) --end;
    const std::string name = Utf8(input.substr(begin, end - begin));
    if (name.empty()) {
        MessageBoxW(hwnd_, TrW(StringId::kSettingsHotwordCategoryEmptyName, language).c_str(),
                    TrW(StringId::kSettingsHotwordCategoryAddTitle, language).c_str(),
                    MB_OK | MB_ICONWARNING);
        return;
    }
    if (name.size() > 30) {
        MessageBoxW(hwnd_, TrW(StringId::kSettingsHotwordCategoryNameTooLong, language).c_str(),
                    TrW(StringId::kSettingsHotwordCategoryAddTitle, language).c_str(),
                    MB_OK | MB_ICONWARNING);
        return;
    }
    if (FindHotwordCategory(config_, name)) {
        MessageBoxW(hwnd_, TrW(StringId::kSettingsHotwordCategoryDuplicate, language).c_str(),
                    TrW(StringId::kSettingsHotwordCategoryAddTitle, language).c_str(),
                    MB_OK | MB_ICONWARNING);
        return;
    }
    // 存回旧分类内容，切换到新分类（空词表）。
    StoreCurrentCategoryWords();
    HotwordCategory category;
    category.name = name;
    config_.hotword_categories.push_back(std::move(category));
    loaded_hotword_category_ = name;
    SetWindowTextW(hotwords_edit_, L"");
    RefreshHotwordCategoryCombo();
}

void SettingsDialog::OnHotwordCategoryDelete() {
    if (!hotword_category_combo_ || !hotwords_edit_) return;
    const auto language = EffectiveUiLanguage(config_.ui_language);
    if (config_.hotword_categories.size() <= 1) {
        MessageBoxW(hwnd_, TrW(StringId::kSettingsHotwordCategoryLastOne, language).c_str(),
                    TrW(StringId::kSettingsHotwordCategoryAddTitle, language).c_str(),
                    MB_OK | MB_ICONWARNING);
        return;
    }
    const auto* category = FindHotwordCategory(config_, loaded_hotword_category_);
    if (!category) return;
    std::string display = category->name.empty()
                              ? Tr(StringId::kSettingsHotwordCategoryDefault, language)
                              : category->name;
    const std::wstring message = FormatText(
        TrW(StringId::kSettingsHotwordCategoryDeleteConfirm, language), {Utf16(display)});
    if (MessageBoxW(hwnd_, message.c_str(),
                    TrW(StringId::kSettingsHotwordCategoryAddTitle, language).c_str(),
                    MB_OKCANCEL | MB_ICONWARNING) != IDOK) {
        return;
    }
    std::erase_if(config_.hotword_categories, [&](const HotwordCategory& item) {
        return item.name == loaded_hotword_category_;
    });
    loaded_hotword_category_ = config_.hotword_categories.front().name;
    SetWindowTextW(hotwords_edit_,
                   Utf16(JoinHotwords(config_.hotword_categories.front().words)).c_str());
    RefreshHotwordCategoryCombo();
}

int SettingsDialog::Dp(int px) const {
    return voicestick::ScalePx(px, dpi_);
}

} // namespace voicestick
