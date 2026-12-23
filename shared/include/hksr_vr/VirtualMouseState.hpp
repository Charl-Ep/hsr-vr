#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace hksr::vr {

struct VirtualMouseFrame {
    bool override_active = false; // True while virtual mouse owns Unity Input mouse icalls
    float pos_x = 0.0f;           // Unity bottom-left screen pixels [0, screen_w]
    float pos_y = 0.0f;           // Unity bottom-left screen pixels [0, screen_h]
    float scroll_y = 0.0f;        // Wheel notch delta for this single Unity frame
    bool held[2]{false, false};   // 0=Left, 1=Right
    bool down[2]{false, false};   // Rising edge for this entire Unity frame
    bool up[2]{false, false};     // Falling edge for this entire Unity frame
};

// Pure, deterministic per-Unity-frame virtual mouse state machine (zero Win32/IL2CPP dependency).
// Guarantees:
//   - Top-down VR tablet UV (u, v) maps cleanly to Unity bottom-left screen pixels
//   - Button press/release edges last exactly one Unity frame
//   - Held buttons on tablet entry require physical release before clicking (release-to-rearm)
//   - Exiting tablet while a button is held emits one clean button-up frame so Unity UGUI never sticks
class VirtualMouseState {
  public:
    void Reset() noexcept {
        active_prev_ = false;
        rearm_[0] = rearm_[1] = false;
        held_prev_[0] = held_prev_[1] = false;
        last_scroll_step_ = 0;
        last_pos_x_ = 0.0f;
        last_pos_y_ = 0.0f;
        frame_ = {};
    }

    VirtualMouseFrame Step(bool want_active, float norm_u, float norm_v, std::uint32_t buttons,
                           std::int32_t scroll_step, float screen_w, float screen_h) noexcept {
        VirtualMouseFrame out{};
        const float sw = std::max(1.0f, screen_w);
        const float sh = std::max(1.0f, screen_h);

        if (!want_active) {
            // Emit one clean release frame if a button was still held on exit so Unity UGUI ends drags cleanly.
            if (held_prev_[0] || held_prev_[1]) {
                out.override_active = true;
                out.pos_x = last_pos_x_;
                out.pos_y = last_pos_y_;
                out.up[0] = held_prev_[0];
                out.up[1] = held_prev_[1];
                held_prev_[0] = false;
                held_prev_[1] = false;
            }
            active_prev_ = false;
            rearm_[0] = rearm_[1] = false;
            frame_ = out;
            return out;
        }

        const bool raw_btn[2] = {(buttons & 1u) != 0u, (buttons & 2u) != 0u};
        if (!active_prev_) {
            active_prev_ = true;
            last_scroll_step_ = scroll_step;
            rearm_[0] = raw_btn[0];
            rearm_[1] = raw_btn[1];
        }
        for (int i = 0; i < 2; ++i) {
            if (rearm_[i] && !raw_btn[i])
                rearm_[i] = false;
        }

        const float cu = std::clamp(norm_u, 0.0f, 1.0f);
        const float cv = std::clamp(norm_v, 0.0f, 1.0f);
        out.override_active = true;
        out.pos_x = cu * (sw - 1.0f);
        // Unity Input.mousePosition uses bottom-left origin (y=0 bottom, y=sh-1 top)
        out.pos_y = (1.0f - cv) * (sh - 1.0f);
        last_pos_x_ = out.pos_x;
        last_pos_y_ = out.pos_y;

        const std::int32_t sdelta = std::clamp(scroll_step - last_scroll_step_, -4, 4);
        last_scroll_step_ = scroll_step;
        out.scroll_y = static_cast<float>(sdelta);

        for (int i = 0; i < 2; ++i) {
            const bool cur = !rearm_[i] && raw_btn[i];
            out.down[i] = cur && !held_prev_[i];
            out.up[i] = !cur && held_prev_[i];
            out.held[i] = cur;
            held_prev_[i] = cur;
        }

        frame_ = out;
        return out;
    }

    const VirtualMouseFrame& Current() const noexcept { return frame_; }

  private:
    bool active_prev_ = false;
    bool rearm_[2]{false, false};
    bool held_prev_[2]{false, false};
    std::int32_t last_scroll_step_ = 0;
    float last_pos_x_ = 0.0f;
    float last_pos_y_ = 0.0f;
    VirtualMouseFrame frame_{};
};

} // namespace hksr::vr
