#pragma once

#include "DesktopStereoPreview.hpp"
#include "DevSimIpc.hpp"
#include <hksr_vr/VrMath.hpp>

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace hksr::vr::devsim {

enum class HandPosePreset : std::uint32_t {
    Neutral = 0,
    LookLeftArm = 1,
    LookRightArm = 2,
    AimLeftPanelWithRight = 3,
    AimRightPanelWithLeft = 4,
};

struct DevSimConfig {
    PreviewViewMode preview_view = PreviewViewMode::SideBySide;
    HandPosePreset hand_preset = HandPosePreset::Neutral;
    bool hmd_connected = true;
    float sim_ipd_mm = 64.0f;
    float eye_height_m = 1.60f;
    std::uint32_t rec_width = 1280u;
    std::uint32_t rec_height = 1280u;

    bool left_thumbrest = false;
    bool right_thumbrest = false;
    bool left_trigger = false;
    bool right_trigger = false;
    bool left_grip = false;
    bool right_grip = false;
    bool btn_menu = false;
    bool btn_a = false;
    bool btn_b = false;
    bool btn_x = false;
    bool btn_y = false;
};

struct DevSimTelemetry {
    bool bridge_connected = false;
    bool preview_textures_bound = false;
    std::uint32_t bridge_pid = 0;
    std::uint32_t session_state = 0;
    std::uint32_t eye_width = 0;
    std::uint32_t eye_height = 0;
    std::uint64_t submitted_frames = 0;
    std::uint64_t rendered_frames = 0;
    std::string manifest_path;
    std::string status_text = "DevSim Virtual OpenXR Headset starting...";
};

// Pure external virtual VR headset simulator:
//   - Writes <exe_dir>\devsim-openxr.json pointing to HksrVrDevSimRuntime.dll
//   - Launches untouched production HksrVrBridge.exe with XR_RUNTIME_JSON
//   - Never touches game shared memory (Local\HksrVrSharedState_v16)
class DesktopSimWorker {
  public:
    DesktopSimWorker();
    ~DesktopSimWorker();
    DesktopSimWorker(const DesktopSimWorker&) = delete;
    DesktopSimWorker& operator=(const DesktopSimWorker&) = delete;

    void Start();
    void Stop();

    void SetPreviewHwnd(HWND hwnd);
    DevSimConfig ModifyConfig(const std::function<void(DevSimConfig&)>& fn);
    DevSimConfig Config() const;
    DevSimTelemetry Telemetry() const;

    void AdjustLook(float delta_yaw_rad, float delta_pitch_rad);
    void AdjustMoveLocal(float forward_m, float right_m, float up_m);
    void ResetPose();

    bool EnsureRuntimeManifest(std::filesystem::path& out_manifest_path, std::string& out_error) const;
    bool LaunchBridgeWithDevSimRuntime(std::string& out_message);

  private:
    void ThreadMain();
    DevSimControlState BuildControlSnapshot(const DevSimConfig& cfg, const SimulatedHmdInput& pose,
                                            std::uint32_t epoch, const LUID* preview_luid) const noexcept;

    mutable std::mutex mutex_;
    std::mutex launch_mutex_;
    DevSimConfig config_{};
    DevSimTelemetry telemetry_{};
    std::string last_launch_error_;
    SimulatedHmdInput sim_pose_{};
    HWND preview_hwnd_ = nullptr;
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

} // namespace hksr::vr::devsim
