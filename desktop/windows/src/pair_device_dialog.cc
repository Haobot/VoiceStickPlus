#include "pair_device_dialog.h"

#include "ble_protocol.h"
#include "dpi_util.h"
#include "localization.h"
#include "log.h"

#include <CommCtrl.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/base.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>

namespace voicestick {

namespace {

constexpr UINT kDeviceListChangedMessage = WM_APP + 20;
constexpr UINT kPairingConnectedMessage = WM_APP + 21;
constexpr UINT kPairingSucceededMessage = WM_APP + 22;
constexpr UINT kPairingErrorMessage = WM_APP + 23;
// WinRT 应用内系统配对（Bond）尝试结束：回 UI 线程决定继续还是中止。
// 两类设备都走这条消息；LPARAM 为堆上 BondFinishedPayload，由 handler 接管。
constexpr UINT kBondFinishedMessage = WM_APP + 24;

// kBondFinishedMessage 的载荷：地址用于丢弃陈旧消息（用户中途换了目标设备），
// bonded 表示系统级配对是否已建立。
struct BondFinishedPayload {
    std::uint64_t address = 0;
    bool bonded = false;
};
constexpr UINT_PTR kPairingTimeoutTimerId = 2;
constexpr UINT_PTR kPairingFinalizeTimerId = 3;
constexpr UINT_PTR kScanRestartTimerId = 4;
constexpr UINT kPairingFinalizeDelayMs = 2500;
constexpr UINT kScanRestartDelayMs = 15000;
constexpr std::uint64_t kNamedCandidateRetainWindowMs = 3000;
constexpr int kDeviceListId = 101;
constexpr int kManualIdEditId = 102;

HMENU ControlId(int id) {
    return reinterpret_cast<HMENU>(static_cast<INT_PTR>(id));
}

std::string Utf8FromHstring(const winrt::hstring& value) {
    return winrt::to_string(value);
}

ByteVector BytesFromBuffer(const winrt::Windows::Storage::Streams::IBuffer& buffer) {
    winrt::Windows::Storage::Streams::DataReader reader =
        winrt::Windows::Storage::Streams::DataReader::FromBuffer(buffer);
    ByteVector bytes(reader.UnconsumedBufferLength());
    if (!bytes.empty()) reader.ReadBytes(bytes);
    return bytes;
}

struct AdvertisementIdentity {
    std::string local_name;
    bool has_voice_stick_service = false;
    bool has_xiaomi_atvv_service = false;
};

AdvertisementIdentity AdvertisementIdentityFrom(
    const winrt::Windows::Devices::Bluetooth::Advertisement::BluetoothLEAdvertisement& advertisement) {
    AdvertisementIdentity identity;
    identity.local_name = Utf8FromHstring(advertisement.LocalName());

    ByteVector ad_data;
    for (const auto& section : advertisement.DataSections()) {
        const auto data = BytesFromBuffer(section.Data());
        if (data.size() > 0xff - 1) continue;
        ad_data.push_back(static_cast<std::uint8_t>(data.size() + 1));
        ad_data.push_back(section.DataType());
        ad_data.insert(ad_data.end(), data.begin(), data.end());
    }
    if (identity.local_name.empty()) {
        identity.local_name = BleProtocol::LocalNameFromAdvertisementData(ad_data).value_or(std::string());
    }
    identity.has_voice_stick_service = BleProtocol::HasVoiceStickServiceUuid(ad_data);
    identity.has_xiaomi_atvv_service = BleProtocol::HasXiaomiAtvvServiceUuid(ad_data);
    return identity;
}

std::string FormatBluetoothAddress(std::uint64_t address) {
    char buffer[18]{};
    snprintf(buffer, sizeof(buffer), "%02llX:%02llX:%02llX:%02llX:%02llX:%02llX",
             (address >> 40) & 0xff,
             (address >> 32) & 0xff,
             (address >> 24) & 0xff,
             (address >> 16) & 0xff,
             (address >> 8) & 0xff,
             address & 0xff);
    return buffer;
}

std::string FormatHresult(std::int32_t code) {
    char buffer[16]{};
    snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned int>(code));
    return buffer;
}

// 配对状态文案与日志用的 ID 展示前缀：StickS3 为 VS-，小米遥控器为 RC-。
const char* IdPrefixFor(DeviceClass device_class) {
    return device_class == DeviceClass::kXiaomiRemote2Pro ? "RC-" : "VS-";
}

void LogBleLine(const std::string& message) {
    LogBle(message);
}

std::wstring ScanStartFailureText(const winrt::hresult_error& error) {
    std::string message = "Turn on Bluetooth to scan (" + FormatHresult(error.code()) + ")";
    const auto detail = winrt::to_string(error.message());
    if (!detail.empty()) message += ": " + detail;
    auto text = winrt::to_hstring(message);
    return std::wstring(text.c_str());
}

bool CanReadAdvertisementAddressType() {
    static const bool available =
        winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
            L"Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementReceivedEventArgs",
            L"BluetoothAddressType");
    return available;
}

BluetoothAddressKind AddressKindFromArgs(
    const winrt::Windows::Devices::Bluetooth::Advertisement::BluetoothLEAdvertisementReceivedEventArgs& args) {
    using winrt::Windows::Devices::Bluetooth::BluetoothAddressType;
    // BluetoothAddressType requires Windows 10 v2004 (build 19041). Windows
    // 10 2019 builds can still pair through the address-only BLE path.
    if (CanReadAdvertisementAddressType()) {
        try {
            switch (args.BluetoothAddressType()) {
            case BluetoothAddressType::Public:
                return BluetoothAddressKind::kPublic;
            case BluetoothAddressType::Random:
                return BluetoothAddressKind::kRandom;
            default:
                return BluetoothAddressKind::kUnspecified;
            }
        } catch (...) {
        }
    }
    return BluetoothAddressKind::kUnspecified;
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

void InsertColumn(HWND list_view, int index, const wchar_t* title, int width) {
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    column.pszText = const_cast<wchar_t*>(title);
    column.cx = width;
    column.iSubItem = index;
    SendMessageW(list_view, LVM_INSERTCOLUMNW, static_cast<WPARAM>(index),
                 reinterpret_cast<LPARAM>(&column));
}

void SetListViewText(HWND list_view, int item_index, int subitem_index, std::wstring* text) {
    LVITEMW item{};
    item.iSubItem = subitem_index;
    item.pszText = text->data();
    SendMessageW(list_view, LVM_SETITEMTEXTW, static_cast<WPARAM>(item_index),
                 reinterpret_cast<LPARAM>(&item));
}

std::wstring FormatText(std::wstring text, std::initializer_list<std::wstring> values) {
    for (const auto& value : values) {
        const auto pos = text.find(L"%s");
        if (pos == std::wstring::npos) break;
        text.replace(pos, 2, value);
    }
    return text;
}

} // namespace

PairDeviceDialog::PairDeviceDialog(HINSTANCE instance,
                                   HWND owner,
                                   UiLanguage language,
                                   std::vector<std::string> existing_device_ids,
                                   std::function<void(std::string, std::uint64_t, BluetoothAddressKind, std::string)> on_pair,
                                   std::function<void(std::string, std::optional<DeviceInfo>)> on_pair_completed)
    : instance_(instance),
      owner_(owner),
      language_(language),
      existing_device_ids_(std::move(existing_device_ids)),
      on_pair_(std::move(on_pair)),
      on_pair_completed_(std::move(on_pair_completed)) {}

PairDeviceDialog::~PairDeviceDialog() {
    StopScan();
    if (hwnd_) {
        EndDialog(hwnd_, IDCANCEL);
        hwnd_ = nullptr;
    }
    if (ui_font_) {
        DeleteObject(ui_font_);
        ui_font_ = nullptr;
    }
}

void PairDeviceDialog::Show() {
    DialogBoxIndirectParamW(instance_, BuildDialogTemplate(), owner_,
                            PairDeviceDialog::DialogProc, reinterpret_cast<LPARAM>(this));
}

void PairDeviceDialog::SetConnectedDevices(const std::vector<ConnectedDevice>& devices) {
    if (!hwnd_ || !pairing_device_id_.has_value()) return;
    const auto pending_device_id = *pairing_device_id_;
    const auto it = std::find_if(devices.begin(), devices.end(), [&](const ConnectedDevice& device) {
        return device.id == pending_device_id;
    });
    if (it != devices.end()) {
        PostMessageW(hwnd_, kPairingConnectedMessage, 0, 0);
    }
}

void PairDeviceDialog::SetDeviceInfo(const DeviceInfo& info) {
    if (!hwnd_ || !pairing_device_id_.has_value() || *pairing_device_id_ != info.device_id ||
        info.firmware_version.empty()) {
        return;
    }
    PostMessageW(hwnd_, kPairingSucceededMessage, 0,
                 reinterpret_cast<LPARAM>(new DeviceInfo(info)));
}

void PairDeviceDialog::SetPairingError(const std::string& device_id, const std::string& message) {
    if (!hwnd_ || !pairing_device_id_.has_value() || *pairing_device_id_ != device_id) return;
    PostMessageW(hwnd_, kPairingErrorMessage, 0, reinterpret_cast<LPARAM>(new std::string(message)));
}

INT_PTR CALLBACK PairDeviceDialog::DialogProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param) {
    auto* dialog = reinterpret_cast<PairDeviceDialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (message == WM_INITDIALOG) {
        dialog = reinterpret_cast<PairDeviceDialog*>(l_param);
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

        dialog->StartScan();
        return TRUE;
    }
    return dialog ? dialog->HandleMessage(message, w_param, l_param) : FALSE;
}

INT_PTR PairDeviceDialog::HandleMessage(UINT message, WPARAM w_param, LPARAM l_param) {
    switch (message) {
    case kDeviceListChangedMessage:
        RebuildList();
        return TRUE;
    case kPairingConnectedMessage:
        HandlePairingConnected();
        return TRUE;
    case kPairingSucceededMessage: {
        std::unique_ptr<DeviceInfo> info(reinterpret_cast<DeviceInfo*>(l_param));
        if (info) HandlePairingSucceeded(*info);
        return TRUE;
    }
    case kPairingErrorMessage: {
        std::unique_ptr<std::string> message(reinterpret_cast<std::string*>(l_param));
        if (message) HandlePairingError(*message);
        return TRUE;
    }
    case kBondFinishedMessage: {
        // 系统配对（Bond）尝试结束：按设备类别决定继续/中止。LPARAM 堆对象由本
        // handler 接管；地址与 pending 候选不符视为陈旧消息丢弃。
        std::unique_ptr<BondFinishedPayload> payload(reinterpret_cast<BondFinishedPayload*>(l_param));
        if (!pairing_device_id_.has_value() || !pending_pair_device_.has_value()) return TRUE;
        if (!payload ||
            !MatchesPendingPairAddress(payload->address,
                                       pending_pair_device_->candidate.bluetooth_address)) {
            LogBleLine("bond finished message dropped: stale address " +
                       std::string(payload ? FormatBluetoothAddress(payload->address) : "<null>") +
                       " pending=" + FormatBluetoothAddress(pending_pair_device_->candidate.bluetooth_address));
            return TRUE;
        }
        HandleBondFinished(payload->address, payload->bonded);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w_param) == IDOK) {
            PairSelectedDevice();
            return TRUE;
        }
        if (LOWORD(w_param) == IDCANCEL) {
            Close();
            return TRUE;
        }
        return FALSE;
    case WM_TIMER:
        if (w_param == kPairingTimeoutTimerId) {
            HandlePairingTimeout();
            return TRUE;
        }
        if (w_param == kPairingFinalizeTimerId) {
            HandlePairingFinalize();
            return TRUE;
        }
        if (w_param == kScanRestartTimerId) {
            RestartScanIfNeeded();
            return TRUE;
        }
        return FALSE;
    case WM_NOTIFY: {
        auto* notify = reinterpret_cast<NMHDR*>(l_param);
        if (notify && notify->idFrom == kDeviceListId && notify->code == NM_DBLCLK) {
            PairSelectedDevice();
            return TRUE;
        }
        return FALSE;
    }
    case WM_CLOSE:
        Close();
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
            RebuildList();
        }
        return TRUE;
    }
    case WM_DESTROY:
        KillTimer(hwnd_, kPairingTimeoutTimerId);
        KillTimer(hwnd_, kPairingFinalizeTimerId);
        KillTimer(hwnd_, kScanRestartTimerId);
        StopScan();
        hwnd_ = nullptr;
        status_label_ = nullptr;
        device_list_ = nullptr;
        pair_button_ = nullptr;
        cancel_button_ = nullptr;
        manual_id_label_ = nullptr;
        manual_id_edit_ = nullptr;
        return TRUE;
    default:
        return FALSE;
    }
}

LPCDLGTEMPLATE PairDeviceDialog::BuildDialogTemplate() {
    dialog_template_.clear();
    AlignDialogData(&dialog_template_, 4);

    DLGTEMPLATE dialog_template{};
    dialog_template.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_SETFONT;
    dialog_template.dwExtendedStyle = WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE;
    dialog_template.cdit = 0;
    dialog_template.x = 0;
    dialog_template.y = 0;
    dialog_template.cx = 260;
    dialog_template.cy = 190;

    AppendDialogData(&dialog_template_, &dialog_template, sizeof(dialog_template));
    AppendDialogWord(&dialog_template_, 0);
    AppendDialogWord(&dialog_template_, 0);
    AppendDialogWideString(&dialog_template_, TrW(StringId::kPairTitle, language_).c_str());
    AppendDialogWord(&dialog_template_, 9);
    AppendDialogWideString(&dialog_template_, L"Segoe UI");
    return reinterpret_cast<LPCDLGTEMPLATE>(dialog_template_.data());
}

void PairDeviceDialog::RebuildUi() {
    DestroyControls();

    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    const DWORD ex_style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    RECT desired{0, 0, Dp(440), Dp(370)};
    AdjustWindowRectExForDpi(&desired, style, FALSE, ex_style, dpi_);
    SetWindowPos(hwnd_, nullptr, 0, 0, desired.right - desired.left,
                 desired.bottom - desired.top, SWP_NOMOVE | SWP_NOZORDER);

    BuildContent();
}

void PairDeviceDialog::DestroyControls() {
    if (device_list_ && IsWindow(device_list_)) DestroyWindow(device_list_);
    if (status_label_ && IsWindow(status_label_)) DestroyWindow(status_label_);
    if (pair_button_ && IsWindow(pair_button_)) DestroyWindow(pair_button_);
    if (cancel_button_ && IsWindow(cancel_button_)) DestroyWindow(cancel_button_);
    if (manual_id_label_ && IsWindow(manual_id_label_)) DestroyWindow(manual_id_label_);
    if (manual_id_edit_ && IsWindow(manual_id_edit_)) DestroyWindow(manual_id_edit_);
    device_list_ = nullptr;
    status_label_ = nullptr;
    pair_button_ = nullptr;
    cancel_button_ = nullptr;
    manual_id_label_ = nullptr;
    manual_id_edit_ = nullptr;
    if (ui_font_) {
        DeleteObject(ui_font_);
        ui_font_ = nullptr;
    }
}

void PairDeviceDialog::BuildContent() {
    INITCOMMONCONTROLSEX common_controls{};
    common_controls.dwSize = sizeof(common_controls);
    common_controls.dwICC = ICC_LISTVIEW_CLASSES;
    InitCommonControlsEx(&common_controls);

    ui_font_ = CreateUiFont(dpi_);
    const HFONT font = ui_font_;
    const int margin = Dp(16);
    const int list_height = Dp(190);
    const int manual_label_height = Dp(22);
    const int manual_edit_height = Dp(26);
    const int button_width = Dp(86);
    const int button_height = Dp(30);
    const int button_gap = Dp(10);
    const int client_width = Dp(440);
    const int manual_label_y = margin + list_height + Dp(10);
    const int manual_edit_y = manual_label_y + manual_label_height + Dp(4);
    const int button_y = manual_edit_y + manual_edit_height + Dp(16);
    const int cancel_x = client_width - margin - button_width;
    const int pair_x = cancel_x - button_gap - button_width;

    device_list_ = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                                       LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS |
                                       LVS_NOSORTHEADER,
                                   margin, margin, client_width - 2 * margin, list_height, hwnd_,
                                   ControlId(kDeviceListId), instance_, nullptr);
    SendMessageW(device_list_, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
                 LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_GRIDLINES);
    const int scrollbar_width = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi_);
    const int list_width = client_width - 2 * margin - scrollbar_width - Dp(6);
    InsertColumn(device_list_, 0, L"VoiceStick", Dp(150));
    const auto signal_title = TrW(StringId::kPairSignal, language_);
    InsertColumn(device_list_, 1, signal_title.c_str(), Dp(86));
    const auto address_title = TrW(StringId::kPairBluetoothAddress, language_);
    InsertColumn(device_list_, 2, address_title.c_str(),
                 list_width - Dp(150) - Dp(86));

    const auto manual_id_hint = TrW(StringId::kPairManualIdHint, language_);
    manual_id_label_ = CreateWindowExW(0, L"STATIC", manual_id_hint.c_str(),
                                       WS_CHILD | WS_VISIBLE,
                                       margin, manual_label_y, client_width - 2 * margin,
                                       manual_label_height, hwnd_, nullptr, instance_, nullptr);
    manual_id_edit_ = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                      margin, manual_edit_y, Dp(130), manual_edit_height, hwnd_,
                                      ControlId(kManualIdEditId), instance_, nullptr);
    SendMessageW(manual_id_edit_, EM_SETLIMITTEXT, 7, 0);

    const auto scanning_text = TrW(StringId::kPairScanning, language_);
    status_label_ = CreateWindowExW(0, L"STATIC", scanning_text.c_str(), WS_CHILD | WS_VISIBLE,
                                    margin, button_y + Dp(5), pair_x - margin - button_gap,
                                    Dp(22), hwnd_, nullptr, instance_, nullptr);
    const auto pair_text = TrW(StringId::kPairButton, language_);
    pair_button_ = CreateWindowExW(0, L"BUTTON", pair_text.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                   pair_x, button_y, button_width, button_height, hwnd_,
                                   ControlId(IDOK), instance_, nullptr);
    const auto cancel_text = TrW(StringId::kCancel, language_);
    cancel_button_ = CreateWindowExW(0, L"BUTTON", cancel_text.c_str(), WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                                     cancel_x, button_y, button_width, button_height, hwnd_,
                                     ControlId(IDCANCEL), instance_, nullptr);
    for (HWND control : {device_list_, manual_id_label_, manual_id_edit_, status_label_, pair_button_, cancel_button_}) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
}

void PairDeviceDialog::StartScan() {
    StopScan();
    {
        std::lock_guard lock(mutex_);
        devices_.clear();
    }
    RebuildList();
    SetWindowTextW(status_label_, TrW(StringId::kPairScanning, language_).c_str());
    if (hwnd_) SetTimer(hwnd_, kScanRestartTimerId, kScanRestartDelayMs, nullptr);
    LogBleLine("pair scan started restart_count=" + std::to_string(scan_restart_count_));
    watcher_ = winrt::Windows::Devices::Bluetooth::Advertisement::BluetoothLEAdvertisementWatcher();
    watcher_.ScanningMode(
        winrt::Windows::Devices::Bluetooth::Advertisement::BluetoothLEScanningMode::Active);
    received_token_ = watcher_.Received([this](const auto& watcher, const auto& args) {
        HandleAdvertisement(watcher, args);
    });
    // watcher 被系统停止时不能无声无息：此前 watcher 被停（radio 坏状态
    // error=1/9 等）后对话框只靠 15s 定时器盲重建，用户对着"仍在扫描"
    // 干等。这里至少记录原因并置位，供 RestartScanIfNeeded 换故障指引文案。
    stopped_token_ = watcher_.Stopped(
        [this](const winrt::Windows::Devices::Bluetooth::Advertisement::BluetoothLEAdvertisementWatcher&,
               const winrt::Windows::Devices::Bluetooth::Advertisement::BluetoothLEAdvertisementWatcherStoppedEventArgs& args) {
            const auto error = args.Error();
            LogBleLine("pair watcher stopped error=" + std::to_string(static_cast<int>(error)));
            if (error == winrt::Windows::Devices::Bluetooth::BluetoothError::Success) return;
            watcher_error_.store(true, std::memory_order_relaxed);
        });
    try {
        watcher_.Start();
    } catch (const winrt::hresult_error& error) {
        try {
            watcher_.Received(received_token_);
        } catch (...) {
        }
        watcher_ = nullptr;
        const auto text = ScanStartFailureText(error);
        LogBleLine("pair scan start failed hr=" + FormatHresult(error.code()));
        SetWindowTextW(status_label_, text.c_str());
        EnableWindow(pair_button_, TRUE);
    } catch (...) {
        try {
            watcher_.Received(received_token_);
        } catch (...) {
        }
        watcher_ = nullptr;
        LogBleLine("pair scan start failed unknown");
        SetWindowTextW(status_label_, TrW(StringId::kPairScanFailed, language_).c_str());
        EnableWindow(pair_button_, TRUE);
    }
}

void PairDeviceDialog::StopScan() {
    if (hwnd_) KillTimer(hwnd_, kScanRestartTimerId);
    if (!watcher_) return;
    try {
        watcher_.Received(received_token_);
        watcher_.Stopped(stopped_token_);
        watcher_.Stop();
    } catch (...) {
    }
    stopped_token_ = {};
    watcher_ = nullptr;
    LogBleLine("pair scan stopped received=" + std::to_string(received_advertisement_count_) +
               " candidates=" + std::to_string(candidate_count_));
}

void PairDeviceDialog::RestartScanIfNeeded() {
    if (pairing_device_id_.has_value()) return;
    bool has_candidates = false;
    {
        std::lock_guard lock(mutex_);
        has_candidates = !devices_.empty();
    }
    if (has_candidates) return;

    ++scan_restart_count_;
    LogBleLine("pair scan restarting after empty window restart_count=" +
               std::to_string(scan_restart_count_));
    // 扫描失明暴露：watcher 被系统异常停止，或连续多个窗口期收到的广播总数
    // 为 0（任意设备的广播都算）——这已经不是"设备没开机"，而是本机蓝牙栈
    // 收不到广播。把"仍在扫描"换成可操作的故障指引，避免用户对着设备
    // Pairing 屏和对话框同时干等（2026-09-05：received=0 持续 5 分钟）。
    // 先重启扫描（StartScan 会把状态文案重置为"正在扫描"），再按失明判定
    // 覆盖为故障指引文案，避免文案刚设置就被 StartScan 覆盖。
    StartScan();
    const bool scan_deaf = received_advertisement_count_ == 0 && scan_restart_count_ >= 3;
    if (watcher_error_.exchange(false, std::memory_order_relaxed) || scan_deaf) {
        LogBleLine("pair scan deaf: " +
                   std::string(scan_deaf ? "zero advertisements across " : "watcher stopped with error, zero advertisements across ") +
                   std::to_string(scan_restart_count_) + " restart windows");
        SetWindowTextW(status_label_, TrW(StringId::kPairScanDeaf, language_).c_str());
    } else {
        SetWindowTextW(status_label_, TrW(StringId::kPairStillScanning, language_).c_str());
    }
}

void PairDeviceDialog::HandleAdvertisement(
    const winrt::Windows::Devices::Bluetooth::Advertisement::BluetoothLEAdvertisementWatcher&,
    const winrt::Windows::Devices::Bluetooth::Advertisement::BluetoothLEAdvertisementReceivedEventArgs& args) {
    ++received_advertisement_count_;
    const auto identity = AdvertisementIdentityFrom(args.Advertisement());
    const auto bluetooth_address = args.BluetoothAddress();
    const auto match = ClassifyPairingAdvertisement(identity.local_name,
                                                    identity.has_voice_stick_service,
                                                    identity.has_xiaomi_atvv_service,
                                                    bluetooth_address);
    if (!match.has_value()) {
        LogBleLine("pair scan ignored address=" + FormatBluetoothAddress(bluetooth_address) +
                   " reason=no_name_or_service rssi=" + std::to_string(args.RawSignalStrengthInDBm()));
        return;
    }
    const auto& device_id = match->device_id;
    const auto id_prefix = IdPrefixFor(match->device_class);

    PairingDevice device;
    device.candidate.bluetooth_address = bluetooth_address;
    device.candidate.address_kind = AddressKindFromArgs(args);
    device.candidate.display_name = identity.local_name.empty()
                                        ? std::string(id_prefix) + device_id
                                        : identity.local_name;
    device.candidate.device_id = device_id;
    device.candidate.device_class = match->device_class;
    device.candidate.rssi = args.RawSignalStrengthInDBm();
    device.candidate.id_source = match->id_source;
    device.candidate.is_existing_device = IsExistingDevice(device_id);
    device.candidate.is_temporary_candidate = match->is_temporary;

    ++candidate_count_;
    LogBleLine("pair scan candidate id=" + std::string(id_prefix) + device_id +
               " address=" + FormatBluetoothAddress(bluetooth_address) +
               " source=" + std::string(match->is_temporary ? "service" : "name") +
               " existing=" + std::string(device.candidate.is_existing_device ? "true" : "false") +
               " rssi=" + std::to_string(device.candidate.rssi));

    {
        std::lock_guard lock(mutex_);
        if (!device.candidate.is_temporary_candidate) {
            RetainNamedPairingCandidate(&retained_named_candidates_, device.candidate, NowMs());
        }
        std::vector<PairingCandidate> candidates;
        candidates.reserve(devices_.size() + 1);
        for (const auto& existing : devices_) {
            candidates.push_back(existing.candidate);
        }
        MergePairingCandidate(&candidates, device.candidate);
        devices_.clear();
        devices_.reserve(candidates.size());
        for (const auto& candidate : candidates) {
            devices_.push_back(PairingDevice{candidate});
        }
        std::sort(devices_.begin(), devices_.end(), [](const PairingDevice& lhs, const PairingDevice& rhs) {
            return lhs.candidate.rssi > rhs.candidate.rssi;
        });
    }
    if (hwnd_) PostMessageW(hwnd_, kDeviceListChangedMessage, 0, 0);
}

void PairDeviceDialog::RebuildList() {
    if (!device_list_ || !status_label_) return;
    const int selected = static_cast<int>(SendMessageW(device_list_, LVM_GETNEXTITEM, static_cast<WPARAM>(-1),
                                                       MAKELPARAM(LVNI_SELECTED, 0)));
    SendMessageW(device_list_, LVM_DELETEALLITEMS, 0, 0);

    std::vector<PairingDevice> devices;
    {
        std::lock_guard lock(mutex_);
        std::vector<PairingCandidate> candidates;
        candidates.reserve(devices_.size());
        for (const auto& device : devices_) {
            candidates.push_back(device.candidate);
        }
        for (const auto& candidate : VisiblePairingCandidates(candidates,
                                                              retained_named_candidates_,
                                                              NowMs(),
                                                              kNamedCandidateRetainWindowMs)) {
            devices.push_back(PairingDevice{candidate});
        }
    }
    for (std::size_t index = 0; index < devices.size(); ++index) {
        const auto& device = devices[index];
        // 名称列加类型标签前缀（[Xiaomi Remote] RC-3A7F），双模扫描下区分设备类别。
        const auto type_tag = device.candidate.device_class == DeviceClass::kXiaomiRemote2Pro
                                  ? TrW(StringId::kDeviceTypeXiaomiRemote, language_)
                                  : TrW(StringId::kDeviceTypeVoiceStick, language_);
        auto name = L"[" + type_tag + L"] " + Utf16(CandidateDisplayTitle(device.candidate));
        // 网关模式下遥控器由 StickS3 中转：行内直接标注，避免用户误配对后直连失败。
        if (gateway_mode_active_ && device.candidate.device_class == DeviceClass::kXiaomiRemote2Pro) {
            name += TrW(StringId::kPairGatewayRelayedSuffix, language_);
        }
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(index);
        item.iSubItem = 0;
        item.pszText = name.data();
        SendMessageW(device_list_, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));

        auto signal = Utf16(std::to_string(device.candidate.rssi) + " dBm");
        SetListViewText(device_list_, static_cast<int>(index), 1, &signal);

        auto address = Utf16(FormatBluetoothAddress(device.candidate.bluetooth_address));
        SetListViewText(device_list_, static_cast<int>(index), 2, &address);
    }
    if (!devices.empty()) {
        const int selection = selected >= 0 && selected < static_cast<int>(devices.size()) ? selected : 0;
        LVITEMW item{};
        item.state = LVIS_SELECTED | LVIS_FOCUSED;
        item.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
        SendMessageW(device_list_, LVM_SETITEMSTATE, static_cast<WPARAM>(selection),
                     reinterpret_cast<LPARAM>(&item));
        SendMessageW(device_list_, LVM_ENSUREVISIBLE, static_cast<WPARAM>(selection), FALSE);
    }

    const auto status = devices.empty()
                            ? FormatText(TrW(StringId::kPairScanningCount, language_),
                                         {Utf16(std::to_string(received_advertisement_count_))})
                            : FormatText(TrW(StringId::kPairFoundCount, language_),
                                         {Utf16(std::to_string(devices.size()))});
    SetWindowTextW(status_label_, status.c_str());
}

void PairDeviceDialog::PairSelectedDevice() {
    if (!device_list_) return;
    if (pairing_device_id_.has_value()) return;
    const int selected = static_cast<int>(SendMessageW(device_list_, LVM_GETNEXTITEM, static_cast<WPARAM>(-1),
                                                       MAKELPARAM(LVNI_SELECTED, 0)));
    std::vector<PairingDevice> devices;
    {
        std::lock_guard lock(mutex_);
        std::vector<PairingCandidate> candidates;
        candidates.reserve(devices_.size());
        for (const auto& device : devices_) {
            candidates.push_back(device.candidate);
        }
        // 与 RebuildList 用同一份可见候选列表取数：列表显示的是
        // VisiblePairingCandidates 过滤后的视图（临时候选隐藏、命名候选保留），
        // 若这里直接用 devices_ 原始列表，索引错位会取到临时候选，配对对话框
        // 命中 "waiting for name" 分支不发起连接（设备卡 Pairing）。
        for (const auto& candidate : VisiblePairingCandidates(candidates,
                                                              retained_named_candidates_,
                                                              NowMs(),
                                                              kNamedCandidateRetainWindowMs)) {
            devices.push_back(PairingDevice{candidate});
        }
    }
    if (selected < 0 || selected >= static_cast<int>(devices.size())) {
        PairManualDeviceId();
        return;
    }
    const auto& device = devices[static_cast<std::size_t>(selected)];
    if (device.candidate.is_existing_device) {
        SetWindowTextW(status_label_, TrW(StringId::kPairAlreadyPaired, language_).c_str());
        return;
    }
    // 网关模式：遥控器由 StickS3 中转，禁止在本机配对（直连 ATVV 必然失败）。
    // 说明文案直接进状态行，并同步打到日志，便于事后回溯用户遇到的这条分支。
    if (gateway_mode_active_ &&
        device.candidate.device_class == DeviceClass::kXiaomiRemote2Pro) {
        LogBleLine("pair blocked: gateway mode active, RC-" + device.candidate.device_id +
                   " is relayed by the StickS3 (no direct ATVV when gateway mode is on)");
        SetWindowTextW(status_label_,
                       TrW(StringId::kPairGatewayRelayedBlocked, language_).c_str());
        return;
    }
    if (device.candidate.is_temporary_candidate) {
        LogBleLine("pair click hit temporary candidate id=VS-" + device.candidate.device_id +
                   " address=" + FormatBluetoothAddress(device.candidate.bluetooth_address) +
                   " rssi=" + std::to_string(device.candidate.rssi) +
                   " (waiting for name)");
        SetWindowTextW(status_label_, TrW(StringId::kPairWaitingForName, language_).c_str());
        return;
    }
    if (!CanPairCandidate(device.candidate)) {
        SetWindowTextW(status_label_, TrW(StringId::kPairSelectDeviceWithId, language_).c_str());
        return;
    }
    BeginPairing(device);
}

void PairDeviceDialog::PairManualDeviceId() {
    if (!manual_id_edit_) {
        SetWindowTextW(status_label_, TrW(StringId::kPairSelectDevice, language_).c_str());
        return;
    }
    wchar_t buffer[32]{};
    GetWindowTextW(manual_id_edit_, buffer, static_cast<int>(sizeof(buffer) / sizeof(buffer[0])));
    const auto input = winrt::to_string(winrt::hstring(buffer));
    auto device_id = ParseManualPairDeviceId(input);
    if (!device_id.has_value()) {
        SetWindowTextW(status_label_, TrW(StringId::kPairEnterManualId, language_).c_str());
        return;
    }
    if (IsExistingDevice(*device_id)) {
        SetWindowTextW(status_label_, TrW(StringId::kPairAlreadyPaired, language_).c_str());
        return;
    }
    // 手动输入的设备类别凭用户键入的前缀判断（DeviceClassFromName 自带 trim/
    // 大写归一，"RC-" 前缀为小米遥控器）；实际类别在广告出现时按名称/UUID
    // 判定，这里仅影响状态文案的显示前缀。
    const bool is_xiaomi_id =
        BleProtocol::DeviceClassFromName(input).value_or(DeviceClass::kStickS3) ==
        DeviceClass::kXiaomiRemote2Pro;
    const std::string display_id = std::string(is_xiaomi_id ? "RC-" : "VS-") + *device_id;
    StopScan();
    SetWindowTextW(status_label_, FormatText(TrW(StringId::kPairSavedManualWaiting, language_),
                                             {Utf16(display_id)}).c_str());
    EnableWindow(pair_button_, FALSE);
    if (on_pair_manual_) on_pair_manual_(*device_id);
    Close();
}

void PairDeviceDialog::Close() {
    if (!hwnd_) return;
    EndDialog(hwnd_, IDCANCEL);
}

void PairDeviceDialog::BeginPairing(const PairingDevice& device) {
    pairing_device_id_ = device.candidate.device_id;
    pairing_device_class_ = device.candidate.device_class;
    pending_pair_device_ = device;
    StopScan();
    EnableWindow(device_list_, FALSE);
    EnableWindow(manual_id_edit_, FALSE);
    EnableWindow(pair_button_, FALSE);
    SetWindowTextW(pair_button_, TrW(StringId::kPairConnecting, language_).c_str());
    // 两类设备都先做系统级蓝牙配对，再走 GATT 连接，差别只在失败策略
    //（见 BleProtocol::PlanAfterOsBondAttempt）：
    //  - 小米遥控器硬前置：ATVV GATT 的读取/订阅要求 OS bond，不配对连上也没用；
    //  - VS 设备软前置：app 自身 GATT 不需要 bond，但网关模式下把遥控器按键经
    //    HOGP 转发进本机需要 bond（没有系统配对就没有 HID 节点）。失败降级继续，
    //    保住「语音可用」，并用状态栏 + 托盘气泡讲清补救方式。
    SetWindowTextW(status_label_, TrW(StringId::kPairXiaomiOsPairing, language_).c_str());
    SetTimer(hwnd_, kPairingTimeoutTimerId, 30000, nullptr);
    AttemptOsPairing(device, device.candidate.device_class == DeviceClass::kXiaomiRemote2Pro);
}

void PairDeviceDialog::StartGattConnect(const PairingDevice& device) {
    const auto id_prefix = IdPrefixFor(device.candidate.device_class);
    const std::string display_id = std::string(id_prefix) + device.candidate.device_id;
    auto status = FormatText(TrW(StringId::kPairPairingDevice, language_), {Utf16(display_id)});
    SetWindowTextW(status_label_, status.c_str());
    // 系统配对阶段可能已耗掉大部分超时窗口：重设 30s，给连接阶段完整窗口。
    SetTimer(hwnd_, kPairingTimeoutTimerId, 30000, nullptr);
    if (on_pair_) {
        on_pair_(device.candidate.device_id,
                 device.candidate.bluetooth_address,
                 device.candidate.address_kind,
                 device.candidate.display_name);
    }
}

void PairDeviceDialog::HandleBondFinished(std::uint64_t address, bool bonded) {
    (void)address;  // 陈旧消息已在消息处理器里按地址滤掉
    if (!pending_pair_device_.has_value()) return;
    const auto device = *pending_pair_device_;
    pending_pair_device_.reset();
    const bool bond_required = device.candidate.device_class == DeviceClass::kXiaomiRemote2Pro;
    switch (BleProtocol::PlanAfterOsBondAttempt(bonded, bond_required)) {
    case OsBondFollowUp::kContinue:
        break;
    case OsBondFollowUp::kAbortWithError:
        HandlePairingError(Tr(StringId::kPairXiaomiBondFailed, language_));
        return;
    case OsBondFollowUp::kContinueWithWarning:
        // 软前置降级：状态栏给出补救方式；StartGattConnect 随后会覆盖状态栏，
        // 故同时经回调弹一条托盘气泡，保证配对窗口关闭后提示仍然可见。
        SetWindowTextW(status_label_,
                       TrW(StringId::kPairOsBondOptionalFailed, language_).c_str());
        if (on_pair_warning_) on_pair_warning_(Tr(StringId::kPairOsBondOptionalFailed, language_));
        break;
    }
    StartGattConnect(device);
}

void PairDeviceDialog::HandlePairingConnected() {
    if (!pairing_device_id_.has_value() || pairing_finalized_) return;
    const std::string display_id =
        std::string(IdPrefixFor(pairing_device_class_)) + *pairing_device_id_;
    auto status = FormatText(TrW(StringId::kPairConnectedFinishing, language_),
                             {Utf16(display_id)});
    SetWindowTextW(status_label_, status.c_str());
    // Give the device a brief window to push device_info via state notification,
    // but treat the BLE link being up as success even if device_info never
    // arrives (a known WinRT quirk where the first post-subscribe notification
    // is sometimes not delivered to the value-changed handler).
    SetTimer(hwnd_, kPairingFinalizeTimerId, kPairingFinalizeDelayMs, nullptr);
}

void PairDeviceDialog::HandlePairingSucceeded(const DeviceInfo& info) {
    if (!pairing_device_id_.has_value() || *pairing_device_id_ != info.device_id) return;
    FinalizePairing(info);
}

winrt::fire_and_forget PairDeviceDialog::AttemptOsPairing(PairingDevice device,
                                                           bool bond_required) {
    // WinRT 应用内 Bond：PairAsync 在后台线程完成，结果经 PostMessage 回 UI 线程。
    // co_await 之后 this 可能已销毁（对话框被关闭），只使用入口快照的值。
    // 两类设备共用本协程；成败都回 kBondFinishedMessage，由 HandleBondFinished()
    // 按 BleProtocol::PlanAfterOsBondAttempt 决定继续还是中止。
    const auto hwnd = hwnd_;
    const auto language = language_;
    const auto address = device.candidate.bluetooth_address;
    auto post_result = [hwnd, address](bool bonded) {
        if (hwnd) {
            auto* payload = new BondFinishedPayload{address, bonded};
            PostMessageW(hwnd, kBondFinishedMessage, 0, reinterpret_cast<LPARAM>(payload));
        }
    };
    try {
        using winrt::Windows::Devices::Bluetooth::BluetoothAddressType;
        using winrt::Windows::Devices::Bluetooth::BluetoothLEDevice;
        BluetoothAddressType address_type = BluetoothAddressType::Unspecified;
        if (device.candidate.address_kind == BluetoothAddressKind::kPublic) {
            address_type = BluetoothAddressType::Public;
        } else if (device.candidate.address_kind == BluetoothAddressKind::kRandom) {
            address_type = BluetoothAddressType::Random;
        }
        auto ble_device = address_type == BluetoothAddressType::Unspecified
                              ? co_await BluetoothLEDevice::FromBluetoothAddressAsync(address)
                              : co_await BluetoothLEDevice::FromBluetoothAddressAsync(address, address_type);
        const auto tag = bond_required ? "RC" : "VS";
        if (!ble_device) {
            LogBleLine(std::string(tag) + " os pairing: device not found address=" +
                       FormatBluetoothAddress(address));
            post_result(false);
            co_return;
        }
        const auto pairing = ble_device.DeviceInformation().Pairing();
        if (pairing.IsPaired()) {
            // 幂等路径：已在系统设置里配过对的存量用户走这里，不重复配对。
            LogBleLine(std::string(tag) + " os pairing: already bonded address=" +
                       FormatBluetoothAddress(address));
        } else {
            const auto result = co_await pairing.PairAsync();
            using winrt::Windows::Devices::Enumeration::DevicePairingResultStatus;
            if (result.Status() != DevicePairingResultStatus::Paired &&
                result.Status() != DevicePairingResultStatus::AlreadyPaired) {
                LogBleLine(std::string(tag) + " os pairing failed address=" +
                           FormatBluetoothAddress(address) +
                           " status=" + std::to_string(static_cast<int>(result.Status())) +
                           (bond_required ? " (required: aborting pair)" : " (optional: continuing)"));
                ble_device.Close();
                post_result(false);
                co_return;
            }
            LogBleLine(std::string(tag) + " os pairing bonded address=" +
                       FormatBluetoothAddress(address));
        }
        ble_device.Close();
        post_result(true);
    } catch (const winrt::hresult_error& error) {
        LogBleLine("os pairing exception address=" + FormatBluetoothAddress(address) +
                   " hr=" + FormatHresult(error.code()) +
                   (bond_required ? " (required: aborting pair)" : " (optional: continuing)"));
        post_result(false);
    }
}

void PairDeviceDialog::HandlePairingFinalize() {
    KillTimer(hwnd_, kPairingFinalizeTimerId);
    if (!pairing_device_id_.has_value() || pairing_finalized_) return;
    FinalizePairing(std::nullopt);
}

void PairDeviceDialog::FinalizePairing(std::optional<DeviceInfo> info) {
    if (!pairing_device_id_.has_value() || pairing_finalized_) return;
    pairing_finalized_ = true;
    KillTimer(hwnd_, kPairingTimeoutTimerId);
    KillTimer(hwnd_, kPairingFinalizeTimerId);
    const auto device_id = *pairing_device_id_;
    const std::string display_id = std::string(IdPrefixFor(pairing_device_class_)) + device_id;
    auto status = info && !info->firmware_version.empty()
                      ? FormatText(TrW(StringId::kPairPairedDeviceFirmware, language_),
                                   {Utf16(display_id), Utf16(info->firmware_version)})
                      : FormatText(TrW(StringId::kPairPairedDevice, language_), {Utf16(display_id)});
    SetWindowTextW(status_label_, status.c_str());
    pending_pair_device_.reset();
    if (on_pair_completed_) on_pair_completed_(device_id, std::move(info));
    Close();
}

void PairDeviceDialog::HandlePairingError(const std::string& message) {
    KillTimer(hwnd_, kPairingTimeoutTimerId);
    KillTimer(hwnd_, kPairingFinalizeTimerId);
    pairing_device_id_.reset();
    pending_pair_device_.reset();
    pairing_finalized_ = false;
    EnableWindow(device_list_, TRUE);
    EnableWindow(manual_id_edit_, TRUE);
    EnableWindow(pair_button_, TRUE);
    SetWindowTextW(pair_button_, TrW(StringId::kPairRetry, language_).c_str());
    SetWindowTextW(status_label_, Utf16(message).c_str());
    StartScan();
}

void PairDeviceDialog::HandlePairingTimeout() {
    KillTimer(hwnd_, kPairingTimeoutTimerId);
    KillTimer(hwnd_, kPairingFinalizeTimerId);
    auto timed_out_device = pairing_device_id_;
    pairing_device_id_.reset();
    pending_pair_device_.reset();
    pairing_finalized_ = false;
    EnableWindow(device_list_, TRUE);
    EnableWindow(manual_id_edit_, TRUE);
    EnableWindow(pair_button_, TRUE);
    SetWindowTextW(pair_button_, TrW(StringId::kPairButton, language_).c_str());
    SetWindowTextW(status_label_, TrW(StringId::kPairTimedOut, language_).c_str());
    if (on_pair_timeout && timed_out_device) on_pair_timeout(*timed_out_device);
    StartScan();
}

bool PairDeviceDialog::IsExistingDevice(const std::string& device_id) const {
    return std::find(existing_device_ids_.begin(), existing_device_ids_.end(), device_id) !=
           existing_device_ids_.end();
}

std::wstring PairDeviceDialog::Utf16(const std::string& text) const {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

int PairDeviceDialog::Dp(int px) const {
    return voicestick::ScalePx(px, dpi_);
}

std::uint64_t PairDeviceDialog::NowMs() const {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

} // namespace voicestick
