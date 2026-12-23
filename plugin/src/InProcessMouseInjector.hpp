#pragma once

#include <hksr/control/MouseMode.hpp>
#include <hksr/metadata/RuntimeMetadata.hpp>
#include <hksr_vr/SharedProtocol.hpp>
#include <hksr_vr/VirtualMouseState.hpp>

#include <Windows.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace hksr::vr::plugin {

// Unified in-process VR input bridge supporting BOTH focused and unfocused (background) game control:
//   1. Unfocused Gamepad & UI Unlock:
//        - Hooks RPG.Client.InControlActionsManager.LockActionInput(bool) to suppress Star Rail's
//          focus-loss global input/UI lock (_BlockID) while VR is active, unlocks an already-active
//          focus-loss lock on VR entry, and restores it cleanly on VR stop while unfocused.
//        - Hooks UnityEngine.Application.get_isFocused / get_isForegroundWindow managed icall wrappers
//          so InControl (ApplicationisForegroundWindow) and Star Rail's input-mode switcher keep running
//          when StarRail.exe is not the Windows foreground window.
//   2. Non-hijacking Virtual Mouse + Desktop Mouse Isolation:
//        - Hooks Unity's 6 native Input mouse icalls + UnityEngine.Cursor.get_lockState so VR tablet
//          mouse drives UGUI (InControlInputModule/BaseInput) and InControl.UnityMouseProvider directly
//          in-process even in Gamepad Mode (where Cursor.lockState is Locked) and when unfocused.
//        - While VR is active and StarRail.exe is unfocused with VR tablet mouse inactive, masks real
//          desktop mouse input (mousePresent=false, buttons=false, frozen offscreen pos) so desktop mouse
//          activity in other applications never leaks into Star Rail or switches it out of Gamepad mode.
class InProcessMouseInjector {
  public:
    InProcessMouseInjector();
    ~InProcessMouseInjector();
    InProcessMouseInjector(const InProcessMouseInjector&) = delete;
    InProcessMouseInjector& operator=(const InProcessMouseInjector&) = delete;

    void Prepare(api::RuntimeMetadata& metadata, std::function<void(const std::string&)> log);
    void BindLease(api::MouseModeLease* lease) noexcept { lease_ = lease; }
    void BindFrameCallback(std::function<void()> on_input_update_pre) {
        on_input_update_pre_ = std::move(on_input_update_pre);
    }
    // Optional ModHost virtual pointer publisher: returns true if an ImGui overlay owns the pointer this frame.
    using OverlayPointerPublisher =
        std::function<bool(bool active, float norm_u, float norm_v, std::uint32_t buttons, std::int32_t scroll_step,
                           std::uint32_t seq)>;
    void BindOverlayPointerPublisher(OverlayPointerPublisher publisher) {
        overlay_publisher_ = std::move(publisher);
    }

    // Must be called on Unity's main thread after game runtime initialization.
    void InstallHooks() noexcept;
    void DisableHooks() noexcept;

    // Must be called on Unity's main thread; unlocks/restores Star Rail's focus-loss input lock on transitions.
    void SetBackgroundGamepadActive(bool active, HWND game_hwnd) noexcept;

    // Called once per Unity frame (from InControl.InputManager.UpdateInternal pre-hook or PreRender fallback).
    void Service(const BridgeToGamePayload& bp, HWND game_hwnd, std::int32_t unity_frame) noexcept;
    // Soft inactive step on recoverable VR pause/tracking loss: delivers 1 clean button-up frame if held.
    void ServiceInactive(std::int32_t unity_frame) noexcept;
    void ReleaseAll() noexcept;
    void ResetSession() noexcept;

    bool IsLeaseActive() const noexcept { return last_lease_ok_; }
    bool IsGameForeground() const noexcept { return last_game_fg_; }
    bool IsVirtualMouseHooked() const noexcept { return virtual_mouse_hooked_; }
    bool IsBackgroundGamepadHooked() const noexcept { return app_focus_hooked_ && icam_lock_hooked_; }

    // Internal callbacks invoked by MinHook detours on Unity's main thread
    void OnInControlUpdateInternalPre() noexcept;
    bool ShouldSuppressIcamLock(bool is_lock) noexcept;
    bool IsBackgroundControlActive() const noexcept {
        return bg_gamepad_active_.load(std::memory_order_acquire);
    }
    bool IsVirtualMouseOverrideActive() const noexcept {
        return vm_override_active_.load(std::memory_order_acquire);
    }
    bool ShouldMaskDesktopMouse() const noexcept {
        return bg_unfocused_.load(std::memory_order_acquire) &&
               !vm_override_active_.load(std::memory_order_acquire);
    }
    const VirtualMouseFrame& CurrentVirtualFrame() const noexcept { return active_unity_frame_; }

  private:
    bool QueryRealForeground(HWND game_hwnd) const noexcept;
    void* GetIcamInstance() const noexcept;
    void SyncIcamFocusLock(bool lock) noexcept;
    void QueryScreenSize(HWND game_hwnd, float& out_w, float& out_h) const noexcept;

    std::function<void(const std::string&)> log_;
    std::function<void()> on_input_update_pre_;
    OverlayPointerPublisher overlay_publisher_;
    api::MouseModeLease* lease_ = nullptr;

    // Resolved official IL2CPP methods
    api::Method m_screen_get_width_{};
    api::Method m_screen_get_height_{};
    api::Method m_im_update_internal_{};
    api::Method m_icam_get_instance_{};
    api::Method m_icam_lock_action_input_{};
    api::Method m_app_get_is_focused_{};
    api::Method m_app_get_is_fg_window_{};
    api::Method m_cursor_get_lock_state_{};
    api::Method m_in_get_mouse_btn_{};
    api::Method m_in_get_mouse_btn_dn_{};
    api::Method m_in_get_mouse_btn_up_{};
    api::Method m_in_get_mouse_present_{};
    api::Method m_in_get_mouse_pos_inj_{};
    api::Method m_in_get_mouse_scroll_inj_{};

    // Hooked native targets for clean Uninstall
    void* hooked_im_update_internal_ = nullptr;
    void* hooked_icam_lock_action_input_ = nullptr;
    void* hooked_app_is_focused_ = nullptr;
    void* hooked_app_is_fg_window_ = nullptr;
    void* hooked_cursor_lock_state_ = nullptr;
    void* hooked_mouse_targets_[6]{};
    bool virtual_mouse_hooked_ = false;
    bool icam_lock_hooked_ = false;
    bool app_focus_hooked_ = false;
    bool cursor_lock_hooked_ = false;

    std::atomic<bool> bg_gamepad_active_{false};
    std::atomic<bool> bg_unfocused_{false};
    std::atomic<bool> vm_override_active_{false};
    bool icam_unlocked_for_bg_ = false;
    bool suppressed_focus_lock_ = false;
    bool logged_suppressed_lock_ = false;
    bool logged_unfocused_vm_ = false;
    HWND last_game_hwnd_ = nullptr;
    VirtualMouseState vm_state_{};
    VirtualMouseFrame active_unity_frame_{};
    std::int32_t last_latched_unity_frame_ = -1;

    bool last_lease_ok_ = false;
    bool last_game_fg_ = false;
};

} // namespace hksr::vr::plugin
