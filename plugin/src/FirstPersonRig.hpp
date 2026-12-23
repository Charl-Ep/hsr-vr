#pragma once

#include <hksr/control/ActorControl.hpp>
#include <hksr/entity/EntityAccess.hpp>
#include <hksr/managed/ManagedArrays.hpp>
#include <hksr/managed/ManagedRoots.hpp>
#include <hksr/metadata/RuntimeMetadata.hpp>
#include <hksr/unity/CameraAccess.hpp>
#include <hksr/unity/RenderTargets.hpp>
#include <hksr/unity/SceneObjects.hpp>
#include <hksr/unity/VisualObjects.hpp>
#include <hksr/world/WorldFrames.hpp>
#include <hksr/world/WorldPlacement.hpp>
#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/VrMath.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hksr::vr::plugin {

struct FirstPersonRigServices {
    api::RuntimeMetadata* metadata = nullptr;
    api::ManagedRoots* roots = nullptr;
    const api::CameraAccess* cameras = nullptr;
    const api::RenderTargets* render_targets = nullptr;
    const api::WorldPlacement* world_placement = nullptr;
    const api::EntityAccess* entity_access = nullptr;
    const api::ActorControl* actor_control = nullptr;
    const api::SceneObjects* scene_objects = nullptr;
    const api::VisualObjects* visual_objects = nullptr;
    const api::ManagedArrays* managed_arrays = nullptr;
    std::function<void(const std::string&)> log;
};

struct FirstPersonFrameResult {
    bool active = false;
    bool head_hidden = false;
    bool over_limit = false;
    SolvedFirstPersonEyes solved{};
    XrPoseData used_pose[2]{};
    XrFovData used_fov[2]{};
    std::uint64_t used_pose_seq = 0;
    float used_world_scale = 1.0f;
    float used_ipd_mm = 64.0f;
};

// Overworld True First-Person rig + unified peak-latched character standing eye height tracker.
// Built strictly on Hksr::Api semantic services; fixes A23 (root Face SMR BEFORE disabling).
class FirstPersonRig {
  public:
    FirstPersonRig() = default;
    ~FirstPersonRig() = default;
    FirstPersonRig(const FirstPersonRig&) = delete;
    FirstPersonRig& operator=(const FirstPersonRig&) = delete;

    void Initialize(const FirstPersonRigServices& services);
    void SetPlayerLoopReady(bool ready) noexcept { player_loop_ready_ = ready; }

    // Called once per WorldFrame to acquire Overworld FreeLook eligibility & sample standing character height.
    void UpdateWorldFrame(const api::WorldFrame& frame, bool want_fp) noexcept;

    // Called immediately before PostLateUpdate.UpdateAllSkinnedMeshes on Unity's main thread.
    void OnAnimationStage(const BridgeToGamePayload& bp, AnchorSolverState& anchor_state,
                          float eff_scale) noexcept;

    // Restores Head bone rotation/scale and disabled Face SMRs (called immediately after stereo eyes or on safety-net).
    void RestorePerFrameState(bool delayed_cleanup = false) noexcept;

    // Full teardown on VR idle / session switch / shutdown.
    void ResetSession() noexcept;
    void ClearCachedModel() noexcept;
    void Shutdown() noexcept;

    bool TryConsumeFrameResult(std::int32_t unity_frame, FirstPersonFrameResult& out) const noexcept;

    bool HasCharacterHeight() const noexcept { return has_char_height_; }
    float CharacterEyeHeightM() const noexcept { return char_eye_height_m_; }
    std::uint32_t CharacterRuntimeId() const noexcept { return char_runtime_id_; }
    bool HasPendingRestore() const noexcept { return saved_head_root_ != 0 || !disabled_smr_roots_.empty(); }

  private:
    void SafeReleaseRoot(api::ManagedRootId& id) noexcept;
    api::ManagedRootId KeepRootSafe(void* obj) noexcept;
    void* ResolveRootAlive(api::ManagedRootId id) const noexcept;
    void RefreshFaceRenderers(void* model_go, std::uint32_t rid) noexcept;
    void SampleStandingHeight(const api::WorldFrame& frame) noexcept;

    FirstPersonRigServices svc_{};
    api::RuntimeType t_char_model_{};
    api::ManagedRootId head_name_root_ = 0;
    bool player_loop_ready_ = false;
    bool has_api_ = false;

    // Unified peak-latched standing eye height
    float char_eye_height_m_ = 0.0f;
    bool has_char_height_ = false;
    std::uint32_t char_runtime_id_ = 0;
    std::uint32_t char_height_samples_ = 0;
    std::uint64_t last_char_sample_ms_ = 0;

    // 1P eligibility & session state
    bool eligible_ = false;
    bool session_active_ = false;
    bool active_this_frame_ = false;
    bool head_hidden_this_frame_ = false;
    bool over_limit_ = false;
    bool close_to_head_ = false;
    std::int32_t target_unity_frame_ = -1;
    std::int32_t anim_unity_frame_ = -1;

    Vec3 player_pos_{};
    Quat player_rot_{};
    std::uint32_t char_rid_ = 0;

    api::ManagedRootId model_go_root_ = 0;
    api::ManagedRootId raw_attach_head_root_ = 0;
    api::ManagedRootId resolved_head_root_ = 0;
    api::ManagedRootId freelook_root_ = 0;
    std::vector<api::ManagedRootId> face_smr_roots_;
    bool smr_scanned_ = false;
    std::uint64_t last_smr_retry_ms_ = 0;

    bool bind_valid_ = false;
    Quat head_bind_{0.0f, 0.0f, 0.0f, 1.0f};

    FpSubMode last_sub_mode_ = FpSubMode::HeadDrivenEyeLocked;
    float base_yaw_deg_ = 0.0f;
    float last_written_xaxis_deg_ = 0.0f;
    float last_vr_yaw_rad_ = 0.0f;

    FirstPersonFrameResult frame_result_{};

    // Per-frame saved character head/SMR state
    api::ManagedRootId saved_head_root_ = 0;
    bool rot_modified_ = false;
    bool scale_modified_ = false;
    Quat saved_head_rot_{};
    Quat written_head_rot_{};
    Vec3 saved_head_scale_{1.0f, 1.0f, 1.0f};
    std::vector<api::ManagedRootId> disabled_smr_roots_;
};

} // namespace hksr::vr::plugin
