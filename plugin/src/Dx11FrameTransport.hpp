#pragma once

#include "DesktopMirrorBlitter.hpp"
#include "Pass3HudCapture.hpp"
#include "SharedTexturePool.hpp"

#include <d3d11_4.h>
#include <dxgi.h>
#include <hksr_vr/SharedProtocol.hpp>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace hksr::vr::plugin {

enum class SubmitKind : std::uint32_t {
    OffscreenEye = 0,    // RenderEvent: immediately copy source_texture -> shared_tex[slot][eye] and stage by pair_id
    PresentCommitB2 = 1, // OnPresent (Route B2): copy optional HUD, commit staged L+R pair_id, blit desktop window
    RenderSync = 2,      // RenderEvent: lightweight FIFO render-thread drain barrier (no D3D11 work)
};

enum class RenderWaitResult : std::uint32_t {
    Completed = 0,
    TimedOut = 1,
    Cancelled = 2,
    InvalidToken = 3,
    Expired = 4,
};

struct FrameSubmission {
    bool active = false;
    SubmitKind kind = SubmitKind::PresentCommitB2;
    std::int32_t render_token = 0;
    std::uint64_t transport_generation = 0;

    std::uint64_t pair_id = 0;
    std::uint64_t unity_frame = 0;
    std::uint64_t pose_seq = 0;

    std::uint32_t eye = 0;
    bool flip_y = false;
    bool is_srgb = false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> source_texture;

    bool hud_enabled = false;
    bool hud_flip_y = false;
    bool hud_is_srgb = true;
    float hud_crop_u0 = 0.0f;
    float hud_crop_v0 = 0.0f;
    float hud_crop_u1 = 1.0f;
    float hud_crop_v1 = 1.0f;

    // Telemetry snapshot paired atomically with committed stereo pair (A29)
    std::uint32_t active_anchor_mode = 0;
    std::uint32_t active_temporal_mode = 0;
    std::uint32_t cam_prev_vp_isolated = 0;
    std::uint32_t dither_suppressed = 0;
    std::uint32_t mouse_lease_active = 0;
    std::uint32_t game_hwnd_foreground = 0;
    std::uint32_t fp_active = 0;
    std::uint32_t fp_head_hidden = 0;
    std::uint32_t fp_over_limit = 0;
    std::uint32_t game_language = 0;
    float render_ms = 0.0f;
    float native_fov_deg = 45.0f;
    float effective_world_scale = 1.0f;
    float effective_game_ipd_mm = 64.0f;
    float character_eye_height_m = 0.0f;
    bool has_character_height = false;
    std::uint32_t character_runtime_id = 0;

    XrPoseData eye_pose{};
    XrFovData eye_fov{};
    std::string status_text;
};

// Coordinates render-thread frame capture, Pass-3 HUD alpha capture, shared texture pool commits,
// and StarRail desktop window blit.
class Dx11FrameTransport {
  public:
    static constexpr std::size_t kRingSize = 32;
    static constexpr std::size_t kSyncRingSize = 64;

    Dx11FrameTransport(SharedStateRegion& shared, std::function<void(const std::string&)> log);
    ~Dx11FrameTransport();
    Dx11FrameTransport(const Dx11FrameTransport&) = delete;
    Dx11FrameTransport& operator=(const Dx11FrameTransport&) = delete;

    std::int32_t SubmitFromGameThread(FrameSubmission sub);
    std::int32_t SubmitSyncBarrier();
    RenderWaitResult WaitForRenderEvent(std::int32_t token, std::uint32_t timeout_ms = 1500u,
                                        std::uint64_t* out_elapsed_ms = nullptr) noexcept;

    static void __stdcall OnUnityRenderEvent(int event_id) noexcept;
    static void* RenderEventCallback() noexcept {
        return reinterpret_cast<void*>(&Dx11FrameTransport::OnUnityRenderEvent);
    }

    void OnPresent(IDXGISwapChain* swapchain);
    // Split Present lifecycle for ModHost shared DXGI bus:
    //   priority 100 (Early): end Pass-3 HUD hooks BEFORE ModHost/Framework ImGui draws
    //   priority 1000 (Late): capture composed backbuffer (Star Rail HUD + ImGui), publish & mirror blit
    void OnPresentEarly(IDXGISwapChain* swapchain) noexcept;
    void OnPresentLate(IDXGISwapChain* swapchain);
    void OnResizeBuffers(IDXGISwapChain* swapchain) noexcept;
    void RequestRelease();

    std::uint64_t LastPresentSeenMs() const noexcept {
        return last_present_seen_ms_.load(std::memory_order_acquire);
    }
    HWND GameWindowHandle() const noexcept {
        return game_hwnd_.load(std::memory_order_acquire);
    }

  private:
    struct StagedEye {
        bool valid = false;
        std::uint64_t pair_id = 0;
        std::uint32_t slot = 0;
        bool flip_y = false;
        bool is_srgb = false;
        XrPoseData pose{};
        XrFovData fov{};
    };

    struct SyncSlot {
        std::int32_t token = 0;
        std::uint64_t seq = 0;
        std::uint64_t gen = 0;
    };

    void HandleRenderEvent(int event_id) noexcept;
    void MarkEventCompleted(std::int32_t event_id) noexcept;
    void ResetPublishedState() noexcept;
    void PublishCommittedState(bool textures_ready) noexcept;

    SharedStateRegion& shared_;
    std::function<void(const std::string&)> log_;

    SharedTexturePool pool_;
    Pass3HudCapture pass3_;
    DesktopMirrorBlitter mirror_blitter_;

    std::mutex mailbox_mutex_;
    FrameSubmission ring_[kRingSize]{};
    std::int32_t next_token_ = 1;
    bool release_requested_ = false;
    std::atomic<std::int32_t> present_token_{0};

    std::mutex dxgi_mutex_;
    Microsoft::WRL::ComPtr<IDXGISwapChain> cached_swapchain_;
    IDXGISwapChain* pending_early_swapchain_ = nullptr;
    Pass3Result pending_early_p3_{};
    bool has_pending_early_p3_ = false;
    DWORD render_thread_id_ = 0;
    std::atomic<std::uint64_t> last_present_seen_ms_{0};
    std::atomic<HWND> game_hwnd_{nullptr};

    StagedEye staged_eye_[2]{};

    std::uint64_t published_pair_id_ = 0;
    std::uint64_t published_unity_frame_ = 0;
    std::uint64_t published_pose_seq_ = 0;
    std::uint32_t published_eye_slot_[2]{0, 0};
    std::uint32_t eye_has_frame_[2]{0, 0};
    std::uint32_t eye_flip_y_[2]{0, 0};
    std::uint32_t eye_is_srgb_[2]{0, 0};
    XrPoseData published_eye_pose_[2]{};
    XrFovData published_eye_fov_[2]{};
    HudLayerDesc published_hud_{};
    FrameSubmission committed_meta_{}; // A29: Telemetry paired strictly with last committed stereo pair!
    std::uint64_t exported_frames_ = 0;

    std::mutex sync_mutex_;
    std::condition_variable sync_cv_;
    SyncSlot sync_slots_[kSyncRingSize]{};
    std::uint64_t next_sync_seq_ = 0;
    std::uint64_t completed_seq_ = 0;
    bool shutting_down_ = false;
    std::uint64_t last_timeout_log_ms_ = 0;
    std::atomic<std::uint64_t> transport_generation_{1};

    bool logged_event_sync_ = false;
    bool logged_b2_active_ = false;
    bool logged_hud_active_ = false;
    bool logged_pass3_alpha_ = false;
    bool logged_pass3_fallback_trace_ = false;
    bool logged_thread_mismatch_ = false;
};

} // namespace hksr::vr::plugin
