#include "DebugWindow.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

namespace hksr::vr::devsim {
namespace {

constexpr UINT_PTR kTimerUi = 1;
constexpr UINT_PTR kTimerKeys = 2;

enum ControlId : int {
    kIdPreview = 100,
    kIdStatus = 101,
    kIdBtnLaunchBridge = 102,
    kIdChkHmdConnected = 103,
    kIdComboView = 104,
    kIdComboHandPreset = 105,
    kIdBtnResetPose = 106,
    kIdBtnIpdDown = 107,
    kIdBtnIpdUp = 108,
    kIdChkLThumbrest = 110,
    kIdChkRThumbrest = 111,
    kIdChkLTrigger = 112,
    kIdChkRTrigger = 113,
    kIdChkLGrip = 114,
    kIdChkRGrip = 115,
    kIdChkBtnMenu = 116,
    kIdChkBtnA = 117,
    kIdChkBtnB = 118,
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

} // namespace

DebugWindow::DebugWindow(DesktopSimWorker& worker) : worker_(worker) {}

DebugWindow::~DebugWindow() {
    if (font_) {
        DeleteObject(font_);
        font_ = nullptr;
    }
}

void DebugWindow::CreateControls(HWND hwnd) {
    font_ = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                        DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");

    auto set_font = [&](HWND c) {
        if (c && font_)
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    };

    // Row 1: Bridge relaunch (auto-launches at startup), HMD connection, preview mode, hand pose preset, pose/IPD controls
    btn_launch_bridge_ = CreateWindowW(L"BUTTON", L"Relaunch VR", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                       8, 8, 118, 26, hwnd, reinterpret_cast<HMENU>(kIdBtnLaunchBridge), nullptr, nullptr);
    chk_hmd_connected_ = CreateWindowW(L"BUTTON", L"HMD Online", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                       132, 10, 96, 22, hwnd, reinterpret_cast<HMENU>(kIdChkHmdConnected), nullptr, nullptr);

    combo_view_ = CreateWindowW(L"COMBOBOX", nullptr, WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST,
                                230, 8, 122, 200, hwnd, reinterpret_cast<HMENU>(kIdComboView), nullptr, nullptr);
    const wchar_t* views[] = {L"Side-by-Side", L"L/R Diff x4", L"Anaglyph", L"Left Eye", L"Right Eye"};
    for (const wchar_t* v : views)
        SendMessageW(combo_view_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(v));

    combo_hand_preset_ = CreateWindowW(L"COMBOBOX", nullptr, WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST,
                                       360, 8, 188, 220, hwnd, reinterpret_cast<HMENU>(kIdComboHandPreset), nullptr, nullptr);
    const wchar_t* presets[] = {
        L"Hands: Neutral",
        L"Hands: Look Left Arm (3-Btn)",
        L"Hands: Look Right Arm (3-Btn)",
        L"Hands: Aim Left Panel (R->L)",
        L"Hands: Aim Right Panel (L->R)",
    };
    for (const wchar_t* p : presets)
        SendMessageW(combo_hand_preset_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(p));

    btn_reset_pose_ = CreateWindowW(L"BUTTON", L"Reset Pose", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                    556, 8, 82, 26, hwnd, reinterpret_cast<HMENU>(kIdBtnResetPose), nullptr, nullptr);
    btn_ipd_down_ = CreateWindowW(L"BUTTON", L"IPD -", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                  646, 8, 52, 26, hwnd, reinterpret_cast<HMENU>(kIdBtnIpdDown), nullptr, nullptr);
    btn_ipd_up_ = CreateWindowW(L"BUTTON", L"IPD +", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                704, 8, 52, 26, hwnd, reinterpret_cast<HMENU>(kIdBtnIpdUp), nullptr, nullptr);

    // Row 2: Virtual Oculus Touch controller inputs
    chk_l_thumbrest_ = CreateWindowW(L"BUTTON", L"L-ThumbRest", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                     8, 40, 102, 22, hwnd, reinterpret_cast<HMENU>(kIdChkLThumbrest), nullptr, nullptr);
    chk_r_thumbrest_ = CreateWindowW(L"BUTTON", L"R-ThumbRest", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                     114, 40, 104, 22, hwnd, reinterpret_cast<HMENU>(kIdChkRThumbrest), nullptr, nullptr);
    chk_l_trigger_ = CreateWindowW(L"BUTTON", L"L-Trig", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                   224, 40, 62, 22, hwnd, reinterpret_cast<HMENU>(kIdChkLTrigger), nullptr, nullptr);
    chk_r_trigger_ = CreateWindowW(L"BUTTON", L"R-Trig", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                   292, 40, 64, 22, hwnd, reinterpret_cast<HMENU>(kIdChkRTrigger), nullptr, nullptr);
    chk_l_grip_ = CreateWindowW(L"BUTTON", L"L-Grip", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                362, 40, 62, 22, hwnd, reinterpret_cast<HMENU>(kIdChkLGrip), nullptr, nullptr);
    chk_r_grip_ = CreateWindowW(L"BUTTON", L"R-Grip", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                430, 40, 64, 22, hwnd, reinterpret_cast<HMENU>(kIdChkRGrip), nullptr, nullptr);
    chk_btn_menu_ = CreateWindowW(L"BUTTON", L"Menu", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                  500, 40, 58, 22, hwnd, reinterpret_cast<HMENU>(kIdChkBtnMenu), nullptr, nullptr);
    chk_btn_a_ = CreateWindowW(L"BUTTON", L"Btn A", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                               564, 40, 56, 22, hwnd, reinterpret_cast<HMENU>(kIdChkBtnA), nullptr, nullptr);
    chk_btn_b_ = CreateWindowW(L"BUTTON", L"Btn B", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                               626, 40, 56, 22, hwnd, reinterpret_cast<HMENU>(kIdChkBtnB), nullptr, nullptr);

    status_label_ = CreateWindowW(L"STATIC", L"Initializing virtual OpenXR headset...",
                                  WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
                                  8, 68, 920, 22, hwnd, reinterpret_cast<HMENU>(kIdStatus), nullptr, nullptr);

    WNDCLASSEXW pwc{};
    pwc.cbSize = sizeof(pwc);
    pwc.lpfnWndProc = &DebugWindow::PreviewProc;
    pwc.hInstance = GetModuleHandleW(nullptr);
    pwc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    pwc.lpszClassName = L"HksrVrDevSimPreviewClass";
    RegisterClassExW(&pwc);

    preview_hwnd_ = CreateWindowExW(WS_EX_CLIENTEDGE, pwc.lpszClassName, L"", WS_CHILD | WS_VISIBLE,
                                    8, 94, 940, 500, hwnd, reinterpret_cast<HMENU>(kIdPreview),
                                    GetModuleHandleW(nullptr), this);

    for (HWND c : {btn_launch_bridge_, chk_hmd_connected_, combo_view_, combo_hand_preset_, btn_reset_pose_,
                   btn_ipd_down_, btn_ipd_up_, chk_l_thumbrest_, chk_r_thumbrest_, chk_l_trigger_, chk_r_trigger_,
                   chk_l_grip_, chk_r_grip_, chk_btn_menu_, chk_btn_a_, chk_btn_b_, status_label_}) {
        set_font(c);
    }

    const DevSimConfig cfg = worker_.Config();
    SendMessageW(chk_hmd_connected_, BM_SETCHECK, cfg.hmd_connected ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(combo_view_, CB_SETCURSEL, static_cast<WPARAM>(cfg.preview_view), 0);
    SendMessageW(combo_hand_preset_, CB_SETCURSEL, static_cast<WPARAM>(cfg.hand_preset), 0);
}

void DebugWindow::LayoutControls(int cw, int ch) {
    if (status_label_)
        MoveWindow(status_label_, 8, 68, std::max(100, cw - 16), 22, TRUE);
    if (preview_hwnd_)
        MoveWindow(preview_hwnd_, 8, 94, std::max(160, cw - 16), std::max(120, ch - 102), TRUE);
}

void DebugWindow::RefreshStatus() {
    if (!status_label_)
        return;
    const DevSimTelemetry tel = worker_.Telemetry();
    const DevSimConfig cfg = worker_.Config();
    char line[512]{};
    std::snprintf(line, sizeof(line), "IPD=%.0fmm | %s", static_cast<double>(cfg.sim_ipd_mm), tel.status_text.c_str());
    SetWindowTextW(status_label_, Utf8ToWide(line).c_str());
}

LRESULT CALLBACK DebugWindow::PreviewProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<DebugWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DebugWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self)
        return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
    case WM_LBUTTONDOWN:
        SetFocus(hwnd);
        SetCapture(hwnd);
        self->dragging_ = true;
        self->last_drag_ = {static_cast<LONG>(static_cast<short>(LOWORD(lParam))),
                            static_cast<LONG>(static_cast<short>(HIWORD(lParam)))};
        return 0;
    case WM_LBUTTONUP:
        if (self->dragging_) {
            self->dragging_ = false;
            ReleaseCapture();
        }
        return 0;
    case WM_MOUSEMOVE:
        if (self->dragging_) {
            const POINT pt{static_cast<LONG>(static_cast<short>(LOWORD(lParam))),
                           static_cast<LONG>(static_cast<short>(HIWORD(lParam)))};
            const float dx = static_cast<float>(pt.x - self->last_drag_.x);
            const float dy = static_cast<float>(pt.y - self->last_drag_.y);
            self->last_drag_ = pt;
            self->worker_.AdjustLook(-dx * 0.0055f, -dy * 0.0055f);
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

LRESULT DebugWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        CreateControls(hwnd);
        worker_.SetPreviewHwnd(preview_hwnd_);
        SetTimer(hwnd, kTimerUi, 120, nullptr);
        SetTimer(hwnd, kTimerKeys, 16, nullptr);
        return 0;

    case WM_SIZE:
        LayoutControls(LOWORD(lParam), HIWORD(lParam));
        return 0;

    case WM_TIMER:
        if (wParam == kTimerUi) {
            RefreshStatus();
        } else if (wParam == kTimerKeys) {
            const HWND fg = GetForegroundWindow();
            if (fg == hwnd) {
                const float step = (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 0.045f : 0.015f;
                float fwd = 0.0f, right = 0.0f, up = 0.0f;
                if (GetAsyncKeyState('W') & 0x8000)
                    fwd += step;
                if (GetAsyncKeyState('S') & 0x8000)
                    fwd -= step;
                if (GetAsyncKeyState('D') & 0x8000)
                    right += step;
                if (GetAsyncKeyState('A') & 0x8000)
                    right -= step;
                if (GetAsyncKeyState('E') & 0x8000)
                    up += step;
                if (GetAsyncKeyState('Q') & 0x8000)
                    up -= step;
                if (fwd != 0.0f || right != 0.0f || up != 0.0f)
                    worker_.AdjustMoveLocal(fwd, right, up);
            }
        }
        return 0;

    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        const int code = HIWORD(wParam);
        auto is_checked = [](HWND chk) { return SendMessageW(chk, BM_GETCHECK, 0, 0) == BST_CHECKED; };

        if (id == kIdBtnLaunchBridge && code == BN_CLICKED) {
            std::string msg_out;
            if (!worker_.LaunchBridgeWithDevSimRuntime(msg_out)) {
                MessageBoxW(hwnd, Utf8ToWide(msg_out).c_str(), L"Launch Bridge Failed", MB_OK | MB_ICONWARNING);
            } else {
                SetWindowTextW(status_label_, Utf8ToWide(msg_out).c_str());
            }
            return 0;
        }
        if (id == kIdChkHmdConnected && code == BN_CLICKED) {
            const bool en = is_checked(chk_hmd_connected_);
            worker_.ModifyConfig([en](DevSimConfig& c) { c.hmd_connected = en; });
            return 0;
        }
        if (id == kIdComboView && code == CBN_SELCHANGE) {
            const LRESULT sel = SendMessageW(combo_view_, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel <= 4)
                worker_.ModifyConfig([sel](DevSimConfig& c) { c.preview_view = static_cast<PreviewViewMode>(sel); });
            return 0;
        }
        if (id == kIdComboHandPreset && code == CBN_SELCHANGE) {
            const LRESULT sel = SendMessageW(combo_hand_preset_, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel <= 4)
                worker_.ModifyConfig([sel](DevSimConfig& c) { c.hand_preset = static_cast<HandPosePreset>(sel); });
            return 0;
        }
        if (id == kIdBtnResetPose && code == BN_CLICKED) {
            worker_.ResetPose();
            return 0;
        }
        if (id == kIdBtnIpdDown && code == BN_CLICKED) {
            worker_.ModifyConfig([](DevSimConfig& c) { c.sim_ipd_mm = std::max(50.0f, c.sim_ipd_mm - 2.0f); });
            return 0;
        }
        if (id == kIdBtnIpdUp && code == BN_CLICKED) {
            worker_.ModifyConfig([](DevSimConfig& c) { c.sim_ipd_mm = std::min(78.0f, c.sim_ipd_mm + 2.0f); });
            return 0;
        }
        if (code == BN_CLICKED) {
            worker_.ModifyConfig([&](DevSimConfig& c) {
                c.left_thumbrest = is_checked(chk_l_thumbrest_);
                c.right_thumbrest = is_checked(chk_r_thumbrest_);
                c.left_trigger = is_checked(chk_l_trigger_);
                c.right_trigger = is_checked(chk_r_trigger_);
                c.left_grip = is_checked(chk_l_grip_);
                c.right_grip = is_checked(chk_r_grip_);
                c.btn_menu = is_checked(chk_btn_menu_);
                c.btn_a = is_checked(chk_btn_a_);
                c.btn_b = is_checked(chk_btn_b_);
            });
            return 0;
        }
        break;
    }

    case WM_DESTROY:
        KillTimer(hwnd, kTimerUi);
        KillTimer(hwnd, kTimerKeys);
        worker_.SetPreviewHwnd(nullptr);
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK DebugWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<DebugWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<DebugWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self)
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    return self->HandleMessage(hwnd, msg, wParam, lParam);
}

int DebugWindow::Run(HINSTANCE hInstance, int nCmdShow) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &DebugWindow::WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"HksrVrDevSimWindowClass";
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"HKSR VR DevSim (Virtual OpenXR Headset)",
                            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 980, 640, nullptr, nullptr, hInstance,
                            this);
    if (!hwnd_)
        return 1;

    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

} // namespace hksr::vr::devsim
