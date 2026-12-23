#include "SharedTexturePool.hpp"

#include <dxgi1_2.h>
#include <algorithm>

namespace hksr::vr::plugin {
namespace {

using Microsoft::WRL::ComPtr;

DXGI_FORMAT NormalizeExportFormat(DXGI_FORMAT src) noexcept {
    switch (src) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    default:
        return src;
    }
}

} // namespace

SharedTexturePool::SharedTexturePool(SharedStateRegion& shared, std::function<void(const std::string&)> log)
    : shared_(shared), log_(std::move(log)) {}

std::uint32_t SharedTexturePool::SelectNextWriteSlot(std::uint32_t cursor, std::uint32_t published_slot,
                                                     bool has_published, std::uint32_t consumer_locked_slot) noexcept {
    const std::uint32_t pub = has_published ? (published_slot % kSharedTextureSlots) : kUnlockedSlot;
    const std::uint32_t locked = (consumer_locked_slot < kSharedTextureSlots) ? consumer_locked_slot : kUnlockedSlot;
    for (std::uint32_t step = 0; step < kSharedTextureSlots; ++step) {
        const std::uint32_t cand = (cursor + step) % kSharedTextureSlots;
        if (cand != pub && cand != locked)
            return cand;
    }
    // Unreachable for 3 slots, but safe fallback avoids consumer_locked_slot first
    const std::uint32_t fb = cursor % kSharedTextureSlots;
    return (fb == locked) ? ((fb + 1u) % kSharedTextureSlots) : fb;
}

void SharedTexturePool::Release() noexcept {
    for (std::uint32_t s = 0; s < kSharedTextureSlots; ++s) {
        for (std::uint32_t k = 0; k < 3u; ++k) {
            if (shared_handles_[s][k]) {
                CloseHandle(shared_handles_[s][k]);
                shared_handles_[s][k] = nullptr;
            }
            shared_srvs_[s][k].Reset();
            shared_tex_[s][k].Reset();
        }
    }
    if (shared_fence_handle_) {
        CloseHandle(shared_fence_handle_);
        shared_fence_handle_ = nullptr;
    }
    shared_fence_.Reset();
    cached_ctx_raw_ = nullptr;
    cached_ctx4_.Reset();
    device_.Reset();
    fence_supported_ = false;
    fence_value_ = 0;
    for (std::uint32_t k = 0; k < 3u; ++k) {
        res_w_[k] = 0;
        res_h_[k] = 0;
        res_fmt_[k] = DXGI_FORMAT_UNKNOWN;
        write_slot_[k] = 0;
    }
}

bool SharedTexturePool::EnsureAllocated(ID3D11Device* dev, std::uint32_t kind, std::uint32_t width,
                                        std::uint32_t height, DXGI_FORMAT fmt,
                                        std::uint32_t fallback_hud_w, std::uint32_t fallback_hud_h,
                                        bool& out_reallocated) {
    out_reallocated = false;
    if (kind >= 3u || !dev || width == 0 || height == 0)
        return false;

    if (device_.Get() == dev && res_w_[kind] == width && res_h_[kind] == height &&
        res_fmt_[kind] == fmt && shared_tex_[0][0] && shared_tex_[kSharedTextureSlots - 1][2]) {
        return true;
    }

    const std::uint64_t now_ms = NowMonotonicMs();
    if (alloc_fail_until_ms_ != 0 && now_ms < alloc_fail_until_ms_ &&
        alloc_fail_dev_ == dev && alloc_fail_w_ == width && alloc_fail_h_ == height && alloc_fail_fmt_ == fmt) {
        return false;
    }

    std::uint32_t target_w[3] = {res_w_[0], res_w_[1], res_w_[2]};
    std::uint32_t target_h[3] = {res_h_[0], res_h_[1], res_h_[2]};
    DXGI_FORMAT target_fmt[3] = {res_fmt_[0], res_fmt_[1], res_fmt_[2]};
    const bool eyes_paired = (res_w_[0] != 0 && res_w_[0] == res_w_[1] && res_h_[0] == res_h_[1]);
    if (device_.Get() != dev) {
        for (int k = 0; k < 3; ++k) {
            target_w[k] = 0;
            target_h[k] = 0;
            target_fmt[k] = DXGI_FORMAT_UNKNOWN;
        }
    } else if (kind == kSharedEyeLeft && eyes_paired) {
        target_w[1] = width;
        target_h[1] = height;
        target_fmt[1] = fmt;
    }
    target_w[kind] = width;
    target_h[kind] = height;
    target_fmt[kind] = fmt;
    for (int k = 0; k < 3; ++k) {
        if (target_w[k] == 0 || target_h[k] == 0 || target_fmt[k] == DXGI_FORMAT_UNKNOWN) {
            if (k == static_cast<int>(kSharedHudLayer) && kind != kSharedHudLayer) {
                target_w[k] = (fallback_hud_w >= 64u) ? fallback_hud_w : 64u;
                target_h[k] = (fallback_hud_h >= 64u) ? fallback_hud_h : 64u;
                target_fmt[k] = DXGI_FORMAT_R8G8B8A8_UNORM;
            } else {
                target_w[k] = width;
                target_h[k] = height;
                target_fmt[k] = fmt;
            }
        }
    }

    Release();
    out_reallocated = true;
    device_ = dev;

    ComPtr<IDXGIDevice> dxgi_dev;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dxgi_dev))) && dxgi_dev) {
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dxgi_dev->GetAdapter(&adapter)) && adapter) {
            DXGI_ADAPTER_DESC adesc{};
            if (SUCCEEDED(adapter->GetDesc(&adesc)))
                adapter_luid_ = adesc.AdapterLuid;
        }
    }

    const std::uint32_t next_gen = ++generation_;
    const std::uint32_t pid = GetCurrentProcessId();
    SessionSecurityAttributes sec;

    for (std::uint32_t s = 0; s < kSharedTextureSlots; ++s) {
        for (std::uint32_t k = 0; k < 3u; ++k) {
            D3D11_TEXTURE2D_DESC desc{};
            desc.Width = target_w[k];
            desc.Height = target_h[k];
            desc.MipLevels = 1;
            desc.ArraySize = 1;
            desc.Format = target_fmt[k];
            desc.SampleDesc.Count = 1;
            desc.Usage = D3D11_USAGE_DEFAULT;
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;

            HRESULT hr = dev->CreateTexture2D(&desc, nullptr, &shared_tex_[s][k]);
            if (FAILED(hr)) {
                alloc_fail_dev_ = dev;
                alloc_fail_w_ = width;
                alloc_fail_h_ = height;
                alloc_fail_fmt_ = fmt;
                alloc_fail_until_ms_ = NowMonotonicMs() + 2000u;
                if (log_)
                    log_("SharedTexturePool: CreateTexture2D failed hr=" +
                         std::to_string(static_cast<unsigned long>(hr)));
                Release();
                return false;
            }
            if (k == kSharedEyeLeft || k == kSharedHudLayer) {
                (void)dev->CreateShaderResourceView(shared_tex_[s][k].Get(), nullptr, &shared_srvs_[s][k]);
            }
            ComPtr<IDXGIResource1> res1;
            hr = shared_tex_[s][k].As(&res1);
            if (FAILED(hr)) {
                Release();
                return false;
            }
            const std::wstring name = BuildSharedTextureName(pid, next_gen, s, k);
            hr = res1->CreateSharedHandle(sec.Get(), DXGI_SHARED_RESOURCE_READ, name.c_str(),
                                          &shared_handles_[s][k]);
            if (FAILED(hr)) {
                alloc_fail_dev_ = dev;
                alloc_fail_w_ = width;
                alloc_fail_h_ = height;
                alloc_fail_fmt_ = fmt;
                alloc_fail_until_ms_ = NowMonotonicMs() + 2000u;
                if (log_)
                    log_("SharedTexturePool: CreateSharedHandle failed hr=" +
                         std::to_string(static_cast<unsigned long>(hr)));
                Release();
                return false;
            }
        }
    }
    alloc_fail_until_ms_ = 0;

    fence_supported_ = false;
    fence_value_ = 0;
    ComPtr<ID3D11Device5> dev5;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dev5))) && dev5) {
        if (SUCCEEDED(dev5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(&shared_fence_))) && shared_fence_) {
            const std::wstring fence_name = BuildSharedFenceName(pid, next_gen);
            HRESULT fhr = shared_fence_->CreateSharedHandle(sec.Get(), GENERIC_ALL, fence_name.c_str(),
                                                            &shared_fence_handle_);
            if (FAILED(fhr) || !shared_fence_handle_) {
                shared_fence_handle_ = nullptr;
                fhr = shared_fence_->CreateSharedHandle(sec.Get(), GENERIC_ALL, nullptr, &shared_fence_handle_);
            }
            if (SUCCEEDED(fhr) && shared_fence_handle_) {
                fence_supported_ = true;
            } else {
                shared_fence_.Reset();
                shared_fence_handle_ = nullptr;
            }
        }
    }

    for (int k = 0; k < 3; ++k) {
        res_w_[k] = target_w[k];
        res_h_[k] = target_h[k];
        res_fmt_[k] = target_fmt[k];
    }

    if (log_) {
        log_("SharedTexturePool: allocated gen=" + std::to_string(next_gen) +
             " L=" + std::to_string(target_w[0]) + "x" + std::to_string(target_h[0]) +
             " R=" + std::to_string(target_w[1]) + "x" + std::to_string(target_h[1]) +
             " HUD=" + std::to_string(target_w[2]) + "x" + std::to_string(target_h[2]) +
             " fence=" + std::to_string(fence_supported_ ? 1 : 0));
    }
    return true;
}

bool SharedTexturePool::CaptureTextureToSlot(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* src_tex,
                                             std::uint32_t kind, std::uint32_t published_slot, bool has_published,
                                             std::uint32_t fallback_hud_w, std::uint32_t fallback_hud_h,
                                             std::uint32_t& out_slot, bool& out_reallocated) {
    out_reallocated = false;
    if (!dev || !ctx || !src_tex || kind >= 3u)
        return false;

    D3D11_TEXTURE2D_DESC src_desc{};
    src_tex->GetDesc(&src_desc);
    if (src_desc.Width == 0 || src_desc.Height == 0)
        return false;

    const DXGI_FORMAT export_fmt = NormalizeExportFormat(src_desc.Format);
    if (!EnsureAllocated(dev, kind, src_desc.Width, src_desc.Height, export_fmt,
                         fallback_hud_w, fallback_hud_h, out_reallocated)) {
        return false;
    }

    // Avoid both the currently published slot and the active consumer-locked slot.
    const std::uint32_t consumer_locked = shared_.GetConsumerLockedSlot(kind);
    const std::uint32_t slot = SelectNextWriteSlot(write_slot_[kind], published_slot, has_published, consumer_locked);

    if (src_desc.SampleDesc.Count > 1) {
        ctx->ResolveSubresource(shared_tex_[slot][kind].Get(), 0, src_tex, 0, export_fmt);
    } else if (src_desc.MipLevels == 1 && src_desc.ArraySize == 1) {
        ctx->CopyResource(shared_tex_[slot][kind].Get(), src_tex);
    } else {
        D3D11_BOX box{0, 0, 0, src_desc.Width, src_desc.Height, 1};
        ctx->CopySubresourceRegion(shared_tex_[slot][kind].Get(), 0, 0, 0, 0, src_tex, 0, &box);
    }

    write_slot_[kind] = (slot + 1u) % kSharedTextureSlots;
    out_slot = slot;
    return true;
}

bool SharedTexturePool::SignalFenceAndFlush(ID3D11DeviceContext* ctx) noexcept {
    if (!ctx)
        return false;
    bool ok = true;
    if (fence_supported_ && shared_fence_) {
        if (ctx != cached_ctx_raw_ || !cached_ctx4_) {
            cached_ctx4_.Reset();
            cached_ctx_raw_ = ctx;
            (void)ctx->QueryInterface(IID_PPV_ARGS(&cached_ctx4_));
        }
        if (cached_ctx4_) {
            const std::uint64_t next_val = fence_value_ + 1u;
            if (SUCCEEDED(cached_ctx4_->Signal(shared_fence_.Get(), next_val))) {
                fence_value_ = next_val;
            } else {
                ok = false;
            }
        } else {
            ok = false;
        }
    }
    ctx->Flush();
    return ok;
}

} // namespace hksr::vr::plugin
