#pragma once

#include <hksr_vr/GamepadMapper.hpp>
#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/VrLocalization.hpp>
#include <hksr_vr/VrPresets.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace hksr::vr {

enum class VrInteractMode : std::uint32_t {
    ViewControl = 0, // No panel shown -> full VR camera manipulation (sticks, triggers, grip pull-world, A/X/B/Y)
    GameControl = 1, // Unified panel shows Game HUD + near-range native mouse + Xbox/ThumbTiltDpad
    VrSettings = 2,  // Unified modern settings panel (Camera & 1P, Display & Scale, Controls, System & Language)
};

// Persistent user preferences stored in <exe_dir>\hksr-vr-settings.ini and edited in-VR.
// Always-on VR: no vr_enabled toggle (VR activates automatically when OpenXR session runs).
struct VrSettings {
    AnchorMode anchor_mode = AnchorMode::PosFullRot; // General camera mode (PosFullRot | PosYaw | Free)
    bool fp_enabled = false;                         // Independent Overworld First-Person toggle
    float vr_res_tier_scale = 1.00f;
    TemporalMode temporal_mode = TemporalMode::IsolatePerEye;
    bool disable_capsule_ao = false;
    bool disable_close_dither = true;

    float world_scale = 1.00f;
    ScaleMode scale_mode = ScaleMode::Manual;
    float user_eye_height_m = 1.60f;
    bool user_height_calibrated = false;
    float near_clip = 0.05f;

    GamepadLayout gamepad_layout = GamepadLayout::ThumbTiltDpad;
    bool enable_haptics = true;
    bool mouse_always_on = false;
    float mouse_drag_deadzone_mm = 11.0f;
    std::uint32_t view_move_speed_tier = 1u; // 0=0.5x, 1=1.5x, 2=4.0x

    std::uint32_t default_panel_hand = 0; // 0 = left, 1 = right
    VrInteractMode default_interact_mode = VrInteractMode::GameControl;
    UiLanguage language = UiLanguage::Auto;

    FpSubMode fp_sub_mode = FpSubMode::HeadDrivenEyeLocked;
    FpHeadHideMode fp_head_hide_mode = FpHeadHideMode::Auto;
    float fp_eye_forward_m = 0.085f;
    float fp_eye_up_m = 0.065f;
};

inline void SanitizeVrSettings(VrSettings& s) noexcept {
    // General camera mode is strictly one of PosFullRot / PosYaw / Free (legacy FirstPersonOverworld migrates to fp_enabled).
    if (s.anchor_mode == AnchorMode::FirstPersonOverworld) {
        s.fp_enabled = true;
        s.anchor_mode = AnchorMode::PosFullRot;
    } else if (static_cast<std::uint32_t>(s.anchor_mode) > static_cast<std::uint32_t>(AnchorMode::Free)) {
        s.anchor_mode = AnchorMode::PosFullRot;
    }

    if (!std::isfinite(s.vr_res_tier_scale))
        s.vr_res_tier_scale = 1.00f;
    s.vr_res_tier_scale = kResolutionTierScales[NearestTierIndex(s.vr_res_tier_scale)];

    if (static_cast<std::uint32_t>(s.temporal_mode) > static_cast<std::uint32_t>(TemporalMode::SpatialOnly))
        s.temporal_mode = TemporalMode::IsolatePerEye;

    if (!std::isfinite(s.world_scale))
        s.world_scale = 1.00f;
    s.world_scale = std::clamp(s.world_scale, kMinWorldScale, kMaxWorldScale);

    if (static_cast<std::uint32_t>(s.scale_mode) > static_cast<std::uint32_t>(ScaleMode::FirstPersonEmbodied))
        s.scale_mode = ScaleMode::Manual;

    if (!std::isfinite(s.user_eye_height_m))
        s.user_eye_height_m = 1.60f;
    s.user_eye_height_m = std::clamp(s.user_eye_height_m, kMinUserEyeHeightM, kMaxUserEyeHeightM);

    if (!std::isfinite(s.near_clip))
        s.near_clip = 0.05f;
    s.near_clip = kNearClipChoices[NearestNearClipIndex(s.near_clip)];

    if (static_cast<std::uint32_t>(s.gamepad_layout) > static_cast<std::uint32_t>(GamepadLayout::StandardMenuDpad))
        s.gamepad_layout = GamepadLayout::ThumbTiltDpad;

    if (s.default_panel_hand > 1u)
        s.default_panel_hand = 0u;
    if (s.view_move_speed_tier > 2u)
        s.view_move_speed_tier = 1u;
    if (!std::isfinite(s.mouse_drag_deadzone_mm))
        s.mouse_drag_deadzone_mm = 11.0f;
    s.mouse_drag_deadzone_mm = std::clamp(s.mouse_drag_deadzone_mm, 0.0f, 35.0f);
    if (static_cast<std::uint32_t>(s.default_interact_mode) > static_cast<std::uint32_t>(VrInteractMode::VrSettings))
        s.default_interact_mode = VrInteractMode::GameControl;
    if (static_cast<std::uint32_t>(s.language) >= static_cast<std::uint32_t>(UiLanguage::Count))
        s.language = UiLanguage::Auto;

    if (static_cast<std::uint32_t>(s.fp_sub_mode) > static_cast<std::uint32_t>(FpSubMode::HeadDrivenFixedHeight))
        s.fp_sub_mode = FpSubMode::HeadDrivenEyeLocked;
    if (static_cast<std::uint32_t>(s.fp_head_hide_mode) > static_cast<std::uint32_t>(FpHeadHideMode::AlwaysHead))
        s.fp_head_hide_mode = FpHeadHideMode::Auto;

    if (!std::isfinite(s.fp_eye_forward_m))
        s.fp_eye_forward_m = 0.085f;
    s.fp_eye_forward_m = std::clamp(s.fp_eye_forward_m, kMinFpEyeForwardM, kMaxFpEyeForwardM);

    if (!std::isfinite(s.fp_eye_up_m))
        s.fp_eye_up_m = 0.065f;
    s.fp_eye_up_m = std::clamp(s.fp_eye_up_m, kMinFpEyeUpM, kMaxFpEyeUpM);
}

} // namespace hksr::vr
