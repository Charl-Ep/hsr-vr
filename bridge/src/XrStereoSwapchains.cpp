#include "XrStereoSwapchains.hpp"
#include <hksr_vr/BlitShader.hpp>

#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>

namespace hksr::vr::bridge {

using Microsoft::WRL::ComPtr;

bool IsSrgbDxgiFormat(DXGI_FORMAT fmt) noexcept {
    return fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

void StereoBlitter::Reset() noexcept {
    bs_.Reset();
    dss_.Reset();
    rs_.Reset();
    sampler_.Reset();
    cb_.Reset();
    ps_param_.Reset();
    vs_.Reset();
}

bool StereoBlitter::Init(ID3D11Device* dev, std::string& err_out) {
    Reset();
    err_out.clear();
    if (!dev) {
        err_out = "D3D11 device is null";
        return false;
    }

    auto compile = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& out_blob) -> bool {
        ComPtr<ID3DBlob> err_blob;
        const HRESULT hr = D3DCompile(kYFlipBlitHlsl, sizeof(kYFlipBlitHlsl) - 1, nullptr, nullptr, nullptr, entry,
                                      target, 0, 0, &out_blob, &err_blob);
        if (FAILED(hr)) {
            err_out = std::string("D3DCompile(") + entry + ") failed: ";
            if (err_blob && err_blob->GetBufferPointer()) {
                err_out.append(static_cast<const char*>(err_blob->GetBufferPointer()),
                               std::min<std::size_t>(err_blob->GetBufferSize(), 240));
            } else {
                err_out += "hr=" + std::to_string(static_cast<unsigned long>(hr));
            }
            return false;
        }
        return true;
    };

    ComPtr<ID3DBlob> vs_blob, ps_blob;
    if (!compile("VSMain", "vs_5_0", vs_blob) || !compile("PSMainParam", "ps_5_0", ps_blob))
        return false;

    if (FAILED(dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps_param_))) {
        err_out = "CreateVertexShader/CreatePixelShader failed";
        Reset();
        return false;
    }

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(BlitParamsCB);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateBuffer(&cbd, nullptr, &cb_))) {
        Reset();
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(dev->CreateSamplerState(&sd, &sampler_))) {
        Reset();
        return false;
    }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    if (FAILED(dev->CreateRasterizerState(&rd, &rs_))) {
        Reset();
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    if (FAILED(dev->CreateDepthStencilState(&dsd, &dss_))) {
        Reset();
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(dev->CreateBlendState(&bd, &bs_))) {
        Reset();
        return false;
    }

    return true;
}

bool StereoBlitter::Draw(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* src_srv,
                         ID3D11RenderTargetView* dst_rtv, std::uint32_t dst_w, std::uint32_t dst_h,
                         float color_xform, bool flip_y) const noexcept {
    if (!Valid() || !ctx || !src_srv || !dst_rtv)
        return false;

    BlitParamsCB params{};
    params.flip_y = flip_y ? 1.0f : 0.0f;
    params.srgb_to_linear = color_xform;
    params.preserve_alpha = 0.0f;
    params.key_black_bg = 0.0f;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData)
        return false;
    std::memcpy(mapped.pData, &params, sizeof(params));
    ctx->Unmap(cb_.Get(), 0);

    D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dst_w), static_cast<float>(dst_h), 0.0f, 1.0f};
    ID3D11RenderTargetView* rtvs[1] = {dst_rtv};
    ID3D11ShaderResourceView* srvs[2] = {src_srv, nullptr};
    ID3D11SamplerState* samps[1] = {sampler_.Get()};
    ID3D11Buffer* cbs[1] = {cb_.Get()};
    const float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    ctx->OMSetRenderTargets(1, rtvs, nullptr);
    ctx->OMSetBlendState(bs_.Get(), blend_factor, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(dss_.Get(), 0);
    ctx->RSSetState(rs_.Get());
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ps_param_.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ctx->PSSetSamplers(0, 1, samps);
    ctx->PSSetShaderResources(0, 2, srvs);
    ctx->Draw(3, 0);

    ID3D11ShaderResourceView* null_srv[2] = {nullptr, nullptr};
    ID3D11RenderTargetView* null_rtv[1] = {nullptr};
    ctx->PSSetShaderResources(0, 2, null_srv);
    ctx->OMSetRenderTargets(1, null_rtv, nullptr);
    return true;
}

void XrStereoSwapchains::Destroy() noexcept {
    for (int e = 0; e < 2; ++e) {
        eye_[e].rtvs.clear();
        eye_[e].images.clear();
        if (eye_[e].handle != XR_NULL_HANDLE) {
            xrDestroySwapchain(eye_[e].handle);
            eye_[e].handle = XR_NULL_HANDLE;
        }
        eye_[e].width = 0;
        eye_[e].height = 0;
        eye_[e].pending_acquire = false;
        eye_[e].pending_idx = 0;
    }
}

bool XrStereoSwapchains::EnsureCreated(XrSession session, ID3D11Device* dev, std::int64_t chosen_format,
                                       std::uint32_t desired_w, std::uint32_t desired_h,
                                       std::uint32_t max_w, std::uint32_t max_h, std::string& err_out) {
    if (!dev || session == XR_NULL_HANDLE)
        return false;

    const std::uint32_t cw = std::clamp(desired_w, 256u, std::max(256u, max_w));
    const std::uint32_t ch = std::clamp(desired_h, 256u, std::max(256u, max_h));
    if (eye_[0].handle != XR_NULL_HANDLE && eye_[1].handle != XR_NULL_HANDLE &&
        eye_[0].width == cw && eye_[0].height == ch &&
        eye_[1].width == cw && eye_[1].height == ch) {
        return true;
    }

    Destroy();
    const DXGI_FORMAT dxgi_fmt = static_cast<DXGI_FORMAT>(chosen_format);
    for (int e = 0; e < 2; ++e) {
        XrSwapchainCreateInfo sci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        sci.format = chosen_format;
        sci.sampleCount = 1;
        sci.width = cw;
        sci.height = ch;
        sci.faceCount = 1;
        sci.arraySize = 1;
        sci.mipCount = 1;

        XrSwapchain handle = XR_NULL_HANDLE;
        if (XR_FAILED(xrCreateSwapchain(session, &sci, &handle)) || handle == XR_NULL_HANDLE) {
            err_out = "xrCreateSwapchain failed";
            Destroy();
            return false;
        }

        std::uint32_t img_count = 0;
        if (XR_FAILED(xrEnumerateSwapchainImages(handle, 0, &img_count, nullptr)) || img_count == 0) {
            xrDestroySwapchain(handle);
            err_out = "xrEnumerateSwapchainImages count failed";
            Destroy();
            return false;
        }

        std::vector<XrSwapchainImageD3D11KHR> imgs(img_count, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
        if (XR_FAILED(xrEnumerateSwapchainImages(
                handle, img_count, &img_count, reinterpret_cast<XrSwapchainImageBaseHeader*>(imgs.data())))) {
            xrDestroySwapchain(handle);
            err_out = "xrEnumerateSwapchainImages read failed";
            Destroy();
            return false;
        }

        std::vector<ComPtr<ID3D11RenderTargetView>> rtvs(img_count);
        for (std::uint32_t i = 0; i < img_count; ++i) {
            D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
            rtvd.Format = dxgi_fmt;
            rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            if (FAILED(dev->CreateRenderTargetView(imgs[i].texture, &rtvd, &rtvs[i])) || !rtvs[i]) {
                xrDestroySwapchain(handle);
                err_out = "CreateRenderTargetView(OpenXR swapchain) failed";
                Destroy();
                return false;
            }
        }

        eye_[e].handle = handle;
        eye_[e].width = cw;
        eye_[e].height = ch;
        eye_[e].format = dxgi_fmt;
        eye_[e].images = std::move(imgs);
        eye_[e].rtvs = std::move(rtvs);
        eye_[e].pending_acquire = false;
        eye_[e].pending_idx = 0;
    }
    return true;
}

XrResult XrStereoSwapchains::AcquireAndWait(int eye_idx, const std::atomic<bool>& stop_flag,
                                            std::uint32_t& out_index) noexcept {
    EyeChain& e = eye_[eye_idx & 1];
    if (e.handle == XR_NULL_HANDLE)
        return XR_ERROR_HANDLE_INVALID;

    if (!e.pending_acquire) {
        XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        std::uint32_t acquired = 0;
        const XrResult ar = xrAcquireSwapchainImage(e.handle, &ai, &acquired);
        if (XR_FAILED(ar))
            return ar;
        e.pending_acquire = true;
        e.pending_idx = acquired;
    }

    // Bounded 100ms total wait budget (2 x 50ms) so a slow runtime does not stall the frame loop.
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = 50'000'000LL;
    XrResult wr = XR_TIMEOUT_EXPIRED;
    for (int attempt = 0; attempt < 2 && !stop_flag.load(std::memory_order_acquire); ++attempt) {
        wr = xrWaitSwapchainImage(e.handle, &wi);
        if (wr == XR_SUCCESS || wr != XR_TIMEOUT_EXPIRED)
            break;
    }
    if (wr == XR_SUCCESS)
        out_index = e.pending_idx;
    return wr;
}

XrResult XrStereoSwapchains::Release(int eye_idx) noexcept {
    EyeChain& e = eye_[eye_idx & 1];
    if (e.handle == XR_NULL_HANDLE || !e.pending_acquire)
        return XR_SUCCESS;
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    e.pending_acquire = false;
    return xrReleaseSwapchainImage(e.handle, &ri);
}

} // namespace hksr::vr::bridge
