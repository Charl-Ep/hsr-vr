#pragma once

#include <hksr_vr/VrMath.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>

namespace hksr::vr {

inline constexpr float kResolutionTierScales[] = {
    0.60f, 0.75f, 0.85f, 1.00f, 1.15f, 1.30f, 1.50f, 1.75f, 2.00f, 2.50f, 3.00f, 4.00f,
};

inline constexpr float kNearClipChoices[] = {
    0.02f, 0.05f, 0.08f, 0.10f, 0.15f,
};

inline constexpr float kMinWorldScale = 0.30f;
inline constexpr float kMaxWorldScale = 3.00f;
inline constexpr float kMinUserEyeHeightM = 0.90f;
inline constexpr float kMaxUserEyeHeightM = 2.30f;
inline constexpr float kMinCharEyeHeightM = 0.70f;
inline constexpr float kMinFpEyeForwardM = 0.00f;
inline constexpr float kMaxFpEyeForwardM = 0.18f;
inline constexpr float kMinFpEyeUpM = -0.05f;
inline constexpr float kMaxFpEyeUpM = 0.20f;

// ViewControl movement speed tiers (m/s for stick & vertical trigger flight)
inline constexpr float kViewSpeedMultipliers[] = {0.5f, 1.5f, 4.0f};
inline constexpr float kViewBaseMoveSpeedMps = 1.6f;

// Physical dimensions of the spatial HUD, settings panel, recenter prompt, toast, & forearm strip (meters)
inline constexpr float kSharedPanelWidthM = 0.48f;
inline constexpr float kSharedPanelAspect = 16.0f / 9.0f;
inline constexpr float kSharedPanelHeightM = kSharedPanelWidthM / kSharedPanelAspect;
inline constexpr float kSettingsPanelWidthM = 0.56f;
inline constexpr float kSettingsPanelAspect = 1280.0f / 760.0f;
inline constexpr float kSettingsPanelHeightM = kSettingsPanelWidthM / kSettingsPanelAspect;
inline constexpr float kWristStripW = 0.144f;
inline constexpr float kWristStripH = 0.048f;
inline constexpr float kOverlayCardW = 0.46f;
inline constexpr float kOverlayCardH = 0.16f;
inline constexpr float kToastCardW = 0.36f;
inline constexpr float kToastCardH = 0.072f;

inline int NearestTierIndex(float scale) noexcept {
    int best = 3; // 1.00x default
    float best_d = 1e9f;
    for (int i = 0; i < static_cast<int>(std::size(kResolutionTierScales)); ++i) {
        const float d = std::abs(kResolutionTierScales[i] - scale);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

inline int NearestNearClipIndex(float near_z) noexcept {
    int best = 1; // 0.05m default
    float best_d = 1e9f;
    for (int i = 0; i < static_cast<int>(std::size(kNearClipChoices)); ++i) {
        const float d = std::abs(kNearClipChoices[i] - near_z);
        if (d < best_d) {
            best_d = d;
            best = i;
        }
    }
    return best;
}

inline bool TryCapturePhysicalEyeHeight(bool stage_floor_valid, float stage_eye_height_m,
                                        float& io_user_eye_height_m, bool& io_calibrated) noexcept {
    if (stage_floor_valid && std::isfinite(stage_eye_height_m) &&
        stage_eye_height_m >= kMinUserEyeHeightM && stage_eye_height_m <= kMaxUserEyeHeightM) {
        io_user_eye_height_m = stage_eye_height_m;
        io_calibrated = true;
        return true;
    }
    return false;
}

inline bool TryMatchCharacterHeightScale(bool has_character_height, float character_eye_height_m,
                                         bool stage_floor_valid, float stage_eye_height_m,
                                         float& io_user_eye_height_m, bool& io_calibrated,
                                         float& io_world_scale) noexcept {
    if (!has_character_height || !std::isfinite(character_eye_height_m) ||
        character_eye_height_m < kMinCharEyeHeightM) {
        return false;
    }
    (void)TryCapturePhysicalEyeHeight(stage_floor_valid, stage_eye_height_m, io_user_eye_height_m, io_calibrated);
    io_world_scale = ComputeHeightMappedScale(character_eye_height_m, io_user_eye_height_m,
                                              kMinWorldScale, kMaxWorldScale);
    return true;
}

} // namespace hksr::vr
