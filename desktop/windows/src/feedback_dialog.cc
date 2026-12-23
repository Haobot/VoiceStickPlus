#include "feedback_dialog.h"

#include "dpi_util.h"
#include "localization.h"
#include "llm_chat_client.h"
#include "version.h"
#include "voice_stick_cloud_api_win.h"

#include <memory>
#include <thread>
#include <utility>

namespace voicestick {

namespace {

std::wstring WindowText(HWND hwnd) {
    const int length = GetWindowTextLengthW(hwnd);
    if (length <= 0) return {};
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    GetWindowTextW(hwnd, text.data(), length + 1);
    text.resize(static_cast<std::size_t>(length));
    return text;
}

std::string Trim(std::string text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

HWND CreateLabel(HWND parent, HINSTANCE instance, const wchar_t* text,
                 int x, int y, int width, int height) {
    return CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                           x, y, width, height, parent, nullptr, instance, nullptr);
}

} // namespace

void FeedbackDialog::RegisterWindowClass(HINSTANCE instance) {
    static bool registered = false;
    if (registered) return;
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = &FeedbackDialog::DialogWndProc;
    window_class.hInstance = instance;
    window_class.lpszClassName = kWindowClass;
    window_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
    window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    RegisterClassW(&window_class);
    registered = true;
}

FeedbackDialog::FeedbackDialog(HINSTANCE instance, HWND parent)
    : instance_(instance), parent_(parent) {
    RegisterWindowClass(instance_);
    hwnd_ = CreateWindowExW(WS_EX_DLGMODALFRAME, kWindowClass, L"",
                            WS_POPUP | WS_CAPTION | WS_SYSMENU,
                            0, 0, 0, 0, parent_, nullptr, instance_, this);
    if (!hwnd_) return;
    SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    dpi_ = GetDpiForWindow(hwnd_);
    ui_font_ = CreateUiFont(dpi_);
    BuildControls();
}

FeedbackDialog::~FeedbackDialog() {
    if (hwnd_) DestroyWindow(hwnd_);
    if (ui_font_) DeleteObject(ui_font_);
}

int FeedbackDialog::Dp(int px) const {
    return ScalePx(px, dpi_);
}

void FeedbackDialog::BuildControls() {
    const int margin = Dp(16);
    const int width = Dp(kClientWidth - 32);
    prompt_label_ = CreateLabel(hwnd_, instance_, L"", margin, Dp(16), width, Dp(22));
    content_edit_ = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE |
            ES_AUTOVSCROLL | ES_WANTRETURN,
        margin, Dp(46), width, Dp(190), hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdContent)), instance_, nullptr);
    SendMessageW(content_edit_, EM_SETLIMITTEXT, kMaxContentChars, 0);
    privacy_label_ = CreateLabel(hwnd_, instance_, L"", margin, Dp(246), width, Dp(36));
    status_label_ = CreateLabel(hwnd_, instance_, L"", margin, Dp(288), width, Dp(22));

    const int button_width = Dp(96);
    const int button_height = Dp(32);
    submit_button_ = CreateWindowExW(
        0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        Dp(kClientWidth) - margin * 2 - button_width * 2, Dp(322),
        button_width, button_height, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdSubmit)), instance_, nullptr);
    cancel_button_ = CreateWindowExW(
        0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        Dp(kClientWidth) - margin - button_width, Dp(322),
        button_width, button_height, hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdCancel)), instance_, nullptr);

    for (HWND child = GetWindow(hwnd_, GW_CHILD); child;
         child = GetWindow(child, GW_HWNDNEXT)) {
        SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    }
}

void FeedbackDialog::Show(const AppConfig& config, std::string device_id,
                          std::string firmware_version, UiLanguage language,
                          std::string initial_content) {
    if (!hwnd_) return;
    const bool already_visible = IsWindowVisible(hwnd_) != FALSE;
    if (already_visible && initial_content.empty()) {
        SetForegroundWindow(hwnd_);
        return;
    }

    language_ = language;
    cloud_url_ = config.voicestick_cloud_url;
    api_key_ = config.voicestick_api_key;
    device_id_ = std::move(device_id);
    firmware_version_ = std::move(firmware_version);
    ++request_generation_;
    submitting_ = false;

    SetWindowTextW(hwnd_, TrW(StringId::kFeedbackTitle, language_).c_str());
    SetWindowTextW(prompt_label_, TrW(StringId::kFeedbackPrompt, language_).c_str());
    SetWindowTextW(privacy_label_, TrW(StringId::kFeedbackPrivacy, language_).c_str());
    SetWindowTextW(status_label_, L"");
    const std::wstring initial_wide = LLMChatClient::Utf16FromUtf8(initial_content);
    SetWindowTextW(content_edit_, initial_wide.c_str());
    SetWindowTextW(submit_button_, TrW(StringId::kFeedbackSubmit, language_).c_str());
    SetWindowTextW(cancel_button_, TrW(StringId::kCancel, language_).c_str());
    EnableWindow(content_edit_, TRUE);
    EnableWindow(submit_button_, TRUE);
    if (already_visible) {
        SetForegroundWindow(hwnd_);
        SetFocus(content_edit_);
        return;
    }

    RECT window_rect{0, 0, Dp(kClientWidth), Dp(kClientHeight)};
    AdjustWindowRectExForDpi(&window_rect,
                             static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE)),
                             FALSE,
                             static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE)),
                             dpi_);
    const int width = window_rect.right - window_rect.left;
    const int height = window_rect.bottom - window_rect.top;
    RECT work_area{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (HMONITOR monitor = MonitorFromWindow(parent_, MONITOR_DEFAULTTOPRIMARY)) {
        MONITORINFO monitor_info{};
        monitor_info.cbSize = sizeof(monitor_info);
        if (GetMonitorInfoW(monitor, &monitor_info)) work_area = monitor_info.rcWork;
    }
    const int x = work_area.left + ((work_area.right - work_area.left) - width) / 2;
    const int y = work_area.top + ((work_area.bottom - work_area.top) - height) / 2;
    SetWindowPos(hwnd_, HWND_TOP, x, y, width, height, SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    SetFocus(content_edit_);
}

LRESULT CALLBACK FeedbackDialog::DialogWndProc(HWND hwnd, UINT message, WPARAM w_param,
                                                LPARAM l_param) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(l_param);
        auto* self = static_cast<FeedbackDialog*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    auto* self = reinterpret_cast<FeedbackDialog*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) return self->HandleMessage(message, w_param, l_param);
    return DefWindowProcW(hwnd, message, w_param, l_param);
}

LRESULT FeedbackDialog::HandleMessage(UINT message, WPARAM w_param, LPARAM l_param) {
    switch (message) {
    case WM_COMMAND: {
        const int id = LOWORD(w_param);
        const int code = HIWORD(w_param);
        if (id == kIdSubmit && code == BN_CLICKED) {
            OnSubmit();
            return 0;
        }
        if (id == kIdCancel && code == BN_CLICKED) {
            Hide();
            return 0;
        }
        break;
    }
    case kWmSubmitResult: {
        std::unique_ptr<VoiceStickFeedbackResult> result(
            reinterpret_cast<VoiceStickFeedbackResult*>(l_param));
        if (!result || !submitting_ || w_param != request_generation_) return 0;
        submitting_ = false;
        EnableWindow(content_edit_, TRUE);
        EnableWindow(submit_button_, TRUE);
        if (result->accepted) {
            MessageBoxW(hwnd_, TrW(StringId::kFeedbackSuccess, language_).c_str(),
                        TrW(StringId::kFeedbackTitle, language_).c_str(),
                        MB_OK | MB_ICONINFORMATION);
            Hide();
        } else {
            SetWindowTextW(status_label_, TrW(StringId::kFeedbackFailed, language_).c_str());
            std::wstring detail = TrW(StringId::kFeedbackFailed, language_);
            if (!result->error.empty()) {
                detail += L"\n" + LLMChatClient::Utf16FromUtf8(result->error);
            }
            MessageBoxW(hwnd_, detail.c_str(),
                        TrW(StringId::kFeedbackTitle, language_).c_str(),
                        MB_OK | MB_ICONWARNING);
            SetFocus(content_edit_);
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(w_param);
        SetTextColor(dc, RGB(0, 0, 0));
        SetBkColor(dc, GetSysColor(COLOR_WINDOW));
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }
    case WM_CLOSE:
        Hide();
        return 0;
    case WM_DESTROY:
        SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(hwnd_, message, w_param, l_param);
}

void FeedbackDialog::OnSubmit() {
    if (submitting_) return;
    VoiceStickFeedback feedback;
    feedback.content = Trim(LLMChatClient::Utf8FromUtf16(WindowText(content_edit_)));
    if (feedback.content.empty()) {
        SetWindowTextW(status_label_, TrW(StringId::kFeedbackEmpty, language_).c_str());
        SetFocus(content_edit_);
        return;
    }
    feedback.device_id = device_id_;
    feedback.app_version = VOICESTICK_VERSION_STR;
    feedback.firmware_version = firmware_version_;

    submitting_ = true;
    const std::uint32_t generation = ++request_generation_;
    EnableWindow(content_edit_, FALSE);
    EnableWindow(submit_button_, FALSE);
    SetWindowTextW(status_label_, TrW(StringId::kFeedbackSubmitting, language_).c_str());

    HWND target = hwnd_;
    std::string cloud_url = cloud_url_;
    std::string api_key = api_key_;
    std::thread([target, generation, cloud_url = std::move(cloud_url),
                 api_key = std::move(api_key), feedback = std::move(feedback)]() mutable {
        auto result = SubmitVoiceStickCloudFeedback(cloud_url, api_key, feedback);
        auto* payload = new VoiceStickFeedbackResult(std::move(result));
        if (!PostMessageW(target, kWmSubmitResult, generation,
                          reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void FeedbackDialog::Hide() {
    ++request_generation_;
    submitting_ = false;
    if (content_edit_) EnableWindow(content_edit_, TRUE);
    if (submit_button_) EnableWindow(submit_button_, TRUE);
    ShowWindow(hwnd_, SW_HIDE);
}

} // namespace voicestick
