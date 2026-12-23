#include <hksr_vr/SpatialInteractionState.hpp>
#include <hksr_vr/GamepadMapper.hpp>
#include <hksr_vr/VrPresets.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>

namespace hksr::vr {
namespace {

enum WristBtnId : int {
    kWristGamePanel = 1,
    kWristDetachLock = 2,
    kWristSettings = 3,
};

enum SettingsWidgetId : int {
    // Left navigation tabs
    kTabCamera = 10,
    kTabDisplay = 11,
    kTabControls = 12,
    kTabSystem = 13,

    // Tab 0: Camera & 1P
    kAnchorFull = 100,
    kAnchorYaw = 101,
    kAnchorFree = 102,
    kBtnRecenter = 103,
    kBtnResetOffset = 104,
    kToggleFpEnabled = 110,
    kFpStyleHeadDriven = 111,
    kFpStyleFollowAnim = 112,
    kFpStyleFixedHeight = 113,
    kFpHideAuto = 114,
    kFpHideFace = 115,
    kFpHideHead = 116,
    kSliderFpEyeFwd = 117,
    kSliderFpEyeUp = 118,

    // Tab 1: Display & Scale
    kSliderResTier = 200,
    kBtnMatchCharHeight = 201,
    kToggleEmbodiedScale = 202,
    kSliderWorldScale = 203,
    kAaDualEyeTaa = 204,
    kAaCleanFxaa = 205,
    kToggleCloseDither = 206,
    kToggleCapsuleAo = 207,
    kNearDown = 208,
    kNearUp = 209,

    // Tab 2: Controls
    kGpThumbTilt = 300,
    kGpLeftGrip = 301,
    kGpMenuStick = 302,
    kToggleMouseAlwaysOn = 303,
    kSliderDragDeadzone = 304,
    kToggleHaptics = 305,
    kSpeedSlow = 306,
    kSpeedNormal = 307,
    kSpeedFast = 308,

    // Tab 3: System & Language
    kLangBase = 400, // 400 = Auto, 401..413 = ZhCn..Vi
    kHandLeft = 450,
    kHandRight = 451,
};

float OneEuroAlpha(float dt_sec, float cutoff_hz) noexcept {
    if (cutoff_hz <= 0.0f || dt_sec <= 0.0f)
        return 1.0f;
    constexpr float kTwoPi = 6.28318530717958647692f;
    const float tau = 1.0f / (kTwoPi * cutoff_hz);
    return 1.0f / (1.0f + tau / dt_sec);
}

std::wstring FormatFloatW(const wchar_t* fmt, float v) {
    wchar_t buf[64]{};
    std::swprintf(buf, std::size(buf), fmt, static_cast<double>(v));
    return buf;
}

const wchar_t* AnchorModeName(AnchorMode m, UiLanguage lang) noexcept {
    switch (m) {
    case AnchorMode::PosYaw: return Tr(UiStr::ModeHorizon, lang);
    case AnchorMode::Free: return Tr(UiStr::ModeFree, lang);
    case AnchorMode::PosFullRot:
    default: return Tr(UiStr::ModeFollow, lang);
    }
}

const wchar_t* SpeedTierName(std::uint32_t tier, UiLanguage lang) noexcept {
    switch (tier) {
    case 0u: return Tr(UiStr::SpeedSlow, lang);
    case 2u: return Tr(UiStr::SpeedFast, lang);
    case 1u:
    default: return Tr(UiStr::SpeedNormal, lang);
    }
}

bool IsAnyControllerInputPressed(const SpatialHandState hands[2]) noexcept {
    for (int h = 0; h < 2; ++h) {
        if (!hands[h].active)
            continue;
        if (hands[h].trigger > 0.35f || hands[h].grip > 0.45f ||
            hands[h].btn_primary || hands[h].btn_secondary ||
            hands[h].stick_click || hands[h].btn_menu) {
            return true;
        }
    }
    return false;
}

bool HitTestWidget(const UiWidgetSpec& w, float u, float v, bool is_wrist) noexcept {
    if (w.id == 0 || w.disabled)
        return false;
    if (is_wrist && w.kind == UiWidgetKind::CircleIcon) {
        const float cx = 0.5f * (w.x0 + w.x1);
        const float cy = 0.5f * (w.y0 + w.y1);
        const float rx = std::max(0.01f, 0.5f * (w.x1 - w.x0));
        const float ry = std::max(0.01f, 0.5f * (w.y1 - w.y0));
        const float nx = (u - cx) / rx;
        const float ny = (v - cy) / ry;
        return (nx * nx + ny * ny) <= 1.15f; // Slightly forgiving circular hitbox
    }
    return (u >= w.x0 && u <= w.x1 && v >= w.y0 && v <= w.y1);
}

} // namespace

void SpatialInteractionState::ResetPointerStabilizer(float u, float v, bool arm_pre_trig) noexcept {
    ptr_filt_init_ = false;
    ptr_filt_u_ = std::clamp(u, 0.0f, 1.0f);
    ptr_filt_v_ = std::clamp(v, 0.0f, 1.0f);
    ptr_filt_du_ = 0.0f;
    ptr_filt_dv_ = 0.0f;
    mouse_lbtn_down_ = false;
    pre_trig_armed_ = arm_pre_trig;
    pre_trig_active_ = false;
    pre_trig_start_ms_ = 0;
    pre_trig_u_ = ptr_filt_u_;
    pre_trig_v_ = ptr_filt_v_;
    click_pinned_ = false;
    pin_anchor_u_ = ptr_filt_u_;
    pin_anchor_v_ = ptr_filt_v_;
}

void SpatialInteractionState::ShowToast(std::wstring text, std::uint64_t now_ms, std::uint64_t duration_ms) noexcept {
    toast_text_ = std::move(text);
    toast_until_ms_ = now_ms + duration_ms;
}

void SpatialInteractionState::ResetGripDrag() noexcept {
    grip_drag_hand_ = -1;
}

void SpatialInteractionState::Reset() noexcept {
    Reset(VrSettings{});
}

void SpatialInteractionState::Reset(const VrSettings& cfg) noexcept {
    mode_ = (static_cast<std::uint32_t>(cfg.default_interact_mode) <=
             static_cast<std::uint32_t>(VrInteractMode::VrSettings))
                ? cfg.default_interact_mode
                : VrInteractMode::GameControl;
    active_tab_ = 0;
    panel_hand_ = (cfg.default_panel_hand == 1u) ? 1 : 0;
    panel_detached_ = false;
    panel_pose_valid_ = false;
    panel_pose_ = {};
    wrist_visible_[0] = wrist_visible_[1] = false;
    last_wrist_pose_[0] = last_wrist_pose_[1] = {};
    vr_cam_offset_[0] = vr_cam_offset_[1] = vr_cam_offset_[2] = 0.0f;
    vr_cam_yaw_offset_ = 0.0f;
    recenter_yaw_init_ = false;
    recenter_yaw_rad_ = 0.0f;
    ResetGripDrag();
    active_slider_id_ = 0;
    active_slider_hand_ = -1;
    recenter_pending_ = false;
    recenter_wait_release_ = false;
    pre_recenter_mode_ = mode_;
    toast_text_.clear();
    toast_until_ms_ = 0;
    for (int i = 0; i < 2; ++i) {
        prev_trigger_down_[i] = false;
        prev_grip_down_[i] = false;
        prev_primary_down_[i] = false;
        prev_secondary_down_[i] = false;
        prev_stick_click_[i] = false;
        prev_menu_down_[i] = false;
        rearm_mouse_trig_[i] = false;
        rearm_mouse_sec_[i] = false;
        rearm_gp_trig_[i] = false;
        rearm_gp_sec_[i] = false;
    }
    mouse_active_prev_ = false;
    mouse_prev_hand_ = -1;
    mouse_scroll_step_ = 0;
    mouse_seq_ = 0;
    last_scroll_ms_ = 0;
    ResetPointerStabilizer(0.5f, 0.5f, false);
}

void SpatialInteractionState::ApplyPersistedPreferences(const VrSettings& cfg) noexcept {
    const VrInteractMode next_mode =
        (static_cast<std::uint32_t>(cfg.default_interact_mode) <=
         static_cast<std::uint32_t>(VrInteractMode::VrSettings))
            ? cfg.default_interact_mode
            : VrInteractMode::GameControl;
    const int next_hand = (cfg.default_panel_hand == 1u) ? 1 : 0;
    const bool was_hidden = (mode_ == VrInteractMode::ViewControl);
    if (next_mode != mode_ || next_hand != panel_hand_) {
        mode_ = next_mode;
        panel_hand_ = next_hand;
        if (mode_ == VrInteractMode::ViewControl) {
            panel_detached_ = false;
            panel_pose_valid_ = false;
        } else if (!panel_detached_ || was_hidden) {
            panel_pose_valid_ = false;
        }
    }
}

void SpatialInteractionState::RequestRecenterMode() noexcept {
    if (!recenter_pending_) {
        pre_recenter_mode_ = (mode_ == VrInteractMode::VrSettings) ? VrInteractMode::ViewControl : mode_;
        mode_ = VrInteractMode::ViewControl;
        recenter_pending_ = true;
        recenter_wait_release_ = true;
        active_slider_id_ = 0;
        active_slider_hand_ = -1;
        ResetGripDrag();
    }
}

SpatialFrameOutput SpatialInteractionState::Update(const SpatialFrameInput& in, VrSettings& io_cfg,
                                                   std::uint32_t& io_recenter_counter,
                                                   std::uint32_t& io_free_reset_counter) noexcept {
    SpatialFrameOutput out{};
    out.hands[0] = in.hand[0];
    out.hands[1] = in.hand[1];

    const UiLanguage lang =
        ResolveEffectiveLanguage(io_cfg.language, in.game_connected ? in.game.game_language : 0u);
    out.effective_language = lang;

    // Capture initial head recenter yaw once valid head tracking arrives (mirrors VrMath.cpp SolveStereoEyes)
    float cur_head_yaw_u = recenter_yaw_rad_;
    if (in.head_valid) {
        const UnityPose head_u = XrPoseToUnity(in.head_pose);
        float hy = 0.0f;
        if (TryExtractYawY(head_u.rot, hy)) {
            cur_head_yaw_u = hy;
            if (!recenter_yaw_init_) {
                recenter_yaw_rad_ = hy;
                recenter_yaw_init_ = true;
            }
        }
    }

    // Schmitt-trigger hysteresis for UI clicks & grip pull-world
    bool trig_down[2]{};
    bool trig_click[2]{};
    bool grip_down[2]{};
    bool primary_click[2]{};
    bool secondary_click[2]{};
    bool stick_click_edge[2]{};
    for (int h = 0; h < 2; ++h) {
        trig_down[h] = in.hand[h].active &&
                       (prev_trigger_down_[h] ? (in.hand[h].trigger > 0.40f) : (in.hand[h].trigger > 0.65f));
        trig_click[h] = trig_down[h] && !prev_trigger_down_[h];
        prev_trigger_down_[h] = trig_down[h];

        grip_down[h] = in.hand[h].active &&
                       (prev_grip_down_[h] ? (in.hand[h].grip > 0.45f) : (in.hand[h].grip > 0.65f));
        prev_grip_down_[h] = grip_down[h];

        const bool p_now = in.hand[h].active && in.hand[h].btn_primary;
        primary_click[h] = p_now && !prev_primary_down_[h];
        prev_primary_down_[h] = p_now;

        const bool s_now = in.hand[h].active && in.hand[h].btn_secondary;
        secondary_click[h] = s_now && !prev_secondary_down_[h];
        prev_secondary_down_[h] = s_now;

        const bool sc_now = in.hand[h].active && in.hand[h].stick_click;
        stick_click_edge[h] = sc_now && !prev_stick_click_[h];
        prev_stick_click_[h] = sc_now;

        prev_menu_down_[h] = in.hand[h].active && in.hand[h].btn_menu;
    }

    // 0. Two-Step Recenter Mode (highest priority: unobstructed forward view + confirm on ANY button)
    if (recenter_pending_) {
        out.recenter_pending = true;
        out.suppress_gamepad = true;
        out.mode = VrInteractMode::ViewControl;
        out.hud_visible = false;
        out.show_game_hud = false;

        const bool any_pressed = IsAnyControllerInputPressed(in.hand);
        if (recenter_wait_release_) {
            if (!any_pressed)
                recenter_wait_release_ = false;
        } else if (any_pressed) {
            ++io_recenter_counter;
            if (in.head_valid) {
                recenter_yaw_rad_ = cur_head_yaw_u;
                recenter_yaw_init_ = true;
            }
            vr_cam_offset_[0] = vr_cam_offset_[1] = vr_cam_offset_[2] = 0.0f;
            vr_cam_yaw_offset_ = 0.0f;
            recenter_pending_ = false;
            recenter_wait_release_ = false;
            mode_ = pre_recenter_mode_;
            rearm_gp_trig_[0] = rearm_gp_trig_[1] = true;
            rearm_gp_sec_[0] = rearm_gp_sec_[1] = true;
            rearm_mouse_trig_[0] = rearm_mouse_trig_[1] = true;
            out.haptic_hand = 2; // Both hands
            out.haptic_amp = 0.65f;
            ShowToast(Tr(UiStr::ToastRecentered, lang), in.now_ms, 1700u);
        }

        if (recenter_pending_ && in.head_valid) {
            out.overlay_vm.visible = true;
            out.overlay_vm.kind = UiPanelKind::RecenterPrompt;
            out.overlay_vm.pose = ComputeFloatingPanelPose(in.head_pose, 0.92f, 0.00f);
            out.overlay_vm.width_m = kOverlayCardW;
            out.overlay_vm.height_m = kOverlayCardH;
            out.overlay_vm.title = Tr(UiStr::RecenterTitle, lang);
            out.overlay_vm.subtitle =
                recenter_wait_release_ ? Tr(UiStr::RecenterReleaseHint, lang) : Tr(UiStr::RecenterHint, lang);
        }

        for (int i = 0; i < 3; ++i)
            out.vr_cam_offset[i] = vr_cam_offset_[i];
        out.vr_cam_yaw_offset = vr_cam_yaw_offset_;
        out.recenter_pending = recenter_pending_;
        out.mode = mode_;
        out.hud_visible = (mode_ == VrInteractMode::GameControl);
        return out;
    }

    Vec3 ray_o[2]{}, ray_d[2]{};
    bool ray_ok[2]{false, false};
    for (int h = 0; h < 2; ++h) {
        if (in.hand[h].active && in.hand[h].aim_valid) {
            ray_o[h] = Vec3{in.hand[h].aim_pose.pos[0], in.hand[h].aim_pose.pos[1], in.hand[h].aim_pose.pos[2]};
            const Quat aq = Normalize(Quat{in.hand[h].aim_pose.quat[0], in.hand[h].aim_pose.quat[1],
                                           in.hand[h].aim_pose.quat[2], in.hand[h].aim_pose.quat[3]});
            ray_d[h] = Normalize(Rotate(aq, Vec3{0.0f, 0.0f, -1.0f}));
            ray_ok[h] = true;
        }
    }

    // 1. Update Unified Single Panel Pose (shared across GameControl and VrSettings)
    const bool has_panel = (mode_ != VrInteractMode::ViewControl);
    if (has_panel) {
        if (!panel_detached_) {
            const int hold_h = (panel_hand_ == 1) ? 1 : 0;
            const bool hold_pose_ok = in.hand[hold_h].aim_valid || in.hand[hold_h].grip_valid;
            if (in.hand[hold_h].active && hold_pose_ok) {
                const XrPoseData& anchor_pose =
                    in.hand[hold_h].aim_valid ? in.hand[hold_h].aim_pose : in.hand[hold_h].grip_pose;
                const XrPoseData target = ComputeHandheldTabletPose(anchor_pose, hold_h == 1);
                panel_pose_ = panel_pose_valid_
                                  ? SmoothXrPose(panel_pose_, target, in.dt_seconds, 0.045f)
                                  : target;
                panel_pose_valid_ = true;
            } else if (!panel_pose_valid_ && in.head_valid) {
                panel_pose_ = ComputeFloatingPanelPose(in.head_pose, 0.85f, -0.05f);
                panel_pose_valid_ = true;
            }
        } else if (!panel_pose_valid_ && in.head_valid) {
            panel_pose_ = ComputeFloatingPanelPose(in.head_pose, 0.90f, -0.04f);
            panel_pose_valid_ = true;
        }
    }

    // 2. 3-Button Circular Icon-Only Forearm Control Strip (Symmetric L & R; Settings ALWAYS at farthest elbow end!)
    bool ui_consumed_hand[2]{false, false};
    constexpr float kWristRayMaxDist = 0.30f;

    for (int h = 0; h < 2; ++h) {
        const bool hand_pose_ok = in.hand[h].aim_valid || in.hand[h].grip_valid;
        if (!in.head_valid || !in.hand[h].active || !hand_pose_ok) {
            wrist_visible_[h] = false;
            continue;
        }
        const XrPoseData& anchor_pose = in.hand[h].aim_valid ? in.hand[h].aim_pose : in.hand[h].grip_pose;
        const XrPoseData wp = ComputeWristPanelPose(anchor_pose, h == 1);
        last_wrist_pose_[h] = wp;
        wrist_visible_[h] = ComputeWristPanelVisibility(wp, in.head_pose, wrist_visible_[h]);
        if (!wrist_visible_[h])
            continue;

        // Left forearm (h==0): u=0 is farthest elbow end, u=1 is nearest wrist -> [Settings] [Lock] [Game]
        // Right forearm (h==1): u=0 is nearest wrist, u=1 is farthest elbow end -> [Game] [Lock] [Settings]
        const bool detach_disabled = (mode_ == VrInteractMode::ViewControl);
        auto make_circle = [](int id, UiIconKind icon, float cx, bool active, bool disabled) {
            UiWidgetSpec w{};
            w.id = id;
            w.kind = UiWidgetKind::CircleIcon;
            w.icon = icon;
            constexpr float kRx = 0.145f; // Circle radius in normalized strip coords (3:1 aspect -> 0.145*3 ~ 0.435)
            constexpr float kRy = 0.435f;
            w.x0 = cx - kRx;
            w.x1 = cx + kRx;
            w.y0 = 0.5f - kRy;
            w.y1 = 0.5f + kRy;
            w.active = active;
            w.disabled = disabled;
            return w;
        };

        const float cx_near = (h == 0) ? 0.83f : 0.17f;
        const float cx_mid = 0.50f;
        const float cx_far = (h == 0) ? 0.17f : 0.83f;

        std::vector<UiWidgetSpec> widgets = {
            make_circle(kWristGamePanel, UiIconKind::Gamepad, cx_near, mode_ == VrInteractMode::GameControl, false),
            make_circle(kWristDetachLock, panel_detached_ ? UiIconKind::LockClosed : UiIconKind::LockOpen, cx_mid,
                        !detach_disabled && panel_detached_, detach_disabled),
            make_circle(kWristSettings, UiIconKind::Gear, cx_far, mode_ == VrInteractMode::VrSettings, false),
        };

        const int op = 1 - h;
        int hovered = 0;
        float hit_u = 0.0f, hit_v = 0.0f, hit_d = 0.0f;
        bool has_hit = false;
        if (ray_ok[op] &&
            IntersectRayQuad(ray_o[op], ray_d[op], wp, kWristStripW, kWristStripH, hit_u, hit_v, hit_d,
                             kWristRayMaxDist)) {
            has_hit = true;
            ui_consumed_hand[op] = true;
            out.rays[op] = {true, ray_o[op], ray_o[op] + ray_d[op] * hit_d, true, {0.35f, 0.95f, 1.0f, 0.92f}};
            for (const auto& w : widgets) {
                if (HitTestWidget(w, hit_u, hit_v, true)) {
                    hovered = w.id;
                    break;
                }
            }
            if (hovered != 0 && trig_click[op]) {
                out.haptic_hand = op;
                out.haptic_amp = 0.55f;
                rearm_gp_trig_[op] = true;
                rearm_mouse_trig_[op] = true;
                active_slider_id_ = 0;
                active_slider_hand_ = -1;

                auto toggle_mode = [&](VrInteractMode target_mode) {
                    if (mode_ == target_mode) {
                        mode_ = VrInteractMode::ViewControl;
                        panel_detached_ = false;
                    } else {
                        const bool was_hidden = (mode_ == VrInteractMode::ViewControl);
                        mode_ = target_mode;
                        ResetGripDrag();
                        if (was_hidden || !panel_detached_) {
                            if (panel_hand_ != h || was_hidden) {
                                panel_hand_ = h;
                                panel_pose_valid_ = false;
                            }
                        }
                    }
                };

                if (hovered == kWristGamePanel) {
                    toggle_mode(VrInteractMode::GameControl);
                } else if (hovered == kWristSettings) {
                    toggle_mode(VrInteractMode::VrSettings);
                } else if (hovered == kWristDetachLock && mode_ != VrInteractMode::ViewControl) {
                    panel_detached_ = !panel_detached_;
                }

                const std::uint32_t new_hand = static_cast<std::uint32_t>(panel_hand_ == 1 ? 1 : 0);
                if (io_cfg.default_interact_mode != mode_ || io_cfg.default_panel_hand != new_hand) {
                    io_cfg.default_interact_mode = mode_;
                    io_cfg.default_panel_hand = new_hand;
                    out.settings_mutated = true;
                }

                // Refresh button states immediately after click
                const bool post_detach_disabled = (mode_ == VrInteractMode::ViewControl);
                widgets[0].active = (mode_ == VrInteractMode::GameControl);
                widgets[1].icon = panel_detached_ ? UiIconKind::LockClosed : UiIconKind::LockOpen;
                widgets[1].active = (!post_detach_disabled && panel_detached_);
                widgets[1].disabled = post_detach_disabled;
                widgets[2].active = (mode_ == VrInteractMode::VrSettings);
            }
        }

        UiPanelViewModel& vm = out.wrist_vm[h];
        vm.visible = true;
        vm.kind = UiPanelKind::WristStrip;
        vm.pose = wp;
        vm.width_m = kWristStripW;
        vm.height_m = kWristStripH;
        vm.widgets = std::move(widgets);
        vm.hovered_id = hovered;
        vm.reticle_active = has_hit;
        vm.reticle_u = hit_u;
        vm.reticle_v = hit_v;
    }

    // Re-evaluate pose immediately if mode/hand changed on wrist click
    if (mode_ != VrInteractMode::ViewControl && !panel_pose_valid_) {
        const int hold_h = (panel_hand_ == 1) ? 1 : 0;
        if (in.hand[hold_h].active && (in.hand[hold_h].aim_valid || in.hand[hold_h].grip_valid)) {
            const XrPoseData& anchor_pose =
                in.hand[hold_h].aim_valid ? in.hand[hold_h].aim_pose : in.hand[hold_h].grip_pose;
            panel_pose_ = ComputeHandheldTabletPose(anchor_pose, hold_h == 1);
            panel_pose_valid_ = true;
        } else if (in.head_valid) {
            panel_pose_ = ComputeFloatingPanelPose(in.head_pose, 0.85f, -0.05f);
            panel_pose_valid_ = true;
        }
    }

    // 3. Unified Modern 4-Tab Settings Panel (1280x760 Direct2D canvas)
    if (mode_ == VrInteractMode::VrSettings && panel_pose_valid_) {
        out.suppress_gamepad = true;
        std::vector<UiWidgetSpec> widgets;

        auto add_card = [&](float x0, float y0, float x1, float y1, const wchar_t* title, const wchar_t* desc = L"") {
            UiWidgetSpec c{};
            c.kind = UiWidgetKind::SectionCard;
            c.x0 = x0; c.y0 = y0; c.x1 = x1; c.y1 = y1;
            c.label = title;
            c.sublabel = desc;
            widgets.push_back(std::move(c));
        };
        auto add_label = [&](float x0, float y0, float x1, float y1, const wchar_t* text, const wchar_t* sub = L"") {
            UiWidgetSpec l{};
            l.kind = UiWidgetKind::Label;
            l.x0 = x0; l.y0 = y0; l.x1 = x1; l.y1 = y1;
            l.label = text;
            l.sublabel = sub;
            widgets.push_back(std::move(l));
        };
        auto add_pill = [&](float x0, float y0, float x1, float y1, std::wstring text, bool active, bool accent = false) {
            UiWidgetSpec p{};
            p.kind = UiWidgetKind::StatusPill;
            p.x0 = x0; p.y0 = y0; p.x1 = x1; p.y1 = y1;
            p.label = std::move(text);
            p.active = active;
            p.accent = accent;
            widgets.push_back(std::move(p));
        };
        auto add_nav = [&](int id, UiIconKind icon, int row, const wchar_t* label, bool active) {
            UiWidgetSpec t{};
            t.id = id;
            t.kind = UiWidgetKind::NavTab;
            t.icon = icon;
            const float y0 = 0.145f + static_cast<float>(row) * 0.112f;
            t.x0 = 0.020f; t.y0 = y0; t.x1 = 0.215f; t.y1 = y0 + 0.092f;
            t.label = label;
            t.active = active;
            widgets.push_back(std::move(t));
        };
        auto add_btn = [&](int id, float x0, float y0, float x1, float y1, std::wstring label, bool active,
                           bool accent = false, bool disabled = false) {
            UiWidgetSpec b{};
            b.id = id;
            b.kind = UiWidgetKind::Button;
            b.x0 = x0; b.y0 = y0; b.x1 = x1; b.y1 = y1;
            b.label = std::move(label);
            b.active = active;
            b.accent = accent;
            b.disabled = disabled;
            widgets.push_back(std::move(b));
        };
        auto add_seg = [&](int id, float x0, float y0, float x1, float y1, const wchar_t* label, bool active,
                           bool disabled = false) {
            UiWidgetSpec s{};
            s.id = id;
            s.kind = UiWidgetKind::SegmentItem;
            s.x0 = x0; s.y0 = y0; s.x1 = x1; s.y1 = y1;
            s.label = label;
            s.active = active;
            s.disabled = disabled;
            widgets.push_back(std::move(s));
        };
        auto add_toggle = [&](int id, float x0, float y0, float x1, float y1, const wchar_t* label,
                              const wchar_t* sub, bool on, bool disabled = false) {
            UiWidgetSpec t{};
            t.id = id;
            t.kind = UiWidgetKind::ToggleSwitch;
            t.x0 = x0; t.y0 = y0; t.x1 = x1; t.y1 = y1;
            t.label = label;
            t.sublabel = sub;
            t.value_text = on ? Tr(UiStr::StateOn, lang) : Tr(UiStr::StateOff, lang);
            t.active = on;
            t.disabled = disabled;
            widgets.push_back(std::move(t));
        };
        auto add_slider = [&](int id, float x0, float y0, float x1, float y1, const wchar_t* label,
                              std::wstring val_text, float norm_t, bool disabled = false) {
            UiWidgetSpec s{};
            s.id = id;
            s.kind = UiWidgetKind::Slider;
            s.x0 = x0; s.y0 = y0; s.x1 = x1; s.y1 = y1;
            s.label = label;
            s.value_text = std::move(val_text);
            s.slider_t = std::clamp(norm_t, 0.0f, 1.0f);
            s.disabled = disabled;
            widgets.push_back(std::move(s));
        };

        auto build_settings_ui = [&]() {
            widgets.clear();
            const UiLanguage cur_lang =
                ResolveEffectiveLanguage(io_cfg.language, in.game_connected ? in.game.game_language : 0u);

            // Header status pills (right-aligned along top bar y: [0.025, 0.088])
            std::uint32_t tw = 0, th = 0;
            ComputeVrTierResolution(in.rec_w, in.rec_h, io_cfg.vr_res_tier_scale, tw, th, 256u, 10240u, 10240u);
            const float shown_scale =
                (in.game_connected && in.game.vr_rendering_active && in.game.effective_world_scale > 0.05f)
                    ? in.game.effective_world_scale
                    : io_cfg.world_scale;

            add_pill(0.240f, 0.026f, 0.425f, 0.086f,
                     in.game_connected ? Tr(UiStr::StatusConnected, cur_lang) : Tr(UiStr::StatusStandby, cur_lang),
                     in.game_connected);
            wchar_t res_pill[64]{};
            std::swprintf(res_pill, std::size(res_pill), L"%.2fx · %ux%u",
                          static_cast<double>(io_cfg.vr_res_tier_scale), tw, th);
            add_pill(0.438f, 0.026f, 0.655f, 0.086f, res_pill, false);
            wchar_t scale_pill[64]{};
            std::swprintf(scale_pill, std::size(scale_pill), L"%s %.2fx",
                          Tr(UiStr::StatusScaleLabel, cur_lang), static_cast<double>(shown_scale));
            add_pill(0.668f, 0.026f, 0.805f, 0.086f, scale_pill, false);
            if (io_cfg.fp_enabled) {
                const bool fp_live = (in.game_connected && in.game.fp_active != 0u);
                add_pill(0.818f, 0.026f, 0.980f, 0.086f,
                         fp_live ? Tr(UiStr::StatusFpActive, cur_lang) : Tr(UiStr::StatusFpStandby, cur_lang),
                         fp_live, !fp_live);
            } else {
                add_pill(0.818f, 0.026f, 0.980f, 0.086f, AnchorModeName(io_cfg.anchor_mode, cur_lang), true);
            }

            // Left Navigation Sidebar
            add_nav(kTabCamera, UiIconKind::TabCamera, 0, Tr(UiStr::TabCamera, cur_lang), active_tab_ == 0);
            add_nav(kTabDisplay, UiIconKind::TabDisplay, 1, Tr(UiStr::TabDisplay, cur_lang), active_tab_ == 1);
            add_nav(kTabControls, UiIconKind::TabControls, 2, Tr(UiStr::TabControls, cur_lang), active_tab_ == 2);
            add_nav(kTabSystem, UiIconKind::TabSystem, 3, Tr(UiStr::TabSystem, cur_lang), active_tab_ == 3);

            // Content Area: x in [0.235, 0.980], y in [0.135, 0.965]
            if (active_tab_ == 0) {
                // Card 1: General Camera Mode + Recenter / Reset
                add_card(0.235f, 0.135f, 0.980f, 0.435f, Tr(UiStr::SecGeneralCamera, cur_lang),
                         Tr(UiStr::DescGeneralCamera, cur_lang));
                add_seg(kAnchorFull, 0.255f, 0.250f, 0.488f, 0.322f, Tr(UiStr::ModeFollow, cur_lang),
                        io_cfg.anchor_mode == AnchorMode::PosFullRot);
                add_seg(kAnchorYaw, 0.495f, 0.250f, 0.728f, 0.322f, Tr(UiStr::ModeHorizon, cur_lang),
                        io_cfg.anchor_mode == AnchorMode::PosYaw);
                add_seg(kAnchorFree, 0.735f, 0.250f, 0.960f, 0.322f, Tr(UiStr::ModeFree, cur_lang),
                        io_cfg.anchor_mode == AnchorMode::Free);
                add_btn(kBtnRecenter, 0.255f, 0.345f, 0.600f, 0.415f, Tr(UiStr::BtnRecenter, cur_lang), false, true);
                add_btn(kBtnResetOffset, 0.618f, 0.345f, 0.960f, 0.415f, Tr(UiStr::BtnResetOffset, cur_lang), false, false);

                // Card 2: Overworld First-Person (Decoupled Toggle + Sub-Options)
                add_card(0.235f, 0.455f, 0.980f, 0.965f, L"", L"");
                add_toggle(kToggleFpEnabled, 0.255f, 0.472f, 0.960f, 0.562f,
                           Tr(UiStr::SecOverworldFp, cur_lang), Tr(UiStr::DescOverworldFp, cur_lang),
                           io_cfg.fp_enabled);

                // 1P Tracking Style
                add_label(0.255f, 0.578f, 0.440f, 0.642f, Tr(UiStr::LblFpStyle, cur_lang));
                add_seg(kFpStyleHeadDriven, 0.445f, 0.578f, 0.614f, 0.642f, Tr(UiStr::FpStyleHeadDriven, cur_lang),
                        io_cfg.fp_sub_mode == FpSubMode::HeadDrivenEyeLocked);
                add_seg(kFpStyleFollowAnim, 0.620f, 0.578f, 0.788f, 0.642f, Tr(UiStr::FpStyleFollowAnim, cur_lang),
                        io_cfg.fp_sub_mode == FpSubMode::FollowHead6Dof);
                add_seg(kFpStyleFixedHeight, 0.794f, 0.578f, 0.960f, 0.642f, Tr(UiStr::FpStyleFixedHeight, cur_lang),
                        io_cfg.fp_sub_mode == FpSubMode::HeadDrivenFixedHeight);

                // 1P Head Visibility
                add_label(0.255f, 0.662f, 0.440f, 0.726f, Tr(UiStr::LblFpHeadHide, cur_lang));
                add_seg(kFpHideAuto, 0.445f, 0.662f, 0.614f, 0.726f, Tr(UiStr::FpHideAuto, cur_lang),
                        io_cfg.fp_head_hide_mode == FpHeadHideMode::Auto);
                add_seg(kFpHideFace, 0.620f, 0.662f, 0.788f, 0.726f, Tr(UiStr::FpHideFace, cur_lang),
                        io_cfg.fp_head_hide_mode == FpHeadHideMode::HideFace);
                add_seg(kFpHideHead, 0.794f, 0.662f, 0.960f, 0.726f, Tr(UiStr::FpHideHead, cur_lang),
                        io_cfg.fp_head_hide_mode == FpHeadHideMode::AlwaysHead);

                // Eye Forward & Eye Height Sliders
                const float fwd_t = (io_cfg.fp_eye_forward_m - kMinFpEyeForwardM) /
                                    std::max(1e-4f, kMaxFpEyeForwardM - kMinFpEyeForwardM);
                add_slider(kSliderFpEyeFwd, 0.255f, 0.752f, 0.960f, 0.838f, Tr(UiStr::LblFpEyeFwd, cur_lang),
                           FormatFloatW(L"%.1f cm", io_cfg.fp_eye_forward_m * 100.0f), fwd_t);
                const float up_t = (io_cfg.fp_eye_up_m - kMinFpEyeUpM) /
                                   std::max(1e-4f, kMaxFpEyeUpM - kMinFpEyeUpM);
                add_slider(kSliderFpEyeUp, 0.255f, 0.858f, 0.960f, 0.944f, Tr(UiStr::LblFpEyeUp, cur_lang),
                           FormatFloatW(L"%+.1f cm", io_cfg.fp_eye_up_m * 100.0f), up_t);

            } else if (active_tab_ == 1) {
                // Card 1: Render Resolution
                add_card(0.235f, 0.135f, 0.980f, 0.315f, Tr(UiStr::SecRenderRes, cur_lang),
                         Tr(UiStr::DescRenderRes, cur_lang));
                const int tier_idx = NearestTierIndex(io_cfg.vr_res_tier_scale);
                const int tier_max = static_cast<int>(std::size(kResolutionTierScales)) - 1;
                wchar_t res_val[64]{};
                std::swprintf(res_val, std::size(res_val), L"%.2fx (%ux%u)",
                              static_cast<double>(io_cfg.vr_res_tier_scale), tw, th);
                add_slider(kSliderResTier, 0.255f, 0.228f, 0.960f, 0.300f, L"", res_val,
                           static_cast<float>(tier_idx) / static_cast<float>(std::max(1, tier_max)));

                // Card 2: World Scale & Height
                add_card(0.235f, 0.335f, 0.980f, 0.615f, Tr(UiStr::SecWorldScale, cur_lang),
                         Tr(UiStr::DescWorldScale, cur_lang));
                const bool char_ready = (in.game_connected && in.game.has_character_height != 0u);
                add_btn(kBtnMatchCharHeight, 0.255f, 0.432f, 0.560f, 0.502f,
                        Tr(UiStr::BtnMatchCharHeight, cur_lang), false, true, !char_ready);
                add_toggle(kToggleEmbodiedScale, 0.580f, 0.432f, 0.960f, 0.502f,
                           Tr(UiStr::LblAutoFitChar, cur_lang),
                           char_ready ? Tr(UiStr::StatusCharDetected, cur_lang)
                                      : Tr(UiStr::StatusCharPending, cur_lang),
                           io_cfg.scale_mode == ScaleMode::FirstPersonEmbodied);
                const float scale_t = (shown_scale - kMinWorldScale) / std::max(1e-4f, kMaxWorldScale - kMinWorldScale);
                add_slider(kSliderWorldScale, 0.255f, 0.518f, 0.960f, 0.598f, Tr(UiStr::LblManualScale, cur_lang),
                           FormatFloatW(L"%.2fx", shown_scale), scale_t);

                // Card 3: Clarity & Comfort
                add_card(0.235f, 0.635f, 0.980f, 0.965f, Tr(UiStr::SecClarity, cur_lang));
                add_label(0.255f, 0.700f, 0.470f, 0.758f, Tr(UiStr::LblStereoAa, cur_lang));
                add_seg(kAaDualEyeTaa, 0.475f, 0.700f, 0.715f, 0.758f, Tr(UiStr::AaDualEyeTaa, cur_lang),
                        io_cfg.temporal_mode == TemporalMode::IsolatePerEye);
                add_seg(kAaCleanFxaa, 0.722f, 0.700f, 0.960f, 0.758f, Tr(UiStr::AaCleanFxaa, cur_lang),
                        io_cfg.temporal_mode == TemporalMode::SpatialOnly);

                add_toggle(kToggleCloseDither, 0.255f, 0.772f, 0.600f, 0.858f, Tr(UiStr::LblCloseFade, cur_lang),
                           Tr(UiStr::DescCloseFade, cur_lang), io_cfg.disable_close_dither);
                add_toggle(kToggleCapsuleAo, 0.618f, 0.772f, 0.960f, 0.858f, Tr(UiStr::LblContactShadow, cur_lang),
                           Tr(UiStr::DescContactShadow, cur_lang), io_cfg.disable_capsule_ao);

                add_label(0.255f, 0.875f, 0.700f, 0.950f, Tr(UiStr::LblNearCutoff, cur_lang),
                          Tr(UiStr::DescNearCutoff, cur_lang));
                add_btn(kNearDown, 0.715f, 0.880f, 0.775f, 0.944f, L"-", false);
                add_pill(0.782f, 0.880f, 0.893f, 0.944f,
                         FormatFloatW(L"%.0f cm", io_cfg.near_clip * 100.0f), false);
                add_btn(kNearUp, 0.900f, 0.880f, 0.960f, 0.944f, L"+", false);

            } else if (active_tab_ == 2) {
                // Card 1: Gamepad D-Pad Style
                add_card(0.235f, 0.135f, 0.980f, 0.340f, Tr(UiStr::SecGamepadLayout, cur_lang),
                         Tr(UiStr::DescGamepadLayout, cur_lang));
                add_seg(kGpThumbTilt, 0.255f, 0.248f, 0.488f, 0.318f, Tr(UiStr::GpThumbTilt, cur_lang),
                        io_cfg.gamepad_layout == GamepadLayout::ThumbTiltDpad);
                add_seg(kGpLeftGrip, 0.495f, 0.248f, 0.728f, 0.318f, Tr(UiStr::GpLeftGrip, cur_lang),
                        io_cfg.gamepad_layout == GamepadLayout::LeftGripDpad);
                add_seg(kGpMenuStick, 0.735f, 0.248f, 0.960f, 0.318f, Tr(UiStr::GpMenuStick, cur_lang),
                        io_cfg.gamepad_layout == GamepadLayout::StandardMenuDpad);

                // Card 2: Pointer, Deadzone, Haptics
                add_card(0.235f, 0.360f, 0.980f, 0.680f, Tr(UiStr::SecPointerClick, cur_lang));
                add_toggle(kToggleMouseAlwaysOn, 0.255f, 0.422f, 0.675f, 0.506f,
                           Tr(UiStr::LblMouseAlwaysOn, cur_lang), Tr(UiStr::DescMouseAlwaysOn, cur_lang),
                           io_cfg.mouse_always_on);
                add_toggle(kToggleHaptics, 0.692f, 0.422f, 0.960f, 0.506f,
                           Tr(UiStr::LblHaptics, cur_lang), L"", io_cfg.enable_haptics);
                add_slider(kSliderDragDeadzone, 0.255f, 0.525f, 0.960f, 0.618f,
                           Tr(UiStr::LblClickDeadzone, cur_lang),
                           FormatFloatW(L"%.0f mm", io_cfg.mouse_drag_deadzone_mm),
                           io_cfg.mouse_drag_deadzone_mm / 35.0f);
                add_label(0.255f, 0.620f, 0.960f, 0.665f, L"", Tr(UiStr::DescClickDeadzone, cur_lang));

                // Card 3: View Mode Speed & Cheat Sheet
                add_card(0.235f, 0.700f, 0.980f, 0.965f, Tr(UiStr::SecViewControls, cur_lang),
                         Tr(UiStr::DescViewCheatSheet, cur_lang));
                add_label(0.255f, 0.855f, 0.440f, 0.935f, Tr(UiStr::LblMoveSpeed, cur_lang));
                add_seg(kSpeedSlow, 0.445f, 0.858f, 0.614f, 0.935f, Tr(UiStr::SpeedSlow, cur_lang),
                        io_cfg.view_move_speed_tier == 0u);
                add_seg(kSpeedNormal, 0.620f, 0.858f, 0.788f, 0.935f, Tr(UiStr::SpeedNormal, cur_lang),
                        io_cfg.view_move_speed_tier == 1u);
                add_seg(kSpeedFast, 0.794f, 0.858f, 0.960f, 0.935f, Tr(UiStr::SpeedFast, cur_lang),
                        io_cfg.view_move_speed_tier == 2u);

            } else {
                // Tab 3: System & Language (All 13 official HSR languages + Auto)
                add_card(0.235f, 0.135f, 0.980f, 0.760f, Tr(UiStr::SecLanguage, cur_lang),
                         Tr(UiStr::DescLanguage, cur_lang));
                std::wstring auto_lbl = Tr(UiStr::LangAutoFollow, cur_lang);
                if (in.game_connected && in.game.game_language >= 1u &&
                    in.game.game_language < static_cast<std::uint32_t>(UiLanguage::Count)) {
                    auto_lbl += L" · ";
                    auto_lbl += LanguageNativeName(static_cast<UiLanguage>(in.game.game_language));
                }
                add_btn(kLangBase, 0.255f, 0.242f, 0.960f, 0.312f, std::move(auto_lbl),
                        io_cfg.language == UiLanguage::Auto);

                // 4 columns x 4 rows grid for 13 official languages (ZhCn=1 .. Vi=13)
                constexpr float kGridX0 = 0.255f;
                constexpr float kGridX1 = 0.960f;
                constexpr float kGridY0 = 0.330f;
                constexpr float kRowH = 0.088f;
                constexpr float kGapX = 0.012f;
                constexpr float kGapY = 0.014f;
                const float col_w = (kGridX1 - kGridX0 - kGapX * 3.0f) / 4.0f;
                for (std::uint32_t li = 1u; li < static_cast<std::uint32_t>(UiLanguage::Count); ++li) {
                    const int idx = static_cast<int>(li - 1u);
                    const int col = idx % 4;
                    const int row = idx / 4;
                    const float x0 = kGridX0 + static_cast<float>(col) * (col_w + kGapX);
                    const float y0 = kGridY0 + static_cast<float>(row) * (kRowH + kGapY);
                    const auto uilang = static_cast<UiLanguage>(li);
                    add_btn(kLangBase + static_cast<int>(li), x0, y0, x0 + col_w, y0 + kRowH,
                            LanguageNativeName(uilang), io_cfg.language == uilang);
                }

                // Card 2: Panel Hand Preference
                add_card(0.235f, 0.780f, 0.980f, 0.965f, Tr(UiStr::SecPanelPref, cur_lang));
                add_label(0.255f, 0.858f, 0.500f, 0.935f, Tr(UiStr::LblPanelHand, cur_lang));
                add_seg(kHandLeft, 0.515f, 0.858f, 0.734f, 0.935f, Tr(UiStr::HandLeft, cur_lang),
                        io_cfg.default_panel_hand == 0u);
                add_seg(kHandRight, 0.742f, 0.858f, 0.960f, 0.935f, Tr(UiStr::HandRight, cur_lang),
                        io_cfg.default_panel_hand == 1u);
            }
        };

        build_settings_ui();

        int hov_id = 0;
        float hu = 0.0f, hv = 0.0f, hd = 0.0f;
        bool has_hit = false;
        int hit_hand = -1;
        const float max_panel_dist = panel_detached_ ? 0.62f : 0.38f;
        const int order[2] = {panel_hand_ == 0 ? 1 : 0, panel_hand_};
        for (int idx = 0; idx < 2; ++idx) {
            const int h = order[idx];
            if (!panel_detached_ && h == panel_hand_)
                continue;
            if (ui_consumed_hand[h] || !ray_ok[h])
                continue;
            if (IntersectRayQuad(ray_o[h], ray_d[h], panel_pose_, kSettingsPanelWidthM, kSettingsPanelHeightM, hu, hv,
                                 hd, max_panel_dist)) {
                has_hit = true;
                hit_hand = h;
                ui_consumed_hand[h] = true;
                out.rays[h] = {true, ray_o[h], ray_o[h] + ray_d[h] * hd, true, {0.35f, 0.95f, 1.0f, 0.92f}};
                break;
            }
        }

        auto apply_slider_value = [&](int slider_id, const UiWidgetSpec& sw, float u_pos) {
            // Slider track occupies the right 62% of the slider widget if it has a label, or full width if label empty
            const float track_x0 = sw.label.empty() ? (sw.x0 + 0.015f) : (sw.x0 + (sw.x1 - sw.x0) * 0.34f);
            const float track_x1 = sw.x1 - 0.135f;
            const float t = std::clamp((u_pos - track_x0) / std::max(0.02f, track_x1 - track_x0), 0.0f, 1.0f);
            switch (slider_id) {
            case kSliderResTier: {
                const int max_i = static_cast<int>(std::size(kResolutionTierScales)) - 1;
                const int idx = std::clamp(static_cast<int>(std::lround(t * static_cast<float>(max_i))), 0, max_i);
                if (std::abs(io_cfg.vr_res_tier_scale - kResolutionTierScales[idx]) > 1e-4f) {
                    io_cfg.vr_res_tier_scale = kResolutionTierScales[idx];
                    out.settings_mutated = true;
                }
                break;
            }
            case kSliderWorldScale: {
                const float raw = kMinWorldScale + t * (kMaxWorldScale - kMinWorldScale);
                const float stepped = std::clamp(std::round(raw * 20.0f) * 0.05f, kMinWorldScale, kMaxWorldScale);
                if (std::abs(io_cfg.world_scale - stepped) > 1e-4f || io_cfg.scale_mode != ScaleMode::Manual) {
                    io_cfg.world_scale = stepped;
                    io_cfg.scale_mode = ScaleMode::Manual;
                    out.settings_mutated = true;
                }
                break;
            }
            case kSliderDragDeadzone: {
                const float stepped = std::clamp(std::round(t * 35.0f), 0.0f, 35.0f);
                if (std::abs(io_cfg.mouse_drag_deadzone_mm - stepped) > 1e-4f) {
                    io_cfg.mouse_drag_deadzone_mm = stepped;
                    out.settings_mutated = true;
                }
                break;
            }
            case kSliderFpEyeFwd: {
                const float raw = kMinFpEyeForwardM + t * (kMaxFpEyeForwardM - kMinFpEyeForwardM);
                const float stepped = std::clamp(std::round(raw * 200.0f) * 0.005f, kMinFpEyeForwardM, kMaxFpEyeForwardM);
                if (std::abs(io_cfg.fp_eye_forward_m - stepped) > 1e-4f) {
                    io_cfg.fp_eye_forward_m = stepped;
                    out.settings_mutated = true;
                }
                break;
            }
            case kSliderFpEyeUp: {
                const float raw = kMinFpEyeUpM + t * (kMaxFpEyeUpM - kMinFpEyeUpM);
                const float stepped = std::clamp(std::round(raw * 200.0f) * 0.005f, kMinFpEyeUpM, kMaxFpEyeUpM);
                if (std::abs(io_cfg.fp_eye_up_m - stepped) > 1e-4f) {
                    io_cfg.fp_eye_up_m = stepped;
                    out.settings_mutated = true;
                }
                break;
            }
            default:
                break;
            }
        };

        // Release active slider drag if trigger released or hand left panel
        if (active_slider_id_ != 0) {
            if (!has_hit || hit_hand != active_slider_hand_ || !trig_down[active_slider_hand_]) {
                active_slider_id_ = 0;
                active_slider_hand_ = -1;
            }
        }

        if (has_hit) {
            if (active_slider_id_ != 0) {
                hov_id = active_slider_id_;
                for (const auto& w : widgets) {
                    if (w.id == active_slider_id_) {
                        apply_slider_value(active_slider_id_, w, hu);
                        build_settings_ui();
                        break;
                    }
                }
            } else {
                const UiWidgetSpec* hov_widget = nullptr;
                for (const auto& w : widgets) {
                    if (HitTestWidget(w, hu, hv, false)) {
                        hov_id = w.id;
                        hov_widget = &w;
                        break;
                    }
                }
                if (hov_id != 0 && hov_widget && hit_hand >= 0 && trig_click[hit_hand]) {
                    out.haptic_hand = hit_hand;
                    out.haptic_amp = 0.50f;
                    rearm_gp_trig_[hit_hand] = true;

                    if (hov_widget->kind == UiWidgetKind::Slider) {
                        active_slider_id_ = hov_id;
                        active_slider_hand_ = hit_hand;
                        apply_slider_value(hov_id, *hov_widget, hu);
                    } else if (hov_id >= kLangBase &&
                               hov_id < kLangBase + static_cast<int>(UiLanguage::Count)) {
                        io_cfg.language = static_cast<UiLanguage>(hov_id - kLangBase);
                        out.settings_mutated = true;
                    } else {
                        switch (hov_id) {
                        case kTabCamera: active_tab_ = 0; break;
                        case kTabDisplay: active_tab_ = 1; break;
                        case kTabControls: active_tab_ = 2; break;
                        case kTabSystem: active_tab_ = 3; break;

                        case kAnchorFull:
                            io_cfg.anchor_mode = AnchorMode::PosFullRot;
                            out.settings_mutated = true;
                            break;
                        case kAnchorYaw:
                            io_cfg.anchor_mode = AnchorMode::PosYaw;
                            out.settings_mutated = true;
                            break;
                        case kAnchorFree:
                            io_cfg.anchor_mode = AnchorMode::Free;
                            vr_cam_offset_[0] = vr_cam_offset_[1] = vr_cam_offset_[2] = 0.0f;
                            vr_cam_yaw_offset_ = 0.0f;
                            out.settings_mutated = true;
                            break;
                        case kBtnRecenter:
                            RequestRecenterMode();
                            break;
                        case kBtnResetOffset:
                            ++io_free_reset_counter;
                            vr_cam_offset_[0] = vr_cam_offset_[1] = vr_cam_offset_[2] = 0.0f;
                            vr_cam_yaw_offset_ = 0.0f;
                            ShowToast(Tr(UiStr::ToastOffsetReset, lang), in.now_ms, 1500u);
                            break;
                        case kToggleFpEnabled:
                            io_cfg.fp_enabled = !io_cfg.fp_enabled;
                            if (io_cfg.fp_enabled) {
                                vr_cam_offset_[0] = vr_cam_offset_[1] = vr_cam_offset_[2] = 0.0f;
                                vr_cam_yaw_offset_ = 0.0f;
                            }
                            out.settings_mutated = true;
                            break;
                        case kFpStyleHeadDriven:
                            io_cfg.fp_sub_mode = FpSubMode::HeadDrivenEyeLocked;
                            out.settings_mutated = true;
                            break;
                        case kFpStyleFollowAnim:
                            io_cfg.fp_sub_mode = FpSubMode::FollowHead6Dof;
                            out.settings_mutated = true;
                            break;
                        case kFpStyleFixedHeight:
                            io_cfg.fp_sub_mode = FpSubMode::HeadDrivenFixedHeight;
                            out.settings_mutated = true;
                            break;
                        case kFpHideAuto:
                            io_cfg.fp_head_hide_mode = FpHeadHideMode::Auto;
                            out.settings_mutated = true;
                            break;
                        case kFpHideFace:
                            io_cfg.fp_head_hide_mode = FpHeadHideMode::HideFace;
                            out.settings_mutated = true;
                            break;
                        case kFpHideHead:
                            io_cfg.fp_head_hide_mode = FpHeadHideMode::AlwaysHead;
                            out.settings_mutated = true;
                            break;

                        case kBtnMatchCharHeight:
                            if (in.game_connected &&
                                TryMatchCharacterHeightScale(in.game.has_character_height != 0u,
                                                             in.game.character_eye_height_m,
                                                             in.stage_floor_valid, in.stage_eye_height_m,
                                                             io_cfg.user_eye_height_m, io_cfg.user_height_calibrated,
                                                             io_cfg.world_scale)) {
                                if (io_cfg.scale_mode != ScaleMode::FirstPersonEmbodied)
                                    io_cfg.scale_mode = ScaleMode::AutoCharacterOnce;
                                out.settings_mutated = true;
                            }
                            break;
                        case kToggleEmbodiedScale:
                            if (io_cfg.scale_mode == ScaleMode::FirstPersonEmbodied) {
                                if (in.game_connected && in.game.vr_rendering_active &&
                                    in.game.effective_world_scale > 0.05f) {
                                    io_cfg.world_scale =
                                        std::clamp(in.game.effective_world_scale, kMinWorldScale, kMaxWorldScale);
                                }
                                io_cfg.scale_mode = ScaleMode::Manual;
                            } else {
                                (void)TryCapturePhysicalEyeHeight(in.stage_floor_valid, in.stage_eye_height_m,
                                                                  io_cfg.user_eye_height_m,
                                                                  io_cfg.user_height_calibrated);
                                if (in.game_connected) {
                                    (void)TryMatchCharacterHeightScale(
                                        in.game.has_character_height != 0u, in.game.character_eye_height_m,
                                        in.stage_floor_valid, in.stage_eye_height_m, io_cfg.user_eye_height_m,
                                        io_cfg.user_height_calibrated, io_cfg.world_scale);
                                }
                                io_cfg.scale_mode = ScaleMode::FirstPersonEmbodied;
                            }
                            out.settings_mutated = true;
                            break;
                        case kAaDualEyeTaa:
                            io_cfg.temporal_mode = TemporalMode::IsolatePerEye;
                            out.settings_mutated = true;
                            break;
                        case kAaCleanFxaa:
                            io_cfg.temporal_mode = TemporalMode::SpatialOnly;
                            out.settings_mutated = true;
                            break;
                        case kToggleCloseDither:
                            io_cfg.disable_close_dither = !io_cfg.disable_close_dither;
                            out.settings_mutated = true;
                            break;
                        case kToggleCapsuleAo:
                            io_cfg.disable_capsule_ao = !io_cfg.disable_capsule_ao;
                            out.settings_mutated = true;
                            break;
                        case kNearDown: {
                            const int i = std::max(0, NearestNearClipIndex(io_cfg.near_clip) - 1);
                            io_cfg.near_clip = kNearClipChoices[i];
                            out.settings_mutated = true;
                            break;
                        }
                        case kNearUp: {
                            const int i = std::min(static_cast<int>(std::size(kNearClipChoices)) - 1,
                                                   NearestNearClipIndex(io_cfg.near_clip) + 1);
                            io_cfg.near_clip = kNearClipChoices[i];
                            out.settings_mutated = true;
                            break;
                        }

                        case kGpThumbTilt:
                            io_cfg.gamepad_layout = GamepadLayout::ThumbTiltDpad;
                            out.settings_mutated = true;
                            break;
                        case kGpLeftGrip:
                            io_cfg.gamepad_layout = GamepadLayout::LeftGripDpad;
                            out.settings_mutated = true;
                            break;
                        case kGpMenuStick:
                            io_cfg.gamepad_layout = GamepadLayout::StandardMenuDpad;
                            out.settings_mutated = true;
                            break;
                        case kToggleMouseAlwaysOn:
                            io_cfg.mouse_always_on = !io_cfg.mouse_always_on;
                            out.settings_mutated = true;
                            break;
                        case kToggleHaptics:
                            io_cfg.enable_haptics = !io_cfg.enable_haptics;
                            out.settings_mutated = true;
                            break;
                        case kSpeedSlow:
                            io_cfg.view_move_speed_tier = 0u;
                            out.settings_mutated = true;
                            break;
                        case kSpeedNormal:
                            io_cfg.view_move_speed_tier = 1u;
                            out.settings_mutated = true;
                            break;
                        case kSpeedFast:
                            io_cfg.view_move_speed_tier = 2u;
                            out.settings_mutated = true;
                            break;

                        case kHandLeft:
                            io_cfg.default_panel_hand = 0u;
                            panel_hand_ = 0;
                            if (!panel_detached_)
                                panel_pose_valid_ = false;
                            out.settings_mutated = true;
                            break;
                        case kHandRight:
                            io_cfg.default_panel_hand = 1u;
                            panel_hand_ = 1;
                            if (!panel_detached_)
                                panel_pose_valid_ = false;
                            out.settings_mutated = true;
                            break;
                        default:
                            break;
                        }
                    }
                    if (!recenter_pending_)
                        build_settings_ui();
                }
            }
        }

        if (!recenter_pending_) {
            const UiLanguage eff_after =
                ResolveEffectiveLanguage(io_cfg.language, in.game_connected ? in.game.game_language : 0u);
            out.effective_language = eff_after;
            out.shared_panel_vm.visible = true;
            out.shared_panel_vm.kind = UiPanelKind::SettingsPanel;
            out.shared_panel_vm.pose = panel_pose_;
            out.shared_panel_vm.width_m = kSettingsPanelWidthM;
            out.shared_panel_vm.height_m = kSettingsPanelHeightM;
            out.shared_panel_vm.title = Tr(UiStr::AppTitle, eff_after);
            out.shared_panel_vm.widgets = std::move(widgets);
            out.shared_panel_vm.hovered_id = hov_id;
            out.shared_panel_vm.pressed_id = active_slider_id_;
            out.shared_panel_vm.reticle_active = has_hit;
            out.shared_panel_vm.reticle_u = hu;
            out.shared_panel_vm.reticle_v = hv;
        }
    } else {
        active_slider_id_ = 0;
        active_slider_hand_ = -1;
    }

    // 4. No-Panel State (ViewControl) = Full VR Camera Manipulation!
    if (mode_ == VrInteractMode::ViewControl && !recenter_pending_) {
        out.suppress_gamepad = true;
        const bool fp_live_now =
            (io_cfg.fp_enabled && in.game_connected && in.game.fp_active != 0u);

        // Function buttons (4A): A/X cycles general camera mode; B/Y toggles Overworld 1P ON/OFF
        if ((primary_click[0] && !ui_consumed_hand[0]) || (primary_click[1] && !ui_consumed_hand[1])) {
            const std::uint32_t next_m = (static_cast<std::uint32_t>(io_cfg.anchor_mode) + 1u) % 3u;
            io_cfg.anchor_mode = static_cast<AnchorMode>(next_m);
            if (io_cfg.anchor_mode == AnchorMode::Free) {
                vr_cam_offset_[0] = vr_cam_offset_[1] = vr_cam_offset_[2] = 0.0f;
                vr_cam_yaw_offset_ = 0.0f;
            }
            ResetGripDrag();
            out.settings_mutated = true;
            out.haptic_hand = primary_click[1] ? 1 : 0;
            out.haptic_amp = 0.45f;
            ShowToast(std::wstring(Tr(UiStr::ToastModePrefix, lang)) + AnchorModeName(io_cfg.anchor_mode, lang),
                      in.now_ms, 1800u);
        }
        if ((secondary_click[0] && !ui_consumed_hand[0]) || (secondary_click[1] && !ui_consumed_hand[1])) {
            io_cfg.fp_enabled = !io_cfg.fp_enabled;
            if (io_cfg.fp_enabled) {
                vr_cam_offset_[0] = vr_cam_offset_[1] = vr_cam_offset_[2] = 0.0f;
                vr_cam_yaw_offset_ = 0.0f;
            }
            ResetGripDrag();
            out.settings_mutated = true;
            out.haptic_hand = secondary_click[1] ? 1 : 0;
            out.haptic_amp = 0.45f;
            ShowToast(io_cfg.fp_enabled ? Tr(UiStr::ToastFpOn, lang) : Tr(UiStr::ToastFpOff, lang), in.now_ms, 1800u);
        }

        // L3 short click cycles movement speed tier (0.5x / 1.5x / 4.0x)
        if (stick_click_edge[0] && !in.hand[1].stick_click) {
            io_cfg.view_move_speed_tier = (io_cfg.view_move_speed_tier + 1u) % 3u;
            out.settings_mutated = true;
            out.haptic_hand = 0;
            out.haptic_amp = 0.40f;
            ShowToast(std::wstring(Tr(UiStr::ToastSpeedPrefix, lang)) +
                          SpeedTierName(io_cfg.view_move_speed_tier, lang),
                      in.now_ms, 1600u);
        }

        // R3 short click resets camera offset & yaw (and snaps Free anchor back to native camera)
        if (stick_click_edge[1] && !in.hand[0].stick_click) {
            vr_cam_offset_[0] = vr_cam_offset_[1] = vr_cam_offset_[2] = 0.0f;
            vr_cam_yaw_offset_ = 0.0f;
            ++io_free_reset_counter;
            ResetGripDrag();
            out.haptic_hand = 1;
            out.haptic_amp = 0.50f;
            ShowToast(Tr(UiStr::ToastOffsetReset, lang), in.now_ms, 1600u);
        }

        if (!fp_live_now) {
            const float eff_scale =
                (in.game_connected && in.game.vr_rendering_active && in.game.effective_world_scale > 0.05f)
                    ? in.game.effective_world_scale
                    : std::clamp(io_cfg.world_scale, kMinWorldScale, kMaxWorldScale);
            const float inv_scale = 1.0f / std::max(eff_scale, 0.05f);

            // Grip Pull-World ONLY (press grip on either hand to anchor controller & world offset, drag 1:1)
            auto hand_pos_xr = [&](int h, Vec3& out_p) -> bool {
                if (!in.hand[h].active)
                    return false;
                if (in.hand[h].grip_valid) {
                    out_p = Vec3{in.hand[h].grip_pose.pos[0], in.hand[h].grip_pose.pos[1], in.hand[h].grip_pose.pos[2]};
                    return true;
                }
                if (in.hand[h].aim_valid) {
                    out_p = Vec3{in.hand[h].aim_pose.pos[0], in.hand[h].aim_pose.pos[1], in.hand[h].aim_pose.pos[2]};
                    return true;
                }
                return false;
            };

            if (grip_drag_hand_ >= 0) {
                Vec3 cur_p{};
                if (!grip_down[grip_drag_hand_] || !hand_pos_xr(grip_drag_hand_, cur_p)) {
                    ResetGripDrag();
                } else {
                    const Vec3 d_xr = cur_p - grip_anchor_hand_xr_;
                    // OpenXR RH (+X right, +Y up, -Z fwd) -> Unity LH (+X right, +Y up, +Z fwd)
                    const Vec3 d_unity{d_xr.x, d_xr.y, -d_xr.z};
                    const float yaw_rel = grip_anchor_yaw_ - recenter_yaw_rad_;
                    const Vec3 d_base = Rotate(QuatFromYawY(yaw_rel), d_unity) * inv_scale;
                    // Pull World: dragging hand pulls world with it => camera moves opposite to hand delta
                    vr_cam_offset_[0] = grip_anchor_cam_offset_[0] - d_base.x;
                    vr_cam_offset_[1] = grip_anchor_cam_offset_[1] - d_base.y;
                    vr_cam_offset_[2] = grip_anchor_cam_offset_[2] - d_base.z;
                }
            }
            if (grip_drag_hand_ < 0) {
                for (int h = 0; h < 2; ++h) {
                    Vec3 p{};
                    if (grip_down[h] && !ui_consumed_hand[h] && hand_pos_xr(h, p)) {
                        grip_drag_hand_ = h;
                        grip_anchor_hand_xr_ = p;
                        grip_anchor_cam_offset_[0] = vr_cam_offset_[0];
                        grip_anchor_cam_offset_[1] = vr_cam_offset_[1];
                        grip_anchor_cam_offset_[2] = vr_cam_offset_[2];
                        grip_anchor_yaw_ = vr_cam_yaw_offset_;
                        break;
                    }
                }
            }

            // Left stick horizontal move along gaze direction, Right stick yaw turn, LT/RT vertical height
            const float dt = std::clamp(in.dt_seconds, 0.0f, 0.10f);
            float lx = 0.0f, ly = 0.0f, rx = 0.0f, ry = 0.0f;
            if (in.hand[0].active)
                ApplyRadialDeadzone(in.hand[0].stick_x, in.hand[0].stick_y, 0.14f, lx, ly);
            if (in.hand[1].active)
                ApplyRadialDeadzone(in.hand[1].stick_x, in.hand[1].stick_y, 0.14f, rx, ry);

            const std::uint32_t tier = std::min(io_cfg.view_move_speed_tier, 2u);
            const float speed = kViewBaseMoveSpeedMps * kViewSpeedMultipliers[tier] * dt;
            const float yaw_speed = 1.6f * dt;
            vr_cam_yaw_offset_ += rx * yaw_speed;

            if (grip_drag_hand_ < 0) {
                const float move_yaw = vr_cam_yaw_offset_ + (cur_head_yaw_u - recenter_yaw_rad_);
                const float s = std::sin(move_yaw);
                const float c = std::cos(move_yaw);
                vr_cam_offset_[0] += (lx * c + ly * s) * speed;
                vr_cam_offset_[2] += (-lx * s + ly * c) * speed;
                const float up_down = (in.hand[1].active ? in.hand[1].trigger : 0.0f) -
                                      (in.hand[0].active ? in.hand[0].trigger : 0.0f);
                if (std::abs(up_down) > 0.15f && !ui_consumed_hand[0] && !ui_consumed_hand[1])
                    vr_cam_offset_[1] += up_down * speed;
            } else if (std::abs(rx) > 0.01f) {
                // Keep grip anchor coherent if user turns yaw while gripping
                Vec3 cur_p{};
                if (hand_pos_xr(grip_drag_hand_, cur_p)) {
                    grip_anchor_hand_xr_ = cur_p;
                    grip_anchor_cam_offset_[0] = vr_cam_offset_[0];
                    grip_anchor_cam_offset_[1] = vr_cam_offset_[1];
                    grip_anchor_cam_offset_[2] = vr_cam_offset_[2];
                    grip_anchor_yaw_ = vr_cam_yaw_offset_;
                }
            }
        } else {
            ResetGripDrag();
        }
    } else {
        ResetGripDrag();
    }

    // 5. Game Control Mode: Unified Panel displays Game HUD + Near-Range Native Mouse
    if (mode_ == VrInteractMode::GameControl && panel_pose_valid_ && !recenter_pending_) {
        out.show_game_hud = true;
        if (in.game_connected && in.hud_renderable && in.game.hud.ready != 0u) {
            const float crop_w = std::max(0.05f, in.game.hud.crop_u1 - in.game.hud.crop_u0);
            const float crop_h = std::max(0.05f, in.game.hud.crop_v1 - in.game.hud.crop_v0);
            const float aspect =
                (in.game.hud.height > 0)
                    ? ((static_cast<float>(in.game.hud.width) * crop_w) /
                       std::max(1.0f, static_cast<float>(in.game.hud.height) * crop_h))
                    : kSharedPanelAspect;
            const float hud_w = kSharedPanelWidthM;
            const float hud_h = hud_w / std::clamp(aspect, 0.5f, 2.5f);
            const float max_mouse_dist = panel_detached_ ? 0.50f : 0.28f;

            const int order[2] = {panel_hand_ == 0 ? 1 : 0, panel_hand_};
            for (int idx = 0; idx < 2; ++idx) {
                const int op = order[idx];
                if (!panel_detached_ && op == panel_hand_)
                    continue;
                if (ui_consumed_hand[op] || !ray_ok[op])
                    continue;
                if (!io_cfg.mouse_always_on && !in.hand[op].thumbrest_touch)
                    continue;
                float mu = 0.0f, mv = 0.0f, md = 0.0f;
                if (IntersectRayQuad(ray_o[op], ray_d[op], panel_pose_, hud_w, hud_h, mu, mv, md, max_mouse_dist)) {
                    out.near_mouse_active = true;
                    out.request_mouse_mode = true;
                    out.operating_hand = op;
                    out.suppress_gamepad = true;
                    out.rays[op] = {true, ray_o[op], ray_o[op] + ray_d[op] * md, true, {1.0f, 0.90f, 0.35f, 0.88f}};

                    const bool mouse_entered = (!mouse_active_prev_ || mouse_prev_hand_ != op);
                    const float trig = in.hand[op].trigger;
                    if (mouse_entered) {
                        if (trig > 0.55f)
                            rearm_mouse_trig_[op] = true;
                        if (in.hand[op].btn_secondary)
                            rearm_mouse_sec_[op] = true;
                        ResetPointerStabilizer(mu, mv, !rearm_mouse_trig_[op] && trig < 0.15f);
                    }
                    if (rearm_mouse_trig_[op] && trig < 0.20f)
                        rearm_mouse_trig_[op] = false;
                    if (rearm_mouse_sec_[op] && !in.hand[op].btn_secondary)
                        rearm_mouse_sec_[op] = false;

                    // 1. Isotropic 1-Euro adaptive low-pass filter
                    const float raw_u = std::clamp(mu, 0.0f, 1.0f);
                    const float raw_v = std::clamp(mv, 0.0f, 1.0f);
                    if (!ptr_filt_init_) {
                        ptr_filt_u_ = raw_u;
                        ptr_filt_v_ = raw_v;
                        ptr_filt_du_ = 0.0f;
                        ptr_filt_dv_ = 0.0f;
                        ptr_filt_init_ = true;
                    } else {
                        const float fdt = std::clamp(in.dt_seconds, 0.001f, 0.10f);
                        const float raw_du = (raw_u - ptr_filt_u_) / fdt;
                        const float raw_dv = (raw_v - ptr_filt_v_) / fdt;
                        const float a_d = OneEuroAlpha(fdt, 1.0f);
                        ptr_filt_du_ += a_d * (raw_du - ptr_filt_du_);
                        ptr_filt_dv_ += a_d * (raw_dv - ptr_filt_dv_);
                        const float speed_m_s = std::hypot(ptr_filt_du_ * hud_w, ptr_filt_dv_ * hud_h);
                        const float cutoff_hz = 3.0f + 180.0f * speed_m_s;
                        const float a_x = OneEuroAlpha(fdt, cutoff_hz);
                        ptr_filt_u_ += a_x * (raw_u - ptr_filt_u_);
                        ptr_filt_v_ += a_x * (raw_v - ptr_filt_v_);
                    }
                    const float filt_u = std::clamp(ptr_filt_u_, 0.0f, 1.0f);
                    const float filt_v = std::clamp(ptr_filt_v_, 0.0f, 1.0f);

                    // 2. Schmitt-trigger hysteresis for LMB
                    const bool prev_lbtn = mouse_lbtn_down_;
                    if (rearm_mouse_trig_[op]) {
                        mouse_lbtn_down_ = false;
                    } else if (!mouse_lbtn_down_) {
                        if (trig > 0.55f)
                            mouse_lbtn_down_ = true;
                    } else {
                        if (trig < 0.35f)
                            mouse_lbtn_down_ = false;
                    }
                    const bool lbtn = mouse_lbtn_down_;
                    const bool lbtn_pressed_edge = lbtn && !prev_lbtn;
                    const bool lbtn_released_edge = !lbtn && prev_lbtn;
                    const bool rbtn = !rearm_mouse_sec_[op] && in.hand[op].btn_secondary;

                    // 3. Pre-trigger aim anchor + click-pinning physical drag deadzone
                    const float deadzone_m = std::clamp(io_cfg.mouse_drag_deadzone_mm, 0.0f, 35.0f) * 0.001f;
                    auto panel_dist_m = [&](float u0, float v0, float u1, float v1) noexcept -> float {
                        return std::hypot((u0 - u1) * hud_w, (v0 - v1) * hud_h);
                    };

                    float emit_u = filt_u;
                    float emit_v = filt_v;
                    if (deadzone_m <= 1e-5f) {
                        pre_trig_active_ = false;
                        click_pinned_ = false;
                    } else {
                        const float pre_deadzone_m = std::min(deadzone_m, 0.008f);
                        const bool was_pinned = click_pinned_;

                        if (lbtn_pressed_edge) {
                            const bool pre_valid =
                                pre_trig_active_ &&
                                (in.now_ms >= pre_trig_start_ms_ && (in.now_ms - pre_trig_start_ms_) <= 180u) &&
                                (panel_dist_m(filt_u, filt_v, pre_trig_u_, pre_trig_v_) <= deadzone_m);
                            pin_anchor_u_ = pre_valid ? pre_trig_u_ : filt_u;
                            pin_anchor_v_ = pre_valid ? pre_trig_v_ : filt_v;
                            pre_trig_active_ = false;
                            click_pinned_ = true;
                        }

                        if (lbtn) {
                            if (click_pinned_ && panel_dist_m(filt_u, filt_v, pin_anchor_u_, pin_anchor_v_) > deadzone_m)
                                click_pinned_ = false;
                            if (click_pinned_) {
                                emit_u = pin_anchor_u_;
                                emit_v = pin_anchor_v_;
                            }
                        } else {
                            click_pinned_ = false;
                            if (lbtn_released_edge && was_pinned) {
                                emit_u = pin_anchor_u_;
                                emit_v = pin_anchor_v_;
                                pre_trig_active_ = false;
                                if (trig < 0.15f && !rearm_mouse_trig_[op])
                                    pre_trig_armed_ = true;
                            } else {
                                if (trig < 0.15f || rearm_mouse_trig_[op]) {
                                    pre_trig_armed_ = !rearm_mouse_trig_[op];
                                    pre_trig_active_ = false;
                                } else if (pre_trig_armed_) {
                                    pre_trig_armed_ = false;
                                    pre_trig_active_ = true;
                                    pre_trig_start_ms_ = in.now_ms;
                                    pre_trig_u_ = filt_u;
                                    pre_trig_v_ = filt_v;
                                }
                                if (pre_trig_active_) {
                                    const bool expired =
                                        (in.now_ms < pre_trig_start_ms_) || ((in.now_ms - pre_trig_start_ms_) > 150u);
                                    const bool moved_far =
                                        panel_dist_m(filt_u, filt_v, pre_trig_u_, pre_trig_v_) > pre_deadzone_m;
                                    if (expired || moved_far) {
                                        pre_trig_active_ = false;
                                    } else {
                                        emit_u = pre_trig_u_;
                                        emit_v = pre_trig_v_;
                                    }
                                }
                            }
                        }
                    }

                    out.mouse_u = std::clamp(emit_u, 0.0f, 1.0f);
                    out.mouse_v = std::clamp(emit_v, 0.0f, 1.0f);
                    out.mouse_buttons = (lbtn ? 1u : 0u) | (rbtn ? 2u : 0u);

                    const float sy = in.hand[op].stick_y;
                    if (std::abs(sy) > 0.45f) {
                        const std::uint64_t interval_ms = (std::abs(sy) > 0.85f) ? 85u : 150u;
                        if (in.now_ms >= last_scroll_ms_ + interval_ms) {
                            last_scroll_ms_ = in.now_ms;
                            mouse_scroll_step_ += (sy > 0.0f) ? 1 : -1;
                        }
                    }
                    out.mouse_scroll_step = mouse_scroll_step_;
                    out.mouse_seq = ++mouse_seq_;
                    break;
                }
            }
        }
    }

    // Track mouse entry/exit transitions for clean release-to-rearm handoff to Xbox gamepad
    if (mouse_active_prev_ && !out.near_mouse_active) {
        if (mouse_prev_hand_ >= 0 && mouse_prev_hand_ < 2) {
            if (in.hand[mouse_prev_hand_].trigger > 0.25f)
                rearm_gp_trig_[mouse_prev_hand_] = true;
            if (in.hand[mouse_prev_hand_].btn_secondary)
                rearm_gp_sec_[mouse_prev_hand_] = true;
        }
        ResetPointerStabilizer(0.5f, 0.5f, false);
    }
    mouse_active_prev_ = out.near_mouse_active;
    mouse_prev_hand_ = out.near_mouse_active ? out.operating_hand : -1;

    for (int h = 0; h < 2; ++h) {
        if (rearm_gp_trig_[h] && (!in.hand[h].active || in.hand[h].trigger < 0.20f))
            rearm_gp_trig_[h] = false;
        if (rearm_gp_sec_[h] && (!in.hand[h].active || !in.hand[h].btn_secondary))
            rearm_gp_sec_[h] = false;
        if (rearm_mouse_trig_[h] && (!in.hand[h].active || in.hand[h].trigger < 0.20f))
            rearm_mouse_trig_[h] = false;
        if (rearm_mouse_sec_[h] && (!in.hand[h].active || !in.hand[h].btn_secondary))
            rearm_mouse_sec_[h] = false;
        out.mask_gp_trig[h] = rearm_gp_trig_[h] || ui_consumed_hand[h];
        out.mask_gp_sec[h] = rearm_gp_sec_[h];
    }

    // Brief floating HUD toast (when not showing Recenter prompt)
    if (!toast_text_.empty() && in.now_ms < toast_until_ms_ && in.head_valid) {
        out.overlay_vm.visible = true;
        out.overlay_vm.kind = UiPanelKind::ToastPill;
        out.overlay_vm.pose = ComputeFloatingPanelPose(in.head_pose, 0.90f, 0.16f);
        out.overlay_vm.width_m = kToastCardW;
        out.overlay_vm.height_m = kToastCardH;
        out.overlay_vm.title = toast_text_;
    } else if (!toast_text_.empty() && in.now_ms >= toast_until_ms_) {
        toast_text_.clear();
    }

    out.mode = mode_;
    out.panel_detached = panel_detached_;
    out.hud_visible = (mode_ == VrInteractMode::GameControl);
    out.panel_pose_valid = panel_pose_valid_;
    out.panel_pose = panel_pose_;
    out.panel_width_m = (mode_ == VrInteractMode::VrSettings) ? kSettingsPanelWidthM : kSharedPanelWidthM;
    for (int i = 0; i < 3; ++i)
        out.vr_cam_offset[i] = vr_cam_offset_[i];
    out.vr_cam_yaw_offset = vr_cam_yaw_offset_;
    return out;
}

} // namespace hksr::vr
