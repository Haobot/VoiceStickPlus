#include "wifi_provision_dialog.h"

#include "dpi_util.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace voicestick {

namespace {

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
                                        static_cast<int>(text.size()), nullptr, 0,
                                        nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), len, nullptr, nullptr);
    return out;
}

std::wstring GetEditText(HWND hwnd) {
    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring text(static_cast<std::size_t>(len) + 1, L'\0');
    GetWindowTextW(hwnd, text.data(), len + 1);
    text.resize(static_cast<std::size_t>(len));
    return text;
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

HWND CreateLabel(HWND parent, HINSTANCE instance, const wchar_t* text,
                 int x, int y, int w, int h) {
    return CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                           x, y, w, h, parent, nullptr, instance, nullptr);
}

HWND CreateButton(HWND parent, HINSTANCE instance, const wchar_t* text,
                  int x, int y, int w, int h, UINT id, bool default_button) {
    return CreateWindowExW(0, L"BUTTON", text,
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                               (default_button ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
                           x, y, w, h, parent,
                           reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
                           instance, nullptr);
}

}  // namespace

WifiProvisionDialog::WifiProvisionDialog(HINSTANCE instance, HWND parent, UiLanguage language)
    : instance_(instance), parent_(parent), language_(language) {}

WifiProvisionDialog::~WifiProvisionDialog() {
    if (ui_font_) {
        DeleteObject(ui_font_);
        ui_font_ = nullptr;
    }
}

bool WifiProvisionDialog::Show() {
    ssid_.clear();
    password_.clear();
    const INT_PTR result = DialogBoxIndirectParamW(
        instance_, BuildDialogTemplate(), parent_, WifiProvisionDialog::DialogProc,
        reinterpret_cast<LPARAM>(this));
    return result == IDOK;
}

INT_PTR CALLBACK WifiProvisionDialog::DialogProc(HWND hwnd, UINT message,
                                                 WPARAM w_param, LPARAM l_param) {
    auto* dialog = reinterpret_cast<WifiProvisionDialog*>(
        GetWindowLongPtrW(hwnd, DWLP_USER));
    if (message == WM_INITDIALOG) {
        dialog = reinterpret_cast<WifiProvisionDialog*>(l_param);
        SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(dialog));
        dialog->hwnd_ = hwnd;
        dialog->dpi_ = GetDpiForHwnd(hwnd);
        const UiLanguage language = EffectiveUiLanguage(dialog->language_);
        SetWindowTextW(hwnd, TrW(StringId::kWifiProvisionTitle, language).c_str());
        const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
        const DWORD ex_style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
        RECT desired{0, 0, dialog->Dp(kClientWidth), dialog->Dp(kClientHeight)};
        AdjustWindowRectExForDpi(&desired, style, FALSE, ex_style, dialog->dpi_);
        SetWindowPos(hwnd, nullptr, 0, 0, desired.right - desired.left,
                     desired.bottom - desired.top, SWP_NOMOVE | SWP_NOZORDER);
        dialog->BuildControls();
        RECT window_rect{};
        GetWindowRect(hwnd, &window_rect);
        const RECT work_area = GetWorkAreaForWindow(hwnd);
        const int x = work_area.left +
                      ((work_area.right - work_area.left) -
                       (window_rect.right - window_rect.left)) / 2;
        const int y = work_area.top +
                      ((work_area.bottom - work_area.top) -
                       (window_rect.bottom - window_rect.top)) / 2;
        SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        return TRUE;
    }
    return dialog ? dialog->HandleMessage(message, w_param, l_param) : FALSE;
}

INT_PTR WifiProvisionDialog::HandleMessage(UINT message, WPARAM w_param, LPARAM l_param) {
    (void)l_param;
    switch (message) {
    case WM_COMMAND:
        switch (LOWORD(w_param)) {
        case kIdOk:
            OnOk();
            return TRUE;
        case kIdCancel:
            EndDialog(hwnd_, IDCANCEL);
            return TRUE;
        }
        break;
    case WM_CLOSE:
        EndDialog(hwnd_, IDCANCEL);
        return TRUE;
    case WM_DESTROY:
        hwnd_ = nullptr;
        return TRUE;
    default:
        break;
    }
    return FALSE;
}

LPCDLGTEMPLATE WifiProvisionDialog::BuildDialogTemplate() {
    dialog_template_.clear();
    AlignDialogData(&dialog_template_, 4);
    DLGTEMPLATE dialog_template{};
    dialog_template.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT;
    dialog_template.dwExtendedStyle = WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE;
    dialog_template.cdit = 0;
    dialog_template.x = 0;
    dialog_template.y = 0;
    dialog_template.cx = 300;
    dialog_template.cy = 210;
    AppendDialogData(&dialog_template_, &dialog_template, sizeof(dialog_template));
    AppendDialogWord(&dialog_template_, 0);
    AppendDialogWord(&dialog_template_, 0);
    AppendDialogWideString(&dialog_template_, L"VoiceStick");
    AppendDialogWord(&dialog_template_, 9);
    AppendDialogWideString(&dialog_template_, L"Segoe UI");
    return reinterpret_cast<LPCDLGTEMPLATE>(dialog_template_.data());
}

void WifiProvisionDialog::BuildControls() {
    const UiLanguage language = EffectiveUiLanguage(language_);
    ui_font_ = CreateUiFont(dpi_);
    const int margin = Dp(16);
    const int content_w = Dp(kClientWidth) - margin * 2;
    const int label_w = Dp(100);
    const int edit_x = margin + Dp(110);
    const int edit_w = content_w - Dp(110);

    HWND message_label = CreateLabel(hwnd_, instance_,
                                     TrW(StringId::kWifiProvisionMessage, language).c_str(),
                                     margin, Dp(14), content_w, Dp(52));
    HWND ssid_label = CreateLabel(hwnd_, instance_,
                                  TrW(StringId::kWifiSsidLabel, language).c_str(),
                                  margin, Dp(77), label_w, Dp(22));
    ssid_edit_ = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
        edit_x, Dp(74), edit_w, Dp(26), hwnd_, nullptr, instance_, nullptr);
    HWND password_label = CreateLabel(hwnd_, instance_,
                                      TrW(StringId::kWifiPasswordLabel, language).c_str(),
                                      margin, Dp(111), label_w, Dp(22));
    password_edit_ = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD,
        edit_x, Dp(108), edit_w, Dp(26), hwnd_, nullptr, instance_, nullptr);
    const int button_y = Dp(kClientHeight) - Dp(40);
    HWND cancel_button = CreateButton(hwnd_, instance_,
                                      TrW(StringId::kCancel, language).c_str(),
                                      Dp(kClientWidth) - Dp(16) - Dp(88), button_y,
                                      Dp(88), Dp(30), kIdCancel, false);
    HWND ok_button = CreateButton(hwnd_, instance_,
                                  TrW(StringId::kOk, language).c_str(),
                                  Dp(kClientWidth) - Dp(16) - Dp(88) * 2 - Dp(8),
                                  button_y, Dp(88), Dp(30), kIdOk, true);
    const HWND controls[] = {message_label, ssid_label, ssid_edit_, password_label,
                             password_edit_, cancel_button, ok_button};
    for (HWND control : controls) {
        if (control) SendMessageW(control, WM_SETFONT,
                                  reinterpret_cast<WPARAM>(ui_font_), TRUE);
    }
    SetFocus(ssid_edit_);
}

void WifiProvisionDialog::OnOk() {
    const auto language = EffectiveUiLanguage(language_);
    std::string ssid = Utf8(GetEditText(ssid_edit_));
    std::string password = Utf8(GetEditText(password_edit_));
    if (ssid.empty()) {
        MessageBoxW(hwnd_, TrW(StringId::kWifiProvisionEmptySsid, language).c_str(),
                    TrW(StringId::kWifiProvisionTitle, language).c_str(),
                    MB_OK | MB_ICONWARNING);
        SetFocus(ssid_edit_);
        return;
    }
    if (ssid.size() > 32 || password.size() > 63) {
        MessageBoxW(hwnd_, TrW(StringId::kWifiProvisionInvalid, language).c_str(),
                    TrW(StringId::kWifiProvisionTitle, language).c_str(),
                    MB_OK | MB_ICONWARNING);
        return;
    }
    ssid_ = std::move(ssid);
    password_ = std::move(password);
    EndDialog(hwnd_, IDOK);
}

int WifiProvisionDialog::Dp(int px) const {
    return ScalePx(px, dpi_);
}

}  // namespace voicestick
