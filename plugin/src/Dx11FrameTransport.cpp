#include "Dx11FrameTransport.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace hksr::vr::plugin {
namespace {

using Microsoft::WRL::ComPtr;
std::atomic<Dx11FrameTransport*> g_transport_owner{nullptr};

void CopyStatusText(char (&dst)[128], const std::string& src) noexcept {
    std::memset(dst, 0, sizeof(dst));
    const std::size_t n = std::min(src.size(), sizeof(dst) - 1);
    std::memcpy(dst, src.data(), n);
}

} // namespace

Dx11FrameTransport::Dx11FrameTransport(SharedStateRegion& shared, std::function<void(const std::string&)> log)
    : shared_(shared), log_(std::move(log)), pool_(shared, log_), pass3_(log_) {
    g_transport_owner.store(this, std::memory_order_release);
}

Dx11FrameTransport::~Dx11FrameTransport() {
    {
        std::lock_guard<std::mutex> lk(sync_mutex_);
        shutting_down_ = true;
    }
    sync_cv_.notify_all();
    Dx11FrameTransport* expected = this;
    g_transport_owner.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> dxgi_lock(dxgi_mutex_);
    pass3_.RemoveHooks();
    cached_swapchain_.Reset();
    pool_.Release();
    mirror_blitter_.Release();
}

void __stdcall Dx11FrameTransport::OnUnityRenderEvent(int event_id) noexcept {
    if (auto* owner = g_transport_owner.load(std::memory_order_acquire))
        owner->HandleRenderEvent(event_id);
}

std::int32_t Dx11FrameTransport::SubmitFromGameThread(FrameSubmission sub) {
    std::int32_t token = 0;
    std::uint64_t gen = 0;
    {
        std::lock_guard<std::mutex> lock(mailbox_mutex_);
        token = next_token_++;
        if (next_token_ <= 0 || next_token_ > 0x7FFFFFF0)
            next_token_ = 1;
        gen = transport_generation_.load(std::memory_order_acquire);
        sub.render_token = token;
        sub.transport_generation = gen;
        ring_[static_cast<std::size_t>(token) % kRingSize] = std::move(sub);
    }
    {
        std::lock_guard<std::mutex> lock(sync_mutex_);
        const std::uint64_t seq = ++next_sync_seq_;
        sync_slots_[static_cast<std::size_t>(token) % kSyncRingSize] = SyncSlot{token, seq, gen};
    }
    return token;
}

std::int32_t Dx11FrameTransport::SubmitSyncBarrier() {
    FrameSubmission sub{};
    sub.active = true;
    sub.kind = SubmitKind::RenderSync;
    return SubmitFromGameThread(std::move(sub));
}

void Dx11FrameTransport::MarkEventCompleted(std::int32_t event_id) noexcept {
    if (event_id <= 0)
        return;
    bool advanced = false;
    {
        std::lock_guard<std::mutex> lock(sync_mutex_);
        const auto& entry = sync_slots_[static_cast<std::size_t>(event_id) % kSyncRingSize];
        if (entry.token == event_id && entry.seq > completed_seq_) {
            completed_seq_ = entry.seq;
            advanced = true;
        }
    }
    if (advanced)
        sync_cv_.notify_all();
}

RenderWaitResult Dx11FrameTransport::WaitForRenderEvent(std::int32_t token, std::uint32_t timeout_ms,
                                                        std::uint64_t* out_elapsed_ms) noexcept {
    if (out_elapsed_ms)
        *out_elapsed_ms = 0;
    if (token <= 0)
        return RenderWaitResult::InvalidToken;

    const std::uint64_t t0 = NowMonotonicMs();
    std::uint64_t target_seq = 0;
    std::uint64_t done_seq = 0;
    bool timed_out = false;
    bool should_log = false;
    RenderWaitResult res = RenderWaitResult::Completed;

    {
        std::unique_lock<std::mutex> lock(sync_mutex_);
        if (shutting_down_)
            return RenderWaitResult::Cancelled;
        const auto& entry = sync_slots_[static_cast<std::size_t>(token) % kSyncRingSize];
        if (entry.token != token || entry.seq == 0u)
            return RenderWaitResult::Expired;
        target_seq = entry.seq;
        const std::uint64_t target_gen = entry.gen;
        if (completed_seq_ >= target_seq)
            return RenderWaitResult::Completed;
        if (transport_generation_.load(std::memory_order_acquire) != target_gen)
            return RenderWaitResult::Cancelled;

        const bool woke = sync_cv_.wait_for(
            lock, std::chrono::milliseconds(timeout_ms), [&]() noexcept {
                return completed_seq_ >= target_seq || shutting_down_ ||
                       transport_generation_.load(std::memory_order_acquire) != target_gen;
            });
        done_seq = completed_seq_;
        if (completed_seq_ >= target_seq) {
            res = RenderWaitResult::Completed;
        } else if (shutting_down_ || transport_generation_.load(std::memory_order_acquire) != target_gen) {
            res = RenderWaitResult::Cancelled;
        } else if (!woke) {
            res = RenderWaitResult::TimedOut;
            timed_out = true;
            const std::uint64_t now = NowMonotonicMs();
            if (last_timeout_log_ms_ == 0 || (now >= last_timeout_log_ms_ && (now - last_timeout_log_ms_) >= 5000u)) {
                last_timeout_log_ms_ = now;
                should_log = true;
            }
        }
    }

    const std::uint64_t elapsed = NowMonotonicMs() - t0;
    if (out_elapsed_ms)
        *out_elapsed_ms = elapsed;
    if (timed_out && should_log && log_) {
        log_("Dx11FrameTransport: WaitForRenderEvent timed out after " + std::to_string(elapsed) +
             "ms (budget=" + std::to_string(timeout_ms) + "ms, token=" + std::to_string(token) +
             ", target_seq=" + std::to_string(target_seq) + ", completed_seq=" + std::to_string(done_seq) + ")");
    }
    return res;
}

void Dx11FrameTransport::RequestRelease() {
    transport_generation_.fetch_add(1u, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> sync_lock(sync_mutex_);
    }
    sync_cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(mailbox_mutex_);
        for (auto& slot : ring_) {
            slot.active = false;
            slot.render_token = 0;
            slot.source_texture.Reset();
        }
        release_requested_ = true;
        present_token_.store(0, std::memory_order_release);
    }
    // Present-loss watchdog cleanup: immediately disarm Pass-3 hooks, and if Present has stalled
    // (>3s or never observed), release shared textures & Pass-3 backbuffer references immediately.
    std::lock_guard<std::mutex> dxgi_lock(dxgi_mutex_);
    (void)pass3_.EndPass3(false);
    has_pending_early_p3_ = false;
    pending_early_swapchain_ = nullptr;
    const std::uint64_t last_p = last_present_seen_ms_.load(std::memory_order_acquire);
    const std::uint64_t now = NowMonotonicMs();
    if (last_p == 0u || (now >= last_p && (now - last_p) >= 3000u)) {
        pass3_.OnResizeOrDeviceReset();
        pool_.Release();
        mirror_blitter_.Release();
        cached_swapchain_.Reset();
        ResetPublishedState();
        std::lock_guard<std::mutex> lock(mailbox_mutex_);
        release_requested_ = false;
    }
}

void Dx11FrameTransport::ResetPublishedState() noexcept {
    published_pair_id_ = 0;
    published_unity_frame_ = 0;
    published_pose_seq_ = 0;
    published_eye_slot_[0] = published_eye_slot_[1] = 0;
    eye_has_frame_[0] = eye_has_frame_[1] = 0;
    eye_flip_y_[0] = eye_flip_y_[1] = 0;
    eye_is_srgb_[0] = eye_is_srgb_[1] = 0;
    staged_eye_[0] = {};
    staged_eye_[1] = {};
    published_hud_ = {};
}

void Dx11FrameTransport::HandleRenderEvent(int event_id) noexcept {
    if (event_id <= 0)
        return;

    // Unconditionally signal FIFO render-thread completion on every exit path (even early returns
    // or RenderSync barriers) so WaitForRenderEvent can never miss a completed GfxDeviceWorker event.
    struct CompletionGuard {
        Dx11FrameTransport* self;
        std::int32_t id;
        ~CompletionGuard() noexcept { self->MarkEventCompleted(id); }
    } completion_guard{this, static_cast<std::int32_t>(event_id)};

    FrameSubmission sub{};
    bool is_offscreen = false;
    bool is_present_commit = false;
    bool arm_pass3_hud = false;
    std::uint64_t sub_gen = 0;
    {
        std::lock_guard<std::mutex> lock(mailbox_mutex_);
        auto& cand = ring_[static_cast<std::size_t>(event_id) % kRingSize];
        if (cand.active && cand.render_token == event_id) {
            sub_gen = cand.transport_generation;
            if (cand.kind == SubmitKind::RenderSync) {
                cand.active = false;
                cand.source_texture.Reset();
                return;
            } else if (cand.kind == SubmitKind::OffscreenEye) {
                sub = std::move(cand);
                cand.active = false;
                cand.source_texture.Reset();
                is_offscreen = true;
            } else if (cand.kind == SubmitKind::PresentCommitB2) {
                is_present_commit = true;
                arm_pass3_hud = cand.hud_enabled;
            }
        }
    }

    if (!is_offscreen) {
        if (!is_present_commit)
            return;
        std::lock_guard<std::mutex> dxgi_lock(dxgi_mutex_);
        if (sub_gen != transport_generation_.load(std::memory_order_acquire))
            return;
        present_token_.store(event_id, std::memory_order_release);
        if (arm_pass3_hud && cached_swapchain_) {
            ComPtr<ID3D11Device> dev;
            ComPtr<ID3D11DeviceContext> ctx;
            if (SUCCEEDED(cached_swapchain_->GetDevice(IID_PPV_ARGS(&dev))) && dev) {
                dev->GetImmediateContext(&ctx);
                if (ctx)
                    pass3_.BeginPass3(cached_swapchain_.Get(), dev.Get(), ctx.Get());
            }
        }
        return;
    }

    std::lock_guard<std::mutex> dxgi_lock(dxgi_mutex_);
    if (sub_gen != transport_generation_.load(std::memory_order_acquire))
        return;
    // Ensure Pass-3 is never left armed if the previous frame skipped Present.
    (void)pass3_.EndPass3(false);
    has_pending_early_p3_ = false;
    pending_early_swapchain_ = nullptr;

    if (!cached_swapchain_ || !sub.source_texture)
        return;

    const DWORD cur_tid = GetCurrentThreadId();
    if (render_thread_id_ != 0 && render_thread_id_ != cur_tid) {
        if (!logged_thread_mismatch_ && log_) {
            logged_thread_mismatch_ = true;
            log_("Dx11FrameTransport: RenderEvent thread != Present thread; skipping offscreen copy");
        }
        return;
    }

    try {
        ComPtr<ID3D11Device> dev;
        sub.source_texture->GetDevice(&dev);
        ComPtr<ID3D11DeviceContext> ctx;
        if (dev)
            dev->GetImmediateContext(&ctx);
        if (!dev || !ctx)
            return;

        const std::uint32_t eye = sub.eye & 1u;
        std::uint32_t slot = 0;
        bool reallocated = false;
        if (pool_.CaptureTextureToSlot(dev.Get(), ctx.Get(), sub.source_texture.Get(), eye,
                                       published_eye_slot_[eye], eye_has_frame_[eye] != 0u,
                                       pass3_.BackbufferWidth(), pass3_.BackbufferHeight(),
                                       slot, reallocated)) {
            if (reallocated)
                ResetPublishedState();
            staged_eye_[eye].valid = true;
            staged_eye_[eye].pair_id = sub.pair_id;
            staged_eye_[eye].slot = slot;
            staged_eye_[eye].flip_y = sub.flip_y;
            staged_eye_[eye].is_srgb = sub.is_srgb;
            staged_eye_[eye].pose = sub.eye_pose;
            staged_eye_[eye].fov = sub.eye_fov;
        }
    } catch (...) {
    }
}

void Dx11FrameTransport::OnResizeBuffers(IDXGISwapChain* swapchain) noexcept {
    transport_generation_.fetch_add(1u, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> sync_lock(sync_mutex_);
    }
    sync_cv_.notify_all();
    present_token_.store(0, std::memory_order_release);
    std::lock_guard<std::mutex> dxgi_lock(dxgi_mutex_);
    has_pending_early_p3_ = false;
    pending_early_swapchain_ = nullptr;
    if (!swapchain || !cached_swapchain_ || cached_swapchain_.Get() == swapchain) {
        pass3_.OnResizeOrDeviceReset();
        cached_swapchain_.Reset();
        pool_.Release();
        ResetPublishedState();
        mirror_blitter_.Release();
        if (log_)
            log_("Dx11FrameTransport: cleared swapchain cache before DXGI ResizeBuffers");
    }
}

void Dx11FrameTransport::PublishCommittedState(bool textures_ready) noexcept {
    if (!shared_.IsOpen())
        return;
    GameToBridgePayload gp{};
    gp.game_pid = GetCurrentProcessId();
    gp.game_ready = 1u;
    gp.vr_rendering_active = committed_meta_.active ? 1u : 0u;
    gp.textures_ready = textures_ready ? 1u : 0u;
    gp.texture_generation = textures_ready ? pool_.Generation() : 0u;
    gp.published_pair_id = published_pair_id_;
    gp.published_unity_frame = published_unity_frame_;
    gp.published_pose_seq = published_pose_seq_;
    for (int e = 0; e < 2; ++e) {
        gp.published_eye_slot[e] = published_eye_slot_[e];
        gp.eye_has_frame[e] = eye_has_frame_[e];
        gp.eye_width[e] = pool_.Width(static_cast<std::uint32_t>(e));
        gp.eye_height[e] = pool_.Height(static_cast<std::uint32_t>(e));
        gp.eye_dxgi_format[e] = static_cast<std::uint32_t>(pool_.Format(static_cast<std::uint32_t>(e)));
        gp.rendered_eye_pose[e] = published_eye_pose_[e];
        gp.rendered_eye_fov[e] = published_eye_fov_[e];
    }
    gp.flip_y = (eye_flip_y_[0] ? 1u : 0u) | (eye_flip_y_[1] ? 2u : 0u);
    gp.is_srgb = (eye_is_srgb_[0] ? 1u : 0u) | (eye_is_srgb_[1] ? 2u : 0u);
    gp.fence_supported = (textures_ready && pool_.FenceSupported()) ? 1u : 0u;
    gp.fence_value = pool_.FenceValue();
    gp.fence_handle_raw = gp.fence_supported ? pool_.FenceHandleRaw() : 0u;
    gp.hud = published_hud_;

    gp.active_anchor_mode = committed_meta_.active_anchor_mode;
    const LUID luid = pool_.AdapterLuid();
    gp.adapter_luid_high = luid.HighPart;
    gp.adapter_luid_low = luid.LowPart;
    gp.heartbeat_ms = NowMonotonicMs();
    gp.frame_index = exported_frames_;
    gp.render_ms = committed_meta_.render_ms;
    gp.native_fov_deg = committed_meta_.native_fov_deg;
    gp.effective_world_scale = committed_meta_.effective_world_scale;
    gp.effective_game_ipd_mm = committed_meta_.effective_game_ipd_mm;
    gp.character_eye_height_m = committed_meta_.character_eye_height_m;
    gp.has_character_height = committed_meta_.has_character_height ? 1u : 0u;
    gp.character_runtime_id = committed_meta_.character_runtime_id;
    gp.active_temporal_mode = committed_meta_.active_temporal_mode;
    gp.cam_prev_vp_isolated = committed_meta_.cam_prev_vp_isolated;
    gp.dither_suppressed = committed_meta_.dither_suppressed;
    gp.mouse_lease_active = committed_meta_.mouse_lease_active;
    gp.game_hwnd_foreground = committed_meta_.game_hwnd_foreground;
    gp.fp_active = committed_meta_.fp_active;
    gp.fp_head_hidden = committed_meta_.fp_head_hidden;
    gp.fp_over_limit = committed_meta_.fp_over_limit;
    gp.game_language = committed_meta_.game_language;
    CopyStatusText(gp.status_text, committed_meta_.status_text);
    shared_.WriteGame(gp);
}

void Dx11FrameTransport::OnPresent(IDXGISwapChain* swapchain) {
    OnPresentEarly(swapchain);
    OnPresentLate(swapchain);
}

void Dx11FrameTransport::OnPresentEarly(IDXGISwapChain* swapchain) noexcept {
    if (!swapchain)
        return;
    std::lock_guard<std::mutex> dxgi_lock(dxgi_mutex_);
    const bool want_trace = logged_pass3_alpha_ && !logged_pass3_fallback_trace_;
    pending_early_p3_ = pass3_.EndPass3(want_trace);
    pending_early_swapchain_ = swapchain;
    has_pending_early_p3_ = true;
}

void Dx11FrameTransport::OnPresentLate(IDXGISwapChain* swapchain) {
    if (!swapchain)
        return;

    std::lock_guard<std::mutex> dxgi_lock(dxgi_mutex_);
    Pass3Result p3{};
    if (has_pending_early_p3_ && pending_early_swapchain_ == swapchain) {
        p3 = std::move(pending_early_p3_);
    } else {
        const bool want_trace = logged_pass3_alpha_ && !logged_pass3_fallback_trace_;
        p3 = pass3_.EndPass3(want_trace);
    }
    has_pending_early_p3_ = false;
    pending_early_swapchain_ = nullptr;
    pending_early_p3_ = {};

    cached_swapchain_ = swapchain;
    DXGI_SWAP_CHAIN_DESC sc_desc{};
    if (SUCCEEDED(swapchain->GetDesc(&sc_desc)) && sc_desc.OutputWindow)
        game_hwnd_.store(sc_desc.OutputWindow, std::memory_order_release);
    render_thread_id_ = GetCurrentThreadId();
    pass3_.SetRenderThreadId(render_thread_id_);
    last_present_seen_ms_.store(NowMonotonicMs(), std::memory_order_release);

    FrameSubmission sub{};
    bool should_release = false;
    bool have_submission = false;
    const std::int32_t rt_token = present_token_.exchange(0, std::memory_order_acq_rel);

    {
        std::lock_guard<std::mutex> lock(mailbox_mutex_);
        should_release = release_requested_;
        release_requested_ = false;
        if (!should_release && rt_token > 0) {
            auto& cand = ring_[static_cast<std::size_t>(rt_token) % kRingSize];
            if (cand.active && cand.render_token == rt_token &&
                cand.transport_generation == transport_generation_.load(std::memory_order_acquire)) {
                sub = std::move(cand);
                cand.active = false;
                cand.source_texture.Reset();
                have_submission = true;
                if (!logged_event_sync_ && log_) {
                    logged_event_sync_ = true;
                    log_("Dx11FrameTransport: GL.IssuePluginEvent render-thread sync active");
                }
            }
        }
    }

    if (should_release) {
        if (pool_.HasResources()) {
            pool_.Release();
            ResetPublishedState();
        }
        return;
    }

    if (!have_submission || !sub.active)
        return;

    ComPtr<ID3D11Device> dev;
    if (FAILED(swapchain->GetDevice(IID_PPV_ARGS(&dev))) || !dev)
        return;
    ComPtr<ID3D11DeviceContext> ctx;
    dev->GetImmediateContext(&ctx);
    if (!ctx)
        return;

    ComPtr<ID3D11Texture2D> backbuffer;
    (void)swapchain->GetBuffer(0, IID_PPV_ARGS(&backbuffer));
    if (backbuffer) {
        D3D11_TEXTURE2D_DESC bb_desc{};
        backbuffer->GetDesc(&bb_desc);
        pass3_.SetBackbufferDimensions(bb_desc.Width, bb_desc.Height);
    }
    pass3_.EnsureHooksForContext(dev.Get(), ctx.Get());

    if (sub.kind == SubmitKind::PresentCommitB2) {
        const bool pair_complete = staged_eye_[0].valid && staged_eye_[1].valid &&
                                   staged_eye_[0].pair_id == sub.pair_id &&
                                   staged_eye_[1].pair_id == sub.pair_id;
        if (pair_complete) {
            HudLayerDesc next_hud{};
            bool hud_reallocated = false;
            if (sub.hud_enabled && backbuffer) {
                std::uint32_t hud_slot = 0;
                if (pool_.CaptureTextureToSlot(dev.Get(), ctx.Get(), backbuffer.Get(), kSharedHudLayer,
                                               published_hud_.slot, published_hud_.ready != 0u,
                                               pass3_.BackbufferWidth(), pass3_.BackbufferHeight(),
                                               hud_slot, hud_reallocated)) {
                    if (hud_reallocated)
                        ResetPublishedState();
                    next_hud.ready = 1u;
                    next_hud.slot = hud_slot;
                    next_hud.width = pool_.Width(kSharedHudLayer);
                    next_hud.height = pool_.Height(kSharedHudLayer);
                    next_hud.dxgi_format = static_cast<std::uint32_t>(pool_.Format(kSharedHudLayer));
                    next_hud.flip_y = sub.hud_flip_y ? 1u : 0u;
                    next_hud.is_srgb = sub.hud_is_srgb ? 1u : 0u;
                    next_hud.true_alpha = p3.has_true_alpha ? 1u : 0u;
                    next_hud.crop_u0 = sub.hud_crop_u0;
                    next_hud.crop_v0 = sub.hud_crop_v0;
                    next_hud.crop_u1 = sub.hud_crop_u1;
                    next_hud.crop_v1 = sub.hud_crop_v1;
                    if (!logged_hud_active_ && log_) {
                        logged_hud_active_ = true;
                        log_("Dx11FrameTransport: independent HUD layer capture active (" +
                             std::to_string(next_hud.width) + "x" + std::to_string(next_hud.height) + ")");
                    }
                    if (p3.has_true_alpha && !logged_pass3_alpha_ && log_) {
                        logged_pass3_alpha_ = true;
                        log_("Dx11FrameTransport: Pass-3 true Porter-Duff HUD alpha active (direct_bb=" +
                             std::to_string(p3.direct_bb ? 1 : 0) + ", ui_draws=" + std::to_string(p3.ui_draws) +
                             ", swapped=" + std::to_string(p3.swapped_draws) + ")");
                    } else if (!p3.has_true_alpha && logged_pass3_alpha_ && !logged_pass3_fallback_trace_ && log_) {
                        logged_pass3_fallback_trace_ = true;
                        log_("Dx11FrameTransport: Pass-3 true_alpha dropped (ui_draws=" +
                             std::to_string(p3.ui_draws) + ", swapped=" + std::to_string(p3.swapped_draws) +
                             ", blitted=" + std::to_string(p3.blitted_to_bb ? 1 : 0) + "):" + p3.trace_summary);
                    }
                }
            }

            if (staged_eye_[0].valid && staged_eye_[1].valid) {
                // Only advance published slots/pair/telemetry when GPU fence signal succeeded.
                if (pool_.SignalFenceAndFlush(ctx.Get())) {
                    for (int e = 0; e < 2; ++e) {
                        published_eye_slot_[e] = staged_eye_[e].slot;
                        eye_has_frame_[e] = 1u;
                        eye_flip_y_[e] = staged_eye_[e].flip_y ? 1u : 0u;
                        eye_is_srgb_[e] = staged_eye_[e].is_srgb ? 1u : 0u;
                        published_eye_pose_[e] = staged_eye_[e].pose;
                        published_eye_fov_[e] = staged_eye_[e].fov;
                    }
                    published_hud_ = next_hud;
                    published_pair_id_ = sub.pair_id;
                    published_unity_frame_ = sub.unity_frame;
                    published_pose_seq_ = sub.pose_seq;
                    committed_meta_ = sub;
                    committed_meta_.source_texture.Reset();
                    ++exported_frames_;
                    if (!logged_b2_active_ && log_) {
                        logged_b2_active_ = true;
                        log_("Dx11FrameTransport: Route B2 atomic stereo pair commit active (L+R pair_id=" +
                             std::to_string(published_pair_id_) + ")");
                    }
                }
            }
        }

        // Always keep StarRail's desktop window populated (left eye + HUD) so Pass-3 cullingMask=0 doesn't show black.
        if (backbuffer && eye_has_frame_[0] != 0u) {
            const std::uint32_t ls = published_eye_slot_[0] % kSharedTextureSlots;
            ID3D11Texture2D* hud_tex =
                (published_hud_.ready != 0u) ? pool_.Texture(published_hud_.slot, kSharedHudLayer) : nullptr;
            ID3D11ShaderResourceView* hud_srv =
                (published_hud_.ready != 0u) ? pool_.Srv(published_hud_.slot, kSharedHudLayer) : nullptr;
            mirror_blitter_.Blit(dev.Get(), ctx.Get(), backbuffer.Get(),
                                 pool_.Texture(ls, kSharedEyeLeft), pool_.Srv(ls, kSharedEyeLeft),
                                 eye_flip_y_[0] != 0u,
                                 hud_tex, hud_srv, published_hud_.flip_y != 0u,
                                 published_hud_.true_alpha == 0u,
                                 published_hud_.crop_u0, published_hud_.crop_v0,
                                 published_hud_.crop_u1, published_hud_.crop_v1);
        }

        if (pool_.HasResources() && eye_has_frame_[0] != 0u && eye_has_frame_[1] != 0u) {
            PublishCommittedState(true);
        }
    }
}

} // namespace hksr::vr::plugin
