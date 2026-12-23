#include <hksr_vr/desktop/SharedTextureConsumer.hpp>

namespace hksr::vr::desktop {
namespace {

using Microsoft::WRL::ComPtr;

struct NtUnicodeString {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
};

struct NtObjectAttributes {
    ULONG Length;
    HANDLE RootDirectory;
    NtUnicodeString* ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
};

struct D3dkmtOpenSyncObjectNtHandleFromName {
    DWORD dwDesiredAccess;
    NtObjectAttributes* pObjAttrib;
    HANDLE hNtHandle;
};

using PfnOpenSyncObjectNtHandleFromName = LONG(NTAPI*)(D3dkmtOpenSyncObjectNtHandleFromName*);

HANDLE OpenNamedSharedFenceHandle(std::uint32_t game_pid, std::uint32_t generation) noexcept {
    static const PfnOpenSyncObjectNtHandleFromName pfn = []() noexcept -> PfnOpenSyncObjectNtHandleFromName {
        HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
        if (!gdi)
            gdi = LoadLibraryW(L"gdi32.dll");
        if (!gdi)
            return nullptr;
        return reinterpret_cast<PfnOpenSyncObjectNtHandleFromName>(
            GetProcAddress(gdi, "D3DKMTOpenSyncObjectNtHandleFromName"));
    }();
    if (!pfn || game_pid == 0 || generation == 0)
        return nullptr;

    DWORD session_id = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session_id))
        return nullptr;

    // Strip the Win32 "Local\" prefix to build the session-scoped NT object path.
    std::wstring short_name = BuildSharedFenceName(game_pid, generation);
    constexpr wchar_t kLocalPrefix[] = L"Local\\";
    if (short_name.rfind(kLocalPrefix, 0) == 0)
        short_name.erase(0, 6);
    const std::wstring nt_path =
        L"\\Sessions\\" + std::to_wstring(session_id) + L"\\BaseNamedObjects\\" + short_name;

    NtUnicodeString us{};
    us.Buffer = const_cast<PWSTR>(nt_path.c_str());
    us.Length = static_cast<USHORT>(nt_path.size() * sizeof(wchar_t));
    us.MaximumLength = static_cast<USHORT>(us.Length + sizeof(wchar_t));

    NtObjectAttributes oa{};
    oa.Length = sizeof(oa);
    oa.ObjectName = &us;
    oa.Attributes = 0x40u; // OBJ_CASE_INSENSITIVE

    const DWORD access_modes[] = {GENERIC_ALL, SYNCHRONIZE | GENERIC_READ};
    for (DWORD access : access_modes) {
        D3dkmtOpenSyncObjectNtHandleFromName req{};
        req.dwDesiredAccess = access;
        req.pObjAttrib = &oa;
        if (pfn(&req) == 0 && req.hNtHandle != nullptr)
            return req.hNtHandle;
    }
    return nullptr;
}

} // namespace

void SharedTextureConsumer::Reset() noexcept {
    game_pid_ = 0;
    generation_ = 0;
    fence_.Reset();
    last_fence_retry_ms_ = 0;
    cached_ctx_raw_ = nullptr;
    cached_ctx4_.Reset();
    last_waited_fence_value_ = 0;
    for (std::uint32_t s = 0; s < kSharedTextureSlots; ++s) {
        for (std::uint32_t k = 0; k < 3u; ++k) {
            srv_[s][k].Reset();
            tex_[s][k].Reset();
        }
    }
}

bool SharedTextureConsumer::TryOpenFence(ID3D11Device* dev, const GameToBridgePayload& gp) noexcept {
    if (!dev || !gp.fence_supported || gp.game_pid == 0 || gp.texture_generation == 0)
        return false;

    ComPtr<ID3D11Device5> dev5;
    if (FAILED(dev->QueryInterface(IID_PPV_ARGS(&dev5))) || !dev5)
        return false;

    // 1. Primary path: open named session-scoped NT sync handle (works across elevated game -> unelevated Bridge).
    HANDLE local_fence_h = OpenNamedSharedFenceHandle(gp.game_pid, gp.texture_generation);

    // 2. Fallback path: duplicate unnamed NT handle when both processes share elevation level.
    if (!local_fence_h && gp.fence_handle_raw != 0) {
        HANDLE game_proc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, gp.game_pid);
        if (game_proc) {
            const bool dup_ok = DuplicateHandle(game_proc,
                                                reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(gp.fence_handle_raw)),
                                                GetCurrentProcess(), &local_fence_h, 0, FALSE,
                                                DUPLICATE_SAME_ACCESS) != FALSE &&
                                local_fence_h != nullptr;
            CloseHandle(game_proc);
            if (!dup_ok)
                local_fence_h = nullptr;
        }
    }
    if (!local_fence_h)
        return false;

    ComPtr<ID3D11Fence> opened;
    const HRESULT hr = dev5->OpenSharedFence(local_fence_h, IID_PPV_ARGS(&opened));
    CloseHandle(local_fence_h);
    if (FAILED(hr) || !opened)
        return false;

    fence_ = std::move(opened);
    last_waited_fence_value_ = 0;
    return true;
}

bool SharedTextureConsumer::SyncBinding(ID3D11Device* dev, ID3D11Device1* dev1,
                                        const GameToBridgePayload& gp, std::uint64_t now_ms,
                                        std::string& status_out) {
    if (!dev || !dev1 || !gp.textures_ready || gp.texture_generation == 0 || gp.game_pid == 0) {
        if (Valid())
            Reset();
        return false;
    }

    if (Valid() && game_pid_ == gp.game_pid && generation_ == gp.texture_generation) {
        // Retry fence acquisition independently if previously unavailable (1s cooldown)
        if (!fence_ && gp.fence_supported && gp.fence_handle_raw != 0 &&
            (last_fence_retry_ms_ == 0 || now_ms >= last_fence_retry_ms_ + 1000u)) {
            last_fence_retry_ms_ = now_ms;
            if (TryOpenFence(dev, gp)) {
                status_out = "已绑定共享纹理 gen=" + std::to_string(generation_) + " (L=" +
                             std::to_string(gp.eye_width[0]) + "x" + std::to_string(gp.eye_height[0]) +
                             ", R=" + std::to_string(gp.eye_width[1]) + "x" + std::to_string(gp.eye_height[1]) +
                             ", Fence=OK)";
            }
        }
        return true;
    }

    Reset();

    HRESULT last_hr = S_OK;
    bool all_ok = true;
    for (std::uint32_t s = 0; s < kSharedTextureSlots && all_ok; ++s) {
        for (std::uint32_t k = 0; k < 3u && all_ok; ++k) {
            const std::wstring name = BuildSharedTextureName(gp.game_pid, gp.texture_generation, s, k);
            last_hr = dev1->OpenSharedResourceByName(name.c_str(), DXGI_SHARED_RESOURCE_READ,
                                                     IID_PPV_ARGS(&tex_[s][k]));
            if (FAILED(last_hr)) {
                all_ok = false;
                break;
            }
            last_hr = dev->CreateShaderResourceView(tex_[s][k].Get(), nullptr, &srv_[s][k]);
            if (FAILED(last_hr)) {
                all_ok = false;
                break;
            }
        }
    }

    if (!all_ok) {
        Reset();
        status_out = "OpenSharedResourceByName failed hr=" + std::to_string(static_cast<unsigned long>(last_hr));
        return false;
    }

    last_fence_retry_ms_ = now_ms;
    (void)TryOpenFence(dev, gp);

    game_pid_ = gp.game_pid;
    generation_ = gp.texture_generation;
    status_out = "已绑定共享纹理 gen=" + std::to_string(generation_) + " (L=" +
                 std::to_string(gp.eye_width[0]) + "x" + std::to_string(gp.eye_height[0]) +
                 ", R=" + std::to_string(gp.eye_width[1]) + "x" + std::to_string(gp.eye_height[1]) +
                 (fence_ ? ", Fence=OK)" : ", Fence=Off)");
    return true;
}

FenceWaitStatus SharedTextureConsumer::WaitGpuFence(ID3D11DeviceContext* ctx,
                                                    const GameToBridgePayload& gp) noexcept {
    if (!gp.fence_supported || gp.fence_value == 0)
        return FenceWaitStatus::NotApplicable;
    if (!ctx || !fence_)
        return FenceWaitStatus::Unavailable;
    if (gp.fence_value <= last_waited_fence_value_)
        return FenceWaitStatus::AlreadyWaited;
    if (ctx != cached_ctx_raw_ || !cached_ctx4_) {
        cached_ctx4_.Reset();
        cached_ctx_raw_ = ctx;
        (void)ctx->QueryInterface(IID_PPV_ARGS(&cached_ctx4_));
    }
    if (!cached_ctx4_)
        return FenceWaitStatus::Unavailable;
    if (SUCCEEDED(cached_ctx4_->Wait(fence_.Get(), gp.fence_value))) {
        last_waited_fence_value_ = gp.fence_value;
        return FenceWaitStatus::Waited;
    }
    return FenceWaitStatus::WaitFailed;
}

} // namespace hksr::vr::desktop
