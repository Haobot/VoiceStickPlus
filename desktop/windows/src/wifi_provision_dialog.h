#pragma once

#include "localization.h"

#include <Windows.h>

#include <string>
#include <vector>

namespace voicestick {

// Wi-Fi 配网凭据输入对话框（托盘设备子菜单「Wi-Fi 配网...」，仅 StickS3 已连接时显示）。
// 只做本地输入与长度校验；凭据交给协调器经 control_rx 的 wifi_provision 下发。
class WifiProvisionDialog {
public:
    WifiProvisionDialog(HINSTANCE instance, HWND parent, UiLanguage language);
    ~WifiProvisionDialog();

    WifiProvisionDialog(const WifiProvisionDialog&) = delete;
    WifiProvisionDialog& operator=(const WifiProvisionDialog&) = delete;

    // 显示模态对话框。返回 true 表示用户确认且输入已通过长度校验；
    // ssid()/password() 为 UTF-8，可直接拼入 wifi_provision 控制帧。
    bool Show();

    const std::string& ssid() const { return ssid_; }
    const std::string& password() const { return password_; }

private:
    static INT_PTR CALLBACK DialogProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param);
    INT_PTR HandleMessage(UINT message, WPARAM w_param, LPARAM l_param);
    LPCDLGTEMPLATE BuildDialogTemplate();
    void BuildControls();
    void OnOk();
    int Dp(int px) const;

    HINSTANCE instance_;
    HWND parent_;
    HWND hwnd_ = nullptr;
    HWND ssid_edit_ = nullptr;
    HWND password_edit_ = nullptr;
    HFONT ui_font_ = nullptr;
    UINT dpi_ = 96;
    UiLanguage language_;
    std::string ssid_;
    std::string password_;
    std::vector<BYTE> dialog_template_;

    static constexpr int kClientWidth = 420;
    static constexpr int kClientHeight = 210;
    static constexpr int kIdOk = 7410;
    static constexpr int kIdCancel = 7411;
};

}  // namespace voicestick
