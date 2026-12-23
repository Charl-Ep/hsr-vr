#include "Dx11FrameTransport.hpp"
#include "SharedTexturePool.hpp"

#include <hksr_vr/BlitShader.hpp>
#include <hksr_vr/GamepadMapper.hpp>
#include <hksr_vr/SettingsStore.hpp>
#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/SpatialInteractionState.hpp>
#include <hksr_vr/SpatialUiMath.hpp>
#include <hksr_vr/VirtualMouseState.hpp>
#include <hksr_vr/VrMath.hpp>
#include <hksr_vr/VrPresets.hpp>

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

namespace {

using namespace hksr::vr;

constexpr float kPi = 3.14159265358979323846f;
constexpr float kEps = 1e-4f;

void Check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

bool Near(float a, float b, float eps = kEps) {
    return std::abs(a - b) <= eps;
}

bool NearVec(const Vec3& a, const Vec3& b, float eps = kEps) {
    return Near(a.x, b.x, eps) && Near(a.y, b.y, eps) && Near(a.z, b.z, eps);
}

void TestRhToLhConversion() {
    XrPoseData xr{};
    xr.pos[0] = 1.0f;
    xr.pos[1] = 2.0f;
    xr.pos[2] = -3.0f;
    const float half = (kPi * 0.5f) * 0.5f;
    xr.quat[1] = std::sin(half);
    xr.quat[3] = std::cos(half);

    const UnityPose u = XrPoseToUnity(xr);
    Check(NearVec(u.pos, {1.0f, 2.0f, 3.0f}), "pos Z negated RH->LH");

    const Vec3 fwd = Rotate(u.rot, {0.0f, 0.0f, 1.0f});
    Check(NearVec(fwd, {-1.0f, 0.0f, 0.0f}), "RH +90 yaw (look left) -> LH forward points -X");

    XrPoseData xr_up{};
    const float h_up = (kPi / 6.0f) * 0.5f;
    xr_up.quat[0] = std::sin(h_up);
    xr_up.quat[3] = std::cos(h_up);
    const UnityPose u_up = XrPoseToUnity(xr_up);
    const Vec3 fwd_up = Rotate(u_up.rot, {0.0f, 0.0f, 1.0f});
    Check(fwd_up.y > 0.49f && Near(fwd_up.y, 0.5f, 1e-3f), "RH +30 pitch (look up) -> LH forward +Y");
}

void TestAsymmetricProjectionCorners() {
    XrFovData fov{};
    fov.angle_left = -0.95f;
    fov.angle_right = 0.75f;
    fov.angle_up = 0.80f;
    fov.angle_down = -0.85f;
    const float n = 0.05f;
    const float f = 1000.0f;

    const UnityMatrix4x4 p = BuildUnityAsymmetricProjection(fov, n, f);

    auto project = [&](float x, float y, float z, float& nx, float& ny, float& nz) {
        const float cx = p.m[0] * x + p.m[4] * y + p.m[8] * z + p.m[12];
        const float cy = p.m[1] * x + p.m[5] * y + p.m[9] * z + p.m[13];
        const float cz = p.m[2] * x + p.m[6] * y + p.m[10] * z + p.m[14];
        const float cw = p.m[3] * x + p.m[7] * y + p.m[11] * z + p.m[15];
        nx = cx / cw;
        ny = cy / cw;
        nz = cz / cw;
    };

    float nx = 0, ny = 0, nz = 0;
    project(std::tan(fov.angle_left) * n, std::tan(fov.angle_down) * n, -n, nx, ny, nz);
    Check(Near(nx, -1.0f) && Near(ny, -1.0f) && Near(nz, -1.0f), "near-left-bottom corner maps to (-1,-1,-1)");

    project(std::tan(fov.angle_right) * f, std::tan(fov.angle_up) * f, -f, nx, ny, nz);
    Check(Near(nx, 1.0f, 1e-3f) && Near(ny, 1.0f, 1e-3f) && Near(nz, 1.0f, 1e-3f),
          "far-right-top corner maps to (+1,+1,+1)");
}

void TestThreeAnchorModesAndFreeEntry() {
    AnchorSolverState state{};
    AnchorInput in{};
    Check(in.mode == AnchorMode::PosFullRot, "Default AnchorMode is PosFullRot");
    in.native_cam.pos = {10.0f, 2.0f, 5.0f};
    const Quat q_yaw = QuatFromYawY(kPi * 0.5f);
    const Quat q_pitch = {std::sin((kPi / 6.0f) * 0.5f), 0.0f, 0.0f, std::cos((kPi / 6.0f) * 0.5f)};
    in.native_cam.rot = Normalize(Multiply(q_yaw, q_pitch));
    in.world_scale = 1.0f;
    in.hmd_head = {{0.0f, 1.5f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    in.hmd_eye[0] = {{-0.032f, 1.5f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    in.hmd_eye[1] = {{0.032f, 1.5f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    in.hmd_fov[0] = {-0.785398f, 0.785398f, 0.785398f, -0.785398f};
    in.hmd_fov[1] = in.hmd_fov[0];

    in.mode = AnchorMode::PosFullRot;
    const auto r0 = SolveStereoEyes(state, in);
    Check(NearVec(r0.anchor.pos, in.native_cam.pos), "Mode 0 (PosFullRot) keeps native pos");
    Check(Rotate(r0.anchor.rot, {0.0f, 0.0f, 1.0f}).y < -0.45f, "Mode 0 preserves native downward pitch");
    Check(Near(Length(r0.eye[1].pos - r0.eye[0].pos), 0.064f), "Mode 0 preserves 64mm IPD");

    in.mode = AnchorMode::PosYaw;
    const auto r1 = SolveStereoEyes(state, in);
    Check(NearVec(r1.anchor.pos, in.native_cam.pos), "Mode 1 (PosYaw) keeps native pos");
    Check(Near(Rotate(r1.anchor.rot, {0.0f, 1.0f, 0.0f}).y, 1.0f), "Mode 1 stays level");
    Check(Near(Length(r1.eye[1].pos - r1.eye[0].pos), 0.064f), "Mode 1 preserves 64mm IPD");

    in.mode = AnchorMode::Free;
    in.native_cam.pos = {99.0f, 50.0f, -20.0f};
    const auto r2_enter = SolveStereoEyes(state, in);
    Check(NearVec(r2_enter.anchor.pos, r1.anchor.pos, 1e-3f), "Mode 2 (Free) snapshots previous camera pos");
    Check(Near(Rotate(r2_enter.anchor.rot, {0.0f, 1.0f, 0.0f}).y, 1.0f), "Mode 2 enforces vertical Y axis");

    in.native_cam.pos = {200.0f, 80.0f, -60.0f};
    const auto r2_hold = SolveStereoEyes(state, in);
    Check(NearVec(r2_hold.anchor.pos, r2_enter.anchor.pos, 1e-3f), "Mode 2 holds fixed anchor");

    in.free_reset_counter = 1;
    const auto r2_reset = SolveStereoEyes(state, in);
    Check(NearVec(r2_reset.anchor.pos, {200.0f, 80.0f, -60.0f}), "Mode 2 explicit reset snaps to native pos");

    AnchorSolverState st2{};
    AnchorInput in2 = in;
    in2.mode = AnchorMode::PosFullRot;
    in2.native_cam.pos = {3.0f, 1.5f, -2.0f};
    in2.world_scale = 1.6f;
    in2.vr_cam_offset = {0.4f, -0.2f, 0.7f};
    in2.vr_cam_yaw_offset = 0.35f;
    in2.hmd_head.pos[0] = 0.25f; in2.hmd_head.pos[1] = 0.10f; in2.hmd_head.pos[2] = -0.30f;
    in2.hmd_eye[0].pos[0] = 0.25f - 0.032f; in2.hmd_eye[0].pos[1] = 0.10f; in2.hmd_eye[0].pos[2] = -0.30f;
    in2.hmd_eye[1].pos[0] = 0.25f + 0.032f; in2.hmd_eye[1].pos[1] = 0.10f; in2.hmd_eye[1].pos[2] = -0.30f;
    const auto before_free = SolveStereoEyes(st2, in2);
    const Vec3 head_before = (before_free.eye[0].pos + before_free.eye[1].pos) * 0.5f;
    float yaw_before = 0.0f;
    TryExtractYawY(before_free.eye[0].rot, yaw_before);

    in2.mode = AnchorMode::Free;
    const auto after_free = SolveStereoEyes(st2, in2);
    const Vec3 head_after = (after_free.eye[0].pos + after_free.eye[1].pos) * 0.5f;
    float yaw_after = 0.0f;
    TryExtractYawY(after_free.eye[0].rot, yaw_after);
    Check(NearVec(head_after, head_before, 1e-3f), "Tilted PosFullRot -> Free preserves 3D head pos");
    Check(Near(std::sin(yaw_after - yaw_before), 0.0f, 1e-3f) &&
              Near(std::cos(yaw_after - yaw_before), 1.0f, 1e-3f),
          "Tilted PosFullRot -> Free preserves horizontal yaw");
}

void TestSharedProtocolV16AndConcurrentSeqlock() {
    SharedStateRegion a, b;
    std::string err;
    constexpr wchar_t kTestShm[] = L"Local\\HksrVrSharedState_UnitTest_v16";
    Check(a.OpenOrCreate(&err, kTestShm), "SharedStateRegion A open (v16)");
    Check(b.OpenOrCreate(&err, kTestShm), "SharedStateRegion B open (v16)");
    Check(a.SessionEpoch() != 0 && a.SessionEpoch() == b.SessionEpoch(), "SessionEpoch matches across peers");

    // Consumer 3-slot lock round-trip & RAII unlock
    Check(a.GetConsumerLockedSlot(kSharedEyeLeft) == kUnlockedSlot, "Initial consumer slot unlocked");
    {
        ScopedConsumerSlotLock lk(b, kSharedEyeLeft, 2u);
        Check(a.GetConsumerLockedSlot(kSharedEyeLeft) == 2u, "ScopedConsumerSlotLock publishes locked slot 2");
    }
    Check(a.GetConsumerLockedSlot(kSharedEyeLeft) == kUnlockedSlot, "ScopedConsumerSlotLock unlocks on destruction");

    BridgeToGamePayload bp{};
    bp.bridge_pid = 12345;
    bp.tracking_session_epoch = 7;
    bp.openxr_session_running = 1;
    bp.anchor_mode = static_cast<std::uint32_t>(AnchorMode::PosYaw);
    bp.eye_width = 2064;
    bp.eye_height = 2272;
    bp.vr_res_tier_scale = 1.0f;
    bp.hud_visible = 0;
    bp.user_eye_height_m = 1.64f;
    bp.world_scale = 0.85f;
    bp.scale_mode = static_cast<std::uint32_t>(ScaleMode::AutoCharacterOnce);
    bp.disable_capsule_ao = 1;
    bp.disable_close_dither = 1;
    bp.temporal_mode = static_cast<std::uint32_t>(TemporalMode::SpatialOnly);
    bp.vr_cam_offset[0] = 0.25f;
    bp.vr_cam_offset[1] = -0.10f;
    bp.vr_cam_offset[2] = 0.75f;
    bp.vr_cam_yaw_offset = 0.42f;
    bp.request_mouse_mode = 1;
    bp.mouse_u = 0.25f;
    bp.mouse_v = 0.75f;
    bp.mouse_buttons = 1;
    bp.mouse_scroll_step = -3;
    bp.mouse_seq = 17;
    bp.eye_pose[0] = {{-0.032f, 0.01f, -0.02f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    bp.eye_pose[1] = {{0.032f, 0.01f, -0.02f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    bp.eye_fov[0] = {-0.9425f, 0.6981f, 0.7679f, -0.8203f};
    bp.eye_fov[1] = {-0.6981f, 0.9425f, 0.7679f, -0.8203f};
    bp.fp_enabled = 1u;
    bp.fp_sub_mode = static_cast<std::uint32_t>(FpSubMode::FollowHead6Dof);
    bp.fp_head_hide_mode = static_cast<std::uint32_t>(FpHeadHideMode::HideFace);
    bp.fp_eye_forward_m = 0.095f;
    bp.fp_eye_up_m = 0.072f;
    a.WriteBridge(bp);

    GameToBridgePayload gp{};
    gp.game_pid = 67890;
    gp.game_ready = 1;
    gp.textures_ready = 1;
    gp.texture_generation = 2;
    gp.published_pair_id = 42;
    gp.published_unity_frame = 1001;
    gp.published_pose_seq = 777;
    gp.published_eye_slot[0] = 1;
    gp.published_eye_slot[1] = 2;
    gp.eye_has_frame[0] = 1;
    gp.eye_has_frame[1] = 1;
    gp.eye_width[0] = 2064;
    gp.eye_height[0] = 2272;
    gp.eye_width[1] = 2064;
    gp.eye_height[1] = 2272;
    gp.flip_y = 3;
    gp.hud.ready = 1;
    gp.hud.slot = 1;
    gp.hud.width = 2064;
    gp.hud.height = 2272;
    gp.hud.flip_y = 1;
    gp.hud.true_alpha = 1;
    gp.effective_world_scale = 0.85f;
    gp.character_eye_height_m = 1.24f;
    gp.has_character_height = 1;
    gp.fence_supported = 1;
    gp.fence_value = 99;
    gp.fence_handle_raw = 0x1234ull;
    gp.active_temporal_mode = 2;
    gp.cam_prev_vp_isolated = 1;
    gp.dither_suppressed = 1;
    gp.mouse_lease_active = 1;
    gp.game_hwnd_foreground = 1;
    gp.fp_active = 1;
    gp.fp_head_hidden = 1;
    gp.fp_over_limit = 1;
    gp.game_language = static_cast<std::uint32_t>(UiLanguage::Ja);
    gp.rendered_eye_fov[0] = bp.eye_fov[0];
    gp.rendered_eye_fov[1] = bp.eye_fov[1];
    strcpy_s(gp.status_text, "B2 Stereo + Quad HUD v16 OK");
    b.WriteGame(gp);

    BridgeToGamePayload bp_out{};
    Check(b.ReadBridge(bp_out), "ReadBridge succeeds after WriteGame");
    Check(bp_out.bridge_pid == 12345 && bp_out.tracking_session_epoch == 7 &&
              bp_out.openxr_session_running == 1 && bp_out.hud_visible == 0 &&
              bp_out.anchor_mode == 1 && bp_out.eye_width == 2064 && bp_out.eye_height == 2272 &&
              bp_out.disable_capsule_ao == 1 && bp_out.disable_close_dither == 1 &&
              bp_out.temporal_mode == static_cast<std::uint32_t>(TemporalMode::SpatialOnly) &&
              Near(bp_out.world_scale, 0.85f) &&
              bp_out.scale_mode == static_cast<std::uint32_t>(ScaleMode::AutoCharacterOnce) &&
              Near(bp_out.vr_cam_offset[0], 0.25f) && Near(bp_out.vr_cam_yaw_offset, 0.42f) &&
              bp_out.request_mouse_mode == 1 && bp_out.mouse_scroll_step == -3 && bp_out.mouse_seq == 17 &&
              bp_out.fp_enabled == 1u &&
              bp_out.fp_sub_mode == static_cast<std::uint32_t>(FpSubMode::FollowHead6Dof) &&
              Near(bp_out.fp_eye_up_m, 0.072f),
          "BridgeToGamePayload v17 full round-trip matches");

    GameToBridgePayload gp_out{};
    Check(a.ReadGame(gp_out), "ReadGame succeeds");
    Check(gp_out.game_pid == 67890 && gp_out.published_pair_id == 42 &&
              gp_out.hud.true_alpha == 1 && gp_out.fence_value == 99 &&
              gp_out.fp_active == 1 && gp_out.fp_over_limit == 1 &&
              gp_out.game_language == static_cast<std::uint32_t>(UiLanguage::Ja) &&
              std::strcmp(gp_out.status_text, "B2 Stereo + Quad HUD v16 OK") == 0,
          "GameToBridgePayload v17 full round-trip matches");

    // Odd seqlock recovery test
    HANDLE hmap = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kTestShm);
    Check(hmap != nullptr, "OpenFileMappingW for seqlock recovery test");
    auto* raw_view = static_cast<SharedMemoryLayout*>(
        MapViewOfFile(hmap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedMemoryLayout)));
    Check(raw_view != nullptr, "MapViewOfFile for seqlock recovery test");
    raw_view->bridge_seq.store(7u, std::memory_order_release);
    UnmapViewOfFile(raw_view);
    CloseHandle(hmap);

    Check(!b.ReadBridge(bp_out), "ReadBridge rejects odd torn seqlock");
    bp.bridge_pid = 54321;
    a.WriteBridge(bp);
    Check(b.ReadBridge(bp_out) && bp_out.bridge_pid == 54321,
          "WriteBridge normalizes odd seqlock counter cleanly");

    // Concurrent multi-thread atomic-word seqlock stress test (0 torn reads!)
    std::atomic<bool> stop{false};
    std::atomic<std::uint64_t> torn_count{0};
    std::atomic<std::uint64_t> ok_reads{0};
    std::thread writer([&]() {
        for (std::uint64_t i = 1; i <= 25000u; ++i) {
            BridgeToGamePayload p{};
            p.bridge_pid = static_cast<std::uint32_t>(i);
            p.hmd_pose_seq = i;
            p.eye_width = static_cast<std::uint32_t>(i ^ 0x5A5Au);
            p.fp_eye_up_m = static_cast<float>(i & 0xFFu) * 0.001f;
            a.WriteBridge(p);
        }
        stop.store(true, std::memory_order_release);
    });
    auto reader_fn = [&]() {
        BridgeToGamePayload r{};
        while (!stop.load(std::memory_order_acquire)) {
            if (b.ReadBridge(r)) {
                const std::uint64_t seq = r.hmd_pose_seq;
                const bool consistent = (r.bridge_pid == static_cast<std::uint32_t>(seq)) &&
                                        (r.eye_width == static_cast<std::uint32_t>(seq ^ 0x5A5Au)) &&
                                        Near(r.fp_eye_up_m, static_cast<float>(seq & 0xFFu) * 0.001f, 1e-6f);
                if (!consistent && seq != 0u)
                    torn_count.fetch_add(1u, std::memory_order_relaxed);
                else
                    ok_reads.fetch_add(1u, std::memory_order_relaxed);
            }
        }
    };
    std::thread r1(reader_fn);
    std::thread r2(reader_fn);
    writer.join();
    r1.join();
    r2.join();
    Check(torn_count.load() == 0u && ok_reads.load() > 100u,
          "Concurrent atomic-word seqlock produces zero torn payloads under contention");
}

void TestThreeSlotWriteSelection() {
    // Exhaustive check of 3-slot isolation invariant: for every (cursor, pub, has_pub, locked),
    // SelectNextWriteSlot returns a valid slot in [0..2] that NEVER collides with published or consumer-locked!
    for (std::uint32_t cursor = 0; cursor < 3u; ++cursor) {
        for (std::uint32_t pub = 0; pub < 3u; ++pub) {
            for (int has_pub = 0; has_pub <= 1; ++has_pub) {
                const std::uint32_t locks[] = {0u, 1u, 2u, kUnlockedSlot};
                for (std::uint32_t locked : locks) {
                    const std::uint32_t chosen =
                        plugin::SharedTexturePool::SelectNextWriteSlot(cursor, pub, has_pub != 0, locked);
                    Check(chosen < kSharedTextureSlots, "Chosen slot in [0,2]");
                    if (has_pub != 0)
                        Check(chosen != pub, "Chosen write slot never overwrites currently published slot");
                    if (locked < kSharedTextureSlots)
                        Check(chosen != locked, "Chosen write slot never overwrites consumer-locked slot");
                }
            }
        }
    }
}

void TestVrTierResolution() {
    const float tiers[] = {0.60f, 0.75f, 0.85f, 1.00f, 1.15f, 1.30f};
    for (float s : tiers) {
        std::uint32_t w = 0, h = 0;
        ComputeVrTierResolution(2064, 2272, s, w, h);
        Check((w & 1u) == 0u && (h & 1u) == 0u, "VR tier dims even for HSR CRP");
        Check(w >= 256u && h >= 256u && w <= 4096u && h <= 4096u, "VR tier dims within bounds");
    }
    std::uint32_t w1 = 0, h1 = 0, w2 = 0, h2 = 0, w4 = 0, h4 = 0;
    ComputeVrTierResolution(2064, 2272, 1.00f, w1, h1);
    Check(w1 == 2064u && h1 == 2272u, "1.00x tier matches exact Quest 3 recommended 2064x2272");
    ComputeVrTierResolution(2064, 2272, 2.00f, w2, h2);
    Check(w2 == 4128u && h2 == 4544u, "2.00x tier computes 4128x4544");
    ComputeVrTierResolution(2064, 2272, 4.00f, w4, h4);
    Check(w4 == 8256u && h4 == 9088u, "4.00x tier computes 8256x9088");

    std::uint32_t wc = 0, hc = 0;
    ComputeVrTierResolution(2064, 2272, 1.00f, wc, hc, 256u, 2064u, 2272u);
    Check(wc == 2064u && hc == 2272u, "Independent per-axis max_w/max_h preserves 2064x2272");
}

void TestHeightScaleAndIpdCoupling() {
    const float s_girl = ComputeHeightMappedScale(1.24f, 1.60f);
    Check(Near(s_girl, 1.60f / 1.24f, 1e-4f), "Girl eye height 1.24m with 1.60m user -> 1.29x world scale");
    Check(Near(ComputeHeightMappedScale(6.00f, 1.50f), 0.30f), "Min world scale clamp 0.30");
    Check(Near(ComputeHeightMappedScale(0.40f, 1.80f), 3.00f), "Max world scale clamp 3.00");
    Check(Near(ComputeHeightMappedScale(0.0f, 1.60f), 1.0f), "Invalid target falls back to 1.0");

    XrPoseData l{{-0.032f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    XrPoseData r{{0.032f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    Check(Near(ComputePhysicalIpdMeters(l, r), 0.064f), "Physical IPD = 64mm");

    AnchorSolverState state{};
    AnchorInput in{};
    in.mode = AnchorMode::PosYaw;
    in.world_scale = s_girl;
    in.hmd_head = {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    in.hmd_eye[0] = l;
    in.hmd_eye[1] = r;
    const auto solved = SolveStereoEyes(state, in);
    Check(Near(Length(solved.eye[1].pos - solved.eye[0].pos), 0.064f / s_girl, 1e-4f),
          "Virtual game IPD equals physical_ipd / world_scale");
}

void TestSimulatedHmdViews() {
    SimulatedHmdInput sim{};
    sim.ipd_mm = 64.0f;
    const SimulatedHmdViews v0 = BuildSimulatedHmdViews(sim);
    Check(Near(ComputePhysicalIpdMeters(v0.eye[0], v0.eye[1]), 0.064f), "Simulated neutral IPD = 64mm");
    Check(v0.eye[0].pos[0] < -0.031f && v0.eye[1].pos[0] > 0.031f, "Left eye -X, Right eye +X");
    Check(Near(v0.fov[0].angle_left, -v0.fov[1].angle_right) &&
              Near(v0.fov[0].angle_right, -v0.fov[1].angle_left),
          "Simulated Quest 3 asymmetric FOVs mirror cleanly");

    sim.yaw_rad = kPi * 0.5f;
    const SimulatedHmdViews v_left = BuildSimulatedHmdViews(sim);
    const UnityPose u_head = XrPoseToUnity(v_left.head);
    const UnityPose u_l = XrPoseToUnity(v_left.eye[0]);
    const UnityPose u_r = XrPoseToUnity(v_left.eye[1]);
    Check(NearVec(Rotate(u_head.rot, {0.0f, 0.0f, 1.0f}), {-1.0f, 0.0f, 0.0f}),
          "Simulated +90 RH yaw faces -X in Unity LH");
    Check(Near(u_r.pos.z - u_l.pos.z, 0.064f), "Simulated +90 yaw places right eye +64mm along +Z");
}

void TestGamepadMapperAndFixes() {
    float ox = 1.0f, oy = 1.0f;
    ApplyRadialDeadzone(0.05f, 0.05f, 0.12f, ox, oy);
    Check(Near(ox, 0.0f) && Near(oy, 0.0f), "Inside radial deadzone outputs 0");
    ApplyRadialDeadzone(0.0f, 1.0f, 0.12f, ox, oy);
    Check(Near(ox, 0.0f) && Near(oy, 1.0f), "Full stick up outputs +1.0");
    Check(FloatToThumbShort(1.0f) == 32767 && FloatToThumbShort(-1.0f) == -32768, "Thumbstick float->int16");
    Check(FloatToTriggerByte(0.03f, 0.04f) == 0 && FloatToTriggerByte(1.0f, 0.04f) == 255, "Trigger deadzone");

    VrGamepadMapper mapper;
    GamepadMapperConfig cfg{};
    cfg.layout = GamepadLayout::StandardMenuDpad;

    VrControllerSnapshot s{};
    s.left_active = true;
    s.right_active = true;
    s.btn_a = true;
    s.btn_x = true;
    s.left_trigger = 1.0f;
    s.right_trigger = 0.52f;
    s.left_grip = 0.60f;
    s.right_grip = 0.20f;
    s.left_stick_x = 1.0f;
    auto out = mapper.Update(s, cfg, 100);
    Check((out.report.buttons & (kXboxA | kXboxX | kXboxLeftShoulder)) == (kXboxA | kXboxX | kXboxLeftShoulder),
          "Standard layout maps A, X, and Left Grip->LB");
    Check((out.report.buttons & kXboxRightShoulder) == 0, "Right Grip below threshold stays off");

    // Menu short tap -> Start pulse
    s = {};
    s.left_active = true;
    s.right_active = true;
    s.btn_menu = true;
    (void)mapper.Update(s, cfg, 1000);
    s.btn_menu = false;
    out = mapper.Update(s, cfg, 1150);
    Check((out.report.buttons & kXboxStart) != 0, "Short tap on Menu triggers Start pulse");
    out = mapper.Update(s, cfg, 1300);
    Check((out.report.buttons & kXboxStart) == 0, "Start pulse expires cleanly");

    // A33: Left controller tracking loss while Menu held must cancel Menu (zero ghost Start pulse!)
    s = {};
    s.left_active = true;
    s.right_active = true;
    s.btn_menu = true;
    (void)mapper.Update(s, cfg, 1500);
    s.left_active = false;
    s.btn_menu = false;
    out = mapper.Update(s, cfg, 1550);
    Check((out.report.buttons & (kXboxStart | kXboxBack)) == 0,
          "A33: Left controller loss while Menu held emits zero ghost Start/Back pulse");

    // A32: Dual-stick click chord (L3+R3 >= 650ms) suppresses staggered release until BOTH sticks released!
    mapper.Reset();
    s = {};
    s.left_active = true;
    s.right_active = true;
    s.left_stick_click = true;
    s.right_stick_click = true;
    (void)mapper.Update(s, cfg, 5000);
    out = mapper.Update(s, cfg, 5700);
    Check(out.recenter_requested && (out.report.buttons & (kXboxLeftThumb | kXboxRightThumb)) == 0,
          "A32: Recenter chord fires at 650ms and suppresses L3/R3");
    // Release L3 first while R3 is still held -> R3 MUST remain suppressed!
    s.left_stick_click = false;
    out = mapper.Update(s, cfg, 5750);
    Check((out.report.buttons & (kXboxLeftThumb | kXboxRightThumb)) == 0,
          "A32: Staggered release keeps remaining R3 suppressed until both sticks are released");
    // Release both, then click R3 freshly -> R3 works again!
    s.right_stick_click = false;
    (void)mapper.Update(s, cfg, 5800);
    s.right_stick_click = true;
    out = mapper.Update(s, cfg, 5850);
    Check((out.report.buttons & kXboxRightThumb) != 0,
          "A32: Fresh R3 click works normally after both sticks released");

    // A31: ThumbTiltDpad opposing D-pad sanitization & Menu+RightStick priority
    mapper.Reset();
    cfg.layout = GamepadLayout::ThumbTiltDpad;
    s = {};
    s.left_active = true;
    s.right_active = true;
    s.right_pose_valid = true;
    s.right_thumbrest_touch = true;
    s.right_grip_quat[3] = 1.0f;
    (void)mapper.Update(s, cfg, 6100);
    const float h25 = (25.0f * kPi / 180.0f) * 0.5f;
    s.right_grip_quat[0] = std::sin(h25);
    s.right_grip_quat[3] = std::cos(h25);
    out = mapper.Update(s, cfg, 6150);
    Check((out.report.buttons & kXboxDpadUp) != 0 && out.tilt_dpad_edge,
          "ThumbTiltDpad +25 deg pitch triggers D-Pad Up");
    // Hold Menu + Right Stick Down simultaneously -> Menu+RS takes priority, zero Up+Down opposing conflict!
    s.btn_menu = true;
    s.right_stick_y = -0.95f;
    out = mapper.Update(s, cfg, 6200);
    Check((out.report.buttons & kXboxDpadDown) != 0 && (out.report.buttons & kXboxDpadUp) == 0,
          "A31: Menu+RightStick takes priority over ThumbTiltDpad with zero opposing Up+Down bits");
}

void TestSpatialInteractionStateFixes() {
    SpatialInteractionState state;
    VrSettings cfg{};
    std::uint32_t recenter = 0;
    std::uint32_t free_reset = 0;

    auto make_base_input = [&]() {
        SpatialFrameInput in{};
        in.dt_seconds = 0.016f;
        in.now_ms = 1000;
        in.head_valid = true;
        in.head_pose = {{0.0f, 1.60f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
        in.hand[0].active = true;
        in.hand[0].grip_valid = true;
        in.hand[0].aim_valid = true;
        in.hand[0].grip_pose = {{-0.25f, 1.35f, -0.35f}, {0.0f, 0.0f, 0.0f, 1.0f}};
        in.hand[0].aim_pose = in.hand[0].grip_pose;
        in.hand[1].active = true;
        in.hand[1].grip_valid = true;
        in.hand[1].aim_valid = true;
        in.hand[1].grip_pose = {{0.25f, 1.35f, -0.35f}, {0.0f, 0.0f, 0.0f, 1.0f}};
        in.hand[1].aim_pose = in.hand[1].grip_pose;
        in.game_connected = true;
        in.game.hud.ready = 1u;
        in.game.hud.width = 1920u;
        in.game.hud.height = 1080u;
        in.hud_renderable = false;
        return in;
    };

    // 1. Default mode is GameControl (hud_visible=true). Aim right hand at left-hand tablet with hud_renderable=false.
    cfg.mouse_always_on = true;
    SpatialFrameInput in = make_base_input();
    SpatialFrameOutput out = state.Update(in, cfg, recenter, free_reset);
    Check(out.mode == VrInteractMode::GameControl && out.hud_visible && out.panel_pose_valid,
          "M14: Default GameControl sets hud_visible=true and computes tablet pose");

    // Place right aim 0.25m in front of the tablet facing straight into its center
    const Vec3 panel_pos{out.panel_pose.pos[0], out.panel_pose.pos[1], out.panel_pose.pos[2]};
    const Quat panel_q{out.panel_pose.quat[0], out.panel_pose.quat[1], out.panel_pose.quat[2], out.panel_pose.quat[3]};
    const Vec3 panel_normal = Rotate(panel_q, {0.0f, 0.0f, 1.0f});
    in.now_ms = 1016;
    in.hand[1].aim_pose.pos[0] = panel_pos.x + panel_normal.x * 0.25f;
    in.hand[1].aim_pose.pos[1] = panel_pos.y + panel_normal.y * 0.25f;
    in.hand[1].aim_pose.pos[2] = panel_pos.z + panel_normal.z * 0.25f;
    // OpenXR aim ray is -Z -> align aim quat with panel_q so -Z points directly along -panel_normal into panel!
    in.hand[1].aim_pose.quat[0] = panel_q.x;
    in.hand[1].aim_pose.quat[1] = panel_q.y;
    in.hand[1].aim_pose.quat[2] = panel_q.z;
    in.hand[1].aim_pose.quat[3] = panel_q.w;
    in.hand[1].trigger = 0.9f;

    // With hud_renderable=false, mouse must not activate.
    in.hud_renderable = false;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(!out.near_mouse_active && !out.request_mouse_mode && out.mouse_buttons == 0u,
          "H6: Near-range mouse stays inactive when HUD texture is not renderable");

    // With hud_renderable=true, mouse activates cleanly (after trigger release-to-rearm!)
    in.hud_renderable = true;
    in.hand[1].trigger = 0.0f;
    in.now_ms = 1032;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(out.near_mouse_active && out.request_mouse_mode,
          "H6: Near-range mouse activates cleanly once HUD is renderable");

    // 2. Click left wrist Game Panel button (nearest wrist = u=0.83 on left hand) to toggle OFF -> enters ViewControl!
    in.hand[0].grip_pose = {{0.0f, 1.45f, -0.35f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    in.hand[0].aim_pose = in.hand[0].grip_pose;
    in.now_ms = 1050;
    const XrPoseData wp0 = ComputeWristPanelPose(in.hand[0].grip_pose, false);
    const Quat wp0_q{wp0.quat[0], wp0.quat[1], wp0.quat[2], wp0.quat[3]};
    const Vec3 wp0_n = Rotate(wp0_q, {0.0f, 0.0f, 1.0f});
    const Vec3 wp0_right = Rotate(wp0_q, {1.0f, 0.0f, 0.0f});
    in.head_pose.pos[0] = wp0.pos[0] + wp0_n.x * 0.40f;
    in.head_pose.pos[1] = wp0.pos[1] + wp0_n.y * 0.40f;
    in.head_pose.pos[2] = wp0.pos[2] + wp0_n.z * 0.40f;
    in.head_pose.quat[0] = wp0_q.x;
    in.head_pose.quat[1] = wp0_q.y;
    in.head_pose.quat[2] = wp0_q.z;
    in.head_pose.quat[3] = wp0_q.w;
    // Aim right hand at Game Panel circle (u=0.83 on left forearm)
    const float w_game_x = (0.83f - 0.5f) * kWristStripW;
    in.hand[1].aim_pose.pos[0] = wp0.pos[0] + wp0_right.x * w_game_x + wp0_n.x * 0.20f;
    in.hand[1].aim_pose.pos[1] = wp0.pos[1] + wp0_right.y * w_game_x + wp0_n.y * 0.20f;
    in.hand[1].aim_pose.pos[2] = wp0.pos[2] + wp0_right.z * w_game_x + wp0_n.z * 0.20f;
    in.hand[1].aim_pose.quat[0] = wp0_q.x;
    in.hand[1].aim_pose.quat[1] = wp0_q.y;
    in.hand[1].aim_pose.quat[2] = wp0_q.z;
    in.hand[1].aim_pose.quat[3] = wp0_q.w;
    in.hand[1].trigger = 0.0f;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(out.wrist_vm[0].visible && out.wrist_vm[0].widgets.size() == 3u,
          "Wrist strip visible with 3 circular icon buttons");
    Check(out.wrist_vm[0].widgets[2].icon == UiIconKind::Gear &&
              out.wrist_vm[0].widgets[2].x0 < out.wrist_vm[0].widgets[0].x0,
          "Left forearm places Settings gear at farthest elbow end (u=0.17)");

    // Click Game Panel button -> toggles OFF into ViewControl!
    in.now_ms = 1066;
    in.hand[1].trigger = 0.9f;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(out.mode == VrInteractMode::ViewControl, "Wrist Game toggle off enters ViewControl mode");
    Check(!out.hud_visible && !out.show_game_hud && out.suppress_gamepad,
          "ViewControl hides HUD and suppresses game gamepad");
    Check(out.mask_gp_trig[1], "M9: Wrist click arms release-to-rearm trigger mask on operating hand");
    Check(out.settings_mutated && cfg.default_interact_mode == VrInteractMode::ViewControl &&
              cfg.default_panel_hand == 0u,
          "Wrist mode switch persists default_interact_mode and default_panel_hand");

    // Verify Reset(cfg) restores persisted mode and hand
    VrSettings persisted_pref{};
    persisted_pref.default_panel_hand = 1u;
    persisted_pref.default_interact_mode = VrInteractMode::VrSettings;
    SpatialInteractionState restored_state;
    restored_state.Reset(persisted_pref);
    Check(restored_state.Mode() == VrInteractMode::VrSettings && restored_state.PanelHand() == 1,
          "SpatialInteractionState::Reset(cfg) applies persisted mode and hand");

    // 3. In ViewControl: test L3 speed cycle, Grip Pull-World 1:1, R3 reset, A/X mode cycle, B/Y 1P toggle!
    // Move right hand away from wrist strip so wrist doesn't consume hand[1]
    in.hand[1].aim_pose.pos[0] = 0.50f;
    in.hand[1].aim_pose.pos[1] = 1.20f;
    in.hand[1].aim_pose.pos[2] = -0.30f;
    in.hand[1].grip_pose = in.hand[1].aim_pose;
    in.hand[1].trigger = 0.0f;
    in.now_ms = 1080;
    out = state.Update(in, cfg, recenter, free_reset);

    // L3 click cycles speed tier 1 -> 2
    in.hand[0].stick_click = true;
    in.now_ms = 1100;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(cfg.view_move_speed_tier == 2u && out.overlay_vm.visible, "L3 click cycles ViewControl speed tier with toast");
    in.hand[0].stick_click = false;

    // Grip Pull-World: anchor at current hand[1] pos, then move hand +0.20m in +X -> camera moves -0.20m (pull world!)
    cfg.world_scale = 1.0f;
    in.head_pose = {{0.0f, 1.60f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    in.hand[1].grip = 0.9f;
    in.now_ms = 1120;
    out = state.Update(in, cfg, recenter, free_reset);
    in.hand[1].grip_pose.pos[0] += 0.20f;
    in.hand[1].grip_pose.pos[1] += 0.10f;
    in.now_ms = 1140;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(Near(out.vr_cam_offset[1], -0.10f, 1e-3f) &&
              std::hypot(out.vr_cam_offset[0], out.vr_cam_offset[2]) > 0.19f,
          "Grip Pull-World translates camera 1:1 opposite to hand drag");
    in.hand[1].grip = 0.0f;

    // R3 click resets camera offsets & increments free_reset
    in.hand[1].stick_click = true;
    in.now_ms = 1160;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(Near(out.vr_cam_offset[0], 0.0f) && Near(out.vr_cam_offset[1], 0.0f) &&
              Near(out.vr_cam_offset[2], 0.0f) && free_reset == 1u,
          "R3 click resets ViewControl camera offsets and free anchor");
    in.hand[1].stick_click = false;

    // A/X cycles general camera mode; B/Y toggles Overworld 1P
    const AnchorMode prev_anchor = cfg.anchor_mode;
    in.hand[1].btn_primary = true;
    in.now_ms = 1180;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(cfg.anchor_mode != prev_anchor, "A/X cycles general camera mode in ViewControl");
    in.hand[1].btn_primary = false;

    const bool prev_fp = cfg.fp_enabled;
    in.hand[1].btn_secondary = true;
    in.now_ms = 1200;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(cfg.fp_enabled == !prev_fp, "B/Y toggles Overworld 1P in ViewControl");
    in.hand[1].btn_secondary = false;

    // Active Overworld 1P prevents ViewControl sticks from accumulating hidden vr_cam_offset
    cfg.fp_enabled = true;
    in.game.fp_active = 1u;
    in.hand[0].stick_x = 1.0f;
    in.hand[0].stick_y = 1.0f;
    in.now_ms = 1220;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(Near(out.vr_cam_offset[0], 0.0f) && Near(out.vr_cam_offset[2], 0.0f),
          "Active Overworld 1P prevents ViewControl sticks from accumulating vr_cam_offset");
    in.hand[0].stick_x = in.hand[0].stick_y = 0.0f;
    in.game.fp_active = 0u;

    // 4. Two-step Recenter Mode: waits for button release, then confirms on ANY button press!
    state.RequestRecenterMode();
    in.hand[1].btn_primary = true; // still held when entering recenter mode
    in.now_ms = 1240;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(out.recenter_pending && recenter == 0u && out.overlay_vm.kind == UiPanelKind::RecenterPrompt,
          "Recenter mode waits for currently held buttons to release first");
    in.hand[1].btn_primary = false;
    in.now_ms = 1260;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(out.recenter_pending && recenter == 0u, "Recenter stays pending after release awaiting confirm press");
    in.hand[0].btn_secondary = true;
    in.now_ms = 1280;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(!out.recenter_pending && recenter == 1u && out.haptic_hand == 2,
          "Any controller button confirms two-step Recenter with dual-hand haptic");
    in.hand[0].btn_secondary = false;

    // 5. Switch to VrSettings (farthest elbow end = u=0.17 on left forearm) and verify modern 4-tab UI + 13 languages!
    in.head_pose.pos[0] = wp0.pos[0] + wp0_n.x * 0.40f;
    in.head_pose.pos[1] = wp0.pos[1] + wp0_n.y * 0.40f;
    in.head_pose.pos[2] = wp0.pos[2] + wp0_n.z * 0.40f;
    in.head_pose.quat[0] = wp0_q.x;
    in.head_pose.quat[1] = wp0_q.y;
    in.head_pose.quat[2] = wp0_q.z;
    in.head_pose.quat[3] = wp0_q.w;
    const float w_vr_set_x = (0.17f - 0.5f) * kWristStripW;
    in.hand[1].aim_pose.pos[0] = wp0.pos[0] + wp0_right.x * w_vr_set_x + wp0_n.x * 0.20f;
    in.hand[1].aim_pose.pos[1] = wp0.pos[1] + wp0_right.y * w_vr_set_x + wp0_n.y * 0.20f;
    in.hand[1].aim_pose.pos[2] = wp0.pos[2] + wp0_right.z * w_vr_set_x + wp0_n.z * 0.20f;
    in.hand[1].aim_pose.quat[0] = wp0_q.x;
    in.hand[1].aim_pose.quat[1] = wp0_q.y;
    in.hand[1].aim_pose.quat[2] = wp0_q.z;
    in.hand[1].aim_pose.quat[3] = wp0_q.w;
    in.hand[1].trigger = 0.0f;
    in.now_ms = 1300;
    out = state.Update(in, cfg, recenter, free_reset);
    in.hand[1].trigger = 0.9f;
    in.now_ms = 1320;
    out = state.Update(in, cfg, recenter, free_reset);
    Check(out.mode == VrInteractMode::VrSettings && out.shared_panel_vm.visible &&
              out.shared_panel_vm.kind == UiPanelKind::SettingsPanel,
          "Wrist gear click opens unified modern Direct2D SettingsPanel");
    int nav_tabs = 0;
    for (const auto& w : out.shared_panel_vm.widgets) {
        if (w.kind == UiWidgetKind::NavTab)
            ++nav_tabs;
    }
    Check(nav_tabs == 4, "Modern SettingsPanel renders 4 left navigation tabs");

    // 6. Verify 13-language localization mapping & non-empty strings
    Check(ParseGameLanguageTag("cn") == UiLanguage::ZhCn &&
          ParseGameLanguageTag("cht") == UiLanguage::ZhTw &&
          ParseGameLanguageTag("en") == UiLanguage::En &&
          ParseGameLanguageTag("jp") == UiLanguage::Ja &&
          ParseGameLanguageTag("kr") == UiLanguage::Ko &&
          ParseGameLanguageTag("vi") == UiLanguage::Vi &&
          ParseGameLanguageTag("unknown") == UiLanguage::Auto,
          "ParseGameLanguageTag maps official HSR text languages accurately");
    for (std::uint32_t li = 1u; li < static_cast<std::uint32_t>(UiLanguage::Count); ++li) {
        const auto lang_e = static_cast<UiLanguage>(li);
        Check(*LanguageNativeName(lang_e) != L'\0', "Every language has native name");
        for (std::uint32_t si = 0u; si < static_cast<std::uint32_t>(UiStr::Count); ++si) {
            Check(*Tr(static_cast<UiStr>(si), lang_e) != L'\0', "Every UI string is populated in all 13 languages");
        }
    }
}

void TestSpatialPointerClickStabilization() {
    SpatialInteractionState state;
    VrSettings cfg{};
    cfg.mouse_always_on = true;
    cfg.mouse_drag_deadzone_mm = 11.0f;
    std::uint32_t recenter = 0;
    std::uint32_t free_reset = 0;

    SpatialFrameInput in{};
    in.dt_seconds = 0.011f;
    in.now_ms = 1000;
    in.head_valid = true;
    in.head_pose = {{0.0f, 1.60f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    in.hand[0].active = true;
    in.hand[0].grip_valid = true;
    in.hand[0].aim_valid = true;
    in.hand[0].grip_pose = {{-0.25f, 1.35f, -0.35f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    in.hand[0].aim_pose = in.hand[0].grip_pose;
    in.hand[1].active = true;
    in.hand[1].grip_valid = true;
    in.hand[1].aim_valid = true;
    in.game_connected = true;
    in.hud_renderable = true;
    in.game.hud.ready = 1u;
    in.game.hud.width = 1920u;
    in.game.hud.height = 1080u;

    // Establish panel pose first
    SpatialFrameOutput out = state.Update(in, cfg, recenter, free_reset);
    Check(out.panel_pose_valid, "Pointer stabilizer test: panel pose ready");
    const Vec3 panel_pos{out.panel_pose.pos[0], out.panel_pose.pos[1], out.panel_pose.pos[2]};
    const Quat panel_q{out.panel_pose.quat[0], out.panel_pose.quat[1], out.panel_pose.quat[2], out.panel_pose.quat[3]};
    const Vec3 panel_right = Rotate(panel_q, {1.0f, 0.0f, 0.0f});
    const Vec3 panel_up = Rotate(panel_q, {0.0f, 1.0f, 0.0f});
    const Vec3 panel_n = Rotate(panel_q, {0.0f, 0.0f, 1.0f});

    auto aim_at_offset_mm = [&](float dx_mm, float dy_mm, float trig, std::uint64_t t_ms) {
        in.now_ms = t_ms;
        const float dx = dx_mm * 0.001f;
        const float dy = dy_mm * 0.001f;
        in.hand[1].aim_pose.pos[0] = panel_pos.x + panel_right.x * dx + panel_up.x * dy + panel_n.x * 0.22f;
        in.hand[1].aim_pose.pos[1] = panel_pos.y + panel_right.y * dx + panel_up.y * dy + panel_n.y * 0.22f;
        in.hand[1].aim_pose.pos[2] = panel_pos.z + panel_right.z * dx + panel_up.z * dy + panel_n.z * 0.22f;
        in.hand[1].aim_pose.quat[0] = panel_q.x;
        in.hand[1].aim_pose.quat[1] = panel_q.y;
        in.hand[1].aim_pose.quat[2] = panel_q.z;
        in.hand[1].aim_pose.quat[3] = panel_q.w;
        in.hand[1].trigger = trig;
        return state.Update(in, cfg, recenter, free_reset);
    };

    // 1. Hover steadily at center (0, 0 mm) -> initializes 1-Euro at exact (0.5, 0.5)
    out = aim_at_offset_mm(0.0f, 0.0f, 0.0f, 1020);
    Check(out.near_mouse_active && out.mouse_buttons == 0u, "Hover activates virtual mouse");
    const float base_u = out.mouse_u;
    const float base_v = out.mouse_v;
    Check(Near(base_u, 0.5f, 1e-3f) && Near(base_v, 0.5f, 1e-3f), "Initial hover initializes cleanly at center");

    // 2. Pre-trigger pull (0.25) with 5mm hand twitch, then press (0.75) within 40ms -> click lands on pre-trigger anchor!
    out = aim_at_offset_mm(0.0f, 0.0f, 0.25f, 1040);
    Check(out.mouse_buttons == 0u && Near(out.mouse_u, base_u, 1e-4f) && Near(out.mouse_v, base_v, 1e-4f),
          "Pre-trigger ramp latches stable anchor");
    out = aim_at_offset_mm(4.0f, -3.0f, 0.45f, 1055);
    Check(out.mouse_buttons == 0u && Near(out.mouse_u, base_u, 1e-4f) && Near(out.mouse_v, base_v, 1e-4f),
          "5mm twitch during pre-trigger ramp stays locked to pre-trigger anchor");
    out = aim_at_offset_mm(5.0f, -4.0f, 0.75f, 1070);
    Check((out.mouse_buttons & 1u) != 0u && Near(out.mouse_u, base_u, 1e-4f) && Near(out.mouse_v, base_v, 1e-4f),
          "LMB press inherits pre-trigger anchor (zero pull offset)");

    // 3. Schmitt hysteresis: drop trigger to 0.42 (between 0.35 and 0.55) with 7mm jitter -> still held AND pinned!
    out = aim_at_offset_mm(6.0f, -4.0f, 0.42f, 1090);
    Check((out.mouse_buttons & 1u) != 0u && Near(out.mouse_u, base_u, 1e-4f) && Near(out.mouse_v, base_v, 1e-4f),
          "Schmitt hysteresis keeps LMB held at 0.42 and pinned inside 11mm deadzone");

    // 4. Release at 0.30 with jitter still inside deadzone -> Up frame ALSO emits exact pinned anchor (0px drift!)
    out = aim_at_offset_mm(6.0f, -4.0f, 0.30f, 1110);
    Check((out.mouse_buttons & 1u) == 0u && Near(out.mouse_u, base_u, 1e-4f) && Near(out.mouse_v, base_v, 1e-4f),
          "LMB release emits exact pinned coordinates (0.0px Down->Up drift)");

    // 5. Fast second click (0.30 -> 0.75 without dropping < 0.15) still pins cleanly at press point!
    out = aim_at_offset_mm(0.0f, 0.0f, 0.30f, 1130);
    out = aim_at_offset_mm(0.0f, 0.0f, 0.75f, 1145);
    const float click2_u = out.mouse_u;
    const float click2_v = out.mouse_v;
    Check((out.mouse_buttons & 1u) != 0u, "Double-click without full <0.15 release presses LMB");
    out = aim_at_offset_mm(5.0f, -3.0f, 0.80f, 1156);
    Check((out.mouse_buttons & 1u) != 0u && Near(out.mouse_u, click2_u, 1e-4f) && Near(out.mouse_v, click2_v, 1e-4f),
          "Double-click without full <0.15 release stays pinned inside deadzone");
    // Intentional drag: move +30mm right across several frames -> breaks out of 11mm deadzone and tracks live!
    for (int step = 1; step <= 8; ++step) {
        out = aim_at_offset_mm(static_cast<float>(step) * 5.0f, 0.0f, 0.80f, 1167u + static_cast<std::uint64_t>(step) * 11u);
    }
    Check((out.mouse_buttons & 1u) != 0u && out.mouse_u > base_u + 0.05f,
          "Intentional movement beyond 11mm deadzone breaks out cleanly into live drag");

    // Release fully to 0.0 and return to center
    for (int step = 0; step < 12; ++step) {
        out = aim_at_offset_mm(0.0f, 0.0f, 0.0f, 1300u + static_cast<std::uint64_t>(step) * 11u);
    }

    // 6. Anti-sticky pre-trigger timeout: resting finger at 0.25 for >150ms releases pre-trigger lock!
    out = aim_at_offset_mm(0.0f, 0.0f, 0.25f, 1500);
    const float rest_u = out.mouse_u;
    for (int step = 1; step <= 20; ++step) {
        out = aim_at_offset_mm(5.0f, 0.0f, 0.25f, 1500u + static_cast<std::uint64_t>(step) * 15u);
    }
    Check(out.mouse_u > rest_u + 0.005f,
          "Finger resting at 0.25 for >150ms auto-releases pre-trigger lock (never sticky)");

    // 7. Setting mouse_drag_deadzone_mm = 0 disables pinning completely
    cfg.mouse_drag_deadzone_mm = 0.0f;
    out = aim_at_offset_mm(0.0f, 0.0f, 0.0f, 2000);
    for (int step = 1; step <= 10; ++step)
        out = aim_at_offset_mm(0.0f, 0.0f, 0.0f, 2000u + static_cast<std::uint64_t>(step) * 11u);
    out = aim_at_offset_mm(0.0f, 0.0f, 0.80f, 2120);
    const float nopin_u = out.mouse_u;
    for (int step = 1; step <= 10; ++step)
        out = aim_at_offset_mm(6.0f, 0.0f, 0.80f, 2120u + static_cast<std::uint64_t>(step) * 11u);
    Check((out.mouse_buttons & 1u) != 0u && out.mouse_u > nopin_u + 0.008f,
          "mouse_drag_deadzone_mm=0 disables click-pinning cleanly");
}

void TestSettingsStoreRoundTripAndFallback() {
    const auto tmp_path = std::filesystem::temp_directory_path() / L"hksr-vr-settings-unit-test.ini";
    std::error_code ec;
    std::filesystem::remove(tmp_path, ec);

    SettingsStore store(tmp_path);
    VrSettings s{};
    s.anchor_mode = AnchorMode::PosYaw;
    s.fp_enabled = true;
    s.vr_res_tier_scale = 1.50f;
    s.world_scale = 1.35f;
    s.scale_mode = ScaleMode::FirstPersonEmbodied;
    s.user_eye_height_m = 1.72f;
    s.temporal_mode = TemporalMode::SpatialOnly;
    s.disable_capsule_ao = true;
    s.disable_close_dither = false;
    s.mouse_always_on = true;
    s.mouse_drag_deadzone_mm = 14.5f;
    s.view_move_speed_tier = 2u;
    s.gamepad_layout = GamepadLayout::LeftGripDpad;
    s.enable_haptics = false;
    s.default_panel_hand = 1u;
    s.default_interact_mode = VrInteractMode::ViewControl;
    s.language = UiLanguage::Ja;
    s.fp_sub_mode = FpSubMode::HeadDrivenFixedHeight;
    s.fp_head_hide_mode = FpHeadHideMode::HideFace;
    s.fp_eye_forward_m = 0.11f;
    s.fp_eye_up_m = 0.04f;
    Check(store.SaveAtomic(s), "SettingsStore::SaveAtomic succeeds");

    // Verify human-readable enum tokens are written into the INI text
    {
        std::ifstream raw_in(tmp_path, std::ios::binary);
        const std::string raw_text((std::istreambuf_iterator<char>(raw_in)), std::istreambuf_iterator<char>());
        Check(raw_text.find("anchor_mode=pos_yaw") != std::string::npos &&
                  raw_text.find("fp_enabled=true") != std::string::npos &&
                  raw_text.find("temporal_mode=a3_spatial") != std::string::npos &&
                  raw_text.find("scale_mode=embodied") != std::string::npos &&
                  raw_text.find("gamepad_layout=left_grip") != std::string::npos &&
                  raw_text.find("default_panel_hand=right") != std::string::npos &&
                  raw_text.find("default_interact_mode=view") != std::string::npos &&
                  raw_text.find("language=ja") != std::string::npos &&
                  raw_text.find("fp_sub_mode=fixed_height") != std::string::npos &&
                  raw_text.find("fp_head_hide_mode=hide_face") != std::string::npos,
              "SettingsStore writes human-readable enum names");
    }

    // Self-write MUST NOT trigger PollExternalReload!
    VrSettings poll_cfg = s;
    Check(!store.PollExternalReload(poll_cfg, 1000u, 0u),
          "SettingsStore::PollExternalReload ignores its own SaveAtomic write");

    VrSettings loaded{};
    Check(store.Load(loaded), "SettingsStore::Load succeeds");
    Check(loaded.anchor_mode == s.anchor_mode && loaded.fp_enabled == true &&
              Near(loaded.vr_res_tier_scale, 1.50f, 1e-3f) &&
              Near(loaded.world_scale, 1.35f, 1e-3f) &&
              loaded.scale_mode == s.scale_mode &&
              Near(loaded.user_eye_height_m, 1.72f, 1e-3f) &&
              loaded.temporal_mode == s.temporal_mode &&
              loaded.disable_capsule_ao == true && loaded.disable_close_dither == false &&
              loaded.mouse_always_on == true &&
              Near(loaded.mouse_drag_deadzone_mm, 14.5f, 1e-3f) &&
              loaded.view_move_speed_tier == 2u &&
              loaded.gamepad_layout == s.gamepad_layout && loaded.enable_haptics == false &&
              loaded.default_panel_hand == 1u && loaded.default_interact_mode == VrInteractMode::ViewControl &&
              loaded.language == UiLanguage::Ja &&
              loaded.fp_sub_mode == s.fp_sub_mode && loaded.fp_head_hide_mode == s.fp_head_hide_mode &&
              Near(loaded.fp_eye_forward_m, 0.11f, 1e-3f) && Near(loaded.fp_eye_up_m, 0.04f, 1e-3f),
          "SettingsStore round-trip preserves all VrSettings fields");

    // Legacy v2 INI migration: anchor_mode=first_person -> fp_enabled=true & pos_full_rot, vr_control -> view
    {
        std::ofstream f(tmp_path, std::ios::binary | std::ios::trunc);
        f << "[hksr_vr]\r\n"
          << "anchor_mode=first_person\r\n"
          << "default_interact_mode=vr_control\r\n";
    }
    VrSettings migrated{};
    Check(store.Load(migrated) && migrated.fp_enabled &&
              migrated.anchor_mode == AnchorMode::PosFullRot &&
              migrated.default_interact_mode == VrInteractMode::ViewControl,
          "Legacy v2 INI migrates anchor_mode=first_person and vr_control cleanly");

    // External edit hot-reload + legacy numeric INI + UTF-8 BOM + inline comment compatibility
    {
        std::ofstream f(tmp_path, std::ios::binary | std::ios::trunc);
        f << "\xEF\xBB\xBF[hksr_vr]\r\n"
          << "anchor_mode = 2 # legacy numeric free\r\n"
          << "temporal_mode = 0\r\n"
          << "scale_mode = 1\r\n"
          << "gamepad_layout = 2\r\n"
          << "default_panel_hand = 0\r\n"
          << "default_interact_mode = 3\r\n"
          << "world_scale = 1.45 ; inline semicolon comment\r\n"
          << "enable_haptics = true\r\n";
    }
    Check(store.PollExternalReload(poll_cfg, 2000u, 0u),
          "SettingsStore::PollExternalReload detects external edit");
    Check(poll_cfg.anchor_mode == AnchorMode::Free &&
              poll_cfg.temporal_mode == TemporalMode::IsolatePerEye &&
              poll_cfg.scale_mode == ScaleMode::AutoCharacterOnce &&
              poll_cfg.gamepad_layout == GamepadLayout::StandardMenuDpad &&
              poll_cfg.default_panel_hand == 0u &&
              poll_cfg.default_interact_mode == VrInteractMode::VrSettings &&
              Near(poll_cfg.world_scale, 1.45f, 1e-3f) && poll_cfg.enable_haptics,
          "External hot-reload parses legacy numeric enums, UTF-8 BOM, and inline comments");
    Check(!store.PollExternalReload(poll_cfg, 2500u, 0u),
          "PollExternalReload returns false once external edit has been consumed");

    // Empty file during external truncate-and-rewrite MUST NOT reset live settings
    {
        std::ofstream f(tmp_path, std::ios::binary | std::ios::trunc);
    }
    VrSettings preserved = poll_cfg;
    Check(!store.PollExternalReload(preserved, 3000u, 0u),
          "PollExternalReload rejects empty mid-write file");
    Check(preserved.anchor_mode == AnchorMode::Free && Near(preserved.world_scale, 1.45f, 1e-3f),
          "Live settings remain intact after rejecting empty file");

    // Competing edit merge: VR marks enable_haptics=false dirty while external editor changes world_scale=1.80
    Check(store.SaveAtomic(poll_cfg), "Reset baseline INI before concurrent-edit merge test");
    VrSettings vr_edit = poll_cfg;
    vr_edit.enable_haptics = false;
    store.MarkDirty(vr_edit, 4000u);
    {
        std::ofstream f(tmp_path, std::ios::binary | std::ios::trunc);
        f << "[hksr_vr]\r\n"
          << "anchor_mode=free\r\n"
          << "world_scale=1.8000\r\n"
          << "enable_haptics=true\r\n"
          << "default_interact_mode=vr_settings\r\n";
    }
    VrSettings merged_out = vr_edit;
    Check(store.Tick(4500u, &merged_out),
          "SettingsStore::Tick detects external edit and merges local diff onto disk snapshot");
    Check(!merged_out.enable_haptics && Near(merged_out.world_scale, 1.80f, 1e-3f),
          "Concurrent merge preserves BOTH VR haptics edit and external world_scale edit");

    // Partial corruption & out-of-range fallback test
    {
        std::ofstream f(tmp_path, std::ios::binary | std::ios::trunc);
        f << "[HksrVr]\n"
          << "world_scale = 999.0\n"
          << "anchor_mode = garbage_not_an_int\n"
          << "user_eye_height_m = 1.68\n"
          << "enable_haptics = 0\n";
    }
    VrSettings fallback{};
    Check(store.Load(fallback), "SettingsStore::Load handles partial corruption gracefully");
    Check(Near(fallback.world_scale, 3.0f, 1e-3f), "Out-of-range world_scale clamped to 3.0");
    Check(fallback.anchor_mode == AnchorMode::PosFullRot,
          "Invalid anchor_mode falls back to default PosFullRot");
    Check(Near(fallback.user_eye_height_m, 1.68f, 1e-3f) && !fallback.enable_haptics,
          "Valid keys survive alongside corrupt keys");

    std::filesystem::remove(tmp_path, ec);
}

void TestVirtualMouseState() {
    VirtualMouseState vm;

    // 1. Entry with button already held requires release-to-rearm (no accidental click on entry)
    VirtualMouseFrame f = vm.Step(true, 0.0f, 0.0f, 1u, 10, 1920.0f, 1080.0f);
    Check(f.override_active && Near(f.pos_x, 0.0f) && Near(f.pos_y, 1079.0f),
          "VirtualMouseState maps top-left UV (0,0) to Unity bottom-left (0, H-1)");
    Check(!f.held[0] && !f.down[0] && !f.up[0] && Near(f.scroll_y, 0.0f),
          "VirtualMouseState rearms button held on entry and zeroes initial scroll delta");

    // 2. Release -> click -> hold -> release lifecycle + scroll pulse + bottom-right UV
    f = vm.Step(true, 1.0f, 1.0f, 0u, 10, 1920.0f, 1080.0f);
    Check(Near(f.pos_x, 1919.0f) && Near(f.pos_y, 0.0f) && !f.held[0],
          "VirtualMouseState maps bottom-right UV (1,1) to Unity (W-1, 0)");

    f = vm.Step(true, 0.5f, 0.25f, 1u, 12, 1920.0f, 1080.0f);
    Check(f.held[0] && f.down[0] && !f.up[0] && Near(f.scroll_y, 2.0f),
          "VirtualMouseState emits 1-frame down edge and scroll delta");

    f = vm.Step(true, 0.5f, 0.25f, 1u, 12, 1920.0f, 1080.0f);
    Check(f.held[0] && !f.down[0] && !f.up[0] && Near(f.scroll_y, 0.0f),
          "VirtualMouseState clears down edge and scroll delta on subsequent hold frame");

    // 3. Exiting tablet while button is held emits 1 clean button-up frame, then releases override
    f = vm.Step(false, 0.0f, 0.0f, 0u, 12, 1920.0f, 1080.0f);
    Check(f.override_active && !f.held[0] && !f.down[0] && f.up[0],
          "VirtualMouseState emits 1 clean button-up release frame on exit while held");
    f = vm.Step(false, 0.0f, 0.0f, 0u, 12, 1920.0f, 1080.0f);
    Check(!f.override_active && !f.held[0] && !f.up[0],
          "VirtualMouseState releases override on the frame after clean button-up");
}

void TestSpatialUiMath() {
    XrPoseData quad{};
    quad.pos[2] = -1.0f;
    quad.quat[3] = 1.0f;
    float u = 0.0f, v = 0.0f, dist = 0.0f;
    Check(IntersectRayQuad({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, quad, 0.8f, 0.4f, u, v, dist, 2.0f),
          "IntersectRayQuad hits quad center");
    Check(Near(u, 0.5f) && Near(v, 0.5f) && Near(dist, 1.0f), "Quad center UV=(0.5,0.5), dist=1.0m");

    const Vec3 tl_dir = Normalize(Vec3{-0.39f, 0.19f, -1.0f});
    Check(IntersectRayQuad({0.0f, 0.0f, 0.0f}, tl_dir, quad, 0.8f, 0.4f, u, v, dist, 2.0f),
          "IntersectRayQuad hits top-left quadrant");
    Check(u > 0.0f && u < 0.05f && v > 0.0f && v < 0.05f, "Top-left corner maps near (0,0)");
    Check(!IntersectRayQuad({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, quad, 0.8f, 0.4f, u, v, dist, 0.5f),
          "IntersectRayQuad enforces max_dist_m");

    XrPoseData head{};
    head.pos[1] = 1.60f;
    head.quat[3] = 1.0f;
    XrPoseData wrist_panel{};
    wrist_panel.pos[1] = 1.55f;
    wrist_panel.pos[2] = -0.35f;
    wrist_panel.quat[3] = 1.0f;
    Check(ComputeWristPanelVisibility(wrist_panel, head, false), "Wrist panel facing head is visible");
    wrist_panel.pos[2] = +0.50f;
    Check(!ComputeWristPanelVisibility(wrist_panel, head, true), "Wrist panel behind head is hidden");

    XrPoseData grip{};
    grip.pos[1] = 1.2f; grip.pos[2] = -0.4f; grip.quat[3] = 1.0f;
    const XrPoseData wp_l = ComputeWristPanelPose(grip, false);
    const XrPoseData wp_r = ComputeWristPanelPose(grip, true);
    Check(Near(wp_l.pos[0], -wp_r.pos[0], 1e-3f) && Near(wp_l.pos[1], wp_r.pos[1], 1e-3f),
          "Left and Right wrist panels are symmetric");
    const XrPoseData tab_l = ComputeHandheldTabletPose(grip, false);
    const XrPoseData tab_r = ComputeHandheldTabletPose(grip, true);
    Check(tab_l.pos[0] > grip.pos[0] && tab_r.pos[0] < grip.pos[0],
          "Handheld tablet anchors on inner side of controllers");

    XrFovData sym_fov{-0.785398f, 0.785398f, 0.785398f, -0.785398f};
    XrPoseData id_eye{}; id_eye.quat[3] = 1.0f;
    XrPoseData obj_pose{}; obj_pose.pos[2] = -1.0f; obj_pose.quat[3] = 1.0f;
    const ColMajorMat4 mvp = MultiplyColMajorMat4(
        MultiplyColMajorMat4(BuildOpenXrProjectionD3d11(sym_fov, 0.02f, 20.0f), BuildOpenXrViewMatrix(id_eye)),
        BuildOpenXrModelMatrix(obj_pose));
    const float cx = mvp.m[12], cy = mvp.m[13], cz = mvp.m[14], cw = mvp.m[15];
    Check(cw > 0.99f && Near(cx / cw, 0.0f) && Near(cy / cw, 0.0f) && (cz / cw) > 0.0f && (cz / cw) < 1.0f,
          "OpenXR D3D11 MVP projects (0,0,-1) to NDC center");
}

void TestBlitShaderOnWarp() {
    using Microsoft::WRL::ComPtr;

    ComPtr<ID3DBlob> vs_blob, ps_param_blob, err_blob;
    Check(SUCCEEDED(D3DCompile(kYFlipBlitHlsl, sizeof(kYFlipBlitHlsl) - 1, nullptr, nullptr, nullptr, "VSMain", "vs_5_0",
                               0, 0, &vs_blob, &err_blob)),
          "D3DCompile VSMain");
    Check(SUCCEEDED(D3DCompile(kYFlipBlitHlsl, sizeof(kYFlipBlitHlsl) - 1, nullptr, nullptr, nullptr, "PSMainParam",
                               "ps_5_0", 0, 0, &ps_param_blob, &err_blob)),
          "D3DCompile PSMainParam");

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev,
                                      nullptr, &ctx)),
          "Create WARP D3D11 device");

    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps_param;
    Check(SUCCEEDED(dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs)),
          "CreateVertexShader");
    Check(SUCCEEDED(dev->CreatePixelShader(ps_param_blob->GetBufferPointer(), ps_param_blob->GetBufferSize(), nullptr,
                                           &ps_param)),
          "CreatePixelShader PSMainParam");

    const std::uint8_t src_px[2 * 2 * 4] = {
        255, 0, 0, 255, 255, 0, 0, 255,
        128, 64, 200, 255, 128, 64, 200, 255,
    };
    D3D11_TEXTURE2D_DESC sdesc{};
    sdesc.Width = 2; sdesc.Height = 2; sdesc.MipLevels = 1; sdesc.ArraySize = 1;
    sdesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sdesc.SampleDesc.Count = 1;
    sdesc.Usage = D3D11_USAGE_IMMUTABLE; sdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{src_px, 2 * 4, 0};
    ComPtr<ID3D11Texture2D> src_tex;
    ComPtr<ID3D11ShaderResourceView> src_srv;
    Check(SUCCEEDED(dev->CreateTexture2D(&sdesc, &init, &src_tex)), "Create src tex");
    Check(SUCCEEDED(dev->CreateShaderResourceView(src_tex.Get(), nullptr, &src_srv)), "Create src SRV");

    D3D11_TEXTURE2D_DESC ddesc = sdesc;
    ddesc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    ddesc.Usage = D3D11_USAGE_DEFAULT;
    ddesc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> dst_tex, staging;
    ComPtr<ID3D11RenderTargetView> dst_rtv, dst_unorm_rtv;
    Check(SUCCEEDED(dev->CreateTexture2D(&ddesc, nullptr, &dst_tex)), "Create dst typeless tex");
    D3D11_RENDER_TARGET_VIEW_DESC rtv_d{};
    rtv_d.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    rtv_d.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    Check(SUCCEEDED(dev->CreateRenderTargetView(dst_tex.Get(), &rtv_d, &dst_rtv)), "Create typed sRGB RTV");
    rtv_d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    Check(SUCCEEDED(dev->CreateRenderTargetView(dst_tex.Get(), &rtv_d, &dst_unorm_rtv)), "Create typed UNORM RTV");

    D3D11_TEXTURE2D_DESC st_d = ddesc;
    st_d.Usage = D3D11_USAGE_STAGING; st_d.BindFlags = 0; st_d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Check(SUCCEEDED(dev->CreateTexture2D(&st_d, nullptr, &staging)), "Create staging");

    D3D11_SAMPLER_DESC samp_d{};
    samp_d.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    samp_d.AddressU = samp_d.AddressV = samp_d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    ComPtr<ID3D11SamplerState> samp;
    Check(SUCCEEDED(dev->CreateSamplerState(&samp_d, &samp)), "Create sampler");

    D3D11_RASTERIZER_DESC rs_d{};
    rs_d.FillMode = D3D11_FILL_SOLID; rs_d.CullMode = D3D11_CULL_NONE;
    ComPtr<ID3D11RasterizerState> rs;
    Check(SUCCEEDED(dev->CreateRasterizerState(&rs_d, &rs)), "Create rasterizer");

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(BlitParamsCB);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> cb;
    Check(SUCCEEDED(dev->CreateBuffer(&cbd, nullptr, &cb)), "Create BlitParamsCB");

    D3D11_VIEWPORT vp{0.0f, 0.0f, 2.0f, 2.0f, 0.0f, 1.0f};
    auto run_param = [&](ID3D11RenderTargetView* target_rtv, ID3D11ShaderResourceView* tex_srv,
                         const BlitParamsCB& p) {
        D3D11_MAPPED_SUBRESOURCE cbm{};
        Check(SUCCEEDED(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &cbm)), "Map BlitParamsCB");
        std::memcpy(cbm.pData, &p, sizeof(p));
        ctx->Unmap(cb.Get(), 0);
        ID3D11Buffer* cbs[1] = {cb.Get()};
        ID3D11RenderTargetView* rtvs[1] = {target_rtv};
        ID3D11ShaderResourceView* srvs[1] = {tex_srv};
        ID3D11SamplerState* samps[1] = {samp.Get()};
        ctx->OMSetRenderTargets(1, rtvs, nullptr);
        ctx->RSSetState(rs.Get());
        ctx->RSSetViewports(1, &vp);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps_param.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, cbs);
        ctx->PSSetSamplers(0, 1, samps);
        ctx->PSSetShaderResources(0, 1, srvs);
        ctx->Draw(3, 0);
        ctx->CopyResource(staging.Get(), dst_tex.Get());
    };

    // 1. No-flip sRGB->Linear onto sRGB RTV preserves bytes
    BlitParamsCB p{};
    p.flip_y = 0.0f; p.srgb_to_linear = 1.0f; p.preserve_alpha = 0.0f;
    run_param(dst_rtv.Get(), src_srv.Get(), p);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Map no-flip");
    const auto* r0 = static_cast<const std::uint8_t*>(mapped.pData);
    const auto* r1 = r0 + mapped.RowPitch;
    Check(r0[0] >= 254 && r0[1] <= 1 && r0[2] <= 1, "No-flip preserves top row");
    Check(std::abs(int(r1[0]) - 128) <= 1 && std::abs(int(r1[1]) - 64) <= 1 && std::abs(int(r1[2]) - 200) <= 1,
          "No-flip preserves bottom row sRGB bytes");
    ctx->Unmap(staging.Get(), 0);

    // 2. Flip-Y onto sRGB RTV
    p.flip_y = 1.0f;
    run_param(dst_rtv.Get(), src_srv.Get(), p);
    Check(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Map flip-y");
    r0 = static_cast<const std::uint8_t*>(mapped.pData);
    r1 = r0 + mapped.RowPitch;
    Check(std::abs(int(r0[0]) - 128) <= 1 && r1[0] >= 254, "Flip-Y swaps top & bottom rows");
    ctx->Unmap(staging.Get(), 0);

    // 3. OpenXR UNORM swapchain expects linear shader output: sRGB byte 128 (0.502) -> linear ~0.216 (~55/255)!
    p.flip_y = 0.0f; p.srgb_to_linear = 1.0f; p.preserve_alpha = 0.0f;
    run_param(dst_unorm_rtv.Get(), src_srv.Get(), p);
    Check(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Map OpenXR UNORM linear output");
    r0 = static_cast<const std::uint8_t*>(mapped.pData);
    r1 = r0 + mapped.RowPitch;
    Check(std::abs(int(r1[0]) - 55) <= 2,
          "OpenXR UNORM fallback decodes sRGB 128 -> linear ~55 per OpenXR linear UNORM spec");
    ctx->Unmap(staging.Get(), 0);

    // 4. Premultiplied Porter-Duff HUD preservation
    const std::uint8_t hud_px[2 * 2 * 4] = {
        200, 0, 0, 0,     128, 128, 128, 128,
        0, 0, 255, 255,   0, 0, 0, 64,
    };
    D3D11_SUBRESOURCE_DATA hud_init{hud_px, 2 * 4, 0};
    ComPtr<ID3D11Texture2D> hud_tex;
    ComPtr<ID3D11ShaderResourceView> hud_srv;
    Check(SUCCEEDED(dev->CreateTexture2D(&sdesc, &hud_init, &hud_tex)), "Create HUD tex");
    Check(SUCCEEDED(dev->CreateShaderResourceView(hud_tex.Get(), nullptr, &hud_srv)), "Create HUD SRV");
    BlitParamsCB p_hud{};
    p_hud.flip_y = 1.0f; p_hud.srgb_to_linear = 1.0f; p_hud.preserve_alpha = 1.0f;
    run_param(dst_rtv.Get(), hud_srv.Get(), p_hud);
    Check(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "Map HUD");
    const auto* hr0 = static_cast<const std::uint8_t*>(mapped.pData);
    const auto* hr1 = hr0 + mapped.RowPitch;
    Check(hr0[2] >= 254 && hr0[3] == 255, "HUD preserves opaque blue");
    Check(hr0[4] == 0 && std::abs(int(hr0[7]) - 64) <= 1, "HUD preserves pure black drop shadow");
    Check(std::abs(int(hr1[0]) - 200) <= 1 && hr1[3] == 0, "HUD preserves additive glow at alpha 0");
    Check(std::abs(int(hr1[4]) - 188) <= 2 && std::abs(int(hr1[7]) - 128) <= 1,
          "HUD converts sRGB-premultiplied 50% white to linear-premultiplied");
    ctx->Unmap(staging.Get(), 0);
}

void TestD3d11SharedFenceOnWarp() {
    using Microsoft::WRL::ComPtr;
    D3D_FEATURE_LEVEL fl{};
    ComPtr<ID3D11Device> dev_a, dev_b;
    ComPtr<ID3D11DeviceContext> ctx_a, ctx_b;
    Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                      &dev_a, &fl, &ctx_a)),
          "Create WARP device A");
    Check(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                      &dev_b, &fl, &ctx_b)),
          "Create WARP device B");

    ComPtr<ID3D11Device5> dev5_a, dev5_b;
    ComPtr<ID3D11DeviceContext4> ctx4_a, ctx4_b;
    if (FAILED(dev_a.As(&dev5_a)) || FAILED(dev_b.As(&dev5_b)) ||
        FAILED(ctx_a.As(&ctx4_a)) || FAILED(ctx_b.As(&ctx4_b))) {
        return;
    }

    ComPtr<ID3D11Fence> fence_a, fence_b;
    Check(SUCCEEDED(dev5_a->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence_a))), "CreateFence");
    SessionSecurityAttributes sec;
    HANDLE raw_h = nullptr;
    Check(SUCCEEDED(fence_a->CreateSharedHandle(sec.Get(), GENERIC_ALL, nullptr, &raw_h)) && raw_h != nullptr,
          "CreateSharedHandle with current-user SID DACL");

    HANDLE dup_h = nullptr;
    Check(DuplicateHandle(GetCurrentProcess(), raw_h, GetCurrentProcess(), &dup_h, 0, FALSE, DUPLICATE_SAME_ACCESS) != 0 &&
              dup_h != nullptr,
          "DuplicateHandle on shared fence");
    Check(SUCCEEDED(dev5_b->OpenSharedFence(dup_h, IID_PPV_ARGS(&fence_b))) && fence_b != nullptr,
          "OpenSharedFence");
    CloseHandle(dup_h);

    Check(SUCCEEDED(ctx4_a->Signal(fence_a.Get(), 7)), "Signal(7)");
    ctx_a->Flush();
    Check(SUCCEEDED(ctx4_b->Wait(fence_b.Get(), 7)), "Wait(7)");
    ctx_b->Flush();

    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Check(ev != nullptr, "CreateEventW");
    Check(SUCCEEDED(fence_b->SetEventOnCompletion(7, ev)), "SetEventOnCompletion(7)");
    Check(WaitForSingleObject(ev, 5000) == WAIT_OBJECT_0, "Consumer fence reached 7");
    CloseHandle(ev);
    CloseHandle(raw_h);
}

void TestFirstPersonHeadAndEyeMath() {
    const Quat body_yaw = QuatFromYawY(0.75f);
    const Quat perm = Normalize(Multiply(Quat{0.0f, 0.0f, std::sin(0.78539816f), std::cos(0.78539816f)},
                                         Quat{std::sin(0.78539816f), 0.0f, 0.0f, std::cos(0.78539816f)}));
    const Quat idle_noise = Normalize(Multiply(QuatFromYawY(0.24f), Quat{std::sin(0.10f), 0.0f, 0.0f, std::cos(0.10f)}));
    const Quat head_anim = Normalize(Multiply(Multiply(body_yaw, idle_noise), perm));
    const Quat snapped = SnapBoneAxisMap(body_yaw, head_anim);
    Check(NearVec(Rotate(snapped, {1.0f, 0.0f, 0.0f}), Rotate(perm, {1.0f, 0.0f, 0.0f}), 1e-4f) &&
              NearVec(Rotate(snapped, {0.0f, 1.0f, 0.0f}), Rotate(perm, {0.0f, 1.0f, 0.0f}), 1e-4f),
          "SnapBoneAxisMap recovers exact 90-degree bone basis");

    float ydeg = 0.0f, pdeg = 0.0f, rdeg = 0.0f;
    ComputeHeadRelativeAnglesDeg(QuatFromYawY(0.0f), QuatFromYawY(1.5707963f), ydeg, pdeg, rdeg);
    Check(Near(ydeg, 90.0f, 0.5f), "Relative yaw +90 deg");
    Check(UpdateHeadOverLimit(false, 80.0f, 0.0f, 0.0f), "80 deg yaw triggers over-limit");
    Check(!UpdateHeadOverLimit(true, 70.0f, 0.0f, 0.0f), "70 deg yaw exits over-limit");

    FirstPersonEyeInput fp{};
    fp.sub_mode = FpSubMode::HeadDrivenEyeLocked;
    fp.head_bone_world_pos = {1.0f, 1.44f, 2.0f};
    fp.body_root_pos = {1.0f, 0.0f, 2.0f};
    fp.char_eye_height_m = 1.50f;
    fp.hmd_world_rot = {0.0f, 0.0f, 0.0f, 1.0f};
    fp.world_scale = 1.0f;
    fp.eye_forward_m = 0.085f;
    fp.eye_up_m = 0.065f;
    fp.recenter_pos = {0.0f, 1.60f, 0.0f};
    fp.stage_floor_valid = true;
    fp.stage_eye_height_m = 1.60f;
    fp.hmd_head = {{0.0f, 1.60f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    fp.hmd_eye[0] = {{-0.032f, 1.60f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    fp.hmd_eye[1] = {{0.032f, 1.60f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};

    const auto eye_locked = SolveFirstPersonStereoEyes(fp);
    Check(Near(eye_locked.eye_center.y, 1.505f, 1e-4f) && Near(eye_locked.eye_center.z, 2.085f, 1e-4f),
          "Eye-locked 1P centers stereo eyes at rotated character eyes");

    fp.sub_mode = FpSubMode::HeadDrivenFixedHeight;
    fp.world_scale = ComputeHeightMappedScale(1.50f, 1.60f, 0.30f, 3.00f);
    const auto fh_close = SolveFirstPersonStereoEyes(fp);
    Check(fh_close.close_to_head && Near(fh_close.eye_center.y, 1.50f, 1e-4f),
          "Fixed-height + embodied scale matches character standing eye height");

    fp.stage_eye_height_m = 1.15f;
    fp.prev_close_to_head = true;
    const auto fh_far = SolveFirstPersonStereoEyes(fp);
    Check(!fh_far.close_to_head && fh_far.head_distance_m > 0.35f,
          "Fixed-height restores head when crouching >0.30m");

    FirstPersonEyeInput fp_fh6 = fp;
    fp_fh6.sub_mode = FpSubMode::FollowHead6Dof;
    fp_fh6.world_scale = 1.0f;
    fp_fh6.head_bone_world_pos = {0.0f, 1.44f, 0.0f};
    fp_fh6.head_canonical_rot = QuatFromYawY(kPi * 0.5f);
    fp_fh6.hmd_head = {{0.0f, 1.60f, -0.10f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    fp_fh6.hmd_eye[0] = {{-0.032f, 1.60f, -0.10f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    fp_fh6.hmd_eye[1] = {{0.032f, 1.60f, -0.10f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    const auto fh6 = SolveFirstPersonStereoEyes(fp_fh6);
    Check(Near(fh6.char_eye_pos.x, 0.085f, 1e-4f) && Near(fh6.eye_center.x, 0.185f, 1e-4f),
          "FollowHead6Dof anchors eyes to animated Head + HMD 6DOF offset");
}

void TestDx11FrameTransportSyncBarriers() {
    SharedStateRegion shared;
    plugin::Dx11FrameTransport transport(shared, [](const std::string&) {});

    // 1. Invalid token returns InvalidToken immediately.
    Check(transport.WaitForRenderEvent(0, 10u) == plugin::RenderWaitResult::InvalidToken,
          "WaitForRenderEvent(0) returns InvalidToken");
    Check(transport.WaitForRenderEvent(-5, 10u) == plugin::RenderWaitResult::InvalidToken,
          "WaitForRenderEvent(-5) returns InvalidToken");

    // 2. SubmitSyncBarrier completes cleanly when Unity render thread fires OnUnityRenderEvent.
    const std::int32_t tok1 = transport.SubmitSyncBarrier();
    Check(tok1 > 0, "SubmitSyncBarrier returned positive token");
    std::thread render_sim([tok1]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        plugin::Dx11FrameTransport::OnUnityRenderEvent(tok1);
    });
    std::uint64_t elapsed1 = 9999u;
    const auto r1 = transport.WaitForRenderEvent(tok1, 500u, &elapsed1);
    render_sim.join();
    Check(r1 == plugin::RenderWaitResult::Completed, "WaitForRenderEvent returns Completed after render event");

    // 3. Unfired barrier returns TimedOut, and can still complete later once render thread catches up!
    const std::int32_t tok2 = transport.SubmitSyncBarrier();
    Check(tok2 > tok1, "SubmitSyncBarrier monotonic token");
    const auto r2_timeout = transport.WaitForRenderEvent(tok2, 25u);
    Check(r2_timeout == plugin::RenderWaitResult::TimedOut, "Unfired barrier returns TimedOut");
    plugin::Dx11FrameTransport::OnUnityRenderEvent(tok2);
    const auto r2_late = transport.WaitForRenderEvent(tok2, 50u);
    Check(r2_late == plugin::RenderWaitResult::Completed, "Timed-out barrier completes once render thread fires");

    // 4. RequestRelease() cancels an in-flight wait immediately and returns Cancelled.
    const std::int32_t tok3 = transport.SubmitSyncBarrier();
    std::thread cancel_sim([&transport]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        transport.RequestRelease();
    });
    const auto r3 = transport.WaitForRenderEvent(tok3, 1500u);
    cancel_sim.join();
    Check(r3 == plugin::RenderWaitResult::Cancelled, "RequestRelease() wakes waiter with Cancelled");
}

} // namespace

int main() {
    TestRhToLhConversion();
    TestAsymmetricProjectionCorners();
    TestThreeAnchorModesAndFreeEntry();
    TestSharedProtocolV16AndConcurrentSeqlock();
    TestThreeSlotWriteSelection();
    TestVrTierResolution();
    TestHeightScaleAndIpdCoupling();
    TestFirstPersonHeadAndEyeMath();
    TestSimulatedHmdViews();
    TestGamepadMapperAndFixes();
    TestSpatialInteractionStateFixes();
    TestSpatialPointerClickStabilization();
    TestSettingsStoreRoundTripAndFallback();
    TestVirtualMouseState();
    TestSpatialUiMath();
    TestBlitShaderOnWarp();
    TestD3d11SharedFenceOnWarp();
    TestDx11FrameTransportSyncBarriers();
    std::printf("All v16 Protocol, 3-Slot Pool, Dx11FrameTransport Sync, SpatialInteractionState, SettingsStore, GamepadMapper, 1P, Math, Shader, and D3D11.4 Fence tests passed.\n");
    return 0;
}
