#pragma once

#include <Windows.h>
#include <hksr_vr/GamepadMapper.hpp>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace hksr::vr::bridge {

// Minimal private Win32 ViGEmBus Xbox 360 client using the 6 kernel IOCTLs directly:
//   - Talks directly to the ViGEmBus kernel driver via SetupAPI + DeviceIoControl
//   - RAII handles on every error path (zero handle leaks)
//   - Joinable rumble notification thread with CancelIoEx + GetOverlappedResult drain (zero UAF)
class VigemBusX360 {
  public:
    VigemBusX360() = default;
    ~VigemBusX360();
    VigemBusX360(const VigemBusX360&) = delete;
    VigemBusX360& operator=(const VigemBusX360&) = delete;

    // Ensures controller is plugged in when enabled (with backoff if ViGEmBus is missing),
    // or cleanly unplugged when disabled.
    void SetEnabled(bool enabled, std::uint64_t now_ms);
    void Shutdown() noexcept;

    bool IsPluggedIn() const noexcept { return plugged_in_; }
    const std::string& StatusText() const noexcept { return status_; }

    bool SubmitReport(const Xbox360Report& report) noexcept;
    bool SubmitNeutral() noexcept;

    void ReadRumble(float& large_motor_out, float& small_motor_out) const noexcept;

  private:
    bool TryConnectAndPlugIn();
    bool SubmitReportRaw(const Xbox360Report& report, DWORD* last_err_out = nullptr) noexcept;
    void StopNotifyThread() noexcept;
    void NotifyThreadMain() noexcept;

    HANDLE bus_handle_ = INVALID_HANDLE_VALUE;
    HANDLE submit_event_ = nullptr;
    HANDLE notify_stop_event_ = nullptr;
    std::uint32_t serial_no_ = 0;
    bool plugged_in_ = false;
    bool shutting_down_ = false;
    bool has_last_report_ = false;
    Xbox360Report last_report_{};

    std::uint64_t last_connect_attempt_ms_ = 0;
    std::uint32_t failed_attempts_ = 0;
    std::string status_ = "ViGEmBus 未连接";

    std::atomic<bool> stop_notify_{false};
    std::thread notify_thread_;
    std::atomic<std::uint8_t> rumble_large_{0};
    std::atomic<std::uint8_t> rumble_small_{0};
};

} // namespace hksr::vr::bridge
