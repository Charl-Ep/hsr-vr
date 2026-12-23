#pragma once

#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/SpatialUiMath.hpp>
#include <hksr_vr/VrLocalization.hpp>
#include <hksr_vr/VrSettings.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace hksr::vr {

struct SpatialHandState {
    bool active = false;
    bool grip_valid = false;
    bool aim_valid = false;
    XrPoseData grip_pose{};
    XrPoseData aim_pose{};
    float trigger = 0.0f;
    float grip = 0.0f;
    float stick_x = 0.0f;
    float stick_y = 0.0f;
    bool stick_click = false;   // L3 (left) / R3 (right)
    bool btn_primary = false;   // X (left) / A (right)
    bool btn_secondary = false; // Y (left) / B (right)
    bool btn_menu = false;      // Left Menu button
    bool thumbrest_touch = false;
    bool thumbstick_touch = false;
};

struct SpatialFrameInput {
    float dt_seconds = 0.011f;
    std::uint64_t now_ms = 0;
    bool head_valid = false;
    XrPoseData head_pose{};
    SpatialHandState hand[2]{}; // 0 = Left, 1 = Right
    std::uint32_t rec_w = 2064;
    std::uint32_t rec_h = 2272;
    bool stage_floor_valid = false;
    float stage_eye_height_m = 1.60f;
    bool game_connected = false;
    bool hud_renderable = false; // True ONLY when HUD texture is bound and actually visible to render
    GameToBridgePayload game{};
};

enum class UiPanelKind : std::uint32_t {
    None = 0,
    WristStrip = 1,     // 3 standalone circular icon buttons, transparent canvas
    SettingsPanel = 2,  // Modern 4-tab Direct2D settings panel (1280x760)
    RecenterPrompt = 3, // Centered head-following translucent recenter prompt with crosshair
    ToastPill = 4,      // Brief top floating status toast
};

enum class UiWidgetKind : std::uint32_t {
    Button = 0,       // Rounded action button (interactive)
    CircleIcon = 1,   // Standalone circular icon-only button for wrist strip (interactive)
    NavTab = 2,       // Left sidebar navigation tab with icon + label (interactive)
    ToggleSwitch = 3, // Card row with title + optional desc + pill ON/OFF switch (interactive)
    SegmentItem = 4,  // Segmented radio choice inside a group (interactive)
    Slider = 5,       // Interactive clickable/draggable track + thumb + value badge (interactive)
    SectionCard = 6,  // Non-interactive rounded container card with header & optional description
    Label = 7,        // Non-interactive text / helper label
    StatusPill = 8,   // Non-interactive header status pill
};

enum class UiIconKind : std::uint32_t {
    None = 0,
    Gamepad = 1,
    LockOpen = 2,
    LockClosed = 3,
    Gear = 4,
    TabCamera = 5,
    TabDisplay = 6,
    TabControls = 7,
    TabSystem = 8,
    RecenterCrosshair = 9,
};

struct UiWidgetSpec {
    int id = 0; // 0 = non-interactive visual element
    UiWidgetKind kind = UiWidgetKind::Button;
    UiIconKind icon = UiIconKind::None;
    float x0 = 0.0f, y0 = 0.0f, x1 = 1.0f, y1 = 1.0f; // normalized [0, 1]
    std::wstring label;
    std::wstring sublabel;
    std::wstring value_text;
    float slider_t = 0.0f; // [0, 1] for UiWidgetKind::Slider
    bool active = false;
    bool accent = false;
    bool disabled = false;
};

struct UiPanelViewModel {
    bool visible = false;
    UiPanelKind kind = UiPanelKind::None;
    XrPoseData pose{};
    float width_m = 0.0f;
    float height_m = 0.0f;
    std::wstring title;
    std::wstring subtitle;
    std::vector<UiWidgetSpec> widgets;
    int hovered_id = 0;
    int pressed_id = 0;
    bool reticle_active = false;
    float reticle_u = 0.0f;
    float reticle_v = 0.0f;
};

struct SpatialRayVisual {
    bool visible = false;
    Vec3 origin{};
    Vec3 end{};
    bool has_hit = false;
    float color[4]{0.25f, 0.85f, 1.0f, 0.85f};
};

struct SpatialFrameOutput {
    VrInteractMode mode = VrInteractMode::GameControl;
    UiLanguage effective_language = UiLanguage::En;
    bool recenter_pending = false;
    bool panel_detached = false;
    bool hud_visible = true;    // Authoritative flag sent to GameToBridge / BridgeToGamePayload::hud_visible
    bool show_game_hud = false; // True ONLY when mode == GameControl and panel_pose is valid
    bool suppress_gamepad = false;
    bool mask_gp_trig[2]{false, false}; // Release-to-rearm guard after UI click or mouse exit
    bool mask_gp_sec[2]{false, false};
    int operating_hand = -1; // 0=left, 1=right when near-range mouse or UI clicking
    bool near_mouse_active = false;
    bool request_mouse_mode = false;
    float mouse_u = 0.5f;
    float mouse_v = 0.5f;
    std::uint32_t mouse_buttons = 0;    // bit0=Left, bit1=Right
    std::int32_t mouse_scroll_step = 0; // monotonic wheel step counter
    std::uint32_t mouse_seq = 0;
    bool settings_mutated = false;

    // ViewControl camera offsets (Unity anchor-local coordinates)
    float vr_cam_offset[3]{0.0f, 0.0f, 0.0f};
    float vr_cam_yaw_offset = 0.0f;

    // Haptic tick request on UI click / mode switch / recenter confirm (haptic_hand = 0, 1, or 2 for both hands)
    int haptic_hand = -1;
    float haptic_amp = 0.0f;

    // Unified single panel pose & physical width in OpenXR LOCAL space
    bool panel_pose_valid = false;
    XrPoseData panel_pose{};
    float panel_width_m = 0.48f;

    // Pure view models consumed by SpatialUiRenderer (zero D3D11/D2D coupling here!)
    UiPanelViewModel wrist_vm[2]{};
    UiPanelViewModel shared_panel_vm{};
    UiPanelViewModel overlay_vm{}; // Recenter prompt OR brief floating HUD toast
    SpatialRayVisual rays[2]{};
    SpatialHandState hands[2]{};
};

// Pure graphics-independent spatial interaction state machine (fully unit-testable).
class SpatialInteractionState {
  public:
    SpatialInteractionState() = default;

    void Reset() noexcept;
    void Reset(const VrSettings& cfg) noexcept;
    void ApplyPersistedPreferences(const VrSettings& cfg) noexcept;

    // Enters two-step Recenter Mode (triggered by Settings button, L3+R3 chord, or desktop window).
    void RequestRecenterMode() noexcept;

    SpatialFrameOutput Update(const SpatialFrameInput& in, VrSettings& io_cfg,
                              std::uint32_t& io_recenter_counter,
                              std::uint32_t& io_free_reset_counter) noexcept;

    VrInteractMode Mode() const noexcept { return mode_; }
    int PanelHand() const noexcept { return panel_hand_; }
    bool PanelDetached() const noexcept { return panel_detached_; }
    bool IsRecenterPending() const noexcept { return recenter_pending_; }
    int ActiveSettingsTab() const noexcept { return active_tab_; }

  private:
    void ResetPointerStabilizer(float u = 0.5f, float v = 0.5f, bool arm_pre_trig = false) noexcept;
    void ShowToast(std::wstring text, std::uint64_t now_ms, std::uint64_t duration_ms = 1700u) noexcept;
    void ResetGripDrag() noexcept;

    VrInteractMode mode_ = VrInteractMode::GameControl;
    int active_tab_ = 0;          // 0=Camera&1P, 1=Display&Scale, 2=Controls, 3=System&Lang
    int panel_hand_ = 0;          // 0 = Left hand, 1 = Right hand
    bool panel_detached_ = false; // false = handheld on panel_hand_, true = frozen in LOCAL space
    bool panel_pose_valid_ = false;
    XrPoseData panel_pose_{};

    bool wrist_visible_[2]{false, false};
    XrPoseData last_wrist_pose_[2]{};

    // Camera manipulation state (ViewControl mode)
    float vr_cam_offset_[3]{0.0f, 0.0f, 0.0f};
    float vr_cam_yaw_offset_ = 0.0f;
    bool recenter_yaw_init_ = false;
    float recenter_yaw_rad_ = 0.0f;

    // Grip Pull-World drag state
    int grip_drag_hand_ = -1;
    Vec3 grip_anchor_hand_xr_{};
    float grip_anchor_cam_offset_[3]{0.0f, 0.0f, 0.0f};
    float grip_anchor_yaw_ = 0.0f;
    bool prev_grip_down_[2]{false, false};

    // Button edge tracking for ViewControl & two-step Recenter
    bool prev_trigger_down_[2]{false, false};
    bool prev_primary_down_[2]{false, false};
    bool prev_secondary_down_[2]{false, false};
    bool prev_stick_click_[2]{false, false};
    bool prev_menu_down_[2]{false, false};

    // Active slider drag tracking inside Settings panel
    int active_slider_id_ = 0;
    int active_slider_hand_ = -1;

    // Two-step Recenter Mode state
    bool recenter_pending_ = false;
    bool recenter_wait_release_ = false;
    VrInteractMode pre_recenter_mode_ = VrInteractMode::ViewControl;

    // Brief floating HUD toast state
    std::wstring toast_text_;
    std::uint64_t toast_until_ms_ = 0;

    // Near-range HUD mouse state
    bool mouse_active_prev_ = false;
    int mouse_prev_hand_ = -1;
    bool rearm_mouse_trig_[2]{false, false};
    bool rearm_mouse_sec_[2]{false, false};
    bool rearm_gp_trig_[2]{false, false};
    bool rearm_gp_sec_[2]{false, false};
    std::int32_t mouse_scroll_step_ = 0;
    std::uint32_t mouse_seq_ = 0;
    std::uint64_t last_scroll_ms_ = 0;

    // Unified Game-HUD pointer stabilizer (1-Euro filter + pre-trigger aim anchor + click-pinning drag deadzone)
    bool ptr_filt_init_ = false;
    float ptr_filt_u_ = 0.5f;
    float ptr_filt_v_ = 0.5f;
    float ptr_filt_du_ = 0.0f;
    float ptr_filt_dv_ = 0.0f;
    bool mouse_lbtn_down_ = false;
    bool pre_trig_armed_ = false;
    bool pre_trig_active_ = false;
    std::uint64_t pre_trig_start_ms_ = 0;
    float pre_trig_u_ = 0.5f;
    float pre_trig_v_ = 0.5f;
    bool click_pinned_ = false;
    float pin_anchor_u_ = 0.5f;
    float pin_anchor_v_ = 0.5f;
};

} // namespace hksr::vr
