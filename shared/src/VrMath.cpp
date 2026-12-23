#include <hksr_vr/VrMath.hpp>
#include <algorithm>
#include <cmath>

namespace hksr::vr {
namespace {
std::uint32_t RoundEvenClamped(double v, std::uint32_t min_dim, std::uint32_t max_dim) noexcept {
    if (!std::isfinite(v) || v < static_cast<double>(min_dim))
        v = static_cast<double>(min_dim);
    if (v > static_cast<double>(max_dim))
        v = static_cast<double>(max_dim);
    auto iv = static_cast<std::uint32_t>(std::llround(v));
    if (iv & 1u) {
        iv = (iv < max_dim) ? (iv + 1u) : (iv - 1u);
    }
    return std::clamp(iv, min_dim, max_dim);
}

Quat Mat3ToQuat(const float m[3][3]) noexcept {
    const float tr = m[0][0] + m[1][1] + m[2][2];
    Quat q{};
    if (tr > 0.0f) {
        const float s = std::sqrt(tr + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m[2][1] - m[1][2]) / s;
        q.y = (m[0][2] - m[2][0]) / s;
        q.z = (m[1][0] - m[0][1]) / s;
    } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
        const float s = std::sqrt(std::max(1e-8f, 1.0f + m[0][0] - m[1][1] - m[2][2])) * 2.0f;
        q.w = (m[2][1] - m[1][2]) / s;
        q.x = 0.25f * s;
        q.y = (m[0][1] + m[1][0]) / s;
        q.z = (m[0][2] + m[2][0]) / s;
    } else if (m[1][1] > m[2][2]) {
        const float s = std::sqrt(std::max(1e-8f, 1.0f + m[1][1] - m[0][0] - m[2][2])) * 2.0f;
        q.w = (m[0][2] - m[2][0]) / s;
        q.x = (m[0][1] + m[1][0]) / s;
        q.y = 0.25f * s;
        q.z = (m[1][2] + m[2][1]) / s;
    } else {
        const float s = std::sqrt(std::max(1e-8f, 1.0f + m[2][2] - m[0][0] - m[1][1])) * 2.0f;
        q.w = (m[1][0] - m[0][1]) / s;
        q.x = (m[0][2] + m[2][0]) / s;
        q.y = (m[1][2] + m[2][1]) / s;
        q.z = 0.25f * s;
    }
    return Normalize(q);
}
} // namespace

Vec3 operator+(const Vec3& a, const Vec3& b) noexcept {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
Vec3 operator-(const Vec3& a, const Vec3& b) noexcept {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
Vec3 operator*(const Vec3& v, float s) noexcept {
    return {v.x * s, v.y * s, v.z * s};
}

float Dot(const Vec3& a, const Vec3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 Cross(const Vec3& a, const Vec3& b) noexcept {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

float Length(const Vec3& v) noexcept {
    return std::sqrt(Dot(v, v));
}

Vec3 Normalize(const Vec3& v) noexcept {
    const float n = Length(v);
    if (n <= 1e-8f)
        return {0.0f, 0.0f, 0.0f};
    const float inv = 1.0f / n;
    return {v.x * inv, v.y * inv, v.z * inv};
}

Quat Normalize(const Quat& q) noexcept {
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (n <= 1e-8f)
        return {0.0f, 0.0f, 0.0f, 1.0f};
    const float inv = 1.0f / n;
    return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

Quat Conjugate(const Quat& q) noexcept {
    return {-q.x, -q.y, -q.z, q.w};
}

Quat Multiply(const Quat& a, const Quat& b) noexcept {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

Quat operator*(const Quat& a, const Quat& b) noexcept {
    return Multiply(a, b);
}

Vec3 Rotate(const Quat& q, const Vec3& v) noexcept {
    const float tx = 2.0f * (q.y * v.z - q.z * v.y);
    const float ty = 2.0f * (q.z * v.x - q.x * v.z);
    const float tz = 2.0f * (q.x * v.y - q.y * v.x);
    return {
        v.x + q.w * tx + (q.y * tz - q.z * ty),
        v.y + q.w * ty + (q.z * tx - q.x * tz),
        v.z + q.w * tz + (q.x * ty - q.y * tx),
    };
}

Quat QuatFromYawY(float yaw_rad) noexcept {
    const float half = yaw_rad * 0.5f;
    return {0.0f, std::sin(half), 0.0f, std::cos(half)};
}

bool TryExtractYawY(const Quat& q, float& yaw_rad_out) noexcept {
    const Vec3 fwd = Rotate(Normalize(q), {0.0f, 0.0f, 1.0f});
    const float horiz_sq = fwd.x * fwd.x + fwd.z * fwd.z;
    if (horiz_sq < 1e-6f)
        return false;
    yaw_rad_out = std::atan2(fwd.x, fwd.z);
    return true;
}

UnityPose XrPoseToUnity(const XrPoseData& xr) noexcept {
    UnityPose out{};
    out.pos = {xr.pos[0], xr.pos[1], -xr.pos[2]};
    out.rot = Normalize({-xr.quat[0], -xr.quat[1], xr.quat[2], xr.quat[3]});
    return out;
}

UnityMatrix4x4 BuildUnityAsymmetricProjection(const XrFovData& fov, float near_clip, float far_clip) noexcept {
    UnityMatrix4x4 mat{};
    const float n = std::max(near_clip, 1e-4f);
    const float f = std::max(far_clip, n + 0.1f);
    const float tan_l = std::tan(fov.angle_left);
    const float tan_r = std::tan(fov.angle_right);
    const float tan_u = std::tan(fov.angle_up);
    const float tan_d = std::tan(fov.angle_down);
    const float w = tan_r - tan_l;
    const float h = tan_u - tan_d;
    if (std::abs(w) < 1e-6f || std::abs(h) < 1e-6f) {
        mat.m[0] = mat.m[5] = mat.m[10] = mat.m[15] = 1.0f;
        return mat;
    }

    mat.m[0] = 2.0f / w;
    mat.m[5] = 2.0f / h;
    mat.m[8] = (tan_r + tan_l) / w;
    mat.m[9] = (tan_u + tan_d) / h;
    mat.m[10] = -(f + n) / (f - n);
    mat.m[11] = -1.0f;
    mat.m[14] = -(2.0f * f * n) / (f - n);
    mat.m[15] = 0.0f;
    return mat;
}

void ComputeVrTierResolution(std::uint32_t rec_w, std::uint32_t rec_h, float tier_scale,
                             std::uint32_t& out_w, std::uint32_t& out_h,
                             std::uint32_t min_dim, std::uint32_t max_w, std::uint32_t max_h) noexcept {
    const std::uint32_t base_w = (rec_w >= 256u) ? rec_w : 2064u;
    const std::uint32_t base_h = (rec_h >= 256u) ? rec_h : 2272u;
    const std::uint32_t cap_w = std::max(min_dim, (max_w >= min_dim) ? max_w : 10240u);
    const std::uint32_t cap_h = std::max(min_dim, (max_h >= min_dim) ? max_h : 10240u);
    const float s = std::clamp(tier_scale, 0.40f, 4.00f);
    double w = static_cast<double>(base_w) * static_cast<double>(s);
    double h = static_cast<double>(base_h) * static_cast<double>(s);

    const double scale_down = std::min(static_cast<double>(cap_w) / std::max(w, 1.0),
                                       static_cast<double>(cap_h) / std::max(h, 1.0));
    if (scale_down < 1.0) {
        w *= scale_down;
        h *= scale_down;
    }
    const double min_d = static_cast<double>(min_dim);
    if (w < min_d || h < min_d) {
        const double k = min_d / std::min(w, h);
        w *= k;
        h *= k;
    }

    out_w = RoundEvenClamped(w, min_dim, cap_w);
    out_h = RoundEvenClamped(h, min_dim, cap_h);
}

float ComputeHeightMappedScale(float target_eye_height_m, float user_eye_height_m,
                               float min_scale, float max_scale) noexcept {
    if (target_eye_height_m <= 0.30f || user_eye_height_m <= 0.30f)
        return 1.0f;
    return std::clamp(user_eye_height_m / target_eye_height_m, min_scale, max_scale);
}

float ComputePhysicalIpdMeters(const XrPoseData& left, const XrPoseData& right) noexcept {
    const Vec3 d{right.pos[0] - left.pos[0], right.pos[1] - left.pos[1], right.pos[2] - left.pos[2]};
    return Length(d);
}

SimulatedHmdViews BuildSimulatedHmdViews(const SimulatedHmdInput& input) noexcept {
    const float clamped_pitch = std::clamp(input.pitch_rad, -1.40f, 1.40f);
    const float hy = input.yaw_rad * 0.5f;
    const float hp = clamped_pitch * 0.5f;
    const Quat q_yaw{0.0f, std::sin(hy), 0.0f, std::cos(hy)};
    const Quat q_pitch{std::sin(hp), 0.0f, 0.0f, std::cos(hp)};
    const Quat q_head = Normalize(Multiply(q_yaw, q_pitch));

    const float half_ipd = std::clamp(input.ipd_mm, 45.0f, 80.0f) * 0.0005f;
    const Vec3 right_rh = Rotate(q_head, {1.0f, 0.0f, 0.0f});
    const Vec3 head_pos{input.pos_x, input.pos_y, input.pos_z};
    const Vec3 left_pos = head_pos - right_rh * half_ipd;
    const Vec3 right_pos = head_pos + right_rh * half_ipd;

    SimulatedHmdViews out{};
    out.head.pos[0] = head_pos.x;
    out.head.pos[1] = head_pos.y;
    out.head.pos[2] = head_pos.z;
    out.head.quat[0] = q_head.x;
    out.head.quat[1] = q_head.y;
    out.head.quat[2] = q_head.z;
    out.head.quat[3] = q_head.w;

    out.eye[0].pos[0] = left_pos.x;
    out.eye[0].pos[1] = left_pos.y;
    out.eye[0].pos[2] = left_pos.z;
    out.eye[1].pos[0] = right_pos.x;
    out.eye[1].pos[1] = right_pos.y;
    out.eye[1].pos[2] = right_pos.z;
    for (int e = 0; e < 2; ++e) {
        out.eye[e].quat[0] = q_head.x;
        out.eye[e].quat[1] = q_head.y;
        out.eye[e].quat[2] = q_head.z;
        out.eye[e].quat[3] = q_head.w;
    }

    out.fov[0] = {-0.9425f, 0.6981f, 0.7679f, -0.8203f};
    out.fov[1] = {-0.6981f, 0.9425f, 0.7679f, -0.8203f};
    return out;
}

SolvedStereoEyes SolveStereoEyes(AnchorSolverState& state, const AnchorInput& input) noexcept {
    const UnityPose head_u = XrPoseToUnity(input.hmd_head);
    if (!state.recenter_initialized || input.recenter_counter != state.last_recenter_counter) {
        state.recenter_pos = head_u.pos;
        float hyaw = 0.0f;
        if (TryExtractYawY(head_u.rot, hyaw))
            state.recenter_yaw_rad = hyaw;
        state.recenter_initialized = true;
        state.last_recenter_counter = input.recenter_counter;
    }

    float cam_yaw = state.last_valid_cam_yaw_rad;
    if (TryExtractYawY(input.native_cam.rot, cam_yaw))
        state.last_valid_cam_yaw_rad = cam_yaw;
    const Quat cam_yaw_rot = QuatFromYawY(cam_yaw);
    const Quat cam_full_rot = Normalize(input.native_cam.rot);

    const UnityPose level_pose{input.native_cam.pos, cam_yaw_rot};
    const Quat inv_recenter_yaw = QuatFromYawY(-state.recenter_yaw_rad);
    const float world_scale = (input.world_scale > 0.05f && input.world_scale < 20.0f) ? input.world_scale : 1.0f;
    const float motion_scale = 1.0f / world_scale;

    const bool explicit_free_reset = (input.free_reset_counter != state.last_free_reset_counter);
    const bool entering_free =
        (input.mode == AnchorMode::Free) && state.has_last_effective && (state.last_mode != AnchorMode::Free);

    if (!state.free_initialized) {
        state.free_anchor = level_pose;
        state.free_initialized = true;
        state.last_free_reset_counter = input.free_reset_counter;
    } else if (explicit_free_reset && !entering_free) {
        state.free_anchor = level_pose;
        state.last_free_reset_counter = input.free_reset_counter;
    }

    if (entering_free) {
        const UnityPose& src = state.last_effective_anchor;
        const Quat b_prev = Normalize(Multiply(src.rot, inv_recenter_yaw));
        const Vec3 head_rel = (head_u.pos - state.recenter_pos) * motion_scale;
        const Vec3 head_world_pos = src.pos + Rotate(b_prev, head_rel);
        const Quat head_world_rot = Normalize(Multiply(b_prev, head_u.rot));

        float yaw_world = state.last_valid_head_world_yaw_rad;
        if (TryExtractYawY(head_world_rot, yaw_world))
            state.last_valid_head_world_yaw_rad = yaw_world;
        float yaw_hmd = state.recenter_yaw_rad;
        (void)TryExtractYawY(head_u.rot, yaw_hmd);

        const Quat b_free = QuatFromYawY(yaw_world - yaw_hmd);
        const Quat a_free = Normalize(Multiply(b_free, QuatFromYawY(state.recenter_yaw_rad)));
        const Vec3 p_free = head_world_pos - Rotate(b_free, head_rel);

        const Quat base_rot = (std::abs(input.vr_cam_yaw_offset) > 1e-5f)
                                  ? Normalize(Multiply(a_free, QuatFromYawY(-input.vr_cam_yaw_offset)))
                                  : a_free;
        const Vec3 base_pos = (std::abs(input.vr_cam_offset.x) > 1e-5f || std::abs(input.vr_cam_offset.y) > 1e-5f ||
                               std::abs(input.vr_cam_offset.z) > 1e-5f)
                                  ? (p_free - Rotate(base_rot, input.vr_cam_offset))
                                  : p_free;
        state.free_anchor = {base_pos, base_rot};
        state.free_initialized = true;
        state.last_free_reset_counter = input.free_reset_counter;
    }

    UnityPose anchor{input.native_cam.pos, cam_full_rot};
    switch (input.mode) {
    case AnchorMode::PosFullRot:
    case AnchorMode::FirstPersonOverworld: // Fallback when outside Overworld
        anchor = {input.native_cam.pos, cam_full_rot};
        break;
    case AnchorMode::PosYaw:
        anchor = {input.native_cam.pos, cam_yaw_rot};
        break;
    case AnchorMode::Free:
        anchor = state.free_anchor;
        break;
    }

    if (std::abs(input.vr_cam_offset.x) > 1e-5f || std::abs(input.vr_cam_offset.y) > 1e-5f ||
        std::abs(input.vr_cam_offset.z) > 1e-5f) {
        anchor.pos = anchor.pos + Rotate(anchor.rot, input.vr_cam_offset);
    }
    if (std::abs(input.vr_cam_yaw_offset) > 1e-5f) {
        anchor.rot = Normalize(Multiply(anchor.rot, QuatFromYawY(input.vr_cam_yaw_offset)));
    }

    state.last_effective_anchor = anchor;
    state.last_mode = input.mode;
    state.has_last_effective = true;
    {
        const Quat b_cur = Normalize(Multiply(anchor.rot, inv_recenter_yaw));
        const Quat q_cur = Normalize(Multiply(b_cur, head_u.rot));
        float hy = 0.0f;
        if (TryExtractYawY(q_cur, hy))
            state.last_valid_head_world_yaw_rad = hy;
    }

    SolvedStereoEyes out{};
    out.anchor = anchor;
    for (int e = 0; e < 2; ++e) {
        const UnityPose eye_u = XrPoseToUnity(input.hmd_eye[e]);
        const Vec3 rel_pos = Rotate(inv_recenter_yaw, eye_u.pos - state.recenter_pos) * motion_scale;
        const Quat rel_rot = Normalize(Multiply(inv_recenter_yaw, eye_u.rot));
        out.eye[e].pos = anchor.pos + Rotate(anchor.rot, rel_pos);
        out.eye[e].rot = Normalize(Multiply(anchor.rot, rel_rot));
    }
    return out;
}

float WrapAngleDeg(float deg) noexcept {
    if (!std::isfinite(deg))
        return 0.0f;
    float d = std::fmod(deg + 180.0f, 360.0f);
    if (d < 0.0f)
        d += 360.0f;
    return d - 180.0f;
}

Quat SnapBoneAxisMap(const Quat& body_yaw_rot, const Quat& head_anim_rot) noexcept {
    const Quat q_rel = Normalize(Multiply(Conjugate(Normalize(body_yaw_rot)), Normalize(head_anim_rot)));
    const Vec3 cols[3] = {
        Rotate(q_rel, {1.0f, 0.0f, 0.0f}),
        Rotate(q_rel, {0.0f, 1.0f, 0.0f}),
        Rotate(q_rel, {0.0f, 0.0f, 1.0f}),
    };
    const Vec3 basis[6] = {
        {1.0f, 0.0f, 0.0f},  {-1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},  {0.0f, -1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f},  {0.0f, 0.0f, -1.0f},
    };

    float best_score = -1e9f;
    Vec3 best_c0{1.0f, 0.0f, 0.0f}, best_c1{0.0f, 1.0f, 0.0f}, best_c2{0.0f, 0.0f, 1.0f};
    for (int i = 0; i < 6; ++i) {
        const Vec3 c0 = basis[i];
        for (int j = 0; j < 6; ++j) {
            if ((i / 2) == (j / 2))
                continue;
            const Vec3 c1 = basis[j];
            const Vec3 c2 = Cross(c0, c1);
            const float score = Dot(c0, cols[0]) + Dot(c1, cols[1]) + Dot(c2, cols[2]);
            if (score > best_score) {
                best_score = score;
                best_c0 = c0;
                best_c1 = c1;
                best_c2 = c2;
            }
        }
    }

    float m[3][3]{
        {best_c0.x, best_c1.x, best_c2.x},
        {best_c0.y, best_c1.y, best_c2.y},
        {best_c0.z, best_c1.z, best_c2.z},
    };
    return Mat3ToQuat(m);
}

void ComputeHeadRelativeAnglesDeg(const Quat& body_yaw_rot, const Quat& hmd_world_rot,
                                  float& out_yaw_deg, float& out_pitch_deg, float& out_roll_deg) noexcept {
    constexpr float kRadToDeg = 57.29577951308232f;
    const Quat q_loc = Normalize(Multiply(Conjugate(Normalize(body_yaw_rot)), Normalize(hmd_world_rot)));
    const Vec3 fwd = Rotate(q_loc, {0.0f, 0.0f, 1.0f});
    const Vec3 up = Rotate(q_loc, {0.0f, 1.0f, 0.0f});
    const Vec3 right = Rotate(q_loc, {1.0f, 0.0f, 0.0f});

    out_yaw_deg = std::atan2(fwd.x, fwd.z) * kRadToDeg;
    out_pitch_deg = std::asin(std::clamp(-fwd.y, -1.0f, 1.0f)) * kRadToDeg;
    const Vec3 raw_horiz_right = Cross({0.0f, 1.0f, 0.0f}, fwd);
    const float hr_len = Length(raw_horiz_right);
    if (hr_len > 0.1f) {
        const Vec3 horiz_right = raw_horiz_right * (1.0f / hr_len);
        const Vec3 horiz_up = Cross(fwd, horiz_right);
        out_roll_deg = std::atan2(Dot(right, horiz_up), Dot(right, horiz_right)) * kRadToDeg;
    } else {
        out_roll_deg = std::atan2(up.x, up.z) * kRadToDeg;
    }
}

bool UpdateHeadOverLimit(bool prev_over_limit, float yaw_deg, float pitch_deg, float roll_deg) noexcept {
    const float ay = std::abs(yaw_deg);
    const float ap = std::abs(pitch_deg);
    const float ar = std::abs(roll_deg);
    if (!prev_over_limit) {
        return (ay > 78.0f) || (ap > 62.0f) || (ar > 48.0f);
    }
    return (ay > 72.0f) || (ap > 56.0f) || (ar > 42.0f);
}

SolvedFirstPersonEyes SolveFirstPersonStereoEyes(const FirstPersonEyeInput& input) noexcept {
    SolvedFirstPersonEyes out{};
    const float world_scale = (input.world_scale > 0.05f && input.world_scale < 20.0f) ? input.world_scale : 1.0f;
    const float motion_scale = 1.0f / world_scale;

    const UnityPose hmd_head_u = XrPoseToUnity(input.hmd_head);
    const Quat inv_hmd_head_rot = Conjugate(Normalize(hmd_head_u.rot));

    if (input.sub_mode == FpSubMode::FollowHead6Dof) {
        const Quat head_anim_canon = Normalize(input.head_canonical_rot);
        out.char_eye_pos = input.head_bone_world_pos +
                           Rotate(head_anim_canon, Vec3{0.0f, input.eye_up_m, input.eye_forward_m});
        const Quat inv_recenter_yaw = QuatFromYawY(-input.recenter_yaw_rad);
        const Quat b_rot = Normalize(Multiply(head_anim_canon, inv_recenter_yaw));
        const Vec3 head_rel = (hmd_head_u.pos - input.recenter_pos) * motion_scale;
        out.eye_center = out.char_eye_pos + Rotate(b_rot, head_rel);
        out.view_world_rot = Normalize(Multiply(b_rot, Normalize(hmd_head_u.rot)));
        out.head_distance_m = Length(out.eye_center - out.char_eye_pos);
        out.close_to_head = input.prev_close_to_head ? (out.head_distance_m < 0.30f) : (out.head_distance_m < 0.26f);

        for (int e = 0; e < 2; ++e) {
            const UnityPose eye_u = XrPoseToUnity(input.hmd_eye[e]);
            const Vec3 eye_rel = (eye_u.pos - input.recenter_pos) * motion_scale;
            out.eye[e].pos = out.char_eye_pos + Rotate(b_rot, eye_rel);
            out.eye[e].rot = Normalize(Multiply(b_rot, Normalize(eye_u.rot)));
        }
        return out;
    }

    const Quat head_rot = Normalize(input.hmd_world_rot);
    out.char_eye_pos = input.head_bone_world_pos +
                       Rotate(head_rot, Vec3{0.0f, input.eye_up_m, input.eye_forward_m});
    out.view_world_rot = head_rot;

    if (input.sub_mode == FpSubMode::HeadDrivenEyeLocked) {
        out.eye_center = out.char_eye_pos;
        out.head_distance_m = 0.0f;
        out.close_to_head = true;
    } else {
        float eye_y = input.body_root_pos.y + input.char_eye_height_m;
        if (input.stage_floor_valid) {
            eye_y = input.body_root_pos.y + std::max(0.0f, input.stage_eye_height_m) * motion_scale;
        } else {
            const float dy_game = (hmd_head_u.pos.y - input.recenter_pos.y) * motion_scale;
            eye_y = input.body_root_pos.y + input.char_eye_height_m + dy_game;
        }
        out.eye_center = {
            out.char_eye_pos.x,
            eye_y,
            out.char_eye_pos.z,
        };
        out.head_distance_m = Length(out.eye_center - out.char_eye_pos);
        out.close_to_head = input.prev_close_to_head ? (out.head_distance_m < 0.30f) : (out.head_distance_m < 0.26f);
    }

    for (int e = 0; e < 2; ++e) {
        const UnityPose eye_u = XrPoseToUnity(input.hmd_eye[e]);
        const Vec3 eye_local_from_head = Rotate(inv_hmd_head_rot, eye_u.pos - hmd_head_u.pos) * motion_scale;
        const Quat eye_local_rot = Normalize(Multiply(inv_hmd_head_rot, Normalize(eye_u.rot)));
        out.eye[e].pos = out.eye_center + Rotate(head_rot, eye_local_from_head);
        out.eye[e].rot = Normalize(Multiply(head_rot, eye_local_rot));
    }
    return out;
}

} // namespace hksr::vr
