#pragma once

#include <hksr_vr/SharedProtocol.hpp>

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

namespace hksr::vr::devsim {

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)
#endif

inline constexpr std::uint32_t kDevSimIpcMagic = 0x5653494Du; // "VSIM"
inline constexpr std::uint32_t kDevSimIpcVersion = 1u;
inline constexpr const wchar_t* kDevSimIpcMapName = L"Local\\HksrVrDevSimRuntimeIpc_v1";

enum DevSimButtonBits : std::uint32_t {
    kBtnPrimary = 1u << 0,        // Left: X, Right: A
    kBtnSecondary = 1u << 1,      // Left: Y, Right: B
    kBtnMenu = 1u << 2,           // Left: Menu
    kBtnStickClick = 1u << 3,     // Thumbstick click
    kBtnStickTouch = 1u << 4,     // Thumbstick touch
    kBtnThumbrestTouch = 1u << 5, // Quest 3 / Touch thumbrest capacitive touch
};

struct alignas(8) DevSimHandInput {
    std::uint32_t active = 1u;
    std::uint32_t buttons_mask = 0u;
    float grip_pos[3]{0.0f, -0.25f, -0.35f};
    float grip_quat[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float aim_pos[3]{0.0f, -0.25f, -0.35f};
    float aim_quat[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float stick_x = 0.0f;
    float stick_y = 0.0f;
    float trigger = 0.0f;
    float grip = 0.0f;
};

struct alignas(8) DevSimControlState {
    std::uint64_t heartbeat_ms = 0;
    std::uint32_t sim_pid = 0;
    std::uint32_t session_epoch = 0;
    std::uint32_t hmd_connected = 1u;
    std::uint32_t request_exit = 0u;

    float ipd_m = 0.064f;
    float fov_half_h_rad = 0.837758f; // ~48 deg
    float fov_half_v_rad = 0.785398f; // ~45 deg
    float stage_eye_height_m = 1.60f;

    std::uint32_t rec_width = 1280u;
    std::uint32_t rec_height = 1280u;
    std::uint32_t refresh_hz = 72u;
    std::uint32_t preferred_luid_valid = 0u;
    std::uint32_t preferred_luid_low = 0u;
    std::int32_t preferred_luid_high = 0;

    float head_pos[3]{0.0f, 0.0f, 0.0f};
    float head_quat[4]{0.0f, 0.0f, 0.0f, 1.0f};

    DevSimHandInput hands[2]{};
};

struct alignas(8) DevSimRuntimeOutput {
    std::uint64_t heartbeat_ms = 0;
    std::uint32_t bridge_pid = 0;
    std::uint32_t runtime_epoch = 0;
    std::uint32_t session_state = 0;
    std::uint32_t swapchain_width = 0;
    std::uint32_t swapchain_height = 0;
    std::uint32_t swapchain_dxgi_format = 0;
    std::uint32_t texture_generation = 0;
    std::uint32_t adapter_luid_low = 0;
    std::int32_t adapter_luid_high = 0;
    std::uint32_t has_submitted_frame = 0;
    std::uint64_t submitted_frames = 0;
    float last_haptic_amp[2]{0.0f, 0.0f};
    wchar_t eye_handle_name[2][96]{};
};

inline constexpr std::size_t kDevSimControlWords = (sizeof(DevSimControlState) + 7u) / 8u;
inline constexpr std::size_t kDevSimOutputWords = (sizeof(DevSimRuntimeOutput) + 7u) / 8u;

struct alignas(64) DevSimIpcLayout {
    std::atomic<std::uint32_t> magic;
    std::atomic<std::uint32_t> version;
    std::atomic<std::uint32_t> struct_size;
    std::atomic<std::uint32_t> reserved;

    alignas(64) std::atomic<std::uint32_t> ctrl_seq;
    std::uint32_t ctrl_pad;
    std::atomic<std::uint64_t> ctrl_words[kDevSimControlWords];

    alignas(64) std::atomic<std::uint32_t> out_seq;
    std::uint32_t out_pad;
    std::atomic<std::uint64_t> out_words[kDevSimOutputWords];
};

class DevSimIpcRegion {
  public:
    DevSimIpcRegion() = default;
    ~DevSimIpcRegion() { Close(); }
    DevSimIpcRegion(const DevSimIpcRegion&) = delete;
    DevSimIpcRegion& operator=(const DevSimIpcRegion&) = delete;

    bool OpenOrCreate(std::string* err_out = nullptr) noexcept {
        if (view_)
            return true;
        wchar_t custom_name[128]{};
        const DWORD env_n = GetEnvironmentVariableW(L"HKSR_DEVSIM_IPC_NAME", custom_name, 128);
        const wchar_t* map_name = (env_n > 0 && env_n < 128) ? custom_name : kDevSimIpcMapName;
        SessionSecurityAttributes sec;
        map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, sec.Get(), PAGE_READWRITE, 0,
                                  static_cast<DWORD>(sizeof(DevSimIpcLayout)), map_name);
        if (!map_) {
            if (err_out)
                *err_out = "CreateFileMappingW(DevSimIpc) failed err=" + std::to_string(GetLastError());
            return false;
        }
        const bool created = (GetLastError() != ERROR_ALREADY_EXISTS);
        void* p = MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DevSimIpcLayout));
        if (!p) {
            if (err_out)
                *err_out = "MapViewOfFile(DevSimIpc) failed err=" + std::to_string(GetLastError());
            CloseHandle(map_);
            map_ = nullptr;
            return false;
        }
        auto* layout = static_cast<DevSimIpcLayout*>(p);
        if (created || layout->magic.load(std::memory_order_acquire) != kDevSimIpcMagic ||
            layout->version.load(std::memory_order_acquire) != kDevSimIpcVersion ||
            layout->struct_size.load(std::memory_order_acquire) != sizeof(DevSimIpcLayout)) {
            layout->magic.store(0u, std::memory_order_relaxed);
            layout->ctrl_seq.store(0u, std::memory_order_relaxed);
            layout->out_seq.store(0u, std::memory_order_relaxed);
            for (auto& w : layout->ctrl_words)
                w.store(0ull, std::memory_order_relaxed);
            for (auto& w : layout->out_words)
                w.store(0ull, std::memory_order_relaxed);
            layout->version.store(kDevSimIpcVersion, std::memory_order_relaxed);
            layout->struct_size.store(static_cast<std::uint32_t>(sizeof(DevSimIpcLayout)), std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);
            layout->magic.store(kDevSimIpcMagic, std::memory_order_release);
        }
        view_ = layout;
        return true;
    }

    void Close() noexcept {
        if (view_) {
            UnmapViewOfFile(view_);
            view_ = nullptr;
        }
        if (map_) {
            CloseHandle(map_);
            map_ = nullptr;
        }
    }

    bool IsOpen() const noexcept { return view_ != nullptr; }

    void WriteControl(const DevSimControlState& st) noexcept {
        if (!view_)
            return;
        SeqlockWrite(view_->ctrl_seq, view_->ctrl_words, st);
    }

    bool ReadControl(DevSimControlState& out) const noexcept {
        if (!view_)
            return false;
        return SeqlockRead(view_->ctrl_seq, view_->ctrl_words, out);
    }

    void WriteOutput(const DevSimRuntimeOutput& st) noexcept {
        if (!view_)
            return;
        SeqlockWrite(view_->out_seq, view_->out_words, st);
    }

    bool ReadOutput(DevSimRuntimeOutput& out) const noexcept {
        if (!view_)
            return false;
        return SeqlockRead(view_->out_seq, view_->out_words, out);
    }

  private:
    template <typename T, std::size_t N>
    static void SeqlockWrite(std::atomic<std::uint32_t>& seq, std::atomic<std::uint64_t> (&dst)[N],
                             const T& val) noexcept {
        std::uint64_t tmp[N]{};
        std::memcpy(tmp, &val, sizeof(T));
        std::uint32_t s = seq.load(std::memory_order_relaxed);
        if (s & 1u)
            ++s;
        seq.store(s + 1u, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t i = 0; i < N; ++i)
            dst[i].store(tmp[i], std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        seq.store(s + 2u, std::memory_order_release);
    }

    template <typename T, std::size_t N>
    static bool SeqlockRead(const std::atomic<std::uint32_t>& seq, const std::atomic<std::uint64_t> (&src)[N],
                            T& out) noexcept {
        std::uint64_t tmp[N]{};
        for (int attempt = 0; attempt < 64; ++attempt) {
            const std::uint32_t s1 = seq.load(std::memory_order_acquire);
            if (s1 & 1u) {
                YieldProcessor();
                if ((attempt & 15) == 15)
                    SwitchToThread();
                continue;
            }
            for (std::size_t i = 0; i < N; ++i)
                tmp[i] = src[i].load(std::memory_order_relaxed);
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

    HANDLE map_ = nullptr;
    DevSimIpcLayout* view_ = nullptr;
};

#ifdef _MSC_VER
#pragma warning(pop)
#endif

} // namespace hksr::vr::devsim
