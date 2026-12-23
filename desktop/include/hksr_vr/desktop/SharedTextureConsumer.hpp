#pragma once

#include <d3d11_4.h>
#include <hksr_vr/SharedProtocol.hpp>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace hksr::vr::desktop {

enum class FenceWaitStatus : std::uint32_t {
    NotApplicable = 0, // Producer reported fence_supported == 0 or fence_value == 0
    AlreadyWaited = 1, // Already waited on this fence_value
    Waited = 2,        // Issued ID3D11DeviceContext4::Wait successfully
    Unavailable = 3,   // Producer supports fence, but consumer could not open it (e.g. cross-IL access denied)
    WaitFailed = 4,    // Fence was open, but ID3D11DeviceContext4::Wait returned a failure HRESULT
};

// Unified shared D3D11 texture & cross-process fence consumer used by both
// production HksrVrBridge and standalone HksrVrDevSim.
class SharedTextureConsumer {
  public:
    SharedTextureConsumer() = default;
    ~SharedTextureConsumer() { Reset(); }
    SharedTextureConsumer(const SharedTextureConsumer&) = delete;
    SharedTextureConsumer& operator=(const SharedTextureConsumer&) = delete;

    // Ensures shared NT textures ([slot][0=L, 1=R, 2=HUD]) and optional cross-process ID3D11Fence
    // are opened for (gp.game_pid, gp.texture_generation).
    // If textures are already bound but fence acquisition previously failed transiently, retries fence
    // acquisition on a 1s cooldown without tearing down the bound textures.
    bool SyncBinding(ID3D11Device* dev, ID3D11Device1* dev1, const GameToBridgePayload& gp,
                     std::uint64_t now_ms, std::string& status_out);

    // Issues non-blocking GPU-side ID3D11DeviceContext4::Wait on the game's signaled fence value if supported.
    FenceWaitStatus WaitGpuFence(ID3D11DeviceContext* ctx, const GameToBridgePayload& gp) noexcept;

    void Reset() noexcept;

    bool Valid() const noexcept { return generation_ != 0 && srv_[0][0] != nullptr && srv_[0][1] != nullptr; }
    bool HasFence() const noexcept { return fence_ != nullptr; }
    std::uint32_t GamePid() const noexcept { return game_pid_; }
    std::uint32_t Generation() const noexcept { return generation_; }

    ID3D11ShaderResourceView* EyeSrv(std::uint32_t slot, std::uint32_t eye) const noexcept {
        return srv_[slot % kSharedTextureSlots][eye & 1u].Get();
    }
    ID3D11ShaderResourceView* HudSrv(std::uint32_t slot) const noexcept {
        return srv_[slot % kSharedTextureSlots][kSharedHudLayer].Get();
    }

  private:
    bool TryOpenFence(ID3D11Device* dev, const GameToBridgePayload& gp) noexcept;

    std::uint32_t game_pid_ = 0;
    std::uint32_t generation_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex_[kSharedTextureSlots][3];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv_[kSharedTextureSlots][3];
    Microsoft::WRL::ComPtr<ID3D11Fence> fence_;
    std::uint64_t last_fence_retry_ms_ = 0;
    ID3D11DeviceContext* cached_ctx_raw_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> cached_ctx4_;
    std::uint64_t last_waited_fence_value_ = 0;
};

} // namespace hksr::vr::desktop
