#include "Pass3HudCapture.hpp"

#include <MinHook.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace hksr::vr::plugin {
namespace {

using Microsoft::WRL::ComPtr;
using DrawIndexedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using DrawFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using DrawIndexedInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
using DrawInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
using ClearRtvFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11RenderTargetView*, const FLOAT[4]);

std::atomic<Pass3HudCapture*> g_pass3_owner{nullptr};
DrawIndexedFn g_orig_draw_indexed = nullptr;
DrawFn g_orig_draw = nullptr;
DrawIndexedInstancedFn g_orig_draw_indexed_inst = nullptr;
DrawInstancedFn g_orig_draw_inst = nullptr;
ClearRtvFn g_orig_clear_rtv = nullptr;

bool IsHudColorFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return true;
    default:
        return false;
    }
}

bool BlendDescEqual(const D3D11_BLEND_DESC& a, const D3D11_BLEND_DESC& b) noexcept {
    return std::memcmp(&a, &b, sizeof(D3D11_BLEND_DESC)) == 0;
}

} // namespace

Pass3HudCapture::Pass3HudCapture(std::function<void(const std::string&)> log) : log_(std::move(log)) {
    g_pass3_owner.store(this, std::memory_order_release);
}

Pass3HudCapture::~Pass3HudCapture() {
    active_.store(false, std::memory_order_release);
    Pass3HudCapture* expected = this;
    g_pass3_owner.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    RemoveHooks();
}

bool Pass3HudCapture::DrainDetours() noexcept {
    // Return real drain status so callers do not tear down state while a detour is still in flight.
    for (int spin = 0; spin < 4000; ++spin) {
        if (detour_depth_.load(std::memory_order_acquire) == 0)
            return true;
        if (spin < 500)
            Sleep(0);
        else
            Sleep(1);
    }
    return detour_depth_.load(std::memory_order_acquire) == 0;
}

void Pass3HudCapture::EnsureHooksForContext(ID3D11Device* dev, ID3D11DeviceContext* ctx) noexcept {
    if (!dev || !ctx)
        return;
    // A11: Re-probe cleanly if D3D11 device changed after ResizeBuffers / device recreation!
    if (hooks_attempted_ && hooked_dev_ == dev)
        return;
    if (hooks_attempted_ && hooked_dev_ != dev)
        RemoveHooks();

    hooks_attempted_ = true;
    hooked_dev_ = dev;

    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
        return;

    void** vtbl = *reinterpret_cast<void***>(ctx);
    if (!vtbl)
        return;

    auto hook_one = [](void* target, void* detour, void** orig, MH_STATUS& c_out, MH_STATUS& e_out) -> bool {
        c_out = MH_UNKNOWN;
        e_out = MH_UNKNOWN;
        if (!target)
            return false;
        c_out = MH_CreateHook(target, detour, orig);
        if (c_out != MH_OK && c_out != MH_ERROR_ALREADY_CREATED)
            return false;
        e_out = MH_EnableHook(target);
        return (e_out == MH_OK || e_out == MH_ERROR_ENABLED);
    };

    void* fn_di = vtbl[12];
    void* fn_d = vtbl[13];
    void* fn_dii = vtbl[20];
    void* fn_di2 = vtbl[21];
    void* fn_clr = vtbl[50];

    MH_STATUS c_di, e_di, c_d, e_d, c_dii, e_dii, c_di2, e_di2, c_clr, e_clr;
    bool ok_di = hook_one(fn_di, reinterpret_cast<void*>(&DetourDrawIndexed),
                          reinterpret_cast<void**>(&g_orig_draw_indexed), c_di, e_di);
    bool ok_d = hook_one(fn_d, reinterpret_cast<void*>(&DetourDraw),
                         reinterpret_cast<void**>(&g_orig_draw), c_d, e_d);
    bool ok_dii = hook_one(fn_dii, reinterpret_cast<void*>(&DetourDrawIndexedInstanced),
                           reinterpret_cast<void**>(&g_orig_draw_indexed_inst), c_dii, e_dii);
    bool ok_di2 = hook_one(fn_di2, reinterpret_cast<void*>(&DetourDrawInstanced),
                           reinterpret_cast<void**>(&g_orig_draw_inst), c_di2, e_di2);
    bool ok_clr = hook_one(fn_clr, reinterpret_cast<void*>(&DetourClearRtv),
                           reinterpret_cast<void**>(&g_orig_clear_rtv), c_clr, e_clr);

    if (ok_di) hooked_draw_indexed_ = fn_di;
    if (ok_d) hooked_draw_ = fn_d;
    if (ok_dii) hooked_draw_indexed_inst_ = fn_dii;
    if (ok_di2) hooked_draw_inst_ = fn_di2;
    if (ok_clr) hooked_clear_rtv_ = fn_clr;

    hooks_installed_ = (ok_di || ok_d || ok_dii || ok_di2 || ok_clr);
    if (log_) {
        log_("Pass3HudCapture: hooks ready (di=" + std::to_string(ok_di ? 1 : 0) +
             ", d=" + std::to_string(ok_d ? 1 : 0) + ", dii=" + std::to_string(ok_dii ? 1 : 0) +
             ", dinst=" + std::to_string(ok_di2 ? 1 : 0) + ", clr=" + std::to_string(ok_clr ? 1 : 0) + ")");
    }
}

void Pass3HudCapture::ResetFrameState() noexcept {
    for (std::size_t i = 0; i < kMaxClearedRts; ++i)
        cleared_rts_[i].Reset();
    cleared_rt_count_ = 0;
    ui_rt_.Reset();
    bb_saw_opaque_geom_ = false;
    blitted_to_bb_ = false;
    ui_draws_ = 0;
    swapped_draws_ = 0;
    trace_count_ = 0;
}

void Pass3HudCapture::RecordClearedRt(ID3D11Texture2D* tex) noexcept {
    if (!tex)
        return;
    for (std::size_t i = 0; i < cleared_rt_count_; ++i) {
        if (cleared_rts_[i].Get() == tex)
            return;
    }
    if (cleared_rt_count_ < kMaxClearedRts)
        cleared_rts_[cleared_rt_count_++] = tex;
}

void Pass3HudCapture::InvalidateClearedRt(ID3D11Texture2D* tex) noexcept {
    if (!tex)
        return;
    for (std::size_t i = 0; i < cleared_rt_count_; ++i) {
        if (cleared_rts_[i].Get() == tex) {
            for (std::size_t j = i + 1; j < cleared_rt_count_; ++j)
                cleared_rts_[j - 1] = std::move(cleared_rts_[j]);
            cleared_rts_[cleared_rt_count_ - 1].Reset();
            --cleared_rt_count_;
            return;
        }
    }
}

bool Pass3HudCapture::IsClearedRt(ID3D11Texture2D* tex) const noexcept {
    if (!tex)
        return false;
    for (std::size_t i = 0; i < cleared_rt_count_; ++i) {
        if (cleared_rts_[i].Get() == tex)
            return true;
    }
    return false;
}

void Pass3HudCapture::RecordTrace(char kind, ID3D11Texture2D* tex, bool is_bb, bool cleared, bool swapped,
                                  UINT prim) noexcept {
    if (trace_count_ >= kMaxTrace)
        return;
    Pass3TraceEntry& e = trace_[trace_count_++];
    e.kind = kind;
    e.is_bb = is_bb;
    e.cleared = cleared;
    e.swapped = swapped;
    e.prim = prim;
    e.tex_tag = reinterpret_cast<std::uintptr_t>(tex);
    if (tex) {
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        e.w = td.Width;
        e.h = td.Height;
        e.fmt = static_cast<std::uint32_t>(td.Format);
    }
}

void Pass3HudCapture::BeginPass3(IDXGISwapChain* swapchain, ID3D11Device* dev, ID3D11DeviceContext* ctx) noexcept {
    if (!swapchain || !dev || !ctx || !hooks_installed_ || bb_w_ == 0 || bb_h_ == 0)
        return;
    if (GetCurrentThreadId() != render_tid_.load(std::memory_order_relaxed))
        return;
    ResetFrameState();
    backbuffer_tex_.Reset();
    (void)swapchain->GetBuffer(0, IID_PPV_ARGS(&backbuffer_tex_));
    if (backbuffer_tex_)
        active_.store(true, std::memory_order_release);
}

Pass3Result Pass3HudCapture::EndPass3(bool collect_trace) noexcept {
    active_.store(false, std::memory_order_release);
    if (!DrainDetours()) {
        // Defer destructive state cleanup if a detour is still in flight; active_=false prevents new entries.
        return {};
    }

    Pass3Result res{};
    res.has_true_alpha = (ui_draws_ > 0u && blitted_to_bb_);
    res.direct_bb = (ui_rt_ && backbuffer_tex_ && ui_rt_.Get() == backbuffer_tex_.Get());
    res.blitted_to_bb = blitted_to_bb_;
    res.ui_draws = ui_draws_;
    res.swapped_draws = swapped_draws_;
    if (collect_trace && trace_count_ > 0u) {
        for (std::size_t i = 0; i < trace_count_; ++i) {
            const auto& e = trace_[i];
            char buf[96]{};
            std::snprintf(buf, sizeof(buf), " %c(bb=%d,c=%d,s=%d,%ux%u,f=%u,p=%u,t=%04llX)", e.kind,
                          e.is_bb ? 1 : 0, e.cleared ? 1 : 0, e.swapped ? 1 : 0, e.w, e.h, e.fmt, e.prim,
                          static_cast<unsigned long long>(e.tex_tag & 0xFFFFu));
            res.trace_summary += buf;
        }
    }
    ResetFrameState();
    backbuffer_tex_.Reset();
    return res;
}

void Pass3HudCapture::OnResizeOrDeviceReset() noexcept {
    active_.store(false, std::memory_order_release);
    if (!DrainDetours())
        return;
    ResetFrameState();
    backbuffer_tex_.Reset();
    blend_cache_.clear();
    bb_w_ = 0;
    bb_h_ = 0;
}

void Pass3HudCapture::RemoveHooks() noexcept {
    active_.store(false, std::memory_order_release);
    const bool drained = DrainDetours();
    if (drained) {
        backbuffer_tex_.Reset();
        ResetFrameState();
        blend_cache_.clear();
    }

    // Always disable ANY hooked function slot (fixes single-slot ok_clr uninstall leak!)
    auto unhook = [](void*& fn) {
        if (fn) {
            (void)MH_DisableHook(fn);
            fn = nullptr;
        }
    };
    unhook(hooked_draw_indexed_);
    unhook(hooked_draw_);
    unhook(hooked_draw_indexed_inst_);
    unhook(hooked_draw_inst_);
    unhook(hooked_clear_rtv_);

    hooks_installed_ = false;
    hooks_attempted_ = false;
    hooked_dev_ = nullptr;
}

Pass3HudCapture::BlendClass Pass3HudCapture::ClassifyAndGetPorterDuffBlend(ID3D11Device* dev,
                                                                           const D3D11_BLEND_DESC& src_desc,
                                                                           ID3D11BlendState*& out_blend) noexcept {
    out_blend = nullptr;
    const auto& rt0 = src_desc.RenderTarget[0];
    if (!rt0.BlendEnable || (rt0.RenderTargetWriteMask & 0x7u) == 0u)
        return BlendClass::UnsupportedOrFailed;

    D3D11_BLEND_DESC twin_desc = src_desc;
    auto& dst0 = twin_desc.RenderTarget[0];
    const bool is_src_alpha_or_one =
        (rt0.SrcBlend == D3D11_BLEND_SRC_ALPHA || rt0.SrcBlend == D3D11_BLEND_ONE);
    if (is_src_alpha_or_one && rt0.DestBlend == D3D11_BLEND_INV_SRC_ALPHA && rt0.BlendOp == D3D11_BLEND_OP_ADD) {
        dst0.SrcBlendAlpha = D3D11_BLEND_ONE;
        dst0.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        dst0.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        dst0.RenderTargetWriteMask = static_cast<UINT8>(rt0.RenderTargetWriteMask | D3D11_COLOR_WRITE_ENABLE_ALPHA);
    } else if (is_src_alpha_or_one && rt0.DestBlend == D3D11_BLEND_ONE && rt0.BlendOp == D3D11_BLEND_OP_ADD) {
        dst0.SrcBlendAlpha = D3D11_BLEND_ZERO;
        dst0.DestBlendAlpha = D3D11_BLEND_ONE;
        dst0.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        dst0.RenderTargetWriteMask = static_cast<UINT8>(rt0.RenderTargetWriteMask | D3D11_COLOR_WRITE_ENABLE_ALPHA);
    } else {
        return BlendClass::UnsupportedOrFailed;
    }

    if (BlendDescEqual(src_desc, twin_desc))
        return BlendClass::AlreadyCorrect;

    for (const auto& c : blend_cache_) {
        if (BlendDescEqual(c.src_desc, src_desc)) {
            out_blend = c.twin.Get();
            return BlendClass::Corrected;
        }
    }

    if (!dev || blend_cache_.size() >= 64u)
        return BlendClass::UnsupportedOrFailed;

    ComPtr<ID3D11BlendState> created;
    if (FAILED(dev->CreateBlendState(&twin_desc, &created)) || !created)
        return BlendClass::UnsupportedOrFailed;
    blend_cache_.push_back({src_desc, created});
    out_blend = created.Get();
    return BlendClass::Corrected;
}

void Pass3HudCapture::OnClearRtv(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv, const FLOAT color[4]) noexcept {
    if (!g_orig_clear_rtv)
        return;
    if (!active_.load(std::memory_order_acquire) || !ctx || !rtv || !color ||
        GetCurrentThreadId() != render_tid_.load(std::memory_order_relaxed) ||
        ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        g_orig_clear_rtv(ctx, rtv, color);
        return;
    }
    detour_depth_.fetch_add(1, std::memory_order_acq_rel);
    if (!active_.load(std::memory_order_acquire)) {
        detour_depth_.fetch_sub(1, std::memory_order_acq_rel);
        g_orig_clear_rtv(ctx, rtv, color);
        return;
    }

    ComPtr<ID3D11Resource> res;
    rtv->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (res && SUCCEEDED(res.As(&tex)) && tex) {
        D3D11_TEXTURE2D_DESC td{};
        tex->GetDesc(&td);
        const bool is_candidate_rt = (td.Width == bb_w_ && td.Height == bb_h_ && IsHudColorFormat(td.Format));
        const bool is_black_clear = (color[0] <= 0.002f && color[1] <= 0.002f && color[2] <= 0.002f);
        const bool is_bb = (backbuffer_tex_ && tex.Get() == backbuffer_tex_.Get());
        if (is_candidate_rt && is_black_clear) {
            const FLOAT transparent_black[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            RecordClearedRt(tex.Get());
            RecordTrace('C', tex.Get(), is_bb, true, false, 0u);
            detour_depth_.fetch_sub(1, std::memory_order_acq_rel);
            g_orig_clear_rtv(ctx, rtv, transparent_black);
            return;
        }
        RecordTrace('C', tex.Get(), is_bb, false, false, 0u);
    }
    detour_depth_.fetch_sub(1, std::memory_order_acq_rel);
    g_orig_clear_rtv(ctx, rtv, color);
}

void Pass3HudCapture::OnDrawCommon(ID3D11DeviceContext* ctx, UINT prim_count,
                                   const std::function<void()>& invoke_orig) noexcept {
    if (!active_.load(std::memory_order_acquire) || !ctx ||
        GetCurrentThreadId() != render_tid_.load(std::memory_order_relaxed) ||
        ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        invoke_orig();
        return;
    }
    struct DepthGuard {
        std::atomic<std::int32_t>& d;
        ~DepthGuard() { d.fetch_sub(1, std::memory_order_acq_rel); }
    };
    detour_depth_.fetch_add(1, std::memory_order_acq_rel);
    DepthGuard dg{detour_depth_};
    if (!active_.load(std::memory_order_acquire)) {
        invoke_orig();
        return;
    }

    ComPtr<ID3D11RenderTargetView> rtv0;
    ID3D11RenderTargetView* raw_rtv[1] = {nullptr};
    ctx->OMGetRenderTargets(1, raw_rtv, nullptr);
    rtv0.Attach(raw_rtv[0]);
    if (!rtv0) {
        invoke_orig();
        return;
    }

    ComPtr<ID3D11Resource> res;
    rtv0->GetResource(&res);
    ComPtr<ID3D11Texture2D> tex;
    if (!res || FAILED(res.As(&tex)) || !tex) {
        invoke_orig();
        return;
    }

    ComPtr<ID3D11BlendState> orig_bs;
    FLOAT bf[4]{1.0f, 1.0f, 1.0f, 1.0f};
    UINT sample_mask = 0xFFFFFFFFu;
    ctx->OMGetBlendState(&orig_bs, bf, &sample_mask);

    D3D11_BLEND_DESC bd{};
    if (orig_bs)
        orig_bs->GetDesc(&bd);
    const auto& rt0 = bd.RenderTarget[0];
    const bool is_bb = (backbuffer_tex_ && tex.Get() == backbuffer_tex_.Get());

    const bool writes_rgb = (!orig_bs || (rt0.RenderTargetWriteMask & 0x7u) != 0u);

    if (is_bb && !rt0.BlendEnable) {
        bool matched_ui_rt = false;
        if (ui_rt_ && prim_count <= 6u) {
            ID3D11ShaderResourceView* raw_srv[4] = {nullptr, nullptr, nullptr, nullptr};
            ctx->PSGetShaderResources(0, 4, raw_srv);
            for (int si = 0; si < 4; ++si) {
                ComPtr<ID3D11ShaderResourceView> srv;
                srv.Attach(raw_srv[si]);
                if (!srv || matched_ui_rt)
                    continue;
                ComPtr<ID3D11Resource> sres;
                srv->GetResource(&sres);
                if (sres.Get() == ui_rt_.Get()) {
                    blitted_to_bb_ = true;
                    matched_ui_rt = true;
                }
            }
        }
        if (!matched_ui_rt && writes_rgb) {
            bb_saw_opaque_geom_ = true;
            InvalidateClearedRt(tex.Get());
        }
        RecordTrace('O', tex.Get(), true, matched_ui_rt, false, prim_count);
        invoke_orig();
        return;
    }

    if (!rt0.BlendEnable || !writes_rgb) {
        if (!rt0.BlendEnable) {
            if (writes_rgb)
                InvalidateClearedRt(tex.Get());
            RecordTrace('O', tex.Get(), is_bb, false, false, prim_count);
        }
        invoke_orig();
        return;
    }

    bool is_cleared = IsClearedRt(tex.Get());
    const bool can_synth_clear = (!is_cleared && is_bb && !bb_saw_opaque_geom_ && !ui_rt_ && g_orig_clear_rtv);
    if (!is_cleared && !can_synth_clear) {
        RecordTrace('B', tex.Get(), is_bb, false, false, prim_count);
        invoke_orig();
        return;
    }

    ComPtr<ID3D11Device> dev;
    ctx->GetDevice(&dev);
    ID3D11BlendState* pd_bs = nullptr;
    const BlendClass bc = ClassifyAndGetPorterDuffBlend(dev.Get(), bd, pd_bs);
    if (bc == BlendClass::UnsupportedOrFailed) {
        // A14: Unsupported blend or CreateBlendState failure -> never clear backbuffer or certify true_alpha!
        invoke_orig();
        RecordTrace('U', tex.Get(), is_bb, is_cleared, false, prim_count);
        return;
    }

    if (can_synth_clear) {
        const FLOAT transparent_black[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        g_orig_clear_rtv(ctx, rtv0.Get(), transparent_black);
        RecordClearedRt(tex.Get());
        RecordTrace('F', tex.Get(), true, true, false, prim_count);
        is_cleared = true;
    }

    if (bc == BlendClass::Corrected && pd_bs) {
        ctx->OMSetBlendState(pd_bs, bf, sample_mask);
        invoke_orig();
        ctx->OMSetBlendState(orig_bs.Get(), bf, sample_mask);
        ++swapped_draws_;
        RecordTrace('B', tex.Get(), is_bb, true, true, prim_count);
        ui_rt_ = tex;
        ++ui_draws_;
        if (is_bb)
            blitted_to_bb_ = true;
    } else {
        invoke_orig();
        RecordTrace('B', tex.Get(), is_bb, true, false, prim_count);
        ui_rt_ = tex;
        ++ui_draws_;
        if (is_bb)
            blitted_to_bb_ = true;
    }
}

void STDMETHODCALLTYPE Pass3HudCapture::DetourDrawIndexed(ID3D11DeviceContext* ctx, UINT idx_cnt, UINT start_idx,
                                                          INT base_vtx) noexcept {
    if (auto* o = g_pass3_owner.load(std::memory_order_acquire)) {
        if (o->active_.load(std::memory_order_acquire)) {
            o->OnDrawCommon(ctx, idx_cnt, [&]() {
                if (g_orig_draw_indexed)
                    g_orig_draw_indexed(ctx, idx_cnt, start_idx, base_vtx);
            });
            return;
        }
    }
    if (g_orig_draw_indexed)
        g_orig_draw_indexed(ctx, idx_cnt, start_idx, base_vtx);
}

void STDMETHODCALLTYPE Pass3HudCapture::DetourDraw(ID3D11DeviceContext* ctx, UINT vtx_cnt, UINT start_vtx) noexcept {
    if (auto* o = g_pass3_owner.load(std::memory_order_acquire)) {
        if (o->active_.load(std::memory_order_acquire)) {
            o->OnDrawCommon(ctx, vtx_cnt, [&]() {
                if (g_orig_draw)
                    g_orig_draw(ctx, vtx_cnt, start_vtx);
            });
            return;
        }
    }
    if (g_orig_draw)
        g_orig_draw(ctx, vtx_cnt, start_vtx);
}

void STDMETHODCALLTYPE Pass3HudCapture::DetourDrawIndexedInstanced(ID3D11DeviceContext* ctx, UINT idx_per_inst,
                                                                   UINT inst_cnt, UINT start_idx, INT base_vtx,
                                                                   UINT start_inst) noexcept {
    if (auto* o = g_pass3_owner.load(std::memory_order_acquire)) {
        if (o->active_.load(std::memory_order_acquire)) {
            o->OnDrawCommon(ctx, idx_per_inst * std::max(1u, inst_cnt), [&]() {
                if (g_orig_draw_indexed_inst)
                    g_orig_draw_indexed_inst(ctx, idx_per_inst, inst_cnt, start_idx, base_vtx, start_inst);
            });
            return;
        }
    }
    if (g_orig_draw_indexed_inst)
        g_orig_draw_indexed_inst(ctx, idx_per_inst, inst_cnt, start_idx, base_vtx, start_inst);
}

void STDMETHODCALLTYPE Pass3HudCapture::DetourDrawInstanced(ID3D11DeviceContext* ctx, UINT vtx_per_inst,
                                                           UINT inst_cnt, UINT start_vtx, UINT start_inst) noexcept {
    if (auto* o = g_pass3_owner.load(std::memory_order_acquire)) {
        if (o->active_.load(std::memory_order_acquire)) {
            o->OnDrawCommon(ctx, vtx_per_inst * std::max(1u, inst_cnt), [&]() {
                if (g_orig_draw_inst)
                    g_orig_draw_inst(ctx, vtx_per_inst, inst_cnt, start_vtx, start_inst);
            });
            return;
        }
    }
    if (g_orig_draw_inst)
        g_orig_draw_inst(ctx, vtx_per_inst, inst_cnt, start_vtx, start_inst);
}

void STDMETHODCALLTYPE Pass3HudCapture::DetourClearRtv(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                                                      const FLOAT color[4]) noexcept {
    if (auto* o = g_pass3_owner.load(std::memory_order_acquire)) {
        if (o->active_.load(std::memory_order_acquire)) {
            o->OnClearRtv(ctx, rtv, color);
            return;
        }
    }
    if (g_orig_clear_rtv)
        g_orig_clear_rtv(ctx, rtv, color);
}

} // namespace hksr::vr::plugin
