#pragma once

#include <d3d11.h>
#include <wrl/client.h>

namespace hksr::vr::plugin {

// Lightweight D3D11 game-window blitter that renders Left Eye + HUD onto StarRail's desktop backbuffer
// during Pass-3 so StarRail's desktop window stays visible instead of going black.
class DesktopMirrorBlitter {
  public:
    DesktopMirrorBlitter() = default;
    ~DesktopMirrorBlitter() { Release(); }
    DesktopMirrorBlitter(const DesktopMirrorBlitter&) = delete;
    DesktopMirrorBlitter& operator=(const DesktopMirrorBlitter&) = delete;

    void Blit(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* backbuffer,
              ID3D11Texture2D* eye_tex, ID3D11ShaderResourceView* eye_srv, bool eye_flip_y,
              ID3D11Texture2D* hud_tex, ID3D11ShaderResourceView* hud_srv, bool hud_flip_y,
              bool hud_key_black_bg, float u0, float v0, float u1, float v1) noexcept;

    void Release() noexcept;

  private:
    bool EnsurePipeline(ID3D11Device* dev) noexcept;

    ID3D11Device* owner_dev_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_opaque_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_alpha_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rs_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> ds_;
    ID3D11Texture2D* bb_key_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> bb_rtv_;
    bool attempted_ = false;
    bool ready_ = false;
};

} // namespace hksr::vr::plugin
