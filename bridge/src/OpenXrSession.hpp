#pragma once

#include <hksr_vr/SettingsStore.hpp>
#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/VrSettings.hpp>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace hksr::vr::bridge {

struct BridgeTelemetry {
    bool openxr_ready = false;
    bool session_running = false;
    bool hmd_tracking = false;
    bool waiting_reconnect = false;
    std::string runtime_name;
    std::string xr_status = "Initializing...";

    bool gamepad_plugged = false;
    std::string gamepad_status;

    bool game_connected = false;
    bool shared_textures_bound = false;
    std::uint32_t active_swapchain_w = 0;
    std::uint32_t active_swapchain_h = 0;
    std::uint64_t submitted_frames = 0;
    std::string texture_status;
    std::string settings_path;
    UiLanguage effective_language = UiLanguage::En;
};

// Production OpenXR Bridge worker:
//   - Auto-loads/auto-saves settings in <exe_dir>\hksr-vr-settings.ini
//   - Activates VR automatically when an OpenXR session runs; clears shared state on exit
class OpenXrBridgeWorker {
  public:
    OpenXrBridgeWorker();
    ~OpenXrBridgeWorker();
    OpenXrBridgeWorker(const OpenXrBridgeWorker&) = delete;
    OpenXrBridgeWorker& operator=(const OpenXrBridgeWorker&) = delete;

    void Start();
    void Stop();

    void RequestRecenter() noexcept;
    void RequestReconnect() noexcept;

    BridgeTelemetry Telemetry() const;
    std::wstring SettingsFilePath() const;

  private:
    void ThreadMain();

    mutable std::mutex mutex_;
    SettingsStore settings_store_;
    VrSettings settings_{};
    BridgeTelemetry telemetry_{};

    std::atomic<std::uint32_t> external_recenter_counter_{0};
    std::atomic<std::uint32_t> reconnect_counter_{0};
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

} // namespace hksr::vr::bridge
