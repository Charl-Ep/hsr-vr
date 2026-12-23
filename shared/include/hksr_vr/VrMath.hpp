#pragma once

#include <hksr_vr/SharedProtocol.hpp>

namespace hksr::vr {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

// Matches UnityEngine.Matrix4x4 memory layout (column-major):
// m[0..3]=col0 (m00,m10,m20,m30), m[4..7]=col1, m[8..11]=col2, m[12..15]=col3.
struct UnityMatrix4x4 {
    float m[16]{};
};

struct UnityPose {
    Vec3 pos{};
    Quat rot{};
};

Vec3 operator+(const Vec3& a, const Vec3& b) noexcept;
Vec3 operator-(const Vec3& a, const Vec3& b) noexcept;
Vec3 operator*(const Vec3& v, float s) noexcept;

float Dot(const Vec3& a, const Vec3& b) noexcept;
Vec3 Cross(const Vec3& a, const Vec3& b) noexcept;
float Length(const Vec3& v) noexcept;
Vec3 Normalize(const Vec3& v) noexcept;
Quat Normalize(const Quat& q) noexcept;
Quat Conjugate(const Quat& q) noexcept;
Quat Multiply(const Quat& a, const Quat& b) noexcept;
Quat operator*(const Quat& a, const Quat& b) noexcept;
Vec3 Rotate(const Quat& q, const Vec3& v) noexcept;

// Unity LH: +X right, +Y up, +Z forward. Yaw rotates +Z toward +X (clockwise from above).
Quat QuatFromYawY(float yaw_rad) noexcept;
bool TryExtractYawY(const Quat& q, float& yaw_rad_out) noexcept;

// Coordinate conversion from OpenXR RH (+X right, +Y up, -Z forward) to Unity LH (+Z forward).
UnityPose XrPoseToUnity(const XrPoseData& xr) noexcept;

// Builds Unity Camera.projectionMatrix (OpenGL clip space [-1, 1], looking down -Z)
// directly from OpenXR asymmetric FOV tangents.
UnityMatrix4x4 BuildUnityAsymmetricProjection(const XrFovData& fov, float near_clip, float far_clip) noexcept;

// Computes headset-driven VR per-eye render resolution for a quality tier scale (e.g. 0.60x..4.00x).
// Rounds both dimensions to even integers and clamps safely within [min_dim, max_w] x [min_dim, max_h].
void ComputeVrTierResolution(std::uint32_t rec_w, std::uint32_t rec_h, float tier_scale,
                             std::uint32_t& out_w, std::uint32_t& out_h,
                             std::uint32_t min_dim = 256u, std::uint32_t max_w = 10240u,
                             std::uint32_t max_h = 10240u) noexcept;

// Computes perceived World Scale from target character standing eye height and user standing eye height.
// WorldScale > 1 makes the world appear larger (motion_scale = 1 / world_scale).
float ComputeHeightMappedScale(float target_eye_height_m, float user_eye_height_m,
                               float min_scale = 0.30f, float max_scale = 3.00f) noexcept;

// Measures physical interpupillary distance (meters) between OpenXR left/right eye poses.
float ComputePhysicalIpdMeters(const XrPoseData& left, const XrPoseData& right) noexcept;

struct SimulatedHmdInput {
    float pos_x = 0.0f;
    float pos_y = 0.0f;
    float pos_z = 0.0f;
    float yaw_rad = 0.0f;   // positive = turn left around +Y
    float pitch_rad = 0.0f; // positive = look up around +X
    float ipd_mm = 64.0f;
};

struct SimulatedHmdViews {
    XrPoseData head{};
    XrPoseData eye[2]{};
    XrFovData fov[2]{};
};

SimulatedHmdViews BuildSimulatedHmdViews(const SimulatedHmdInput& input) noexcept;

struct AnchorSolverState {
    bool recenter_initialized = false;
    Vec3 recenter_pos{};
    float recenter_yaw_rad = 0.0f;

    bool free_initialized = false;
    UnityPose free_anchor{};

    bool has_last_effective = false;
    AnchorMode last_mode = AnchorMode::PosFullRot;
    UnityPose last_effective_anchor{};
    float last_valid_head_world_yaw_rad = 0.0f;

    float last_valid_cam_yaw_rad = 0.0f;
    std::uint32_t last_recenter_counter = 0;
    std::uint32_t last_free_reset_counter = 0;
};

struct AnchorInput {
    AnchorMode mode = AnchorMode::PosFullRot;
    UnityPose native_cam{};
    float native_vfov_deg = 45.0f;
    float world_scale = 1.0f;
    Vec3 vr_cam_offset{0.0f, 0.0f, 0.0f};
    float vr_cam_yaw_offset = 0.0f;
    std::uint32_t recenter_counter = 0;
    std::uint32_t free_reset_counter = 0;
    XrPoseData hmd_head{};
    XrPoseData hmd_eye[2]{};
    XrFovData hmd_fov[2]{};
};

struct SolvedStereoEyes {
    UnityPose anchor{};
    UnityPose eye[2]{};
};

SolvedStereoEyes SolveStereoEyes(AnchorSolverState& state, const AnchorInput& input) noexcept;

// Wraps an angle in degrees into [-180, 180].
float WrapAngleDeg(float deg) noexcept;

// Auto-calibrates the exact 90-degree signed-axis permutation quaternion mapping Unity's canonical
// (+X right, +Y up, +Z forward) frame into a rigged character Head bone's local axes.
Quat SnapBoneAxisMap(const Quat& body_yaw_rot, const Quat& head_anim_rot) noexcept;

// Computes HMD head rotation angles (Tait-Bryan Y-X-Z in degrees) relative to character torso upright yaw.
void ComputeHeadRelativeAnglesDeg(const Quat& body_yaw_rot, const Quat& hmd_world_rot,
                                  float& out_yaw_deg, float& out_pitch_deg, float& out_roll_deg) noexcept;

// Hysteresis check for whether HMD neck rotation exceeds natural character head range.
bool UpdateHeadOverLimit(bool prev_over_limit, float yaw_deg, float pitch_deg, float roll_deg) noexcept;

struct FirstPersonEyeInput {
    FpSubMode sub_mode = FpSubMode::HeadDrivenEyeLocked;
    Vec3 head_bone_world_pos{};
    Quat head_canonical_rot{};
    Vec3 body_root_pos{};
    float char_eye_height_m = 1.50f;
    Quat hmd_world_rot{};
    float world_scale = 1.0f;
    float eye_forward_m = 0.085f;
    float eye_up_m = 0.065f;
    Vec3 recenter_pos{};
    float recenter_yaw_rad = 0.0f;
    bool stage_floor_valid = false;
    float stage_eye_height_m = 1.60f;
    XrPoseData hmd_head{};
    XrPoseData hmd_eye[2]{};
    bool prev_close_to_head = false;
};

struct SolvedFirstPersonEyes {
    UnityPose eye[2]{};
    Vec3 eye_center{};
    Quat view_world_rot{};
    Vec3 char_eye_pos{};
    float head_distance_m = 0.0f;
    bool close_to_head = false;
};

SolvedFirstPersonEyes SolveFirstPersonStereoEyes(const FirstPersonEyeInput& input) noexcept;

} // namespace hksr::vr
