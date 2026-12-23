#pragma once

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <type_traits>

namespace hksr::vr {

inline constexpr std::uint32_t kProtocolMagic = 0x52565348u; // 'HSVR'
inline constexpr std::uint32_t kProtocolVersion = 17u;
inline constexpr std::uint32_t kSharedTextureSlots = 3u; // Triple-buffered per-eye & HUD shared D3D11 textures
inline constexpr std::uint32_t kUnlockedSlot = 0xFFFFFFFFu;
inline constexpr wchar_t kSharedMemoryName[] = L"Local\\HksrVrSharedState_v17";
inline constexpr wchar_t kSharedInitMutexName[] = L"Local\\HksrVrSharedStateInit_v17";
inline constexpr wchar_t kSingleProducerMutexName[] = L"Local\\HksrVrProducer_v17";

// Resource kinds for BuildSharedTextureName and consumer_locked_slot[]
inline constexpr std::uint32_t kSharedEyeLeft = 0u;
inline constexpr std::uint32_t kSharedEyeRight = 1u;
inline constexpr std::uint32_t kSharedHudLayer = 2u;

enum class TemporalMode : std::uint32_t {
    IsolatePerEye = 0, // A2-Lite: Per-eye heap CameraHistoryContainer + Camera._PreviousVP (auto-fallback to A3+)
    SpatialOnly = 1,   // A3+: Pure C# zero-UnityPlayer-touch (FXAA + spatial SSGI/SSR filtering, zero temporal ghosting)
};

enum class AnchorMode : std::uint32_t {
    PosFullRot = 0,          // Default: native camera position + full 3-axis rotation
    PosYaw = 1,              // Native camera position + world-Y yaw only
    Free = 2,                // World-fixed free anchor (instant snapshot on entry)
    FirstPersonOverworld = 3 // True First-Person in Overworld (HMD drives character Head 3-axis -> eye feedback)
};

enum class FpSubMode : std::uint32_t {
    HeadDrivenEyeLocked = 0,   // Default: HMD drives Head bone 3-axis -> eyes locked to rotated character eye bridge
    FollowHead6Dof = 1,        // Stricter: do NOT drive Head bone; anchor to native animated Head 3-axis + HMD 6DOF
    HeadDrivenFixedHeight = 2, // Relaxed: HMD drives Head bone 3-axis; Y ignores walk bob (standing=char eyes, floor=char feet)
};

enum class FpHeadHideMode : std::uint32_t {
    Auto = 0,       // Default: hide NOTHING normally; hide head only on over-limit rotation or close fixed-height
    HideFace = 1,   // Hide Face SkinnedMeshRenderer(s) only, keeping Hair & Body visible
    AlwaysHead = 2, // Always collapse Head bone scale in 1P (zero hair/hat occlusion)
};

// Unified world-scale control mode.
enum class ScaleMode : std::uint32_t {
    Manual = 0,              // Direct user-controlled world_scale (>1 enlarges world; IPD/6DOF = physical / world_scale)
    AutoCharacterOnce = 1,   // One-shot button wrote world_scale = user_eye_height / character_eye_height
    FirstPersonEmbodied = 2, // Dynamic per-character embodied scale = user_eye_height / character_eye_height
};

struct XrPoseData {
    float pos[3]{0.0f, 0.0f, 0.0f};        // OpenXR right-handed (+X right, +Y up, -Z forward)
    float quat[4]{0.0f, 0.0f, 0.0f, 1.0f}; // x, y, z, w
};

struct XrFovData {
    float angle_left = -0.78539816f;
    float angle_right = 0.78539816f;
    float angle_up = 0.78539816f;
    float angle_down = -0.78539816f;
};

struct BridgeToGamePayload {
    std::uint32_t bridge_pid = 0;
    std::uint32_t tracking_session_epoch = 0; // Incremented on every OpenXR session start/reconnect
    std::uint32_t anchor_mode = static_cast<std::uint32_t>(AnchorMode::PosFullRot);

    // Exact per-eye render resolution owned by VR (computed from OpenXR recommendedImageRect * tier_scale, even dims)
    std::uint32_t eye_width = 1600;
    std::uint32_t eye_height = 1760;
    float vr_res_tier_scale = 1.0f;
    std::uint32_t recenter_counter = 0;
    std::uint32_t free_reset_counter = 0;

    // 1 = Game captures Pass-3 HUD for VR GameControl panel; 0 = hide/skip Pass-3 HUD capture
    std::uint32_t hud_visible = 1;

    // Rendering & stability toggles
    std::uint32_t disable_capsule_ao = 0;
    std::uint32_t disable_close_dither = 1;
    std::uint32_t temporal_mode = static_cast<std::uint32_t>(TemporalMode::IsolatePerEye);

    // Simplified unified perceived World Scale (>1 enlarges world => game IPD/6DOF = physical / world_scale)
    float world_scale = 1.0f;
    std::uint32_t scale_mode = static_cast<std::uint32_t>(ScaleMode::Manual);
    float user_eye_height_m = 1.60f;
    float near_clip = 0.05f;

    // In-VR camera mode free-roam offset (applied on top of solved anchor in Unity local space)
    float vr_cam_offset[3]{0.0f, 0.0f, 0.0f};
    float vr_cam_yaw_offset = 0.0f;

    // Official HSR MouseInputController lease + in-process elevated mouse injection when near HUD tablet
    std::uint32_t request_mouse_mode = 0;
    float mouse_u = 0.5f;
    float mouse_v = 0.5f;
    std::uint32_t mouse_buttons = 0;    // bit0=Left, bit1=Right
    std::int32_t mouse_scroll_step = 0; // monotonic wheel step counter (+1 / -1 per notch)
    std::uint32_t mouse_seq = 0;        // incremented whenever mouse target is active

    // Always-on VR session readiness: VR activates automatically when openxr_session_running && should_render && hmd_valid
    std::uint32_t hmd_valid = 0;
    std::uint32_t openxr_session_running = 0;
    std::uint32_t should_render = 0;
    std::uint32_t stage_floor_valid = 0;
    float stage_eye_height_m = 0.0f;
    float hmd_ipd_mm = 64.0f;
    std::uint64_t heartbeat_ms = 0;
    std::uint64_t hmd_pose_seq = 0;
    XrPoseData head_pose{};
    XrPoseData eye_pose[2]{};
    XrFovData eye_fov[2]{};

    // Overworld True First-Person controls (decoupled from general anchor_mode)
    std::uint32_t fp_enabled = 0;        // 1 = enable Overworld 1P when exploring; auto-falls back to anchor_mode otherwise
    std::uint32_t fp_sub_mode = 0;       // FpSubMode
    std::uint32_t fp_head_hide_mode = 0; // FpHeadHideMode
    float fp_eye_forward_m = 0.085f;     // Eye forward offset in Head local frame (meters)
    float fp_eye_up_m = 0.065f;          // Eye up offset above Head pivot (meters)
};

struct HudLayerDesc {
    std::uint32_t ready = 0;
    std::uint32_t slot = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t dxgi_format = 28; // DXGI_FORMAT_R8G8B8A8_UNORM
    std::uint32_t flip_y = 0;
    std::uint32_t is_srgb = 0;
    std::uint32_t true_alpha = 0; // 1 = true Porter-Duff premultiplied RGBA (skip key_black_bg)
    float crop_u0 = 0.0f;
    float crop_v0 = 0.0f;
    float crop_u1 = 1.0f;
    float crop_v1 = 1.0f;
};

struct GameToBridgePayload {
    std::uint32_t game_pid = 0;
    std::uint32_t game_ready = 0;
    std::uint32_t vr_rendering_active = 0;
    std::uint32_t textures_ready = 0;
    std::uint32_t texture_generation = 0;

    // Atomic stereo pair commit identity (both eyes guaranteed from the same pair_id)
    std::uint64_t published_pair_id = 0;
    std::uint64_t published_unity_frame = 0;
    std::uint64_t published_pose_seq = 0;
    std::uint32_t published_eye_slot[2]{0, 0};
    std::uint32_t eye_has_frame[2]{0, 0};
    std::uint32_t eye_width[2]{0, 0};
    std::uint32_t eye_height[2]{0, 0};
    std::uint32_t eye_dxgi_format[2]{28, 28};

    // Per-eye bitmasks: bit0=Left, bit1=Right
    std::uint32_t flip_y = 0;
    std::uint32_t is_srgb = 0;

    // Cross-process D3D11.4 shared fence for GPU completion sync
    std::uint32_t fence_supported = 0;
    std::uint64_t fence_value = 0;
    std::uint64_t fence_handle_raw = 0; // Game-process NT HANDLE duplicated by Bridge via DuplicateHandle + OpenSharedFence

    // Dedicated transparent RGBA HUD layer descriptor
    HudLayerDesc hud{};

    std::uint32_t active_anchor_mode = 0;
    std::int32_t adapter_luid_high = 0;
    std::uint32_t adapter_luid_low = 0;
    std::uint64_t heartbeat_ms = 0;
    std::uint64_t frame_index = 0;
    float render_ms = 0.0f;
    float native_fov_deg = 45.0f;

    float effective_world_scale = 1.0f;
    float effective_game_ipd_mm = 64.0f;
    float character_eye_height_m = 0.0f;
    std::uint32_t has_character_height = 0;
    std::uint32_t character_runtime_id = 0;

    std::uint32_t active_temporal_mode = 0; // 0=idle, 1=A2-Lite(PerEyeHeap), 2=A3+(SpatialOnly)
    std::uint32_t cam_prev_vp_isolated = 0;
    std::uint32_t dither_suppressed = 0;
    std::uint32_t mouse_lease_active = 0;
    std::uint32_t game_hwnd_foreground = 0;
    std::uint32_t fp_active = 0;      // 1 = live Overworld 1P currently driving camera & Head bone
    std::uint32_t fp_head_hidden = 0; // 1 = character head/face currently hidden
    std::uint32_t fp_over_limit = 0;  // 1 = HMD rotation currently exceeds natural neck rotation range
    std::uint32_t game_language = 0;  // UiLanguage code (0=Unknown, 1..13 = official HSR text languages)

    // Exact OpenXR poses/FOVs used to render published_pair_id (for accurate ATW/reprojection)
    XrPoseData rendered_eye_pose[2]{};
    XrFovData rendered_eye_fov[2]{};
    char status_text[128]{};
};

static_assert(std::is_trivially_copyable_v<BridgeToGamePayload>, "BridgeToGamePayload must be trivially copyable");
static_assert(std::is_trivially_copyable_v<GameToBridgePayload>, "GameToBridgePayload must be trivially copyable");

inline constexpr std::size_t kBridgePayloadWords =
    (sizeof(BridgeToGamePayload) + sizeof(std::uint64_t) - 1u) / sizeof(std::uint64_t);
inline constexpr std::size_t kGamePayloadWords =
    (sizeof(GameToBridgePayload) + sizeof(std::uint64_t) - 1u) / sizeof(std::uint64_t);

struct SharedMemoryLayout {
    std::atomic<std::uint32_t> magic;
    std::atomic<std::uint32_t> version;
    std::atomic<std::uint32_t> struct_size;
    std::atomic<std::uint32_t> session_epoch;

    // Non-blocking 3-slot consumer read reservation (kSharedEyeLeft/Right/HudLayer -> slot 0..2 or kUnlockedSlot).
    // Producer avoids both published slot and consumer_locked_slot, guaranteeing a conflict-free 3rd slot.
    std::atomic<std::uint32_t> consumer_locked_slot[3];
    std::uint32_t reserved_pad;

    std::atomic<std::uint32_t> bridge_seq;
    std::atomic<std::uint32_t> game_seq;

    alignas(8) std::atomic<std::uint64_t> bridge_words[kBridgePayloadWords];
    alignas(8) std::atomic<std::uint64_t> game_words[kGamePayloadWords];
};

static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "atomic<uint32_t> must be lock-free");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "atomic<uint64_t> must be lock-free");

std::wstring BuildSharedTextureName(std::uint32_t game_pid, std::uint32_t generation,
                                    std::uint32_t slot, std::uint32_t resource_kind);
std::wstring BuildSharedFenceName(std::uint32_t game_pid, std::uint32_t generation);

std::uint64_t NowMonotonicMs() noexcept;

// Builds a SECURITY_ATTRIBUTES granting GENERIC_ALL strictly to the current user's SID
// (with Medium-IL write-up SACL so unelevated Bridge and elevated StarRail interoperate cleanly).
class SessionSecurityAttributes {
  public:
    SessionSecurityAttributes() noexcept;
    ~SessionSecurityAttributes() noexcept;
    SessionSecurityAttributes(const SessionSecurityAttributes&) = delete;
    SessionSecurityAttributes& operator=(const SessionSecurityAttributes&) = delete;

    SECURITY_ATTRIBUTES* Get() noexcept {
        return valid_ ? &sa_ : nullptr;
    }

  private:
    PSECURITY_DESCRIPTOR sd_ = nullptr;
    SECURITY_ATTRIBUTES sa_{};
    bool valid_ = false;
};

class SharedStateRegion {
  public:
    SharedStateRegion() = default;
    ~SharedStateRegion();
    SharedStateRegion(const SharedStateRegion&) = delete;
    SharedStateRegion& operator=(const SharedStateRegion&) = delete;

    bool OpenOrCreate(std::string* error_out = nullptr, const wchar_t* mapping_name = kSharedMemoryName);
    void Close() noexcept;

    bool IsOpen() const noexcept {
        return view_.load(std::memory_order_acquire) != nullptr;
    }
    std::uint32_t SessionEpoch() const noexcept {
        auto* v = view_.load(std::memory_order_acquire);
        return v ? v->session_epoch.load(std::memory_order_acquire) : 0u;
    }

    // Thread-safe single-writer serialized seqlock writes using atomic 64-bit word operations
    void WriteBridge(const BridgeToGamePayload& payload) noexcept;
    bool ReadBridge(BridgeToGamePayload& out) const noexcept;

    void WriteGame(const GameToBridgePayload& payload) noexcept;
    bool ReadGame(GameToBridgePayload& out) const noexcept;

    // Non-blocking consumer slot lock for triple-buffered shared textures (kind = 0/1/2)
    void SetConsumerLockedSlot(std::uint32_t kind, std::uint32_t slot) noexcept;
    void ClearAllConsumerLockedSlots() noexcept;
    std::uint32_t GetConsumerLockedSlot(std::uint32_t kind) const noexcept;

  private:
    HANDLE mapping_ = nullptr;
    std::atomic<SharedMemoryLayout*> view_{nullptr};
    mutable std::mutex lifecycle_mu_;
    mutable std::mutex bridge_write_mu_;
    mutable std::mutex game_write_mu_;
};

// RAII helper to guard a consumer texture slot during D3D11 GPU blit + Flush.
class ScopedConsumerSlotLock {
  public:
    ScopedConsumerSlotLock(SharedStateRegion& shm, std::uint32_t kind, std::uint32_t slot) noexcept
        : shm_(&shm), kind_(kind) {
        shm_->SetConsumerLockedSlot(kind_, slot);
    }
    ~ScopedConsumerSlotLock() noexcept {
        Release();
    }
    ScopedConsumerSlotLock(const ScopedConsumerSlotLock&) = delete;
    ScopedConsumerSlotLock& operator=(const ScopedConsumerSlotLock&) = delete;

    void Release() noexcept {
        if (shm_) {
            shm_->SetConsumerLockedSlot(kind_, kUnlockedSlot);
            shm_ = nullptr;
        }
    }

  private:
    SharedStateRegion* shm_ = nullptr;
    std::uint32_t kind_ = 0;
};

} // namespace hksr::vr
