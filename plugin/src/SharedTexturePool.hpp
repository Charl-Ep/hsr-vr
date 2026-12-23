#pragma once

#include <d3d11_4.h>
#include <hksr_vr/SharedProtocol.hpp>
#include <wrl/client.h>

#include <cstdint>
#include <functional>
#include <string>

namespace hksr::vr::plugin {

// Owns the triple-buffered cross-process shared D3D11 textures (L/R/HUD) and D3D11.4 shared fence.
// Enforces non-blocking 3-slot producer/consumer isolation via SharedStateRegion::GetConsumerLockedSlot
// and explicit fence signal verification.
class SharedTexturePool {
  public:
    SharedTexturePool(SharedStateRegion& shared, std::function<void(const std::string&)> log);
    ~SharedTexturePool() { Release(); }
    SharedTexturePool(const SharedTexturePool&) = delete;
    SharedTexturePool& operator=(const SharedTexturePool&) = delete;

    // Picks a conflict-free slot != published_slot && != consumer_locked_slot (3 slots guarantee >= 1 free!).
    static std::uint32_t SelectNextWriteSlot(std::uint32_t cursor, std::uint32_t published_slot, bool has_published,
                                             std::uint32_t consumer_locked_slot) noexcept;

    bool CaptureTextureToSlot(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* src_tex,
                              std::uint32_t kind, std::uint32_t published_slot, bool has_published,
                              std::uint32_t fallback_hud_w, std::uint32_t fallback_hud_h,
                              std::uint32_t& out_slot, bool& out_reallocated);

    // Signals cross-process fence (when supported) and flushes context.
    // Returns false if fences are supported and Signal() failed.
    bool SignalFenceAndFlush(ID3D11DeviceContext* ctx) noexcept;

    void Release() noexcept;

    bool HasResources() const noexcept { return shared_tex_[0][0] != nullptr; }
    ID3D11Device* Device() const noexcept { return device_.Get(); }
    std::uint32_t Generation() const noexcept { return generation_; }
    std::uint32_t Width(std::uint32_t kind) const noexcept { return (kind < 3u) ? res_w_[kind] : 0u; }
    std::uint32_t Height(std::uint32_t kind) const noexcept { return (kind < 3u) ? res_h_[kind] : 0u; }
    DXGI_FORMAT Format(std::uint32_t kind) const noexcept { return (kind < 3u) ? res_fmt_[kind] : DXGI_FORMAT_UNKNOWN; }
    LUID AdapterLuid() const noexcept { return adapter_luid_; }

    bool FenceSupported() const noexcept { return fence_supported_ && shared_fence_handle_ != nullptr; }
    std::uint64_t FenceValue() const noexcept { return fence_value_; }
    std::uint64_t FenceHandleRaw() const noexcept {
        return FenceSupported() ? static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(shared_fence_handle_)) : 0u;
    }

    ID3D11Texture2D* Texture(std::uint32_t slot, std::uint32_t kind) const noexcept {
        return (kind < 3u) ? shared_tex_[slot % kSharedTextureSlots][kind].Get() : nullptr;
    }
    ID3D11ShaderResourceView* Srv(std::uint32_t slot, std::uint32_t kind) const noexcept {
        return (kind < 3u) ? shared_srvs_[slot % kSharedTextureSlots][kind].Get() : nullptr;
    }

  private:
    bool EnsureAllocated(ID3D11Device* dev, std::uint32_t kind, std::uint32_t width, std::uint32_t height,
                         DXGI_FORMAT fmt, std::uint32_t fallback_hud_w, std::uint32_t fallback_hud_h,
                         bool& out_reallocated);

    SharedStateRegion& shared_;
    std::function<void(const std::string&)> log_;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> shared_tex_[kSharedTextureSlots][3];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> shared_srvs_[kSharedTextureSlots][3];
    HANDLE shared_handles_[kSharedTextureSlots][3]{};
    Microsoft::WRL::ComPtr<ID3D11Fence> shared_fence_;
    HANDLE shared_fence_handle_ = nullptr;
    ID3D11DeviceContext* cached_ctx_raw_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> cached_ctx4_;
    std::uint64_t fence_value_ = 0;
    bool fence_supported_ = false;

    ID3D11Device* alloc_fail_dev_ = nullptr;
    std::uint32_t alloc_fail_w_ = 0;
    std::uint32_t alloc_fail_h_ = 0;
    DXGI_FORMAT alloc_fail_fmt_ = DXGI_FORMAT_UNKNOWN;
    std::uint64_t alloc_fail_until_ms_ = 0;

    std::uint32_t generation_ = 0;
    std::uint32_t res_w_[3]{0, 0, 0};
    std::uint32_t res_h_[3]{0, 0, 0};
    DXGI_FORMAT res_fmt_[3]{DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN};
    std::uint32_t write_slot_[3]{0, 0, 0};
    LUID adapter_luid_{};
};

} // namespace hksr::vr::plugin
