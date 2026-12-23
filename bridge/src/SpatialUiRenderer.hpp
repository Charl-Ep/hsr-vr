#pragma once

#include <hksr_vr/SpatialInteractionState.hpp>
#include <hksr_vr/SpatialUiMath.hpp>

#include <d2d1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace hksr::vr::bridge {

struct SpatialRenderHudInput {
    ID3D11ShaderResourceView* srv = nullptr;
    bool ready = false;
    bool flip_y = false;
    bool is_srgb = true;
    bool true_alpha = false;
    float crop_u0 = 0.0f;
    float crop_v0 = 0.0f;
    float crop_u1 = 1.0f;
    float crop_v1 = 1.0f;
    float aspect = 16.0f / 9.0f;
    std::uint32_t hud_px_w = 1920;
    std::uint32_t hud_px_h = 1080;
    bool game_foreground = true;
};

// Pure D3D11 / Direct2D / DirectWrite renderer for in-VR spatial elements:
//   - Quest 3 Touch Plus controllers (opaque Z-buffered)
//   - 3-button circular icon-only forearm strips (transparent canvas, no outer rectangle)
//   - Modern 4-tab Direct2D Settings panel (1280x760), Recenter prompt card, & floating HUD toast
//   - Game HUD tablet + native HCURSOR overlay + smooth fading laser rays
// Holds zero interaction state logic (all state lives in hksr::vr::SpatialInteractionState).
class SpatialUiRenderer {
  public:
    SpatialUiRenderer() = default;
    ~SpatialUiRenderer();
    SpatialUiRenderer(const SpatialUiRenderer&) = delete;
    SpatialUiRenderer& operator=(const SpatialUiRenderer&) = delete;

    bool Initialize(ID3D11Device* dev, ID3D11DeviceContext* ctx);
    void Shutdown() noexcept;
    bool IsReady() const noexcept { return initialized_ && renderer_ready_; }

    // Uploads changed Direct2D panel textures and refreshes native Windows HCURSOR texture once per frame.
    void PrepareFrame(const SpatialFrameOutput& frame, const SpatialRenderHudInput& hud) noexcept;

    // Renders unified same-layer Z-buffered 3D overlay into an eye swapchain RTV.
    void RenderEye(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* dst_rtv,
                   std::uint32_t dst_w, std::uint32_t dst_h, bool dst_is_srgb,
                   const XrPoseData& eye_pose, const XrFovData& eye_fov,
                   const SpatialFrameOutput& frame, const SpatialRenderHudInput& hud) noexcept;

  private:
    struct D2dPanelTexture {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        Microsoft::WRL::ComPtr<IWICBitmap> wic_bmp;
        Microsoft::WRL::ComPtr<ID2D1RenderTarget> rt;
        std::vector<std::uint8_t> bgra_scratch;
        std::uint64_t last_hash = 0;
        bool initialized = false;
    };

    struct ControllerMesh {
        Microsoft::WRL::ComPtr<ID3D11Buffer> vb;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        std::uint32_t vertex_count = 0;
        bool has_texture = false;
    };

    bool InitD2dFactories() noexcept;
    void ReleaseD2dFactories() noexcept;
    bool CreateD2dPanelTexture(D2dPanelTexture& out, std::uint32_t w, std::uint32_t h);
    void DestroyD2dPanelTexture(D2dPanelTexture& p) noexcept;
    void RenderPanelD2d(D2dPanelTexture& p, const UiPanelViewModel& vm) noexcept;

    bool InitRenderer(ID3D11Device* dev) noexcept;
    bool EnsureDepthBuffer(std::uint32_t w, std::uint32_t h) noexcept;
    void ReleaseRenderer() noexcept;
    void DrawSpatialQuad(ID3D11DeviceContext* ctx, const ColMajorMat4& vp,
                         const XrPoseData& pose, float width_m, float height_m,
                         ID3D11ShaderResourceView* srv, bool srgb_to_linear, bool flip_y, bool key_black_bg,
                         float u0, float v0, float u1, float v1,
                         ID3D11ShaderResourceView* cursor_srv, float cur_u0, float cur_v0,
                         float cur_inv_w, float cur_inv_h) noexcept;

    void UpdateNativeCursorTexture() noexcept;
    void BuildFallbackCursorTexture() noexcept;
    void BuildReticleTexture() noexcept;
    void ReleaseNativeCursor() noexcept;

    ID3D11Device* dev_ = nullptr;
    ID3D11DeviceContext* ctx_ = nullptr;
    bool initialized_ = false;
    bool com_initialized_ = false;

    // Direct2D / DirectWrite / WIC factories & text formats
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic_factory_;
    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_factory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_factory_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tf_title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tf_section_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tf_body_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tf_body_center_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tf_small_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tf_small_center_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tf_value_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tf_overlay_title_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> tf_overlay_sub_;

    D2dPanelTexture wrist_panel_[2]{};
    D2dPanelTexture shared_ui_panel_{};
    D2dPanelTexture overlay_panel_{};

    // Native HCURSOR cache
    HCURSOR cached_hcursor_ = nullptr;
    std::uint32_t cursor_w_ = 32;
    std::uint32_t cursor_h_ = 32;
    int cursor_hot_x_ = 0;
    int cursor_hot_y_ = 0;
    bool cursor_active_ = false;
    float cursor_u0_ = 0.0f;
    float cursor_v0_ = 0.0f;
    float cursor_inv_w_ = 0.0f;
    float cursor_inv_h_ = 0.0f;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cursor_tex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cursor_srv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> reticle_tex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> reticle_srv_;

    // D3D11 pipeline state
    Microsoft::WRL::ComPtr<ID3D11VertexShader> ctrl_vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ctrl_ps_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> ctrl_il_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> ctrl_cb_;
    ControllerMesh ctrl_mesh_[2]{};
    Microsoft::WRL::ComPtr<ID3D11Buffer> ray_vb_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> ctrl_sampler_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> ctrl_blend_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> ctrl_rs_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> ctrl_ds_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> ctrl_ds_readonly_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_tex_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_dsv_;
    std::uint32_t depth_w_ = 0;
    std::uint32_t depth_h_ = 0;
    bool renderer_ready_ = false;
};

} // namespace hksr::vr::bridge
