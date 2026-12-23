#pragma once

#include "OpenXrSession.hpp"
#include <hksr_vr/VrLocalization.hpp>
#include <Windows.h>
#include <string>

namespace hksr::vr::bridge {

// Compact visible desktop status window for HKSR VR (no system tray).
// Displays live OpenXR / Game / ViGEmBus status and 3 actions: Recenter, Reconnect OpenXR, Open INI.
// Automatically follows the active localized UI language (game language or user override).
class StatusWindow {
  public:
    explicit StatusWindow(OpenXrBridgeWorker& worker);
    ~StatusWindow();
    StatusWindow(const StatusWindow&) = delete;
    StatusWindow& operator=(const StatusWindow&) = delete;

    int Run(HINSTANCE hInstance, int nCmdShow);

  private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void CreateControls(HWND hwnd);
    void ApplyLanguage(UiLanguage lang) noexcept;
    void RefreshStatus() noexcept;
    void OpenSettingsIni(HWND hwnd) noexcept;

    OpenXrBridgeWorker& worker_;
    HWND hwnd_ = nullptr;
    HWND status_lbl_ = nullptr;
    HWND hint_lbl_ = nullptr;
    HWND btn_recenter_ = nullptr;
    HWND btn_reconnect_ = nullptr;
    HWND btn_open_ini_ = nullptr;
    HFONT ui_font_ = nullptr;
    HFONT mono_font_ = nullptr;
    HICON icon_big_ = nullptr;
    HICON icon_small_ = nullptr;
    UiLanguage current_lang_ = UiLanguage::Count;
    std::wstring last_status_text_;
};

} // namespace hksr::vr::bridge
