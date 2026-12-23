#include "DesktopMirrorBlitter.hpp"

#include <d3dcompiler.h>
#include <hksr_vr/BlitShader.hpp>

#include <algorithm>
#include <cstring>

namespace hksr::vr::plugin {

using Microsoft::WRL::ComPtr;

void DesktopMirrorBlitter::Release() noexcept {
    owner_dev_ = nullptr;
    bb_key_ = nullptr;
    bb_rtv_.Reset();
    vs_.Reset();
    ps_.Reset();
    sampler_.Reset();
    cb_.Reset();
    blend_opaque_.Reset();
    blend_alpha_.Reset();
    rs_.Reset();
    ds_.Reset();
    attempted_ = false;
    ready_ = false;
}

bool DesktopMirrorBlitter::EnsurePipeline(ID3D11Device* dev) noexcept {
    if (!dev)
        return false;
    if (owner_dev_ != dev)
        Release();
    if (ready_)
        return true;
    if (attempted_)
        return false;
    attempted_ = true;
    owner_dev_ = dev;

    ComPtr<ID3DBlob> vs_blob, ps_blob, err;
    if (FAILED(D3DCompile(kYFlipBlitHlsl, std::strlen(kYFlipBlitHlsl), nullptr, nullptr, nullptr, "VSMain", "vs_5_0", 0,
                          0, &vs_blob, &err)) ||
        FAILED(D3DCompile(kYFlipBlitHlsl, std::strlen(kYFlipBlitHlsl), nullptr, nullptr, nullptr, "PSMainParam",
                          "ps_5_0", 0, 0, &ps_blob, &err))) {
        return false;
    }
    if (FAILED(dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps_))) {
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(BlitParamsCB);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_BLEND_DESC bd_op{};
    bd_op.RenderTarget[0].BlendEnable = FALSE;
    bd_op.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_BLEND_DESC bd_al{};
    bd_al.RenderTarget[0].BlendEnable = TRUE;
    bd_al.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd_al.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd_al.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd_al.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd_al.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd_al.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd_al.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.DepthClipEnable = FALSE;
    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = FALSE;
    dsd.StencilEnable = FALSE;

    if (FAILED(dev->CreateSamplerState(&sd, &sampler_)) ||
        FAILED(dev->CreateBuffer(&cbd, nullptr, &cb_)) ||
        FAILED(dev->CreateBlendState(&bd_op, &blend_opaque_)) ||
        FAILED(dev->CreateBlendState(&bd_al, &blend_alpha_)) ||
        FAILED(dev->CreateRasterizerState(&rsd, &rs_)) ||
        FAILED(dev->CreateDepthStencilState(&dsd, &ds_))) {
        return false;
    }

    ready_ = true;
    return true;
}

void DesktopMirrorBlitter::Blit(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* backbuffer,
                                ID3D11Texture2D* eye_tex, ID3D11ShaderResourceView* eye_srv, bool eye_flip_y,
                                ID3D11Texture2D* hud_tex, ID3D11ShaderResourceView* hud_srv, bool hud_flip_y,
                                bool hud_key_black_bg, float u0, float v0, float u1, float v1) noexcept {
    if (!dev || !ctx || !backbuffer || !eye_tex || !EnsurePipeline(dev))
        return;

    D3D11_TEXTURE2D_DESC bb_desc{};
    backbuffer->GetDesc(&bb_desc);
    if (bb_desc.SampleDesc.Count > 1)
        return;

    if (bb_key_ != backbuffer || !bb_rtv_) {
        bb_rtv_.Reset();
        bb_key_ = nullptr;
        if (FAILED(dev->CreateRenderTargetView(backbuffer, nullptr, &bb_rtv_)) || !bb_rtv_)
            return;
        bb_key_ = backbuffer;
    }
    ID3D11RenderTargetView* rtv = bb_rtv_.Get();

    ComPtr<ID3D11ShaderResourceView> eye_srv_fallback;
    if (!eye_srv) {
        if (FAILED(dev->CreateShaderResourceView(eye_tex, nullptr, &eye_srv_fallback)) || !eye_srv_fallback)
            return;
        eye_srv = eye_srv_fallback.Get();
    }

    ComPtr<ID3D11RenderTargetView> prev_rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    ComPtr<ID3D11DepthStencilView> prev_dsv;
    ID3D11RenderTargetView* raw_prev_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, raw_prev_rtvs, &prev_dsv);
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
        prev_rtv[i].Attach(raw_prev_rtvs[i]);

    D3D11_VIEWPORT prev_vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    UINT prev_vp_cnt = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    ctx->RSGetViewports(&prev_vp_cnt, prev_vps);
    ComPtr<ID3D11VertexShader> prev_vs;
    ComPtr<ID3D11PixelShader> prev_ps;
    ComPtr<ID3D11GeometryShader> prev_gs;
    ComPtr<ID3D11HullShader> prev_hs;
    ComPtr<ID3D11DomainShader> prev_ds_sh;
    ctx->VSGetShader(&prev_vs, nullptr, nullptr);
    ctx->PSGetShader(&prev_ps, nullptr, nullptr);
    ctx->GSGetShader(&prev_gs, nullptr, nullptr);
    ctx->HSGetShader(&prev_hs, nullptr, nullptr);
    ctx->DSGetShader(&prev_ds_sh, nullptr, nullptr);
    ComPtr<ID3D11ShaderResourceView> prev_srv;
    ctx->PSGetShaderResources(0, 1, &prev_srv);
    ComPtr<ID3D11SamplerState> prev_samp;
    ctx->PSGetSamplers(0, 1, &prev_samp);
    ComPtr<ID3D11Buffer> prev_cb;
    ctx->PSGetConstantBuffers(0, 1, &prev_cb);
    ComPtr<ID3D11BlendState> prev_blend;
    float prev_bf[4]{};
    UINT prev_mask = 0;
    ctx->OMGetBlendState(&prev_blend, prev_bf, &prev_mask);
    ComPtr<ID3D11RasterizerState> prev_rs;
    ctx->RSGetState(&prev_rs);
    ComPtr<ID3D11DepthStencilState> prev_ds;
    UINT prev_stencil = 0;
    ctx->OMGetDepthStencilState(&prev_ds, &prev_stencil);
    D3D11_PRIMITIVE_TOPOLOGY prev_topo = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    ctx->IAGetPrimitiveTopology(&prev_topo);
    ComPtr<ID3D11InputLayout> prev_il;
    ctx->IAGetInputLayout(&prev_il);

    auto draw_quad = [&](ID3D11ShaderResourceView* srv, ID3D11BlendState* blend, const BlitParamsCB& params) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData)
            return;
        std::memcpy(mapped.pData, &params, sizeof(params));
        ctx->Unmap(cb_.Get(), 0);
        ID3D11Buffer* cbs[1] = {cb_.Get()};
        ID3D11ShaderResourceView* srvs[1] = {srv};
        ID3D11SamplerState* samps[1] = {sampler_.Get()};
        ctx->OMSetBlendState(blend, nullptr, 0xFFFFFFFFu);
        ctx->PSSetConstantBuffers(0, 1, cbs);
        ctx->PSSetShaderResources(0, 1, srvs);
        ctx->PSSetSamplers(0, 1, samps);
        ctx->Draw(3, 0);
    };

    const float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    ctx->ClearRenderTargetView(rtv, clear);

    ID3D11RenderTargetView* rtvs[1] = {rtv};
    ctx->OMSetRenderTargets(1, rtvs, nullptr);
    ctx->OMSetDepthStencilState(ds_.Get(), 0);
    ctx->RSSetState(rs_.Get());
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ps_.Get(), nullptr, 0);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->HSSetShader(nullptr, nullptr, 0);
    ctx->DSSetShader(nullptr, nullptr, 0);

    D3D11_TEXTURE2D_DESC eye_desc{};
    eye_tex->GetDesc(&eye_desc);
    const float bb_w = static_cast<float>(bb_desc.Width);
    const float bb_h = static_cast<float>(bb_desc.Height);
    const float eye_aspect =
        (eye_desc.Height > 0) ? (static_cast<float>(eye_desc.Width) / static_cast<float>(eye_desc.Height)) : 1.0f;
    const float bb_aspect = (bb_desc.Height > 0) ? (bb_w / bb_h) : 1.7778f;

    auto fit_aspect_vp = [&](float src_aspect) -> D3D11_VIEWPORT {
        D3D11_VIEWPORT v{0.0f, 0.0f, bb_w, bb_h, 0.0f, 1.0f};
        if (src_aspect < bb_aspect) {
            const float draw_w = bb_h * src_aspect;
            v.TopLeftX = 0.5f * (bb_w - draw_w);
            v.Width = draw_w;
        } else if (src_aspect > bb_aspect) {
            const float draw_h = bb_w / src_aspect;
            v.TopLeftY = 0.5f * (bb_h - draw_h);
            v.Height = draw_h;
        }
        return v;
    };

    const D3D11_VIEWPORT eye_vp = fit_aspect_vp(eye_aspect);
    ctx->RSSetViewports(1, &eye_vp);
    BlitParamsCB eye_cb{};
    eye_cb.flip_y = eye_flip_y ? 1.0f : 0.0f;
    draw_quad(eye_srv, blend_opaque_.Get(), eye_cb);

    if (hud_tex) {
        ComPtr<ID3D11ShaderResourceView> hud_srv_fallback;
        if (!hud_srv) {
            (void)dev->CreateShaderResourceView(hud_tex, nullptr, &hud_srv_fallback);
            hud_srv = hud_srv_fallback.Get();
        }
        if (hud_srv) {
            D3D11_TEXTURE2D_DESC hud_desc{};
            hud_tex->GetDesc(&hud_desc);
            const float cw = std::max(0.05f, u1 - u0);
            const float ch = std::max(0.05f, v1 - v0);
            const float hud_aspect = (hud_desc.Height > 0)
                                         ? ((static_cast<float>(hud_desc.Width) * cw) /
                                            (static_cast<float>(hud_desc.Height) * ch))
                                         : bb_aspect;
            const D3D11_VIEWPORT hud_vp = fit_aspect_vp(hud_aspect);
            ctx->RSSetViewports(1, &hud_vp);
            BlitParamsCB hud_cb{};
            hud_cb.uv_min_x = u0;
            hud_cb.uv_min_y = v0;
            hud_cb.uv_max_x = u1;
            hud_cb.uv_max_y = v1;
            hud_cb.flip_y = hud_flip_y ? 1.0f : 0.0f;
            hud_cb.preserve_alpha = 1.0f;
            hud_cb.key_black_bg = hud_key_black_bg ? 1.0f : 0.0f;
            draw_quad(hud_srv, blend_alpha_.Get(), hud_cb);
        }
    }

    ID3D11ShaderResourceView* null_srv[1] = {nullptr};
    ctx->PSSetShaderResources(0, 1, null_srv);
    ID3D11RenderTargetView* restore_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
        restore_rtvs[i] = prev_rtv[i].Get();
    ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, restore_rtvs, prev_dsv.Get());
    ctx->RSSetViewports(prev_vp_cnt, prev_vp_cnt > 0 ? prev_vps : nullptr);
    ctx->VSSetShader(prev_vs.Get(), nullptr, 0);
    ctx->PSSetShader(prev_ps.Get(), nullptr, 0);
    ctx->GSSetShader(prev_gs.Get(), nullptr, 0);
    ctx->HSSetShader(prev_hs.Get(), nullptr, 0);
    ctx->DSSetShader(prev_ds_sh.Get(), nullptr, 0);
    ID3D11ShaderResourceView* restore_srv[1] = {prev_srv.Get()};
    ctx->PSSetShaderResources(0, 1, restore_srv);
    ID3D11SamplerState* restore_samp[1] = {prev_samp.Get()};
    ctx->PSSetSamplers(0, 1, restore_samp);
    ID3D11Buffer* restore_cb[1] = {prev_cb.Get()};
    ctx->PSSetConstantBuffers(0, 1, restore_cb);
    ctx->OMSetBlendState(prev_blend.Get(), prev_bf, prev_mask);
    ctx->RSSetState(prev_rs.Get());
    ctx->OMSetDepthStencilState(prev_ds.Get(), prev_stencil);
    ctx->IASetPrimitiveTopology(prev_topo);
    ctx->IASetInputLayout(prev_il.Get());
}

} // namespace hksr::vr::plugin
