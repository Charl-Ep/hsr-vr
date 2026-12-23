#pragma once

#include "DesktopSimWorker.hpp"
#include <Windows.h>

namespace hksr::vr::devsim {

// Virtual Quest 3 + Oculus Touch OpenXR device console & stereo preview window.
// Drives untouched production HksrVrBridge.exe via HksrVrDevSimRuntime.dll.
class DebugWindow {
  public:
    explicit DebugWindow(DesktopSimWorker& worker);
    ~DebugWindow();
    DebugWindow(const DebugWindow&) = delete;
    DebugWindow& operator=(const DebugWindow&) = delete;

    int Run(HINSTANCE hInstance, int nCmdShow);

  private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK PreviewProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void CreateControls(HWND hwnd);
    void LayoutControls(int cw, int ch);
    void RefreshStatus();

    DesktopSimWorker& worker_;
    HWND hwnd_ = nullptr;
    HWND preview_hwnd_ = nullptr;
    HWND status_label_ = nullptr;

    HWND btn_launch_bridge_ = nullptr;
    HWND chk_hmd_connected_ = nullptr;
    HWND combo_view_ = nullptr;
    HWND combo_hand_preset_ = nullptr;
    HWND btn_reset_pose_ = nullptr;
    HWND btn_ipd_down_ = nullptr;
    HWND btn_ipd_up_ = nullptr;

    HWND chk_l_thumbrest_ = nullptr;
    HWND chk_r_thumbrest_ = nullptr;
    HWND chk_l_trigger_ = nullptr;
    HWND chk_r_trigger_ = nullptr;
    HWND chk_l_grip_ = nullptr;
    HWND chk_r_grip_ = nullptr;
    HWND chk_btn_menu_ = nullptr;
    HWND chk_btn_a_ = nullptr;
    HWND chk_btn_b_ = nullptr;
    HFONT font_ = nullptr;

    bool dragging_ = false;
    POINT last_drag_{};
};

} // namespace hksr::vr::devsim
