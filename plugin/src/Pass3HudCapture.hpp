#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hksr::vr::plugin {

struct Pass3Result {
    bool has_true_alpha = false;
    bool direct_bb = false;
    bool blitted_to_bb = false;
    std::uint32_t ui_draws = 0;
    std::uint32_t swapped_draws = 0;
    std::string trace_summary;
};

// Render-thread D3D11 Pass-3 Porter-Duff transparent HUD alpha capture helper.
// Manages unified EndPass3 teardown across frame boundaries and detour drain state.
// A11 (context/device change re-probe), A12 (CAS on vtable writes), and
// A14 (3-way Porter-Duff blend classification + complete single-slot cleanup).
class Pass3HudCapture {
  public:
    explicit Pass3HudCapture(std::function<void(const std::string&)> log);
    ~Pass3HudCapture();
    Pass3HudCapture(const Pass3HudCapture&) = delete;
    Pass3HudCapture& operator=(const Pass3HudCapture&) = delete;

    void EnsureHooksForContext(ID3D11Device* dev, ID3D11DeviceContext* ctx) noexcept;
    void SetRenderThreadId(DWORD tid) noexcept { render_tid_.store(tid, std::memory_order_relaxed); }
    void SetBackbufferDimensions(std::uint32_t w, std::uint32_t h) noexcept {
        bb_w_ = w;
        bb_h_ = h;
    }

    // Arms Pass-3 transparent HUD capture at the Pass 2 -> Pass 3 boundary.
    void BeginPass3(IDXGISwapChain* swapchain, ID3D11Device* dev, ID3D11DeviceContext* ctx) noexcept;

    // Unified teardown called on OffscreenEye, OnPresent, OnResizeBuffers, and RequestRelease.
    Pass3Result EndPass3(bool collect_trace = false) noexcept;

    void OnResizeOrDeviceReset() noexcept;
    void RemoveHooks() noexcept;

    std::uint32_t BackbufferWidth() const noexcept { return bb_w_; }
    std::uint32_t BackbufferHeight() const noexcept { return bb_h_; }

  private:
    enum class BlendClass {
        AlreadyCorrect,
        Corrected,
        UnsupportedOrFailed,
    };

    struct CachedBlendPair {
        D3D11_BLEND_DESC src_desc{};
        Microsoft::WRL::ComPtr<ID3D11BlendState> twin;
    };

    struct Pass3TraceEntry {
        char kind = 0;
        bool is_bb = false;
        bool cleared = false;
        bool swapped = false;
        std::uint32_t w = 0;
        std::uint32_t h = 0;
        std::uint32_t fmt = 0;
        std::uint32_t prim = 0;
        std::uintptr_t tex_tag = 0;
    };

    bool DrainDetours() noexcept;
    void ResetFrameState() noexcept;
    void RecordClearedRt(ID3D11Texture2D* tex) noexcept;
    void InvalidateClearedRt(ID3D11Texture2D* tex) noexcept;
    bool IsClearedRt(ID3D11Texture2D* tex) const noexcept;
    void RecordTrace(char kind, ID3D11Texture2D* tex, bool is_bb, bool cleared, bool swapped, UINT prim) noexcept;
    BlendClass ClassifyAndGetPorterDuffBlend(ID3D11Device* dev, const D3D11_BLEND_DESC& src_desc,
                                             ID3D11BlendState*& out_blend) noexcept;

    void OnClearRtv(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv, const FLOAT color[4]) noexcept;
    void OnDrawCommon(ID3D11DeviceContext* ctx, UINT prim_count,
                      const std::function<void()>& invoke_orig) noexcept;

    static void STDMETHODCALLTYPE DetourDrawIndexed(ID3D11DeviceContext* ctx, UINT idx_cnt, UINT start_idx,
                                                    INT base_vtx) noexcept;
    static void STDMETHODCALLTYPE DetourDraw(ID3D11DeviceContext* ctx, UINT vtx_cnt, UINT start_vtx) noexcept;
    static void STDMETHODCALLTYPE DetourDrawIndexedInstanced(ID3D11DeviceContext* ctx, UINT idx_per_inst,
                                                             UINT inst_cnt, UINT start_idx, INT base_vtx,
                                                             UINT start_inst) noexcept;
    static void STDMETHODCALLTYPE DetourDrawInstanced(ID3D11DeviceContext* ctx, UINT vtx_per_inst,
                                                      UINT inst_cnt, UINT start_vtx, UINT start_inst) noexcept;
    static void STDMETHODCALLTYPE DetourClearRtv(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                                                 const FLOAT color[4]) noexcept;

    std::function<void(const std::string&)> log_;
    std::atomic<bool> active_{false};
    std::atomic<DWORD> render_tid_{0};
    std::atomic<std::int32_t> detour_depth_{0};

    ID3D11Device* hooked_dev_ = nullptr;
    bool hooks_attempted_ = false;
    bool hooks_installed_ = false;
    void* hooked_draw_indexed_ = nullptr;
    void* hooked_draw_ = nullptr;
    void* hooked_draw_indexed_inst_ = nullptr;
    void* hooked_draw_inst_ = nullptr;
    void* hooked_clear_rtv_ = nullptr;

    static constexpr std::size_t kMaxClearedRts = 4;
    static constexpr std::size_t kMaxTrace = 24;
    std::uint32_t bb_w_ = 0;
    std::uint32_t bb_h_ = 0;
    std::size_t cleared_rt_count_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cleared_rts_[kMaxClearedRts];
    Microsoft::WRL::ComPtr<ID3D11Texture2D> backbuffer_tex_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> ui_rt_;
    bool bb_saw_opaque_geom_ = false;
    bool blitted_to_bb_ = false;
    std::uint32_t ui_draws_ = 0;
    std::uint32_t swapped_draws_ = 0;
    Pass3TraceEntry trace_[kMaxTrace]{};
    std::size_t trace_count_ = 0;
    std::vector<CachedBlendPair> blend_cache_;
};

} // namespace hksr::vr::plugin
