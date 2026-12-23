#include "DesktopStereoPreview.hpp"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace hksr::vr::devsim {
namespace {

using Microsoft::WRL::ComPtr;

struct PreviewCB {
    float mode;   // 0=Single, 1=Diff, 2=Anaglyph
    float flip_0; // 1=flip tex0 V
    float flip_1; // 1=flip tex1 V
    float pad;
};

constexpr const char kPreviewHlsl[] = R"(
Texture2D<float4> g_tex0 : register(t0);
Texture2D<float4> g_tex1 : register(t1);
SamplerState g_samp : register(s0);

cbuffer PreviewParams : register(b0) {
    float g_mode;
    float g_flip0;
    float g_flip1;
    float g_pad;
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    float2 uv = float2((id == 1) ? 2.0 : 0.0, (id == 2) ? 2.0 : 0.0);
    VSOut o;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uv;
    return o;
}

float4 PSMain(VSOut i) : SV_Target {
    float2 uv0 = float2(i.uv.x, (g_flip0 > 0.5) ? (1.0 - i.uv.y) : i.uv.y);
    float2 uv1 = float2(i.uv.x, (g_flip1 > 0.5) ? (1.0 - i.uv.y) : i.uv.y);
    float3 c0 = g_tex0.Sample(g_samp, uv0).rgb;
    if (g_mode < 0.5) {
        return float4(c0, 1.0);
    }
    float3 c1 = g_tex1.Sample(g_samp, uv1).rgb;
    if (g_mode < 1.5) {
        float3 d = abs(c0 - c1) * 4.0;
        return float4(saturate(c0 * 0.20 + d), 1.0);
    }
    return float4(c0.r, c1.g, c1.b, 1.0);
}
)";

bool IsDeviceLostHr(HRESULT hr) noexcept {
    return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG;
}

} // namespace

void DesktopStereoPreview::Reset() noexcept {
    bs_.Reset();
    dss_.Reset();
    rs_.Reset();
    sampler_.Reset();
    cb_.Reset();
    ps_.Reset();
    vs_.Reset();
    rtv_.Reset();
    swapchain_.Reset();
    ctx_.Reset();
    device1_.Reset();
    device_.Reset();
    hwnd_ = nullptr;
    adapter_luid_ = {};
    width_ = 0;
    height_ = 0;
    device_lost_ = false;
}

bool DesktopStereoPreview::Init(HWND hwnd, const LUID* preferred_luid, std::string& err_out) {
    Reset();
    err_out.clear();
    if (!hwnd || !IsWindow(hwnd)) {
        err_out = "Desktop preview HWND unavailable";
        return false;
    }

    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        err_out = "CreateDXGIFactory1 failed hr=" + std::to_string(static_cast<unsigned long>(hr));
        return false;
    }

    ComPtr<IDXGIAdapter1> chosen;
    if (preferred_luid && (preferred_luid->HighPart != 0 || preferred_luid->LowPart != 0)) {
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> ad;
            if (factory->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND)
                break;
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(ad->GetDesc1(&desc)) &&
                desc.AdapterLuid.HighPart == preferred_luid->HighPart &&
                desc.AdapterLuid.LowPart == preferred_luid->LowPart) {
                chosen = ad;
                adapter_luid_ = desc.AdapterLuid;
                break;
            }
        }
    }
    if (!chosen && SUCCEEDED(factory->EnumAdapters1(0, &chosen)) && chosen) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(chosen->GetDesc1(&desc)))
            adapter_luid_ = desc.AdapterLuid;
    }

    RECT rc{};
    GetClientRect(hwnd, &rc);
    const std::uint32_t init_w = std::max<std::uint32_t>(static_cast<std::uint32_t>(rc.right - rc.left), 64u);
    const std::uint32_t init_h = std::max<std::uint32_t>(static_cast<std::uint32_t>(rc.bottom - rc.top), 64u);

    DXGI_SWAP_CHAIN_DESC scd{};
    scd.BufferDesc.Width = init_w;
    scd.BufferDesc.Height = init_h;
    scd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 2;
    scd.OutputWindow = hwnd;
    scd.Windowed = TRUE;
    scd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL actual = D3D_FEATURE_LEVEL_11_0;
    hr = D3D11CreateDeviceAndSwapChain(
        chosen.Get(), chosen ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
        &scd, &swapchain_, &device_, &actual, &ctx_);
    if (FAILED(hr) || !device_ || !swapchain_ || !ctx_ || FAILED(device_.As(&device1_))) {
        err_out = "D3D11CreateDeviceAndSwapChain failed hr=" + std::to_string(static_cast<unsigned long>(hr));
        Reset();
        return false;
    }

    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    ComPtr<ID3D11Texture2D> bb;
    if (FAILED(swapchain_->GetBuffer(0, IID_PPV_ARGS(&bb))) ||
        FAILED(device_->CreateRenderTargetView(bb.Get(), nullptr, &rtv_))) {
        err_out = "CreateRenderTargetView failed";
        Reset();
        return false;
    }

    ComPtr<ID3DBlob> vsb, psb, eb;
    if (FAILED(D3DCompile(kPreviewHlsl, sizeof(kPreviewHlsl) - 1, nullptr, nullptr, nullptr,
                          "VSMain", "vs_5_0", 0, 0, &vsb, &eb)) ||
        FAILED(D3DCompile(kPreviewHlsl, sizeof(kPreviewHlsl) - 1, nullptr, nullptr, nullptr,
                          "PSMain", "ps_5_0", 0, 0, &psb, &eb)) ||
        FAILED(device_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(device_->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_))) {
        err_out = "Preview shader compilation failed";
        Reset();
        return false;
    }

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(PreviewCB);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

    if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_)) ||
        FAILED(device_->CreateSamplerState(&sd, &sampler_)) ||
        FAILED(device_->CreateRasterizerState(&rd, &rs_)) ||
        FAILED(device_->CreateDepthStencilState(&dsd, &dss_)) ||
        FAILED(device_->CreateBlendState(&bd, &bs_))) {
        err_out = "Preview state creation failed";
        Reset();
        return false;
    }

    hwnd_ = hwnd;
    width_ = init_w;
    height_ = init_h;
    return true;
}

bool DesktopStereoPreview::EnsureBackbufferSize(std::uint32_t w, std::uint32_t h) {
    if (w == 0 || h == 0)
        return false;
    if (w == width_ && h == height_ && rtv_)
        return true;
    rtv_.Reset();
    ctx_->OMSetRenderTargets(0, nullptr, nullptr);
    const HRESULT hr = swapchain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        if (IsDeviceLostHr(hr))
            device_lost_ = true;
        return false;
    }
    ComPtr<ID3D11Texture2D> bb;
    if (FAILED(swapchain_->GetBuffer(0, IID_PPV_ARGS(&bb))) ||
        FAILED(device_->CreateRenderTargetView(bb.Get(), nullptr, &rtv_))) {
        return false;
    }
    width_ = w;
    height_ = h;
    return true;
}

void DesktopStereoPreview::DrawPass(std::uint32_t mode, bool flip_0, bool flip_1,
                                    ID3D11ShaderResourceView* srv0, ID3D11ShaderResourceView* srv1,
                                    float x, float y, float w, float h) noexcept {
    if (!srv0 || w <= 0.0f || h <= 0.0f)
        return;

    PreviewCB d{static_cast<float>(mode), flip_0 ? 1.0f : 0.0f, flip_1 ? 1.0f : 0.0f, 0.0f};
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx_->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)) && m.pData) {
        std::memcpy(m.pData, &d, sizeof(d));
        ctx_->Unmap(cb_.Get(), 0);
    }

    D3D11_VIEWPORT vp{x, y, w, h, 0.0f, 1.0f};
    ID3D11RenderTargetView* rtvs[1] = {rtv_.Get()};
    ID3D11ShaderResourceView* srvs[2] = {srv0, srv1};
    ID3D11SamplerState* samps[1] = {sampler_.Get()};
    ID3D11Buffer* cbs[1] = {cb_.Get()};
    const float blend[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    ctx_->OMSetRenderTargets(1, rtvs, nullptr);
    ctx_->OMSetBlendState(bs_.Get(), blend, 0xFFFFFFFFu);
    ctx_->OMSetDepthStencilState(dss_.Get(), 0);
    ctx_->RSSetState(rs_.Get());
    ctx_->RSSetViewports(1, &vp);
    ctx_->IASetInputLayout(nullptr);
    ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx_->VSSetShader(vs_.Get(), nullptr, 0);
    ctx_->PSSetShader(ps_.Get(), nullptr, 0);
    ctx_->PSSetConstantBuffers(0, 1, cbs);
    ctx_->PSSetSamplers(0, 1, samps);
    ctx_->PSSetShaderResources(0, 2, srvs);
    ctx_->Draw(3, 0);

    ID3D11ShaderResourceView* nulls[2] = {nullptr, nullptr};
    ctx_->PSSetShaderResources(0, 2, nulls);
}

bool DesktopStereoPreview::RenderAndPresent(ID3D11ShaderResourceView* left_srv, ID3D11ShaderResourceView* right_srv,
                                            bool left_ready, bool right_ready, std::uint32_t flip_y_mask,
                                            PreviewViewMode view) {
    if (!IsValid() || !hwnd_ || !IsWindow(hwnd_) || !IsWindowVisible(hwnd_) || IsIconic(hwnd_))
        return false;

    RECT rc{};
    if (!GetClientRect(hwnd_, &rc))
        return false;
    const std::uint32_t cw = static_cast<std::uint32_t>(std::max<LONG>(rc.right - rc.left, 0));
    const std::uint32_t ch = static_cast<std::uint32_t>(std::max<LONG>(rc.bottom - rc.top, 0));
    if (cw < 16 || ch < 16 || !EnsureBackbufferSize(cw, ch))
        return false;

    const float clear_col[4] = {0.04f, 0.05f, 0.09f, 1.0f};
    ctx_->ClearRenderTargetView(rtv_.Get(), clear_col);

    const bool flip_l = (flip_y_mask & 1u) != 0u;
    const bool flip_r = (flip_y_mask & 2u) != 0u;
    const float fw = static_cast<float>(width_);
    const float fh = static_cast<float>(height_);

    switch (view) {
    case PreviewViewMode::SideBySide: {
        const float half_w = std::floor(fw * 0.5f);
        if (left_ready && left_srv)
            DrawPass(0u, flip_l, false, left_srv, nullptr, 0.0f, 0.0f, half_w - 1.0f, fh);
        if (right_ready && right_srv)
            DrawPass(0u, flip_r, false, right_srv, nullptr, half_w + 1.0f, 0.0f, fw - (half_w + 1.0f), fh);
        break;
    }
    case PreviewViewMode::LeftRightDiff:
        if (left_ready && right_ready && left_srv && right_srv)
            DrawPass(1u, flip_l, flip_r, left_srv, right_srv, 0.0f, 0.0f, fw, fh);
        break;
    case PreviewViewMode::Anaglyph:
        if (left_ready && right_ready && left_srv && right_srv)
            DrawPass(2u, flip_l, flip_r, left_srv, right_srv, 0.0f, 0.0f, fw, fh);
        break;
    case PreviewViewMode::LeftOnly:
        if (left_ready && left_srv)
            DrawPass(0u, flip_l, false, left_srv, nullptr, 0.0f, 0.0f, fw, fh);
        break;
    case PreviewViewMode::RightOnly:
        if (right_ready && right_srv)
            DrawPass(0u, flip_r, false, right_srv, nullptr, 0.0f, 0.0f, fw, fh);
        break;
    }

    const HRESULT hr = swapchain_->Present(1, 0);
    if (IsDeviceLostHr(hr)) {
        device_lost_ = true;
        return false;
    }
    return SUCCEEDED(hr);
}

} // namespace hksr::vr::devsim
