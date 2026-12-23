#pragma once

#include <Windows.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace hksr::vr::devsim {

enum class PreviewViewMode : std::uint32_t {
    SideBySide = 0,
    LeftRightDiff = 1,
    Anaglyph = 2,
    LeftOnly = 3,
    RightOnly = 4,
};

// Standalone dev-only stereo preview renderer for HksrVrDevSim.exe.
// Handles arbitrary per-eye flip_y combinations cleanly via a constant buffer
// and detects DXGI_ERROR_DEVICE_REMOVED / DEVICE_RESET for clean recovery.
class DesktopStereoPreview {
  public:
    DesktopStereoPreview() = default;
    ~DesktopStereoPreview() { Reset(); }
    DesktopStereoPreview(const DesktopStereoPreview&) = delete;
    DesktopStereoPreview& operator=(const DesktopStereoPreview&) = delete;

    bool Init(HWND hwnd, const LUID* preferred_luid, std::string& err_out);
    void Reset() noexcept;

    bool IsValid() const noexcept { return device_ && device1_ && ctx_ && swapchain_ && vs_ && ps_ && cb_; }
    bool NeedsRecreate() const noexcept { return device_lost_; }
    ID3D11Device* Device() const noexcept { return device_.Get(); }
    ID3D11Device1* Device1() const noexcept { return device1_.Get(); }
    ID3D11DeviceContext* Context() const noexcept { return ctx_.Get(); }
    LUID AdapterLuid() const noexcept { return adapter_luid_; }
    HWND TargetHwnd() const noexcept { return hwnd_; }

    bool RenderAndPresent(ID3D11ShaderResourceView* left_srv, ID3D11ShaderResourceView* right_srv,
                          bool left_ready, bool right_ready, std::uint32_t flip_y_mask, PreviewViewMode view);

  private:
    bool EnsureBackbufferSize(std::uint32_t w, std::uint32_t h);
    void DrawPass(std::uint32_t mode, bool flip_0, bool flip_1,
                  ID3D11ShaderResourceView* srv0, ID3D11ShaderResourceView* srv1,
                  float x, float y, float w, float h) noexcept;

    HWND hwnd_ = nullptr;
    LUID adapter_luid_{};
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    bool device_lost_ = false;

    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11Device1> device1_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
    Microsoft::WRL::ComPtr<IDXGISwapChain> swapchain_;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rs_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> dss_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> bs_;
};

} // namespace hksr::vr::devsim
