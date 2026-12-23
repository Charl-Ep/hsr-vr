#include <hksr_vr/GamepadMapper.hpp>
#include <hksr_vr/SpatialUiMath.hpp>

#include <algorithm>
#include <cmath>

namespace hksr::vr {
namespace {

std::uint16_t StickToDpadMask(float x, float y, float threshold) noexcept {
    std::uint16_t mask = 0;
    if (y >= threshold)
        mask |= kXboxDpadUp;
    else if (y <= -threshold)
        mask |= kXboxDpadDown;
    if (x >= threshold)
        mask |= kXboxDpadRight;
    else if (x <= -threshold)
        mask |= kXboxDpadLeft;
    return mask;
}

std::uint16_t SanitizeOpposingDpadBits(std::uint16_t buttons) noexcept {
    if ((buttons & kXboxDpadUp) && (buttons & kXboxDpadDown))
        buttons &= static_cast<std::uint16_t>(~(kXboxDpadUp | kXboxDpadDown));
    if ((buttons & kXboxDpadLeft) && (buttons & kXboxDpadRight))
        buttons &= static_cast<std::uint16_t>(~(kXboxDpadLeft | kXboxDpadRight));
    return buttons;
}

bool UpdateHysteresis(bool current, float value, float press_th, float release_th) noexcept {
    if (current)
        return value >= release_th;
    return value >= press_th;
}

} // namespace

void ApplyRadialDeadzone(float in_x, float in_y, float deadzone, float& out_x, float& out_y) noexcept {
    if (!std::isfinite(in_x) || !std::isfinite(in_y)) {
        out_x = 0.0f;
        out_y = 0.0f;
        return;
    }
    const float dz = std::clamp(deadzone, 0.0f, 0.85f);
    const float len = std::sqrt(in_x * in_x + in_y * in_y);
    if (len <= dz || len <= 1e-6f) {
        out_x = 0.0f;
        out_y = 0.0f;
        return;
    }
    const float scaled = std::clamp((len - dz) / (1.0f - dz), 0.0f, 1.0f);
    const float factor = scaled / len;
    out_x = std::clamp(in_x * factor, -1.0f, 1.0f);
    out_y = std::clamp(in_y * factor, -1.0f, 1.0f);
}

std::int16_t FloatToThumbShort(float v) noexcept {
    if (!std::isfinite(v))
        return 0;
    const float clamped = std::clamp(v, -1.0f, 1.0f);
    if (clamped >= 0.0f) {
        const long iv = std::lround(clamped * 32767.0f);
        return static_cast<std::int16_t>(std::clamp(iv, 0L, 32767L));
    }
    const long iv = std::lround(clamped * 32768.0f);
    return static_cast<std::int16_t>(std::clamp(iv, -32768L, 0L));
}

std::uint8_t FloatToTriggerByte(float v, float deadzone) noexcept {
    if (!std::isfinite(v))
        return 0;
    const float dz = std::clamp(deadzone, 0.0f, 0.50f);
    if (v <= dz)
        return 0;
    const float scaled = std::clamp((v - dz) / (1.0f - dz), 0.0f, 1.0f);
    const long iv = std::lround(scaled * 255.0f);
    return static_cast<std::uint8_t>(std::clamp(iv, 0L, 255L));
}

void VrGamepadMapper::Reset() noexcept {
    left_grip_down_ = false;
    right_grip_down_ = false;
    prev_menu_down_ = false;
    menu_press_ms_ = 0;
    menu_used_for_dpad_ = false;
    menu_long_fired_ = false;
    start_pulse_until_ms_ = 0;
    chord_down_ = false;
    chord_press_ms_ = 0;
    chord_fired_ = false;
    chord_suppress_until_release_ = false;
    tilt_latched_hand_ = -1;
    tilt_base_quat_[0] = tilt_base_quat_[1] = tilt_base_quat_[2] = 0.0f;
    tilt_base_quat_[3] = 1.0f;
    prev_tilt_mask_ = 0;
}

GamepadMapOutput VrGamepadMapper::Update(const VrControllerSnapshot& in, const GamepadMapperConfig& cfg,
                                         std::uint64_t now_ms) noexcept {
    GamepadMapOutput out{};
    Xbox360Report& r = out.report;

    // Update grip hysteresis
    left_grip_down_ = UpdateHysteresis(left_grip_down_, in.left_active ? in.left_grip : 0.0f,
                                       cfg.grip_press_threshold, cfg.grip_release_threshold);
    right_grip_down_ = UpdateHysteresis(right_grip_down_, in.right_active ? in.right_grip : 0.0f,
                                        cfg.grip_press_threshold, cfg.grip_release_threshold);

    // Dual-thumbstick click chord (L3 + R3 held >= recenter_chord_ms) -> VR Recenter.
    // Once both sticks are pressed (or chord fires), keep suppressing L3/R3 until BOTH sticks are released
    // so staggered release never emits a spurious L3/R3 click!
    const bool left_click = in.left_active && in.left_stick_click;
    const bool right_click = in.right_active && in.right_stick_click;
    const bool both_sticks_clicked = left_click && right_click;
    if (both_sticks_clicked) {
        chord_suppress_until_release_ = true;
        if (!chord_down_) {
            chord_down_ = true;
            chord_press_ms_ = now_ms;
            chord_fired_ = false;
        } else if (!chord_fired_ && now_ms >= chord_press_ms_ && (now_ms - chord_press_ms_) >= cfg.recenter_chord_ms) {
            chord_fired_ = true;
            out.recenter_requested = true;
        }
    } else {
        chord_down_ = false;
        chord_fired_ = false;
        if (!left_click && !right_click)
            chord_suppress_until_release_ = false;
    }
    const bool suppress_stick_clicks = both_sticks_clicked || chord_suppress_until_release_;

    // Face buttons & triggers
    if (in.right_active) {
        if (in.btn_a)
            r.buttons |= kXboxA;
        if (in.btn_b)
            r.buttons |= kXboxB;
        r.right_trigger = FloatToTriggerByte(in.right_trigger, cfg.trigger_deadzone);
    }
    if (in.left_active) {
        if (in.btn_x)
            r.buttons |= kXboxX;
        if (in.btn_y)
            r.buttons |= kXboxY;
        r.left_trigger = FloatToTriggerByte(in.left_trigger, cfg.trigger_deadzone);
    }

    // Deadzoned sticks
    float lx = 0.0f, ly = 0.0f;
    float rx = 0.0f, ry = 0.0f;
    if (in.left_active)
        ApplyRadialDeadzone(in.left_stick_x, in.left_stick_y, cfg.stick_deadzone, lx, ly);
    if (in.right_active)
        ApplyRadialDeadzone(in.right_stick_x, in.right_stick_y, cfg.stick_deadzone, rx, ry);

    // Menu button state machine: short tap = Start pulse, long hold = Back,
    // Menu + Right Stick = D-Pad. Controller loss cancels pending Menu without firing Start!
    bool suppress_right_stick = false;
    bool suppress_left_stick = false;

    if (!in.left_active) {
        prev_menu_down_ = false;
        menu_used_for_dpad_ = false;
        menu_long_fired_ = false;
    } else {
        const bool menu_down = in.btn_menu;
        if (menu_down && !prev_menu_down_) {
            menu_press_ms_ = now_ms;
            menu_used_for_dpad_ = false;
            menu_long_fired_ = false;
        }

        if (menu_down) {
            if (cfg.layout == GamepadLayout::StandardMenuDpad || cfg.layout == GamepadLayout::ThumbTiltDpad) {
                const std::uint16_t dpad = StickToDpadMask(rx, ry, cfg.dpad_stick_threshold);
                if (dpad != 0) {
                    r.buttons |= dpad;
                    menu_used_for_dpad_ = true;
                    suppress_right_stick = true;
                } else if (menu_used_for_dpad_) {
                    suppress_right_stick = true;
                }
            }
            if (!menu_used_for_dpad_ && now_ms >= menu_press_ms_ && (now_ms - menu_press_ms_) >= cfg.menu_long_press_ms) {
                menu_long_fired_ = true;
                r.buttons |= kXboxBack;
            }
        } else if (prev_menu_down_) {
            if (!menu_used_for_dpad_ && !menu_long_fired_) {
                start_pulse_until_ms_ = now_ms + cfg.start_pulse_ms;
            }
            menu_used_for_dpad_ = false;
            menu_long_fired_ = false;
        }
        prev_menu_down_ = menu_down;
    }

    if (start_pulse_until_ms_ > 0 && now_ms < start_pulse_until_ms_) {
        r.buttons |= kXboxStart;
    }

    // Layout-specific shoulders, stick clicks, and D-Pad mapping
    if (cfg.layout == GamepadLayout::ThumbTiltDpad) {
        if (left_grip_down_)
            r.buttons |= kXboxLeftShoulder;
        if (right_grip_down_)
            r.buttons |= kXboxRightShoulder;
        if (!suppress_stick_clicks) {
            if (left_click)
                r.buttons |= kXboxLeftThumb;
            if (right_click)
                r.buttons |= kXboxRightThumb;
        }

        // Either controller on thumbrest (thumb NOT on thumbstick) turns wrist tilt into 4-way D-Pad.
        // Skip tilt D-pad while Menu+RightStick is explicitly driving D-pad to prevent conflicting sources.
        const bool left_rest = !menu_used_for_dpad_ && in.left_active && in.left_pose_valid &&
                               in.left_thumbrest_touch && !in.left_thumbstick_touch;
        const bool right_rest = !menu_used_for_dpad_ && in.right_active && in.right_pose_valid &&
                                in.right_thumbrest_touch && !in.right_thumbstick_touch;

        int active_hand = -1;
        if (tilt_latched_hand_ == 0 && left_rest)
            active_hand = 0;
        else if (tilt_latched_hand_ == 1 && right_rest)
            active_hand = 1;
        else if (left_rest)
            active_hand = 0;
        else if (right_rest)
            active_hand = 1;

        if (active_hand >= 0) {
            const float* cur_q = (active_hand == 0) ? in.left_grip_quat : in.right_grip_quat;
            if (tilt_latched_hand_ != active_hand) {
                tilt_latched_hand_ = active_hand;
                for (int i = 0; i < 4; ++i)
                    tilt_base_quat_[i] = cur_q[i];
                prev_tilt_mask_ = 0;
            }
            const Quat base_q{tilt_base_quat_[0], tilt_base_quat_[1], tilt_base_quat_[2], tilt_base_quat_[3]};
            const Quat cur{cur_q[0], cur_q[1], cur_q[2], cur_q[3]};
            const std::uint16_t mask = ComputeThumbTiltDpad(base_q, cur, prev_tilt_mask_,
                                                            cfg.tilt_dpad_press_deg, cfg.tilt_dpad_release_deg);
            out.tilt_dpad_active = true;
            out.tilt_dpad_hand = active_hand;
            if (mask != 0 && mask != prev_tilt_mask_)
                out.tilt_dpad_edge = true;
            prev_tilt_mask_ = mask;
            r.buttons |= mask;
        } else {
            tilt_latched_hand_ = -1;
            prev_tilt_mask_ = 0;
        }
    } else if (cfg.layout == GamepadLayout::StandardMenuDpad) {
        tilt_latched_hand_ = -1;
        prev_tilt_mask_ = 0;
        if (left_grip_down_)
            r.buttons |= kXboxLeftShoulder;
        if (right_grip_down_)
            r.buttons |= kXboxRightShoulder;
        if (!suppress_stick_clicks) {
            if (left_click)
                r.buttons |= kXboxLeftThumb;
            if (right_click)
                r.buttons |= kXboxRightThumb;
        }
    } else {
        // GamepadLayout::LeftGripDpad
        tilt_latched_hand_ = -1;
        prev_tilt_mask_ = 0;
        if (left_grip_down_) {
            suppress_left_stick = true;
            r.buttons |= StickToDpadMask(lx, ly, cfg.dpad_stick_threshold);
        }
        if (right_grip_down_)
            r.buttons |= kXboxRightShoulder;
        if (!suppress_stick_clicks) {
            if (left_click)
                r.buttons |= kXboxLeftShoulder;
            if (right_click)
                r.buttons |= kXboxRightThumb;
        }
    }

    r.buttons = SanitizeOpposingDpadBits(r.buttons);

    if (!suppress_left_stick) {
        r.thumb_lx = FloatToThumbShort(lx);
        r.thumb_ly = FloatToThumbShort(ly);
    }
    if (!suppress_right_stick) {
        r.thumb_rx = FloatToThumbShort(rx);
        r.thumb_ry = FloatToThumbShort(ry);
    }

    return out;
}

} // namespace hksr::vr
