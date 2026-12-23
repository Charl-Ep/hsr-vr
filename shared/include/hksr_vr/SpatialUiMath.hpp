#pragma once

#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/VrMath.hpp>

#include <cstdint>

namespace hksr::vr {

struct ColMajorMat4 {
    float m[16]{};
};

// Computes 4-way Xbox D-Pad bitmask from controller wrist tilt relative to a latched base orientation
// (OpenXR right-handed coordinates: +X right, +Y up, -Z forward).
// Dominant-axis hysteresis prevents diagonal misfires and jitter.
std::uint16_t ComputeThumbTiltDpad(const Quat& base_rot, const Quat& cur_rot,
                                   std::uint16_t prev_mask,
                                   float press_deg = 18.0f, float release_deg = 12.0f) noexcept;

// Computes inner-forearm wrist control panel pose in OpenXR local space (panel +Z faces user's eyes).
XrPoseData ComputeWristPanelPose(const XrPoseData& grip_pose, bool is_right_hand) noexcept;

// Evaluates whether a wrist panel should be visible given HMD eye pose (with angle hysteresis).
bool ComputeWristPanelVisibility(const XrPoseData& panel_pose, const XrPoseData& head_pose,
                                 bool prev_visible) noexcept;

// Computes one-handed tablet HUD pose anchored on the inner palm/forearm side of the chosen hand.
XrPoseData ComputeHandheldTabletPose(const XrPoseData& grip_pose, bool is_right_hand) noexcept;

// Exponentially smooths an OpenXR pose (position lerp + quaternion slerp/nlerp) to suppress hand tremor.
XrPoseData SmoothXrPose(const XrPoseData& current, const XrPoseData& target,
                        float dt_seconds, float tau_seconds = 0.045f) noexcept;

// Computes a comfortable floating panel pose directly in front of the HMD (yaw-only, upright).
XrPoseData ComputeFloatingPanelPose(const XrPoseData& head_pose, float distance_m, float y_offset_m = -0.06f) noexcept;

// Ray-quad intersection in OpenXR right-handed space (quad lies in local XY plane, normal = +Z).
// Returns true if hit from front or back within max_dist_m, outputting top-down UV in [0,1] and hit distance.
bool IntersectRayQuad(const Vec3& ray_origin, const Vec3& ray_dir,
                      const XrPoseData& quad_pose, float quad_width_m, float quad_height_m,
                      float& out_u, float& out_v, float& out_dist,
                      float max_dist_m = 4.0f) noexcept;

// Builds a right-handed D3D11 [0,1] depth projection matrix directly from an OpenXR asymmetric FOV.
ColMajorMat4 BuildOpenXrProjectionD3d11(const XrFovData& fov, float near_z, float far_z) noexcept;

// Builds a right-handed view matrix (world -> eye) directly from an OpenXR pose.
ColMajorMat4 BuildOpenXrViewMatrix(const XrPoseData& eye_pose) noexcept;

// Builds a right-handed model matrix (local -> world) from an OpenXR pose and uniform/non-uniform scale.
ColMajorMat4 BuildOpenXrModelMatrix(const XrPoseData& pose, float sx = 1.0f, float sy = 1.0f, float sz = 1.0f) noexcept;

ColMajorMat4 MultiplyColMajorMat4(const ColMajorMat4& a, const ColMajorMat4& b) noexcept;

} // namespace hksr::vr
