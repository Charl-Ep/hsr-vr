#include <hksr_vr/SharedProtocol.hpp>

#include <sddl.h>
#include <cstring>
#include <vector>

namespace hksr::vr {
namespace {

template <typename T, std::size_t WordCount>
void SeqlockWrite(std::atomic<std::uint32_t>& seq, std::atomic<std::uint64_t> (&dst)[WordCount],
                  const T& payload) noexcept {
    std::uint64_t tmp[WordCount]{};
    std::memcpy(tmp, &payload, sizeof(T));

    // Normalize odd sequence in case a previous writer process crashed mid-write.
    std::uint32_t s = seq.load(std::memory_order_relaxed);
    if (s & 1u)
        ++s;
    seq.store(s + 1u, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_release);
    for (std::size_t i = 0; i < WordCount; ++i) {
        dst[i].store(tmp[i], std::memory_order_relaxed);
    }
    std::atomic_thread_fence(std::memory_order_release);
    seq.store(s + 2u, std::memory_order_release);
}

template <typename T, std::size_t WordCount>
bool SeqlockRead(const std::atomic<std::uint32_t>& seq, const std::atomic<std::uint64_t> (&src)[WordCount],
                 T& out) noexcept {
    std::uint64_t tmp[WordCount]{};
    for (int attempt = 0; attempt < 64; ++attempt) {
        const std::uint32_t s1 = seq.load(std::memory_order_acquire);
        if (s1 & 1u) {
            YieldProcessor();
            if ((attempt & 15) == 15)
                SwitchToThread();
            continue;
        }
        for (std::size_t i = 0; i < WordCount; ++i) {
            tmp[i] = src[i].load(std::memory_order_relaxed);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        const std::uint32_t s2 = seq.load(std::memory_order_relaxed);
        if (s1 == s2) {
            if (s1 == 0u)
                return false;
            std::memcpy(&out, tmp, sizeof(T));
            return true;
        }
        YieldProcessor();
        if ((attempt & 15) == 15)
            SwitchToThread();
    }
    return false;
}

bool ValidateHeader(const SharedMemoryLayout* v) noexcept {
    return v &&
           v->magic.load(std::memory_order_acquire) == kProtocolMagic &&
           v->version.load(std::memory_order_acquire) == kProtocolVersion &&
           v->struct_size.load(std::memory_order_acquire) == static_cast<std::uint32_t>(sizeof(SharedMemoryLayout));
}

void InitializeLayoutHeader(SharedMemoryLayout* mapped) noexcept {
    // Zero payload and atomics first, then publish header fields with release barrier last.
    mapped->magic.store(0u, std::memory_order_relaxed);
    mapped->version.store(0u, std::memory_order_relaxed);
    mapped->struct_size.store(0u, std::memory_order_relaxed);
    for (std::size_t i = 0; i < 3; ++i)
        mapped->consumer_locked_slot[i].store(kUnlockedSlot, std::memory_order_relaxed);
    mapped->reserved_pad = 0u;
    mapped->bridge_seq.store(0u, std::memory_order_relaxed);
    mapped->game_seq.store(0u, std::memory_order_relaxed);
    for (std::size_t i = 0; i < kBridgePayloadWords; ++i)
        mapped->bridge_words[i].store(0ull, std::memory_order_relaxed);
    for (std::size_t i = 0; i < kGamePayloadWords; ++i)
        mapped->game_words[i].store(0ull, std::memory_order_relaxed);

    mapped->session_epoch.store(static_cast<std::uint32_t>((NowMonotonicMs() & 0xFFFFFFFFu) | 1u),
                                std::memory_order_relaxed);
    mapped->struct_size.store(static_cast<std::uint32_t>(sizeof(SharedMemoryLayout)), std::memory_order_relaxed);
    mapped->version.store(kProtocolVersion, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    mapped->magic.store(kProtocolMagic, std::memory_order_release);
}

std::wstring QueryCurrentUserSidString() noexcept {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) || !token)
        return {};
    DWORD needed = 0;
    (void)GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    std::wstring sid_str;
    if (needed > 0) {
        std::vector<std::uint8_t> buf(needed);
        if (GetTokenInformation(token, TokenUser, buf.data(), needed, &needed)) {
            const auto* user = reinterpret_cast<const TOKEN_USER*>(buf.data());
            LPWSTR raw = nullptr;
            if (user && user->User.Sid && ConvertSidToStringSidW(user->User.Sid, &raw) && raw) {
                sid_str = raw;
                LocalFree(raw);
            }
        }
    }
    CloseHandle(token);
    return sid_str;
}

} // namespace

std::wstring BuildSharedTextureName(std::uint32_t game_pid, std::uint32_t generation,
                                    std::uint32_t slot, std::uint32_t resource_kind) {
    return L"Local\\HksrVrTex_" + std::to_wstring(game_pid) + L"_" + std::to_wstring(generation) +
           L"_s" + std::to_wstring(slot) + L"_k" + std::to_wstring(resource_kind);
}

std::wstring BuildSharedFenceName(std::uint32_t game_pid, std::uint32_t generation) {
    return L"Local\\HksrVrFence_" + std::to_wstring(game_pid) + L"_" + std::to_wstring(generation);
}

std::uint64_t NowMonotonicMs() noexcept {
    return static_cast<std::uint64_t>(GetTickCount64());
}

SessionSecurityAttributes::SessionSecurityAttributes() noexcept {
    const std::wstring sid = QueryCurrentUserSidString();
    if (sid.empty())
        return;

    // Explicit current-user DACL + Medium-IL Mandatory Label SACL so unelevated Bridge and
    // elevated StarRail under the SAME Windows user account interoperate without a NULL DACL.
    const std::wstring sddl_with_ml = L"D:(A;;GA;;;" + sid + L")S:(ML;;NW;;;ME)";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl_with_ml.c_str(), SDDL_REVISION_1, &sd_, nullptr)) {
        const std::wstring sddl_dacl_only = L"D:(A;;GA;;;" + sid + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl_dacl_only.c_str(), SDDL_REVISION_1, &sd_, nullptr)) {
            sd_ = nullptr;
            return;
        }
    }

    sa_.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa_.lpSecurityDescriptor = sd_;
    sa_.bInheritHandle = FALSE;
    valid_ = true;
}

SessionSecurityAttributes::~SessionSecurityAttributes() noexcept {
    if (sd_) {
        LocalFree(sd_);
        sd_ = nullptr;
    }
    valid_ = false;
}

SharedStateRegion::~SharedStateRegion() {
    Close();
}

bool SharedStateRegion::OpenOrCreate(std::string* error_out, const wchar_t* mapping_name) {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mu_);
    if (view_.load(std::memory_order_acquire) != nullptr)
        return true;

    const wchar_t* name = (mapping_name && *mapping_name) ? mapping_name : kSharedMemoryName;
    SessionSecurityAttributes sec;

    // Serialize cross-process creation & header initialization to eliminate TOCTOU race.
    std::wstring init_mutex_name = std::wstring(name) + L"_InitMu";
    HANDLE init_mu = CreateMutexW(sec.Get(), FALSE, init_mutex_name.c_str());
    bool init_mu_locked = false;
    if (init_mu) {
        const DWORD w = WaitForSingleObject(init_mu, 5000u);
        init_mu_locked = (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED);
    }
    auto release_init_mu = [&]() {
        if (init_mu) {
            if (init_mu_locked)
                ReleaseMutex(init_mu);
            CloseHandle(init_mu);
            init_mu = nullptr;
            init_mu_locked = false;
        }
    };

    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, sec.Get(), PAGE_READWRITE, 0,
                                  static_cast<DWORD>(sizeof(SharedMemoryLayout)), name);
    bool freshly_created = (h != nullptr && GetLastError() != ERROR_ALREADY_EXISTS);
    if (!h) {
        h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name);
        freshly_created = false;
        if (!h) {
            const DWORD open_err = GetLastError();
            release_init_mu();
            if (error_out)
                *error_out = "CreateFileMappingW/OpenFileMappingW failed: win32=" + std::to_string(open_err);
            return false;
        }
    }

    auto* mapped = static_cast<SharedMemoryLayout*>(
        MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedMemoryLayout)));
    if (!mapped) {
        const DWORD map_err = GetLastError();
        CloseHandle(h);
        release_init_mu();
        if (error_out)
            *error_out = "MapViewOfFile failed: win32=" + std::to_string(map_err);
        return false;
    }

    const bool header_valid = ValidateHeader(mapped);
    if (freshly_created) {
        if (!init_mu_locked) {
            UnmapViewOfFile(mapped);
            CloseHandle(h);
            release_init_mu();
            if (error_out)
                *error_out = "SharedMemory init mutex acquisition failed before header init";
            return false;
        }
        InitializeLayoutHeader(mapped);
    } else if (!header_valid) {
        const std::uint32_t peer_magic = mapped->magic.load(std::memory_order_acquire);
        const std::uint32_t peer_ver = mapped->version.load(std::memory_order_acquire);
        const std::uint32_t peer_sz = mapped->struct_size.load(std::memory_order_acquire);
        if (peer_magic != 0u || peer_ver != 0u) {
            UnmapViewOfFile(mapped);
            CloseHandle(h);
            release_init_mu();
            if (error_out) {
                *error_out = "SharedMemory protocol mismatch (peer v" + std::to_string(peer_ver) +
                             " size=" + std::to_string(peer_sz) + ", expected v" +
                             std::to_string(kProtocolVersion) + " size=" +
                             std::to_string(sizeof(SharedMemoryLayout)) + ")";
            }
            return false;
        }
        if (!init_mu_locked) {
            UnmapViewOfFile(mapped);
            CloseHandle(h);
            release_init_mu();
            if (error_out)
                *error_out = "SharedMemory uninitialized and init mutex unavailable (retry)";
            return false;
        }
        InitializeLayoutHeader(mapped);
    }

    mapping_ = h;
    view_.store(mapped, std::memory_order_release);
    release_init_mu();
    return true;
}

void SharedStateRegion::Close() noexcept {
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mu_);
    std::lock_guard<std::mutex> bridge_lock(bridge_write_mu_);
    std::lock_guard<std::mutex> game_lock(game_write_mu_);

    SharedMemoryLayout* mapped = view_.exchange(nullptr, std::memory_order_acq_rel);
    if (mapped) {
        UnmapViewOfFile(mapped);
    }
    if (mapping_) {
        CloseHandle(mapping_);
        mapping_ = nullptr;
    }
}

void SharedStateRegion::WriteBridge(const BridgeToGamePayload& payload) noexcept {
    std::lock_guard<std::mutex> lock(bridge_write_mu_);
    SharedMemoryLayout* v = view_.load(std::memory_order_acquire);
    if (!v)
        return;
    SeqlockWrite(v->bridge_seq, v->bridge_words, payload);
}

bool SharedStateRegion::ReadBridge(BridgeToGamePayload& out) const noexcept {
    const SharedMemoryLayout* v = view_.load(std::memory_order_acquire);
    if (!ValidateHeader(v))
        return false;
    return SeqlockRead(v->bridge_seq, v->bridge_words, out);
}

void SharedStateRegion::WriteGame(const GameToBridgePayload& payload) noexcept {
    std::lock_guard<std::mutex> lock(game_write_mu_);
    SharedMemoryLayout* v = view_.load(std::memory_order_acquire);
    if (!v)
        return;
    SeqlockWrite(v->game_seq, v->game_words, payload);
}

bool SharedStateRegion::ReadGame(GameToBridgePayload& out) const noexcept {
    const SharedMemoryLayout* v = view_.load(std::memory_order_acquire);
    if (!ValidateHeader(v))
        return false;
    return SeqlockRead(v->game_seq, v->game_words, out);
}

void SharedStateRegion::SetConsumerLockedSlot(std::uint32_t kind, std::uint32_t slot) noexcept {
    if (kind >= 3u)
        return;
    SharedMemoryLayout* v = view_.load(std::memory_order_acquire);
    if (!v)
        return;
    const std::uint32_t val = (slot < kSharedTextureSlots) ? slot : kUnlockedSlot;
    v->consumer_locked_slot[kind].store(val, std::memory_order_release);
}

void SharedStateRegion::ClearAllConsumerLockedSlots() noexcept {
    SharedMemoryLayout* v = view_.load(std::memory_order_acquire);
    if (!v)
        return;
    for (std::uint32_t k = 0; k < 3u; ++k)
        v->consumer_locked_slot[k].store(kUnlockedSlot, std::memory_order_release);
}

std::uint32_t SharedStateRegion::GetConsumerLockedSlot(std::uint32_t kind) const noexcept {
    if (kind >= 3u)
        return kUnlockedSlot;
    const SharedMemoryLayout* v = view_.load(std::memory_order_acquire);
    if (!v)
        return kUnlockedSlot;
    return v->consumer_locked_slot[kind].load(std::memory_order_acquire);
}

} // namespace hksr::vr
