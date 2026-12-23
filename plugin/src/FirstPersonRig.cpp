#include "FirstPersonRig.hpp"

#include <hksr_vr/VrPresets.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace hksr::vr::plugin {
namespace {

constexpr float kPiF = 3.14159265358979323846f;
constexpr float kDegToRadF = kPiF / 180.0f;
constexpr float kRadToDegF = 180.0f / kPiF;

bool ContainsAsciiCI(const std::string& haystack, const char* needle) noexcept {
    if (!needle || !*needle)
        return false;
    const std::size_t nlen = std::strlen(needle);
    if (haystack.size() < nlen)
        return false;
    auto lower = [](char c) -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
    };
    for (std::size_t i = 0; i + nlen <= haystack.size(); ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < nlen; ++j) {
            if (lower(haystack[i + j]) != lower(needle[j])) {
                ok = false;
                break;
            }
        }
        if (ok)
            return true;
    }
    return false;
}

Vec3 FromPos3(const api::Position3& p) noexcept { return {p.x, p.y, p.z}; }
api::Position3 ToPos3(const Vec3& v) noexcept { return {v.x, v.y, v.z}; }
Quat FromRot4(const api::Rotation4& r) noexcept { return {r.x, r.y, r.z, r.w}; }
api::Rotation4 ToRot4(const Quat& q) noexcept { return {q.x, q.y, q.z, q.w}; }

} // namespace

void FirstPersonRig::Initialize(const FirstPersonRigServices& services) {
    svc_ = services;
    t_char_model_ = {};
    if (svc_.metadata) {
        try {
            t_char_model_ = svc_.metadata->FindType("RPG.GameCore", "CharacterModelComponent");
        } catch (...) {
        }
    }
    const bool has_cam_fp = svc_.cameras && svc_.cameras->Capabilities().has_freelook &&
                            svc_.cameras->Capabilities().has_local_scale &&
                            svc_.cameras->Capabilities().has_char_model_display;
    has_api_ = (svc_.metadata && svc_.roots && svc_.cameras && svc_.render_targets &&
                svc_.world_placement && svc_.entity_access && svc_.actor_control &&
                t_char_model_ && has_cam_fp);
}

void FirstPersonRig::SafeReleaseRoot(api::ManagedRootId& id) noexcept {
    if (!id)
        return;
    if (svc_.roots) {
        try {
            const auto r = svc_.roots->Release(id);
            if (r.complete)
                (void)svc_.roots->Forget(id);
        } catch (...) {
        }
    }
    id = 0;
}

api::ManagedRootId FirstPersonRig::KeepRootSafe(void* obj) noexcept {
    if (!obj || !svc_.roots)
        return 0;
    try {
        api::ManagedRootId id = svc_.roots->Keep(obj);
        if (id && svc_.roots->Status(id).ready)
            return id;
        if (id)
            SafeReleaseRoot(id);
    } catch (...) {
    }
    return 0;
}

void* FirstPersonRig::ResolveRootAlive(api::ManagedRootId id) const noexcept {
    if (!id || !svc_.roots || !svc_.cameras)
        return nullptr;
    try {
        const auto obj = svc_.roots->Target(id);
        if (obj.call.returned && obj.object && svc_.cameras->IsUnityAlive(obj.object))
            return obj.object;
    } catch (...) {
    }
    return nullptr;
}

void FirstPersonRig::ClearCachedModel() noexcept {
    SafeReleaseRoot(model_go_root_);
    SafeReleaseRoot(raw_attach_head_root_);
    SafeReleaseRoot(resolved_head_root_);
    for (auto& id : face_smr_roots_)
        SafeReleaseRoot(id);
    face_smr_roots_.clear();
    smr_scanned_ = false;
    last_smr_retry_ms_ = 0;
    bind_valid_ = false;
    has_char_height_ = false;
    char_height_samples_ = 0;
}

void FirstPersonRig::RestorePerFrameState(bool delayed_cleanup) noexcept {
    if (saved_head_root_) {
        if (void* head_tr = ResolveRootAlive(saved_head_root_)) {
            if (rot_modified_ && svc_.cameras) {
                bool should_restore_rot = !delayed_cleanup;
                if (delayed_cleanup) {
                    api::Rotation4 cur_r{};
                    if (svc_.cameras->ReadTransformRotation(head_tr, cur_r)) {
                        const float dot = cur_r.x * written_head_rot_.x + cur_r.y * written_head_rot_.y +
                                          cur_r.z * written_head_rot_.z + cur_r.w * written_head_rot_.w;
                        should_restore_rot = (std::abs(dot) > 0.999f);
                    }
                }
                if (should_restore_rot)
                    (void)svc_.cameras->WriteTransformRotation(head_tr, ToRot4(saved_head_rot_));
            }
            if (scale_modified_ && svc_.cameras)
                (void)svc_.cameras->WriteTransformLocalScale(head_tr, ToPos3(saved_head_scale_));
        }
        SafeReleaseRoot(saved_head_root_);
    }
    rot_modified_ = false;
    scale_modified_ = false;

    if (!disabled_smr_roots_.empty()) {
        for (auto& id : disabled_smr_roots_) {
            if (void* smr = ResolveRootAlive(id); smr && svc_.cameras)
                (void)svc_.cameras->WriteRendererEnabled(smr, true);
            SafeReleaseRoot(id);
        }
        disabled_smr_roots_.clear();
    }
    active_this_frame_ = false;
    head_hidden_this_frame_ = false;
}

void FirstPersonRig::ResetSession() noexcept {
    RestorePerFrameState(false);
    eligible_ = false;
    session_active_ = false;
    over_limit_ = false;
    close_to_head_ = false;
    target_unity_frame_ = -1;
    SafeReleaseRoot(freelook_root_);
}

void FirstPersonRig::Shutdown() noexcept {
    ResetSession();
    ClearCachedModel();
    SafeReleaseRoot(head_name_root_);
}

void FirstPersonRig::RefreshFaceRenderers(void* model_go, std::uint32_t rid) noexcept {
    for (auto& id : face_smr_roots_)
        SafeReleaseRoot(id);
    face_smr_roots_.clear();
    smr_scanned_ = false;
    last_smr_retry_ms_ = NowMonotonicMs();

    if (!model_go || !svc_.metadata || !svc_.roots || !svc_.cameras || !svc_.scene_objects || !svc_.managed_arrays ||
        !svc_.cameras->IsUnityAlive(model_go)) {
        return;
    }

    try {
        const auto smr_type = api::ResolveVisualObjectType(*svc_.metadata, api::VisualObjectType::SkinnedMeshRenderer);
        if (!smr_type.call.returned || !smr_type.object)
            return;

        const auto arr_res = svc_.scene_objects->Components(model_go, smr_type.object, true);
        if (!arr_res.call.returned || !arr_res.object)
            return;

        const auto len_res = svc_.managed_arrays->Length(arr_res.object);
        if (!len_res.read.returned || len_res.value <= 0)
            return;

        const std::int32_t capped = std::min<std::int32_t>(len_res.value, 64);
        for (std::int32_t i = 0; i < capped; ++i) {
            const auto item = svc_.managed_arrays->Get(arr_res.object, i);
            if (!item.call.returned || !item.object || !svc_.cameras->IsUnityAlive(item.object))
                continue;
            std::string name;
            (void)svc_.cameras->ReadUnityObjectNameAscii(item.object, name);
            if (ContainsAsciiCI(name, "face") || ContainsAsciiCI(name, "eye") ||
                ContainsAsciiCI(name, "mouth") || ContainsAsciiCI(name, "brow") ||
                ContainsAsciiCI(name, "lash") || ContainsAsciiCI(name, "tongue") ||
                ContainsAsciiCI(name, "teeth")) {
                if (api::ManagedRootId smr_id = KeepRootSafe(item.object))
                    face_smr_roots_.push_back(smr_id);
            }
        }
        smr_scanned_ = true;
        if (svc_.log) {
            svc_.log("FirstPersonRig: scanned character rid=" + std::to_string(rid) +
                     " SMRs=" + std::to_string(len_res.value) +
                     " face_matches=" + std::to_string(face_smr_roots_.size()));
        }
    } catch (...) {
    }
}

void FirstPersonRig::SampleStandingHeight(const api::WorldFrame& frame) noexcept {
    if (!frame.world) {
        has_char_height_ = false;
        char_eye_height_m_ = 0.0f;
        char_runtime_id_ = 0u;
        return;
    }
    if (!svc_.metadata || !svc_.roots || !svc_.cameras || !svc_.world_placement ||
        !svc_.entity_access || !svc_.actor_control || !t_char_model_) {
        return;
    }
    const std::uint64_t now = NowMonotonicMs();
    if (now - last_char_sample_ms_ < 150u)
        return;
    last_char_sample_ms_ = now;

    auto* player = svc_.world_placement->PlayerEntity(frame);
    if (!player) {
        has_char_height_ = false;
        char_eye_height_m_ = 0.0f;
        char_runtime_id_ = 0u;
        return;
    }
    const auto snap = svc_.world_placement->ReadEntity(player);
    if (!snap.ready)
        return;
    const auto ent_snap = svc_.entity_access->Read(player);
    const std::uint32_t rid = ent_snap.runtime_id.read.returned ? ent_snap.runtime_id.value : 0u;
    if (rid != 0u && rid != char_runtime_id_) {
        has_char_height_ = false;
        char_eye_height_m_ = 0.0f;
        char_runtime_id_ = rid;
        char_height_samples_ = 0;
    }
    if (has_char_height_ && char_height_samples_ >= 10u && rid != 0u && rid == char_runtime_id_)
        return;

    const auto cm_type = svc_.metadata->ManagedType(t_char_model_);
    if (!cm_type.call.returned || !cm_type.object)
        return;
    const auto comp_res = svc_.entity_access->Component(player, cm_type.object);
    if (!comp_res.call.returned || !comp_res.object)
        return;

    if (!head_name_root_) {
        const auto s = svc_.metadata->NewStringUtf8("Head");
        if (s.call.returned && s.object)
            head_name_root_ = KeepRootSafe(s.object);
    }
    if (!head_name_root_)
        return;
    const auto head_name_obj = svc_.roots->Target(head_name_root_);
    if (!head_name_obj.call.returned || !head_name_obj.object)
        return;

    const auto head_res = svc_.actor_control->ModelHead(comp_res.object, head_name_obj.object);
    if (!head_res.call.returned || !head_res.object || !svc_.cameras->IsUnityAlive(head_res.object))
        return;

    api::Position3 head_pos{};
    if (!svc_.cameras->ReadTransformPosition(head_res.object, head_pos))
        return;

    const float eye_h = (head_pos.y - snap.position.y) + 0.065f;
    if (eye_h >= kMinCharEyeHeightM && eye_h <= 2.40f) {
        char_eye_height_m_ = has_char_height_ ? std::max(char_eye_height_m_, eye_h) : eye_h;
        has_char_height_ = true;
        char_runtime_id_ = rid;
        ++char_height_samples_;
    }
}

void FirstPersonRig::UpdateWorldFrame(const api::WorldFrame& frame, bool want_fp) noexcept {
    eligible_ = false;
    target_unity_frame_ = -1;
    SafeReleaseRoot(freelook_root_);

    if (!want_fp || !frame.world) {
        session_active_ = false;
        over_limit_ = false;
        close_to_head_ = false;
        SampleStandingHeight(frame);
        return;
    }

    if (!player_loop_ready_ || !has_api_) {
        session_active_ = false;
        over_limit_ = false;
        close_to_head_ = false;
        SampleStandingHeight(frame);
        return;
    }

    std::int32_t unity_frame = 0;
    if (!svc_.render_targets->FrameCount(unity_frame)) {
        session_active_ = false;
        return;
    }

    void* main_cam = svc_.cameras->MainCamera();
    if (!main_cam) {
        session_active_ = false;
        return;
    }
    void* freelook = svc_.cameras->ActiveFreeLookCamera(main_cam);
    if (!freelook) {
        session_active_ = false;
        return;
    }

    auto* player = svc_.world_placement->PlayerEntity(frame);
    if (!player) {
        session_active_ = false;
        return;
    }
    const auto snap = svc_.world_placement->ReadEntity(player);
    if (!snap.ready) {
        session_active_ = false;
        return;
    }

    const auto cm_type = svc_.metadata->ManagedType(t_char_model_);
    if (!cm_type.call.returned || !cm_type.object) {
        session_active_ = false;
        return;
    }
    const auto comp_res = svc_.entity_access->Component(player, cm_type.object);
    if (!comp_res.call.returned || !comp_res.object) {
        session_active_ = false;
        return;
    }

    bool vis = true;
    if (svc_.cameras->ReadCharacterModelVisible(comp_res.object, vis) && !vis) {
        session_active_ = false;
        return;
    }

    if (!head_name_root_) {
        const auto s = svc_.metadata->NewStringUtf8("Head");
        if (s.call.returned && s.object)
            head_name_root_ = KeepRootSafe(s.object);
    }
    if (!head_name_root_) {
        session_active_ = false;
        return;
    }
    const auto head_name_obj = svc_.roots->Target(head_name_root_);
    if (!head_name_obj.call.returned || !head_name_obj.object) {
        session_active_ = false;
        return;
    }

    const auto head_res = svc_.actor_control->ModelHead(comp_res.object, head_name_obj.object);
    if (!head_res.call.returned || !head_res.object || !svc_.cameras->IsUnityAlive(head_res.object)) {
        session_active_ = false;
        return;
    }

    void* model_go = svc_.cameras->GetCharacterModelGameObject(comp_res.object);
    const auto ent_snap = svc_.entity_access->Read(player);
    const std::uint32_t rid = ent_snap.runtime_id.read.returned ? ent_snap.runtime_id.value : 0u;

    void* cached_model_go = ResolveRootAlive(model_go_root_);
    void* cached_raw_head = ResolveRootAlive(raw_attach_head_root_);
    void* head_tr = ResolveRootAlive(resolved_head_root_);
    const bool model_changed =
        (rid != char_rid_) ||
        (model_go != nullptr && model_go != cached_model_go) ||
        (head_res.object != cached_raw_head) ||
        (head_tr == nullptr);

    if (model_changed) {
        ClearCachedModel();
        char_rid_ = rid;
        if (model_go)
            model_go_root_ = KeepRootSafe(model_go);
        raw_attach_head_root_ = KeepRootSafe(head_res.object);

        head_tr = head_res.object;
        if (svc_.visual_objects) {
            std::string head_name;
            (void)svc_.cameras->ReadUnityObjectNameAscii(head_tr, head_name);
            const auto parent_res = svc_.visual_objects->ParentTransform(head_tr);
            if (parent_res.call.returned && parent_res.object && svc_.cameras->IsUnityAlive(parent_res.object)) {
                std::string parent_name;
                (void)svc_.cameras->ReadUnityObjectNameAscii(parent_res.object, parent_name);
                if ((ContainsAsciiCI(head_name, "attach") || ContainsAsciiCI(head_name, "point") ||
                     ContainsAsciiCI(head_name, "effect")) &&
                    ContainsAsciiCI(parent_name, "head")) {
                    head_tr = parent_res.object;
                }
            }
        }
        resolved_head_root_ = KeepRootSafe(head_tr);
        if (!resolved_head_root_) {
            session_active_ = false;
            return;
        }
    }

    if (model_go && !smr_scanned_ && (NowMonotonicMs() - last_smr_retry_ms_) >= 500u) {
        RefreshFaceRenderers(model_go, rid);
    }

    if (!has_char_height_ || char_height_samples_ < 30u || char_runtime_id_ != rid) {
        api::Position3 head_pos{};
        if (svc_.cameras->ReadTransformPosition(head_tr, head_pos)) {
            const float eye_h = (head_pos.y - snap.position.y) + 0.065f;
            if (eye_h >= kMinCharEyeHeightM && eye_h <= 2.40f) {
                const bool same_char = has_char_height_ && (char_runtime_id_ == rid);
                char_eye_height_m_ = same_char ? std::max(char_eye_height_m_, eye_h) : eye_h;
                has_char_height_ = true;
                char_runtime_id_ = rid;
                char_height_samples_ = same_char ? (char_height_samples_ + 1u) : 1u;
            }
        }
    }

    freelook_root_ = KeepRootSafe(freelook);
    if (!freelook_root_) {
        session_active_ = false;
        return;
    }

    player_pos_ = FromPos3(snap.position);
    player_rot_ = Normalize(FromRot4(snap.rotation));
    target_unity_frame_ = unity_frame;
    eligible_ = true;
}

void FirstPersonRig::OnAnimationStage(const BridgeToGamePayload& bp, AnchorSolverState& anchor_state,
                                      float eff_scale) noexcept {
    if (!has_api_ || !player_loop_ready_)
        return;

    std::int32_t unity_frame = 0;
    if (!svc_.render_targets->FrameCount(unity_frame))
        return;
    if (unity_frame == anim_unity_frame_)
        return;

    if (HasPendingRestore())
        RestorePerFrameState(true);
    active_this_frame_ = false;
    head_hidden_this_frame_ = false;

    if (!eligible_ || target_unity_frame_ != unity_frame) {
        session_active_ = false;
        return;
    }

    void* head_tr = ResolveRootAlive(resolved_head_root_);
    void* freelook = ResolveRootAlive(freelook_root_);
    if (!head_tr || !freelook) {
        eligible_ = false;
        session_active_ = false;
        return;
    }

    void* main_cam = svc_.cameras->MainCamera();
    if (!main_cam || svc_.cameras->ActiveFreeLookCamera(main_cam) != freelook) {
        eligible_ = false;
        session_active_ = false;
        return;
    }

    anim_unity_frame_ = unity_frame;

    const FpSubMode fp_sub_mode =
        (bp.fp_sub_mode <= 2u) ? static_cast<FpSubMode>(bp.fp_sub_mode) : FpSubMode::HeadDrivenEyeLocked;

    const UnityPose hmd_head_u = XrPoseToUnity(bp.head_pose);
    float hmd_yaw_rad = 0.0f;
    const bool hmd_yaw_ok = TryExtractYawY(hmd_head_u.rot, hmd_yaw_rad);

    float body_yaw_rad = 0.0f;
    (void)TryExtractYawY(player_rot_, body_yaw_rad);
    const Quat body_yaw_rot = QuatFromYawY(body_yaw_rad);

    float cur_xaxis_deg = body_yaw_rad * kRadToDegF;
    const bool has_xaxis = svc_.cameras->ReadFreeLookXAxis(freelook, cur_xaxis_deg);

    const bool recenter_requested =
        !anchor_state.recenter_initialized || (bp.recenter_counter != anchor_state.last_recenter_counter);

    if (!session_active_) {
        session_active_ = true;
        over_limit_ = false;
        close_to_head_ = false;
        anchor_state.recenter_pos = hmd_head_u.pos;
        if (hmd_yaw_ok)
            anchor_state.recenter_yaw_rad = hmd_yaw_rad;
        anchor_state.recenter_initialized = true;
        anchor_state.last_recenter_counter = bp.recenter_counter;
        base_yaw_deg_ = WrapAngleDeg(cur_xaxis_deg);
        last_written_xaxis_deg_ = cur_xaxis_deg;
        last_vr_yaw_rad_ = base_yaw_deg_ * kDegToRadF;
        last_sub_mode_ = fp_sub_mode;
    } else if (recenter_requested) {
        anchor_state.recenter_pos = hmd_head_u.pos;
        if (hmd_yaw_ok)
            anchor_state.recenter_yaw_rad = hmd_yaw_rad;
        anchor_state.recenter_initialized = true;
        anchor_state.last_recenter_counter = bp.recenter_counter;
        base_yaw_deg_ = WrapAngleDeg(body_yaw_rad * kRadToDegF);
        bind_valid_ = false;
    } else if (last_sub_mode_ == FpSubMode::FollowHead6Dof && fp_sub_mode != FpSubMode::FollowHead6Dof) {
        const float rel_hmd_yaw = hmd_yaw_ok ? (hmd_yaw_rad - anchor_state.recenter_yaw_rad) : 0.0f;
        base_yaw_deg_ = WrapAngleDeg((last_vr_yaw_rad_ - rel_hmd_yaw) * kRadToDegF);
        last_written_xaxis_deg_ = cur_xaxis_deg;
    } else if (has_xaxis && fp_sub_mode != FpSubMode::FollowHead6Dof) {
        const float native_delta_deg = WrapAngleDeg(cur_xaxis_deg - last_written_xaxis_deg_);
        base_yaw_deg_ = WrapAngleDeg(base_yaw_deg_ + native_delta_deg);
    }
    last_sub_mode_ = fp_sub_mode;

    const Quat yaw_align = QuatFromYawY(base_yaw_deg_ * kDegToRadF - anchor_state.recenter_yaw_rad);
    const Quat hmd_world_rot = Normalize(yaw_align * hmd_head_u.rot);

    api::Rotation4 head_anim_rot_api{};
    api::Position3 head_anim_scale_api{1.0f, 1.0f, 1.0f};
    if (!svc_.cameras->ReadTransformRotation(head_tr, head_anim_rot_api))
        return;
    const bool has_saved_scale = svc_.cameras->ReadTransformLocalScale(head_tr, head_anim_scale_api);
    const Quat head_anim_rot = FromRot4(head_anim_rot_api);

    if (!bind_valid_) {
        head_bind_ = SnapBoneAxisMap(body_yaw_rot, head_anim_rot);
        bind_valid_ = true;
    }

    const Quat head_canonical_rot = Normalize(head_anim_rot * Conjugate(head_bind_));

    api::ManagedRootId saved_root = KeepRootSafe(head_tr);
    if (!saved_root)
        return;
    saved_head_root_ = saved_root;
    saved_head_rot_ = head_anim_rot;
    saved_head_scale_ = FromPos3(head_anim_scale_api);
    rot_modified_ = false;
    scale_modified_ = false;

    if (fp_sub_mode != FpSubMode::FollowHead6Dof) {
        const Quat target_bone_rot = Normalize(hmd_world_rot * head_bind_);
        if (svc_.cameras->WriteTransformRotation(head_tr, ToRot4(target_bone_rot))) {
            rot_modified_ = true;
            written_head_rot_ = target_bone_rot;
        }
    }

    api::Position3 head_pos_after_api{};
    if (!svc_.cameras->ReadTransformPosition(head_tr, head_pos_after_api)) {
        RestorePerFrameState(false);
        return;
    }

    const float phys_ipd_m = std::max(ComputePhysicalIpdMeters(bp.eye_pose[0], bp.eye_pose[1]), 0.045f);
    const float eff_ipd_mm = (phys_ipd_m / eff_scale) * 1000.0f;

    FirstPersonEyeInput fp_in{};
    fp_in.sub_mode = fp_sub_mode;
    fp_in.head_bone_world_pos = FromPos3(head_pos_after_api);
    fp_in.head_canonical_rot = head_canonical_rot;
    fp_in.body_root_pos = player_pos_;
    fp_in.char_eye_height_m = has_char_height_ ? char_eye_height_m_ : 1.50f;
    fp_in.hmd_world_rot = hmd_world_rot;
    fp_in.world_scale = eff_scale;
    fp_in.eye_forward_m = std::clamp(bp.fp_eye_forward_m, kMinFpEyeForwardM, 0.25f);
    fp_in.eye_up_m = std::clamp(bp.fp_eye_up_m, -0.10f, kMaxFpEyeUpM);
    fp_in.recenter_pos = anchor_state.recenter_pos;
    fp_in.recenter_yaw_rad = anchor_state.recenter_yaw_rad;
    fp_in.stage_floor_valid = (bp.stage_floor_valid != 0u);
    fp_in.stage_eye_height_m = bp.stage_eye_height_m;
    fp_in.hmd_head = bp.head_pose;
    fp_in.hmd_eye[0] = bp.eye_pose[0];
    fp_in.hmd_eye[1] = bp.eye_pose[1];
    fp_in.prev_close_to_head = close_to_head_;
    const SolvedFirstPersonEyes solved = SolveFirstPersonStereoEyes(fp_in);
    close_to_head_ = solved.close_to_head;

    float rel_yaw_deg = 0.0f, rel_pitch_deg = 0.0f, rel_roll_deg = 0.0f;
    const Quat rel_ref_rot = (fp_sub_mode == FpSubMode::FollowHead6Dof) ? head_canonical_rot : body_yaw_rot;
    ComputeHeadRelativeAnglesDeg(rel_ref_rot, solved.view_world_rot, rel_yaw_deg, rel_pitch_deg, rel_roll_deg);
    over_limit_ = UpdateHeadOverLimit(over_limit_, rel_yaw_deg, rel_pitch_deg, rel_roll_deg);

    float vr_world_yaw_rad = last_vr_yaw_rad_;
    if (TryExtractYawY(solved.view_world_rot, vr_world_yaw_rad))
        last_vr_yaw_rad_ = vr_world_yaw_rad;
    const float vr_world_yaw_deg = WrapAngleDeg(vr_world_yaw_rad * kRadToDegF);
    if (has_xaxis && svc_.cameras->WriteFreeLookXAxis(freelook, vr_world_yaw_deg))
        last_written_xaxis_deg_ = vr_world_yaw_deg;

    const FpHeadHideMode hide_mode =
        (bp.fp_head_hide_mode <= 2u) ? static_cast<FpHeadHideMode>(bp.fp_head_hide_mode) : FpHeadHideMode::Auto;
    const bool force_head_collapse =
        over_limit_ || (fp_sub_mode == FpSubMode::HeadDrivenFixedHeight && close_to_head_);
    bool collapse_head = false;
    bool disable_face_smrs = false;
    if (hide_mode == FpHeadHideMode::AlwaysHead || force_head_collapse) {
        collapse_head = true;
    } else if (hide_mode == FpHeadHideMode::HideFace) {
        if (!face_smr_roots_.empty())
            disable_face_smrs = true;
        else
            collapse_head = true;
    }

    if (disable_face_smrs) {
        std::size_t alive_smrs = 0;
        for (api::ManagedRootId rid_smr : face_smr_roots_) {
            void* smr = ResolveRootAlive(rid_smr);
            if (!smr)
                continue;
            ++alive_smrs;
            bool en = false;
            if (svc_.cameras->ReadRendererEnabled(smr, en) && en) {
                // A23: Root SMR BEFORE disabling it so restore can never miss a disabled renderer if rooting fails!
                api::ManagedRootId dis_id = KeepRootSafe(smr);
                if (!dis_id)
                    continue;
                if (svc_.cameras->WriteRendererEnabled(smr, false)) {
                    disabled_smr_roots_.push_back(dis_id);
                } else {
                    SafeReleaseRoot(dis_id);
                }
            }
        }
        if (alive_smrs == 0) {
            smr_scanned_ = false;
            collapse_head = true;
        } else {
            head_hidden_this_frame_ = !disabled_smr_roots_.empty();
        }
    }

    if (collapse_head && has_saved_scale) {
        if (svc_.cameras->WriteTransformLocalScale(head_tr, api::Position3{0.0001f, 0.0001f, 0.0001f})) {
            scale_modified_ = true;
            head_hidden_this_frame_ = true;
        }
    }

    frame_result_.active = true;
    frame_result_.head_hidden = head_hidden_this_frame_;
    frame_result_.over_limit = over_limit_;
    frame_result_.solved = solved;
    frame_result_.used_pose[0] = bp.eye_pose[0];
    frame_result_.used_pose[1] = bp.eye_pose[1];
    frame_result_.used_fov[0] = bp.eye_fov[0];
    frame_result_.used_fov[1] = bp.eye_fov[1];
    frame_result_.used_pose_seq = bp.hmd_pose_seq;
    frame_result_.used_world_scale = eff_scale;
    frame_result_.used_ipd_mm = eff_ipd_mm;

    anchor_state.last_mode = AnchorMode::FirstPersonOverworld;
    anchor_state.has_last_effective = true;
    if (fp_sub_mode == FpSubMode::FollowHead6Dof) {
        anchor_state.last_effective_anchor = UnityPose{solved.char_eye_pos, head_canonical_rot};
    } else {
        const Quat fp_anchor_rot = QuatFromYawY(base_yaw_deg_ * kDegToRadF);
        const float inv_scale = 1.0f / std::max(eff_scale, 0.05f);
        const Vec3 head_rel_world = Rotate(yaw_align, (hmd_head_u.pos - anchor_state.recenter_pos) * inv_scale);
        anchor_state.last_effective_anchor = UnityPose{solved.eye_center - head_rel_world, fp_anchor_rot};
    }
    anchor_state.last_valid_head_world_yaw_rad = last_vr_yaw_rad_;

    active_this_frame_ = true;
}

bool FirstPersonRig::TryConsumeFrameResult(std::int32_t unity_frame, FirstPersonFrameResult& out) const noexcept {
    if (!active_this_frame_ || anim_unity_frame_ != unity_frame)
        return false;
    out = frame_result_;
    return true;
}

} // namespace hksr::vr::plugin
