#pragma once

#include <hksr_vr/GamepadMapper.hpp>
#include <hksr_vr/SpatialInteractionState.hpp>

#include <openxr/openxr.h>
#include <cstdint>
#include <string>

namespace hksr::vr::bridge {

class XrControllerActions {
  public:
    XrControllerActions() = default;
    ~XrControllerActions() { Destroy(); }
    XrControllerActions(const XrControllerActions&) = delete;
    XrControllerActions& operator=(const XrControllerActions&) = delete;

    bool InitAndAttach(XrInstance instance, XrSession session);
    void Destroy() noexcept;

    bool SyncAndRead(XrInstance instance, XrSession session, XrSpace local_space, XrTime display_time,
                     VrControllerSnapshot& out_gp, SpatialHandState out_hands[2],
                     std::string& sync_diag) const;

    void ApplyHaptic(XrSession session, int hand, float amplitude, float freq_hz,
                     std::int64_t duration_ns) const noexcept;

    bool IsAttached() const noexcept { return attached_; }
    const std::string& InitDiag() const noexcept { return init_diag_; }

  private:
    XrActionSet set_ = XR_NULL_HANDLE;
    XrAction left_stick_ = XR_NULL_HANDLE;
    XrAction right_stick_ = XR_NULL_HANDLE;
    XrAction left_stick_click_ = XR_NULL_HANDLE;
    XrAction right_stick_click_ = XR_NULL_HANDLE;
    XrAction left_stick_touch_ = XR_NULL_HANDLE;
    XrAction right_stick_touch_ = XR_NULL_HANDLE;
    XrAction left_thumbrest_touch_ = XR_NULL_HANDLE;
    XrAction right_thumbrest_touch_ = XR_NULL_HANDLE;
    XrAction left_trigger_ = XR_NULL_HANDLE;
    XrAction right_trigger_ = XR_NULL_HANDLE;
    XrAction left_grip_ = XR_NULL_HANDLE;
    XrAction right_grip_ = XR_NULL_HANDLE;
    XrAction btn_x_ = XR_NULL_HANDLE;
    XrAction btn_y_ = XR_NULL_HANDLE;
    XrAction btn_menu_ = XR_NULL_HANDLE;
    XrAction btn_a_ = XR_NULL_HANDLE;
    XrAction btn_b_ = XR_NULL_HANDLE;
    XrAction left_grip_pose_ = XR_NULL_HANDLE;
    XrAction right_grip_pose_ = XR_NULL_HANDLE;
    XrAction left_aim_pose_ = XR_NULL_HANDLE;
    XrAction right_aim_pose_ = XR_NULL_HANDLE;
    XrAction left_haptic_ = XR_NULL_HANDLE;
    XrAction right_haptic_ = XR_NULL_HANDLE;
    XrSpace left_grip_space_ = XR_NULL_HANDLE;
    XrSpace right_grip_space_ = XR_NULL_HANDLE;
    XrSpace left_aim_space_ = XR_NULL_HANDLE;
    XrSpace right_aim_space_ = XR_NULL_HANDLE;
    bool attached_ = false;
    std::string init_diag_ = "未初始化";
};

} // namespace hksr::vr::bridge
