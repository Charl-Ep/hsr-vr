#pragma once

#include <d3d11_1.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace hksr::vr::bridge {

bool IsSrgbDxgiFormat(DXGI_FORMAT fmt) noexcept;

class StereoBlitter {
  public:
    StereoBlitter() = default;
    ~StereoBlitter() { Reset(); }
    StereoBlitter(const StereoBlitter&) = delete;
    StereoBlitter& operator=(const StereoBlitter&) = delete;

    bool Init(ID3D11Device* dev, std::string& err_out);
    void Reset() noexcept;
    bool Valid() const noexcept { return vs_ && ps_param_ && cb_ && sampler_ && rs_ && dss_ && bs_; }

    // color_xform: >0 = sRGB->Linear, <0 = Linear->sRGB, 0 = pass-through
    bool Draw(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* src_srv, ID3D11RenderTargetView* dst_rtv,
              std::uint32_t dst_w, std::uint32_t dst_h, float color_xform, bool flip_y) const noexcept;

  private:
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_param_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rs_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> dss_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> bs_;
};

class XrStereoSwapchains {
  public:
    XrStereoSwapchains() = default;
    ~XrStereoSwapchains() { Destroy(); }
    XrStereoSwapchains(const XrStereoSwapchains&) = delete;
    XrStereoSwapchains& operator=(const XrStereoSwapchains&) = delete;

    bool EnsureCreated(XrSession session, ID3D11Device* dev, std::int64_t chosen_format,
                       std::uint32_t desired_w, std::uint32_t desired_h,
                       std::uint32_t max_w, std::uint32_t max_h, std::string& err_out);
    void Destroy() noexcept;

    // Bounded acquire+wait (max ~100ms total wait budget so xrWaitSwapchainImage never stalls the frame loop).
    // Preserves pending acquire across timeout per OpenXR 1.0 FIFO spec.
    XrResult AcquireAndWait(int eye, const std::atomic<bool>& stop_flag, std::uint32_t& out_index) noexcept;
    XrResult Release(int eye) noexcept;

    XrSwapchain Handle(int eye) const noexcept { return eye_[eye & 1].handle; }
    std::uint32_t Width(int eye) const noexcept { return eye_[eye & 1].width; }
    std::uint32_t Height(int eye) const noexcept { return eye_[eye & 1].height; }
    DXGI_FORMAT Format(int eye) const noexcept { return eye_[eye & 1].format; }
    ID3D11RenderTargetView* Rtv(int eye, std::uint32_t index) const noexcept {
        const auto& e = eye_[eye & 1];
        return (index < e.rtvs.size()) ? e.rtvs[index].Get() : nullptr;
    }

  private:
    struct EyeChain {
        XrSwapchain handle = XR_NULL_HANDLE;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        std::vector<XrSwapchainImageD3D11KHR> images;
        std::vector<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>> rtvs;
        bool pending_acquire = false;
        std::uint32_t pending_idx = 0;
    };

    EyeChain eye_[2]{};
};

} // namespace hksr::vr::bridge
