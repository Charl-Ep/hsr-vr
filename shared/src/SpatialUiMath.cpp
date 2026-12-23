#include <hksr_vr/SpatialUiMath.hpp>
#include <hksr_vr/GamepadMapper.hpp>

#include <algorithm>
#include <cmath>

namespace hksr::vr {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kDegToRad = kPi / 180.0f;

Quat QuatFromXr(const float q[4]) noexcept {
    return Normalize(Quat{q[0], q[1], q[2], q[3]});
}

Vec3 VecFromXr(const float p[3]) noexcept {
    return Vec3{p[0], p[1], p[2]};
}

XrPoseData MakeXrPose(const Vec3& p, const Quat& q_in) noexcept {
    const Quat q = Normalize(q_in);
    XrPoseData out{};
    out.pos[0] = p.x;
    out.pos[1] = p.y;
    out.pos[2] = p.z;
    out.quat[0] = q.x;
    out.quat[1] = q.y;
    out.quat[2] = q.z;
    out.quat[3] = q.w;
    return out;
}

Quat FromAxisAngle(const Vec3& axis, float rad) noexcept {
    const float half = rad * 0.5f;
    const float s = std::sin(half);
    const float c = std::cos(half);
    return Normalize(Quat{axis.x * s, axis.y * s, axis.z * s, c});
}

Quat FromEulerXYZ(float rx_deg, float ry_deg, float rz_deg) noexcept {
    const Quat qx = FromAxisAngle({1.0f, 0.0f, 0.0f}, rx_deg * kDegToRad);
    const Quat qy = FromAxisAngle({0.0f, 1.0f, 0.0f}, ry_deg * kDegToRad);
    const Quat qz = FromAxisAngle({0.0f, 0.0f, 1.0f}, rz_deg * kDegToRad);
    return Normalize(qy * qx * qz);
}

} // namespace

std::uint16_t ComputeThumbTiltDpad(const Quat& base_rot, const Quat& cur_rot,
                                   std::uint16_t prev_mask,
                                   float press_deg, float release_deg) noexcept {
    const Quat q_rel = Normalize(Conjugate(Normalize(base_rot)) * Normalize(cur_rot));
    // Controller forward is -Z in OpenXR grip space.
    const Vec3 fwd = Rotate(q_rel, Vec3{0.0f, 0.0f, -1.0f});
    const float neg_z = std::max(0.05f, -fwd.z);
    // Pitch > 0: nose tilted UP -> DpadUp; Pitch < 0: nose tilted DOWN -> DpadDown
    const float pitch_deg = std::atan2(fwd.y, neg_z) * kRadToDeg;
    // Yaw > 0: nose flicked LEFT (-X) -> DpadLeft; Yaw < 0: nose flicked RIGHT (+X) -> DpadRight
    const float yaw_deg = std::atan2(-fwd.x, neg_z) * kRadToDeg;

    const float abs_p = std::abs(pitch_deg);
    const float abs_y = std::abs(yaw_deg);

    // Release hysteresis on currently active direction first
    if (prev_mask == kXboxDpadUp && pitch_deg >= release_deg && abs_p >= abs_y * 0.85f)
        return kXboxDpadUp;
    if (prev_mask == kXboxDpadDown && pitch_deg <= -release_deg && abs_p >= abs_y * 0.85f)
        return kXboxDpadDown;
    if (prev_mask == kXboxDpadLeft && yaw_deg >= release_deg && abs_y >= abs_p * 0.85f)
        return kXboxDpadLeft;
    if (prev_mask == kXboxDpadRight && yaw_deg <= -release_deg && abs_y >= abs_p * 0.85f)
        return kXboxDpadRight;

    // Fresh dominant-axis trigger
    if (abs_p >= press_deg && abs_p >= abs_y)
        return (pitch_deg > 0.0f) ? kXboxDpadUp : kXboxDpadDown;
    if (abs_y >= press_deg && abs_y > abs_p)
        return (yaw_deg > 0.0f) ? kXboxDpadLeft : kXboxDpadRight;

    return 0u;
}

XrPoseData ComputeWristPanelPose(const XrPoseData& aim_pose, bool is_right_hand) noexcept {
    const Vec3 p = VecFromXr(aim_pose.pos);
    const Quat q = QuatFromXr(aim_pose.quat);
    // Anchored in OpenXR aim_pose (+X right, +Y up, -Z forward pointer, +Z back along forearm toward elbow).
    // Low-profile horizontal 4-button strip hugging the inner forearm surface (y=+1.6cm instead of floating high).
    const float sign = is_right_hand ? -1.0f : 1.0f;
    const Vec3 local_off{sign * 0.040f, 0.016f, 0.195f};
    const Vec3 world_pos = p + Rotate(q, local_off);

    // Strip +Z faces medially (toward user when turning inner forearm toward eyes) with a sleek low profile.
    const Quat local_rot = FromEulerXYZ(-20.0f, sign * 62.0f, 0.0f);
    return MakeXrPose(world_pos, q * local_rot);
}

bool ComputeWristPanelVisibility(const XrPoseData& panel_pose, const XrPoseData& head_pose,
                                 bool prev_visible) noexcept {
    const Vec3 panel_p = VecFromXr(panel_pose.pos);
    const Vec3 head_p = VecFromXr(head_pose.pos);
    const Vec3 to_eye = head_p - panel_p;
    const float dist = Length(to_eye);
    if (dist < 0.16f || dist > 0.62f)
        return false;

    const Vec3 dir_to_eye = to_eye * (1.0f / dist);
    const Vec3 panel_normal = Normalize(Rotate(QuatFromXr(panel_pose.quat), Vec3{0.0f, 0.0f, 1.0f}));
    const Vec3 head_fwd = Normalize(Rotate(QuatFromXr(head_pose.quat), Vec3{0.0f, 0.0f, -1.0f}));

    const float facing_cos = Dot(panel_normal, dir_to_eye);
    const float gaze_cos = Dot(head_fwd, Vec3{-dir_to_eye.x, -dir_to_eye.y, -dir_to_eye.z});

    // Tight intentional cone (~35 deg trigger, ~47 deg release hysteresis) prevents accidental popups during play
    const float min_facing = prev_visible ? 0.68f : 0.82f;
    const float min_gaze = prev_visible ? 0.68f : 0.82f;
    return (facing_cos >= min_facing) && (gaze_cos >= min_gaze);
}

XrPoseData ComputeHandheldTabletPose(const XrPoseData& aim_pose, bool is_right_hand) noexcept {
    const Vec3 p = VecFromXr(aim_pose.pos);
    const Quat q = QuatFromXr(aim_pose.quat);
    // Anchored in aim_pose: place inner edge of the unified 46cm 16:9 panel right next to the holding hand!
    const float sign = is_right_hand ? -1.0f : 1.0f;
    const Vec3 local_off{sign * 0.24f, 0.065f, 0.02f};
    const Vec3 world_pos = p + Rotate(q, local_off);
    // Tilted 22 deg upward and 20 deg inward toward user's face like holding a handheld tablet
    const Quat local_rot = FromEulerXYZ(-22.0f, sign * 20.0f, 0.0f);
    return MakeXrPose(world_pos, q * local_rot);
}

XrPoseData SmoothXrPose(const XrPoseData& current, const XrPoseData& target,
                        float dt_seconds, float tau_seconds) noexcept {
    if (dt_seconds <= 0.0f || tau_seconds <= 1e-4f)
        return target;
    const float alpha = 1.0f - std::exp(-std::clamp(dt_seconds, 0.0f, 0.25f) / tau_seconds);

    const Vec3 p0 = VecFromXr(current.pos);
    const Vec3 p1 = VecFromXr(target.pos);
    const Vec3 p = p0 + (p1 - p0) * alpha;

    Quat q0 = QuatFromXr(current.quat);
    Quat q1 = QuatFromXr(target.quat);
    const float dot = q0.x * q1.x + q0.y * q1.y + q0.z * q1.z + q0.w * q1.w;
    if (dot < 0.0f) {
        q1 = Quat{-q1.x, -q1.y, -q1.z, -q1.w};
    }
    const Quat q = Normalize(Quat{
        q0.x + (q1.x - q0.x) * alpha,
        q0.y + (q1.y - q0.y) * alpha,
        q0.z + (q1.z - q0.z) * alpha,
        q0.w + (q1.w - q0.w) * alpha,
    });
    return MakeXrPose(p, q);
}

XrPoseData ComputeFloatingPanelPose(const XrPoseData& head_pose, float distance_m, float y_offset_m) noexcept {
    const Vec3 hp = VecFromXr(head_pose.pos);
    const Quat hq = QuatFromXr(head_pose.quat);
    Vec3 fwd = Rotate(hq, Vec3{0.0f, 0.0f, -1.0f});
    fwd.y = 0.0f;
    const float fl = Length(fwd);
    if (fl > 1e-4f)
        fwd = fwd * (1.0f / fl);
    else
        fwd = Vec3{0.0f, 0.0f, -1.0f};

    const Vec3 pos{hp.x + fwd.x * distance_m, hp.y + y_offset_m, hp.z + fwd.z * distance_m};
    // Panel +Z faces back toward the HMD (-fwd)
    const float yaw = std::atan2(-fwd.x, -fwd.z);
    const Quat rot = FromAxisAngle(Vec3{0.0f, 1.0f, 0.0f}, yaw);
    return MakeXrPose(pos, rot);
}

bool IntersectRayQuad(const Vec3& ray_origin, const Vec3& ray_dir,
                      const XrPoseData& quad_pose, float quad_width_m, float quad_height_m,
                      float& out_u, float& out_v, float& out_dist,
                      float max_dist_m) noexcept {
    if (quad_width_m <= 1e-4f || quad_height_m <= 1e-4f)
        return false;
    const Vec3 qp = VecFromXr(quad_pose.pos);
    const Quat qq = QuatFromXr(quad_pose.quat);
    const Quat q_inv = Conjugate(qq);

    const Vec3 local_orig = Rotate(q_inv, ray_origin - qp);
    const Vec3 local_dir = Rotate(q_inv, ray_dir);
    if (std::abs(local_dir.z) < 1e-5f)
        return false;

    const float t = -local_orig.z / local_dir.z;
    if (t <= 0.005f || t > max_dist_m)
        return false;

    const float hit_x = local_orig.x + local_dir.x * t;
    const float hit_y = local_orig.y + local_dir.y * t;
    const float half_w = quad_width_m * 0.5f;
    const float half_h = quad_height_m * 0.5f;
    if (hit_x < -half_w || hit_x > half_w || hit_y < -half_h || hit_y > half_h)
        return false;

    out_u = (hit_x + half_w) / quad_width_m;
    out_v = 1.0f - ((hit_y + half_h) / quad_height_m); // Top-down V (0 at top, 1 at bottom)
    out_dist = t;
    return true;
}

ColMajorMat4 BuildOpenXrProjectionD3d11(const XrFovData& fov, float near_z, float far_z) noexcept {
    const float tl = std::tan(fov.angle_left);
    const float tr = std::tan(fov.angle_right);
    const float tu = std::tan(fov.angle_up);
    const float td = std::tan(fov.angle_down);
    const float w = std::max(tr - tl, 1e-4f);
    const float h = std::max(tu - td, 1e-4f);
    const float nz = std::max(near_z, 0.005f);
    const float fz = std::max(far_z, nz + 1.0f);

    ColMajorMat4 p{};
    // Right-handed (-Z forward), D3D11 NDC Z in [0, 1]
    p.m[0] = 2.0f / w;
    p.m[5] = 2.0f / h;
    p.m[8] = (tr + tl) / w;
    p.m[9] = (tu + td) / h;
    p.m[10] = -fz / (fz - nz);
    p.m[11] = -1.0f;
    p.m[14] = -(fz * nz) / (fz - nz);
    return p;
}

ColMajorMat4 BuildOpenXrViewMatrix(const XrPoseData& eye_pose) noexcept {
    const Vec3 p = VecFromXr(eye_pose.pos);
    const Quat q_inv = Conjugate(QuatFromXr(eye_pose.quat));
    const Vec3 rx = Rotate(q_inv, Vec3{1.0f, 0.0f, 0.0f});
    const Vec3 ry = Rotate(q_inv, Vec3{0.0f, 1.0f, 0.0f});
    const Vec3 rz = Rotate(q_inv, Vec3{0.0f, 0.0f, 1.0f});
    const Vec3 t = Rotate(q_inv, Vec3{-p.x, -p.y, -p.z});

    ColMajorMat4 v{};
    v.m[0] = rx.x; v.m[1] = rx.y; v.m[2] = rx.z; v.m[3] = 0.0f;
    v.m[4] = ry.x; v.m[5] = ry.y; v.m[6] = ry.z; v.m[7] = 0.0f;
    v.m[8] = rz.x; v.m[9] = rz.y; v.m[10] = rz.z; v.m[11] = 0.0f;
    v.m[12] = t.x; v.m[13] = t.y; v.m[14] = t.z; v.m[15] = 1.0f;
    return v;
}

ColMajorMat4 BuildOpenXrModelMatrix(const XrPoseData& pose, float sx, float sy, float sz) noexcept {
    const Vec3 p = VecFromXr(pose.pos);
    const Quat q = QuatFromXr(pose.quat);
    const Vec3 ax = Rotate(q, Vec3{sx, 0.0f, 0.0f});
    const Vec3 ay = Rotate(q, Vec3{0.0f, sy, 0.0f});
    const Vec3 az = Rotate(q, Vec3{0.0f, 0.0f, sz});

    ColMajorMat4 m{};
    m.m[0] = ax.x; m.m[1] = ax.y; m.m[2] = ax.z; m.m[3] = 0.0f;
    m.m[4] = ay.x; m.m[5] = ay.y; m.m[6] = ay.z; m.m[7] = 0.0f;
    m.m[8] = az.x; m.m[9] = az.y; m.m[10] = az.z; m.m[11] = 0.0f;
    m.m[12] = p.x; m.m[13] = p.y; m.m[14] = p.z; m.m[15] = 1.0f;
    return m;
}

ColMajorMat4 MultiplyColMajorMat4(const ColMajorMat4& a, const ColMajorMat4& b) noexcept {
    ColMajorMat4 r{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k)
                s += a.m[k * 4 + row] * b.m[col * 4 + k];
            r.m[col * 4 + row] = s;
        }
    }
    return r;
}

} // namespace hksr::vr
