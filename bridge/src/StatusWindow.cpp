#include "StatusWindow.hpp"
#include "resource.h"

#include <shellapi.h>
#include <filesystem>
#include <string>

namespace hksr::vr::bridge {
namespace {

constexpr UINT_PTR kTimerRefresh = 1;

enum ControlId : int {
    kIdRecenter = 1001,
    kIdReconnect = 1002,
    kIdOpenIni = 1003,
};

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

int ScaleDpi(int px, UINT dpi) noexcept {
    return MulDiv(px, static_cast<int>(dpi), 96);
}

} // namespace

StatusWindow::StatusWindow(OpenXrBridgeWorker& worker) : worker_(worker) {}

StatusWindow::~StatusWindow() {
    if (ui_font_) {
        DeleteObject(ui_font_);
        ui_font_ = nullptr;
    }
    if (mono_font_) {
        DeleteObject(mono_font_);
        mono_font_ = nullptr;
    }
    if (icon_big_) {
        DestroyIcon(icon_big_);
        icon_big_ = nullptr;
    }
    if (icon_small_) {
        DestroyIcon(icon_small_);
        icon_small_ = nullptr;
    }
}

void StatusWindow::CreateControls(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    auto S = [&](int v) { return ScaleDpi(v, dpi); };

    ui_font_ = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    mono_font_ = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

    const int pad = S(14);
    const int w = S(472);

    status_lbl_ = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        pad, pad, w, S(132), hwnd, nullptr, nullptr, nullptr);

    hint_lbl_ = CreateWindowExW(
        0, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE,
        pad, pad + S(140), w, S(42), hwnd, nullptr, nullptr, nullptr);

    const int btn_y = pad + S(190);
    const int btn_h = S(32);
    const int gap = S(10);
    const int btn_w = (w - gap * 2) / 3;

    btn_recenter_ = CreateWindowExW(
        0, L"BUTTON", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        pad, btn_y, btn_w, btn_h, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdRecenter)), nullptr, nullptr);

    btn_reconnect_ = CreateWindowExW(
        0, L"BUTTON", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        pad + btn_w + gap, btn_y, btn_w, btn_h, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdReconnect)),
        nullptr, nullptr);

    btn_open_ini_ = CreateWindowExW(
        0, L"BUTTON", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        pad + (btn_w + gap) * 2, btn_y, w - (btn_w + gap) * 2, btn_h, hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdOpenIni)), nullptr, nullptr);

    if (mono_font_)
        SendMessageW(status_lbl_, WM_SETFONT, reinterpret_cast<WPARAM>(mono_font_), TRUE);
    if (ui_font_) {
        SendMessageW(hint_lbl_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
        SendMessageW(btn_recenter_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
        SendMessageW(btn_reconnect_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
        SendMessageW(btn_open_ini_, WM_SETFONT, reinterpret_cast<WPARAM>(ui_font_), TRUE);
    }
}

void StatusWindow::ApplyLanguage(UiLanguage lang) noexcept {
    if (lang == current_lang_)
        return;
    current_lang_ = lang;
    if (hwnd_)
        SetWindowTextW(hwnd_, Tr(UiStr::WinTitle, lang));
    if (hint_lbl_) {
        const std::wstring hint =
            std::wstring(Tr(UiStr::WinHintLine1, lang)) + L"\r\n" + Tr(UiStr::WinHintLine2, lang);
        SetWindowTextW(hint_lbl_, hint.c_str());
    }
    if (btn_recenter_)
        SetWindowTextW(btn_recenter_, Tr(UiStr::WinBtnRecenter, lang));
    if (btn_reconnect_)
        SetWindowTextW(btn_reconnect_, Tr(UiStr::WinBtnReconnect, lang));
    if (btn_open_ini_)
        SetWindowTextW(btn_open_ini_, Tr(UiStr::WinBtnOpenIni, lang));
}

void StatusWindow::RefreshStatus() noexcept {
    if (!status_lbl_)
        return;

    const BridgeTelemetry t = worker_.Telemetry();
    const UiLanguage lang = t.effective_language;
    ApplyLanguage(lang);

    std::wstring text;
    text += Tr(UiStr::WinLblOpenXr, lang) + Utf8ToWide(t.xr_status);
    if (!t.runtime_name.empty())
        text += L" [" + Utf8ToWide(t.runtime_name) + L"]";
    text += L"\r\n";

    text += Tr(UiStr::WinLblGame, lang);
    if (t.game_connected) {
        text += Tr(UiStr::WinGameConnected, lang);
        if (!t.texture_status.empty())
            text += L" | " + Utf8ToWide(t.texture_status);
    } else {
        text += Tr(UiStr::WinGameWaiting, lang);
    }
    text += L"\r\n";

    text += Tr(UiStr::WinLblSwapchain, lang);
    if (t.active_swapchain_w > 0 && t.active_swapchain_h > 0) {
        text += std::to_wstring(t.active_swapchain_w) + L"x" + std::to_wstring(t.active_swapchain_h) +
                Tr(UiStr::WinFramesSubmitted, lang) + std::to_wstring(t.submitted_frames);
    } else {
        text += std::wstring(Tr(UiStr::WinSwapStandby, lang)) + Tr(UiStr::WinFramesSubmitted, lang) +
                std::to_wstring(t.submitted_frames);
    }
    text += L"\r\n";

    text += Tr(UiStr::WinLblGamepad, lang) +
            (t.gamepad_status.empty() ? std::wstring(Tr(UiStr::WinGamepadInit, lang)) : Utf8ToWide(t.gamepad_status));
    text += L"\r\n";
    text += Tr(UiStr::WinLblConfig, lang) + worker_.SettingsFilePath();

    if (text != last_status_text_) {
        last_status_text_ = text;
        SetWindowTextW(status_lbl_, text.c_str());
    }
}

void StatusWindow::OpenSettingsIni(HWND hwnd) noexcept {
    const std::wstring path = worker_.SettingsFilePath();
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        SettingsStore store(path);
        VrSettings defaults{};
        (void)store.SaveAtomic(defaults);
    }
    ShellExecuteW(hwnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

LRESULT CALLBACK StatusWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StatusWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<StatusWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<StatusWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self)
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT StatusWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        hwnd_ = hwnd;
        if (icon_big_)
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_big_));
        if (icon_small_)
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small_));
        CreateControls(hwnd);
        RefreshStatus();
        SetTimer(hwnd, kTimerRefresh, 250u, nullptr);
        return 0;
    case WM_TIMER:
        if (wParam == kTimerRefresh)
            RefreshStatus();
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case kIdRecenter:
            worker_.RequestRecenter();
            return 0;
        case kIdReconnect:
            worker_.RequestReconnect();
            return 0;
        case kIdOpenIni:
            OpenSettingsIni(hwnd);
            return 0;
        default:
            break;
        }
        return 0;
    case WM_CLOSE:
        KillTimer(hwnd, kTimerRefresh);
        worker_.Stop();
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kTimerRefresh);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

int StatusWindow::Run(HINSTANCE hInstance, int nCmdShow) {
    icon_big_ = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_HKSR_VR_ICON), IMAGE_ICON,
                                              GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    icon_small_ = static_cast<HICON>(LoadImageW(hInstance, MAKEINTRESOURCEW(IDI_HKSR_VR_ICON), IMAGE_ICON,
                                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &StatusWindow::WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = icon_big_ ? icon_big_ : LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = icon_small_ ? icon_small_ : wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"HksrVrStatusWindowClass";
    RegisterClassExW(&wc);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    const UINT dpi = GetDpiForSystem();
    RECT rc{0, 0, ScaleDpi(500, dpi), ScaleDpi(252, dpi)};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"HKSR VR", style,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, this);
    if (!hwnd) {
        worker_.Stop();
        return 1;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    worker_.Stop();
    return static_cast<int>(msg.wParam);
}

} // namespace hksr::vr::bridge
