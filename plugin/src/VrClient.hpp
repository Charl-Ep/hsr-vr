#pragma once

#include "Dx11FrameTransport.hpp"
#include "FirstPersonRig.hpp"
#include "InProcessMouseInjector.hpp"
#include "adapters/CrpStereoAdapter.hpp"

#include <hksr/animation/OfficialCatalog.hpp>
#include <hksr/control/ActorControl.hpp>
#include <hksr/control/MouseMode.hpp>
#include <hksr/entity/EntityAccess.hpp>
#include <hksr/managed/ManagedArrays.hpp>
#include <hksr/managed/ManagedRoots.hpp>
#include <hksr/rendering/GraphicsOverrides.hpp>
#include <hksr/runtime/RuntimeHost.hpp>
#include <hksr/unity/CameraAccess.hpp>
#include <hksr/unity/ComponentConfig.hpp>
#include <hksr/unity/PlayerLoop.hpp>
#include <hksr/unity/RenderTargets.hpp>
#include <hksr/unity/SceneObjects.hpp>
#include <hksr/unity/VisualObjects.hpp>
#include <hksr/world/WorldPlacement.hpp>
#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/VrLocalization.hpp>
#include <hksr_vr/VrMath.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace hksr::vr::plugin {

class VrClient final : public api::RuntimeClient {
  public:
    VrClient(SharedStateRegion& shared, Dx11FrameTransport& transport,
             std::function<void(const std::string&)> log);
    ~VrClient() override;

    void Prepare(api::RuntimeMetadata& metadata) override;
    bool WantsPreWorldFrames() const noexcept override { return true; }
    bool Frame(const api::WorldFrame& frame, bool stop_requested) override;
    void SetOverlayPointerPublisher(InProcessMouseInjector::OverlayPointerPublisher publisher) {
        mouse_injector_.BindOverlayPointerPublisher(std::move(publisher));
    }

    // Callbacks invoked on Unity's main thread
    void OnInputUpdatePre() noexcept;
    void OnAnimationStageHook() noexcept;
    void OnPreRenderHook() noexcept;
    void OnPostFinishFrameHook() noexcept;
    void OnCppUpdateUiPost(void* cpp_pipeline) noexcept;

    bool ShouldSuppressUiBlur() const noexcept {
        return vr_session_active_ && vr_hud_blur_suppress_active_;
    }
    CrpStereoAdapter::ScopedUiBlurMask BeginScopedUiBlurSuppression() noexcept {
        return temporal_.BeginScopedUiPassBlurSuppression();
    }
    void EndScopedUiBlurSuppression(const CrpStereoAdapter::ScopedUiBlurMask& mask) noexcept {
        temporal_.EndScopedUiPassBlurSuppression(mask);
    }

  private:
    struct PersistentRt {
        api::ManagedRootId root = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> d3d_tex;
    };

    bool InstallHooks() noexcept;
    void DisableHooks() noexcept;
    void ShutdownOnGameThread() noexcept;

    bool EnsurePersistentRt(PersistentRt& slot, std::uint32_t width, std::uint32_t height) noexcept;
    bool ResolvePersistentRtNativeTex(PersistentRt& slot, void* rt_obj) noexcept;
    void ReleasePersistentRt(PersistentRt& slot) noexcept;
    void ReleaseAllVrRts() noexcept;

    void SafeReleaseRoot(api::ManagedRootId& id) noexcept;
    api::ManagedRootId KeepRootSafe(void* obj) noexcept;
    void* ResolveRootAlive(api::ManagedRootId id) const noexcept;

    struct PendingRenderBarrier {
        std::int32_t token = 0;
        std::uint64_t session_epoch = 0;
    };

    float ResolveEffectiveWorldScale(const BridgeToGamePayload& bp) const noexcept;
    void CheckBridgeSessionChange(const BridgeToGamePayload& bp) noexcept;
    void ApplyHudCamerasVisible(bool visible) noexcept;
    void RestoreMainCameraState() noexcept;
    void FinishPendingVrPass(bool delayed_fp_cleanup) noexcept;
    void RestoreAllVrState() noexcept;
    RenderWaitResult SyncRenderThreadNow(std::int32_t* out_token = nullptr) noexcept;
    void PublishIdleHeartbeat(const std::string& status) noexcept;
    void PollGameLanguage(std::uint64_t now_ms) noexcept;
    bool ReadBridgeCached(BridgeToGamePayload& out) noexcept;

    void ExecuteRouteB2(void* main_cam, void* main_tr, const BridgeToGamePayload& bp,
                        const SolvedStereoEyes& solved, const XrPoseData (&used_pose)[2],
                        const XrFovData (&used_fov)[2], std::uint64_t used_pose_seq,
                        std::uint32_t effective_anchor_mode, bool fp_active_commit,
                        bool fp_head_hidden_commit, bool fp_over_limit_commit,
                        float near_clip, float far_clip, float eff_scale, float eff_ipd_mm,
                        std::uint64_t pair_id, std::uint64_t unity_frame,
                        const std::string& status_base) noexcept;

    SharedStateRegion& shared_;
    Dx11FrameTransport& transport_;
    std::function<void(const std::string&)> log_;

    // Official Hksr::Api semantic services
    api::RuntimeMetadata* metadata_ = nullptr;
    std::unique_ptr<api::ManagedRoots> roots_;
    std::unique_ptr<api::PlayerLoopCallbacks> player_loop_;
    std::unique_ptr<api::CameraAccess> cameras_;
    std::unique_ptr<api::RenderTargets> render_targets_;
    std::unique_ptr<api::GraphicsOverrides> graphics_;
    std::unique_ptr<api::WorldPlacement> world_placement_;
    std::unique_ptr<api::EntityAccess> entity_access_;
    std::unique_ptr<api::ActorControl> actor_control_;
    std::unique_ptr<api::SceneObjects> scene_objects_;
    std::unique_ptr<api::VisualObjects> visual_objects_;
    std::unique_ptr<api::ManagedArrays> managed_arrays_;
    std::unique_ptr<api::OfficialCatalog> official_catalog_;
    std::unique_ptr<api::MouseModeLease> mouse_mode_lease_;

    // VR-specific private plugin modules
    CrpStereoAdapter temporal_;
    FirstPersonRig fp_rig_;
    InProcessMouseInjector mouse_injector_;

    // VR-specific CRP IL2CPP detour methods (only 2 private detours remain)
    api::Method cpp_update_ui_{};
    api::Method cacd_update_dynamic_data_{};

    bool core_ready_ = false;
    bool hooks_attempted_ = false;
    bool player_loop_active_ = false;
    bool ui_hook_installed_ = false;
    bool cacd_hook_installed_ = false;
    bool vr_session_active_ = false;
    bool vr_hud_blur_suppress_active_ = false;
    bool vr_rts_allocated_ = false;
    std::uint64_t vr_suspend_since_ms_ = 0;
    bool in_sync_eye_render_ = false;
    bool logged_rt_err_ = false;
    std::uint64_t vr_session_epoch_ = 1;
    PendingRenderBarrier pending_barrier_{};

    AnchorSolverState anchor_state_{};

    // Bridge session tracking for clean reset on Bridge restart / OpenXR reconnect (A30)
    std::uint32_t last_bridge_pid_ = 0;
    std::uint32_t last_tracking_epoch_ = 0;

    // Cached Bridge payload to survive brief seqlock contention without VR teardown
    BridgeToGamePayload cached_bridge_{};
    std::uint64_t cached_bridge_ms_ = 0;

    // Persistent VR RenderTargets (recreated only on resolution change; zero per-frame RT churn)
    PersistentRt left_rt_{};
    PersistentRt right_rt_{};

    // GC-rooted saved native MainCamera state restored cleanly at the end/start of every frame (A26)
    bool main_cam_saved_ = false;
    api::ManagedRootId saved_main_cam_root_ = 0;
    api::ManagedRootId saved_main_tr_root_ = 0;
    api::ManagedRootId saved_target_tex_root_ = 0;
    UnityPose saved_native_pose_{};
    float saved_near_clip_ = 0.05f;
    std::int32_t saved_culling_mask_ = -1;
    bool has_saved_target_tex_ = false;
    bool has_saved_near_ = false;
    bool has_saved_mask_ = false;
    bool has_saved_physical_ = false;
    bool saved_use_physical_ = false;
    bool projection_modified_ = false;
    bool logged_native_cam_mode_ = false;

    // GC-rooted HUD camera hide tracking (A26)
    api::ManagedRootId hid_ui_cam_root_ = 0;
    api::ManagedRootId hid_ui3d_cam_root_ = 0;
    bool pass3_aa_overridden_ = false;
    api::AntiAliasingMode pass3_prev_aa_ = api::AntiAliasingMode::Native;

    // Frame counters & telemetry
    std::int32_t last_unity_frame_ = -1;
    std::uint64_t next_pair_id_ = 0;
    std::uint64_t last_idle_heartbeat_ms_ = 0;
    std::uint64_t last_lang_poll_ms_ = 0;
    std::uint32_t cached_game_language_ = 0;
    float last_native_fov_deg_ = 45.0f;
};

} // namespace hksr::vr::plugin
