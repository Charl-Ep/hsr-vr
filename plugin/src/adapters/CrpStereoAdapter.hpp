#pragma once

#include <hksr/managed/ManagedRoots.hpp>
#include <hksr/metadata/RuntimeMetadata.hpp>
#include <hksr/unity/CameraAccess.hpp>
#include <hksr/unity/RenderTargets.hpp>
#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/VrMath.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hksr::vr::plugin {

// Isolated VR-specific CRP stereo temporal history & Pass-3 UI blur adapter.
// Reuses Hksr::Api::CameraAccess and RenderTargets; owns ONLY VR-specific private hooks/layouts:
//   - A2-Lite: UnityPlayer.dll g_CRPManager/g_RTTable per-eye history swap + Camera._PreviousVP isolation
//   - A3+: CRPipelineAsset SSGI/SSR temporal suppression
//   - Pass-3 UIBlur suppression: CRPipelineAsset.uiBlurSettings + RPG.CustomRP.UIPassSettings static blur flags
class CrpStereoAdapter {
  public:
    explicit CrpStereoAdapter(std::function<void(const std::string&)> log);
    ~CrpStereoAdapter() = default;
    CrpStereoAdapter(const CrpStereoAdapter&) = delete;
    CrpStereoAdapter& operator=(const CrpStereoAdapter&) = delete;

    // Metadata-only prepare (safe on worker thread; defers managed object allocation to main thread, A17).
    void Prepare(api::RuntimeMetadata& metadata, api::ManagedRoots* roots,
                 const api::CameraAccess* cameras, const api::RenderTargets* render_targets);

    struct ScopedUiBlurMask {
        bool suppressed[3]{false, false, false};
    };
    ScopedUiBlurMask BeginScopedUiPassBlurSuppression() noexcept;
    void EndScopedUiPassBlurSuppression(const ScopedUiBlurMask& mask) noexcept;

    void SuppressUiPassSettingsBlur() noexcept;
    void RestoreUiPassSettingsBlur() noexcept;

    void OnFrameStart() noexcept;

    TemporalMode BeginVrEye(TemporalMode requested_mode, std::uint32_t eye, void* main_cam,
                            const UnityMatrix4x4& eye_proj) noexcept;
    void CommitPendingEyeVp(std::uint32_t eye) noexcept;
    void DiscardPendingVrEye(std::uint32_t eye) noexcept;

    void BeginHudPass() noexcept;
    void EndHudPass() noexcept;
    void OnVrIdle() noexcept;
    void OnBeforeCppRender(void* cpp_pipeline) noexcept;
    void Shutdown() noexcept;

    bool IsA2Available() const noexcept { return up_resolved_ && !a2_degraded_; }
    bool IsCamPrevVpIsolated() const noexcept { return cam_prev_vp_offset_ != 0 && cam_prev_vp_applied_; }
    std::uint32_t ActiveModeCode() const noexcept { return active_mode_code_; }

  private:
    struct MaskedRtEntry {
        void* entry = nullptr;
        std::int32_t orig_name_id = 0;
    };

    struct SavedAssetTemporal {
        bool valid = false;
        api::ManagedRootId pipeline_root = 0;
        std::uint8_t ssgi_post_taa = 1;
        std::int32_t ssgi_temp_samples = 32;
        std::int32_t ssgi_temp_samples_fast = 8;
        std::uint8_t ssr_use_prev_color = 1;
        float ssr_temp_static = 0.97f;
        float ssr_temp_dynamic = 0.90f;
    };

    struct SavedUiBlur {
        bool valid = false;
        api::ManagedRootId pipeline_root = 0;
        std::int32_t quality = 0;
        float alpha = 0.0f;
        float partial_alpha = 0.0f;
        std::int32_t rect_count = 0;
        std::int32_t circle_count = 0;
        std::uint8_t enable_vignette = 0;
        float vignette_intensity = 0.0f;
    };

    void SafeReleaseRoot(api::ManagedRootId& id) noexcept;
    api::ManagedRootId KeepRootSafe(void* obj) noexcept;
    void* ResolveRootObject(api::ManagedRootId id) const noexcept;

    void EnsureUiPassStaticFieldsOnMainThread() noexcept;
    void ReleaseUiPassStaticRoots() noexcept;
    void ResolveUnityPlayerGlobals();
    void ResolveTemporalPropertyIds();
    bool PrepareHeapHistoryForEye() noexcept;
    void TryLocateCameraPrevVpOffset(void* main_cam) noexcept;
    bool ApplyCameraPrevVpForEye(std::uint32_t eye, void* main_cam, const UnityMatrix4x4& eye_proj) noexcept;
    void RestoreCameraPrevVp(bool reset_eye_history = true) noexcept;
    bool FinishBootstrap() noexcept;
    void UnmaskRtEntries() noexcept;
    void RestoreLeftHistoryContainer() noexcept;
    void ApplySpatialOnlyAssetTemporal(void* cpp_pipeline) noexcept;
    void RestoreAssetTemporal() noexcept;
    void ApplyPass3UiBlurSuppression(void* cpp_pipeline) noexcept;
    void RestorePass3UiBlur() noexcept;

    std::function<void(const std::string&)> log_;
    api::RuntimeMetadata* metadata_ = nullptr;
    api::ManagedRoots* roots_ = nullptr;
    const api::CameraAccess* cameras_ = nullptr;
    const api::RenderTargets* render_targets_ = nullptr;

    static constexpr int kUiPassStaticFlagCount = 3;
    api::ManagedRootId uipass_field_roots_[kUiPassStaticFlagCount]{0, 0, 0};
    api::ManagedRootId boxed_bool_false_root_ = 0;
    api::ManagedRootId boxed_bool_true_root_ = 0;
    api::Method m_get_field_{};
    api::Method m_fi_get_value_{};
    api::Method m_fi_set_value_{};
    std::size_t off_bool_value_ = 0x10;
    bool uipass_static_init_attempted_ = false;
    bool has_uipass_static_ctrl_ = false;
    bool uipass_static_suppressed_[kUiPassStaticFlagCount]{false, false, false};
    bool logged_uipass_static_suppress_ = false;

    // Read-only resolved UnityPlayer.dll global addresses
    void** up_crp_manager_ptr_ = nullptr;
    void*** up_rt_data_ptr_ = nullptr;
    std::size_t* up_rt_count_ptr_ = nullptr;
    bool up_resolved_ = false;
    bool a2_degraded_ = false;
    int a2_bootstrap_failures_ = 0;

    // Per-eye native Camera._PreviousVP isolation (GC-rooted managed Camera, A19)
    std::size_t cam_prev_vp_offset_ = 0;
    std::size_t cam_curr_vp_offset_ = 0;
    int cam_prev_vp_scan_attempts_ = 0;
    bool cam_prev_vp_applied_ = false;
    api::ManagedRootId cam_prev_vp_managed_root_ = 0;
    void* cam_prev_vp_native_cam_ = nullptr;
    void* cam_history_owner_native_ = nullptr;
    UnityMatrix4x4 cam_saved_native_prev_vp_{};
    UnityMatrix4x4 cam_saved_native_curr_vp_{};
    bool cam_has_saved_native_vp_ = false;
    bool cam_has_saved_native_curr_vp_ = false;
    UnityMatrix4x4 cam_eye_prev_vp_[2]{};
    UnityMatrix4x4 cam_eye_pending_vp_[2]{};
    bool cam_eye_prev_vp_valid_[2]{false, false};
    bool cam_eye_pending_valid_[2]{false, false};

    std::vector<std::int32_t> temporal_prop_ids_;
    std::int32_t dummy_mask_prop_id_ = 0;
    bool prop_ids_resolved_ = false;

    void* owner_crp_manager_ = nullptr;
    void* container_L_ = nullptr;
    void* container_R_ = nullptr;
    void* last_written_container_ = nullptr;
    bool bootstrap_pending_ = false;
    bool bootstrap_expect_reuse_ = false;
    std::size_t bootstrap_rt_count_before_ = 0;
    std::vector<MaskedRtEntry> masked_entries_;
    std::vector<void*> owned_r_entries_;

    std::size_t off_cpp_internal_asset_ = 0;
    std::size_t off_asset_ssgi_ = 0;
    std::size_t off_asset_ssr_ = 0;
    std::size_t off_ssgi_post_taa_ = 0;
    std::size_t off_ssgi_temp_count_ = 0;
    std::size_t off_ssgi_temp_count_fast_ = 0;
    std::size_t off_ssr_use_prev_color_ = 0;
    std::size_t off_ssr_temp_static_ = 0;
    std::size_t off_ssr_temp_dynamic_ = 0;
    bool has_spatial_asset_ctrl_ = false;

    std::size_t off_asset_ui_blur_ = 0;
    std::size_t off_uiblur_quality_ = 0;
    std::size_t off_uiblur_alpha_ = 0;
    std::size_t off_uiblur_partial_alpha_ = 0;
    std::size_t off_uiblur_rect_count_ = 0;
    std::size_t off_uiblur_circle_count_ = 0;
    std::size_t off_uiblur_enable_vignette_ = 0;
    std::size_t off_uiblur_vignette_intensity_ = 0;
    bool has_ui_blur_ctrl_ = false;

    SavedAssetTemporal saved_asset_{};
    SavedUiBlur saved_ui_blur_{};

    bool vr_frame_active_ = false;
    bool cpp_render_prepared_ = false;
    std::uint32_t active_eye_ = 0;
    TemporalMode active_mode_ = TemporalMode::IsolatePerEye;
    std::uint32_t active_mode_code_ = 0; // 0=idle, 1=A2-Lite, 2=A3+
};

} // namespace hksr::vr::plugin
