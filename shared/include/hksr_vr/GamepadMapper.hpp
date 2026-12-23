#pragma once

#include <cstdint>

namespace hksr::vr {

enum class GamepadLayout : std::uint32_t {
    ThumbTiltDpad = 0,    // Recommended: 0 buttons stolen! Touch either thumbrest + tilt controller = 4-way D-Pad
    LeftGripDpad = 1,     // Fallback: Hold Left Grip + Left Stick = D-Pad; L3 = LB; Right Grip = RB
    StandardMenuDpad = 2, // Fallback: Grips = LB/RB; Hold Left Menu + Right Stick = D-Pad
};

// Matches XINPUT_GAMEPAD / XUSB_BUTTON bitmask bit-for-bit.
enum Xbox360Button : std::uint16_t {
    kXboxDpadUp = 0x0001,
    kXboxDpadDown = 0x0002,
    kXboxDpadLeft = 0x0004,
    kXboxDpadRight = 0x0008,
    kXboxStart = 0x0010,
    kXboxBack = 0x0020,
    kXboxLeftThumb = 0x0040,
    kXboxRightThumb = 0x0080,
    kXboxLeftShoulder = 0x0100,
    kXboxRightShoulder = 0x0200,
    kXboxA = 0x1000,
    kXboxB = 0x2000,
    kXboxX = 0x4000,
    kXboxY = 0x8000,
};

struct VrControllerSnapshot {
    bool left_active = false;
    bool right_active = false;

    float left_stick_x = 0.0f;
    float left_stick_y = 0.0f;
    bool left_stick_click = false;
    float left_trigger = 0.0f;
    float left_grip = 0.0f;
    bool btn_x = false;
    bool btn_y = false;
    bool btn_menu = false;
    bool left_thumbrest_touch = false;
    bool left_thumbstick_touch = false;
    float left_grip_quat[4]{0.0f, 0.0f, 0.0f, 1.0f};
    bool left_pose_valid = false;

    float right_stick_x = 0.0f;
    float right_stick_y = 0.0f;
    bool right_stick_click = false;
    float right_trigger = 0.0f;
    float right_grip = 0.0f;
    bool btn_a = false;
    bool btn_b = false;
    bool right_thumbrest_touch = false;
    bool right_thumbstick_touch = false;
    float right_grip_quat[4]{0.0f, 0.0f, 0.0f, 1.0f};
    bool right_pose_valid = false;
};

struct Xbox360Report {
    std::uint16_t buttons = 0;
    std::uint8_t left_trigger = 0;
    std::uint8_t right_trigger = 0;
    std::int16_t thumb_lx = 0;
    std::int16_t thumb_ly = 0;
    std::int16_t thumb_rx = 0;
    std::int16_t thumb_ry = 0;

    bool operator==(const Xbox360Report& o) const noexcept {
        return buttons == o.buttons && left_trigger == o.left_trigger && right_trigger == o.right_trigger &&
               thumb_lx == o.thumb_lx && thumb_ly == o.thumb_ly && thumb_rx == o.thumb_rx && thumb_ry == o.thumb_ry;
    }
    bool operator!=(const Xbox360Report& o) const noexcept { return !(*this == o); }
};

struct GamepadMapperConfig {
    GamepadLayout layout = GamepadLayout::ThumbTiltDpad;
    float stick_deadzone = 0.12f;
    float trigger_deadzone = 0.04f;
    float grip_press_threshold = 0.55f;
    float grip_release_threshold = 0.42f;
    float dpad_stick_threshold = 0.45f;
    float tilt_dpad_press_deg = 18.0f;
    float tilt_dpad_release_deg = 12.0f;
    std::uint64_t menu_long_press_ms = 450;
    std::uint64_t start_pulse_ms = 120;
    std::uint64_t recenter_chord_ms = 650;
};

struct GamepadMapOutput {
    Xbox360Report report{};
    bool recenter_requested = false;
    bool tilt_dpad_active = false;
    int tilt_dpad_hand = -1; // -1=none, 0=left, 1=right
    bool tilt_dpad_edge = false;
};

void ApplyRadialDeadzone(float in_x, float in_y, float deadzone, float& out_x, float& out_y) noexcept;
std::int16_t FloatToThumbShort(float v) noexcept;
std::uint8_t FloatToTriggerByte(float v, float deadzone) noexcept;

class VrGamepadMapper {
  public:
    void Reset() noexcept;
    GamepadMapOutput Update(const VrControllerSnapshot& in, const GamepadMapperConfig& cfg,
                            std::uint64_t now_ms) noexcept;

  private:
    bool left_grip_down_ = false;
    bool right_grip_down_ = false;

    bool prev_menu_down_ = false;
    std::uint64_t menu_press_ms_ = 0;
    bool menu_used_for_dpad_ = false;
    bool menu_long_fired_ = false;
    std::uint64_t start_pulse_until_ms_ = 0;

    bool chord_down_ = false;
    std::uint64_t chord_press_ms_ = 0;
    bool chord_fired_ = false;
    bool chord_suppress_until_release_ = false;

    int tilt_latched_hand_ = -1; // -1=none, 0=left, 1=right
    float tilt_base_quat_[4]{0.0f, 0.0f, 0.0f, 1.0f};
    std::uint16_t prev_tilt_mask_ = 0;
};

} // namespace hksr::vr
