#include "app_config.h"

#include <Windows.h>

#include <cstdint>
#include <string>

namespace voicestick {

// 托盘一级菜单「我要反馈」的非模态窗口。提交在后台线程执行，结果经 PostMessage
// 回 UI 线程；失败保留原文，关闭后迟到的响应由请求序号丢弃。
class FeedbackDialog {
public:
    FeedbackDialog(HINSTANCE instance, HWND parent);
    ~FeedbackDialog();

    FeedbackDialog(const FeedbackDialog&) = delete;
    FeedbackDialog& operator=(const FeedbackDialog&) = delete;

    // initial_content 用于语音唤醒后的反馈草稿预填；已有窗口可见时仅在新草稿非空时替换内容。
    void Show(const AppConfig& config, std::string device_id,
              std::string firmware_version, UiLanguage language,
              std::string initial_content = {});

private:
    static LRESULT CALLBACK DialogWndProc(HWND hwnd, UINT message, WPARAM w_param,
                                          LPARAM l_param);
    static void RegisterWindowClass(HINSTANCE instance);
    LRESULT HandleMessage(UINT message, WPARAM w_param, LPARAM l_param);
    void BuildControls();
    void OnSubmit();
    void Hide();
    int Dp(int px) const;

    HINSTANCE instance_;
    HWND parent_;
    HWND hwnd_ = nullptr;
    HWND prompt_label_ = nullptr;
    HWND content_edit_ = nullptr;
    HWND privacy_label_ = nullptr;
    HWND status_label_ = nullptr;
    HWND submit_button_ = nullptr;
    HWND cancel_button_ = nullptr;
    HFONT ui_font_ = nullptr;
    UINT dpi_ = 96;
    UiLanguage language_ = UiLanguage::kEnglish;
    std::string cloud_url_;
    std::string api_key_;
    std::string device_id_;
    std::string firmware_version_;
    std::uint32_t request_generation_ = 0;
    bool submitting_ = false;

    static constexpr UINT kWmSubmitResult = WM_APP + 320;
    static constexpr int kIdContent = 7301;
    static constexpr int kIdSubmit = 7302;
    static constexpr int kIdCancel = 7303;
    static constexpr int kClientWidth = 500;
    static constexpr int kClientHeight = 370;
    static constexpr int kMaxContentChars = 4000;
    static constexpr wchar_t kWindowClass[] = L"VoiceStickFeedbackDialog";
};

} // namespace voicestick
