#include "InProcessMouseInjector.hpp"

#include <MinHook.h>
#include <hksr/native/Invocation.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace hksr::vr::plugin {
namespace {

struct UnityVec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};
struct UnityVec2 {
    float x = 0.0f;
    float y = 0.0f;
};

using ImUpdateInternalFn = void(__fastcall*)(const void* method_info);
using IcamLockActionInputFn = void(__fastcall*)(void* self, bool is_lock, const void* method_info);
using AppBoolFn = bool(__fastcall*)();
using CursorLockStateFn = std::int32_t(__fastcall*)();
using MouseBtnFn = bool(__fastcall*)(std::int32_t button);
using MousePresentFn = bool(__fastcall*)();
using MousePosInjFn = void(__fastcall*)(UnityVec3* out);
using MouseScrollInjFn = void(__fastcall*)(UnityVec2* out);

std::atomic<InProcessMouseInjector*> g_input_bridge{nullptr};

ImUpdateInternalFn g_orig_im_update_internal = nullptr;
IcamLockActionInputFn g_orig_icam_lock_action_input = nullptr;
AppBoolFn g_orig_app_get_is_focused = nullptr;
AppBoolFn g_orig_app_get_is_fg_window = nullptr;
CursorLockStateFn g_orig_cursor_get_lock_state = nullptr;
MouseBtnFn g_orig_get_mouse_btn = nullptr;
MouseBtnFn g_orig_get_mouse_btn_dn = nullptr;
MouseBtnFn g_orig_get_mouse_btn_up = nullptr;
MousePresentFn g_orig_get_mouse_present = nullptr;
MousePosInjFn g_orig_get_mouse_pos_inj = nullptr;
MouseScrollInjFn g_orig_get_mouse_scroll_inj = nullptr;

api::Method TryResolve(api::RuntimeMetadata& md, const char* ns, const char* cls, const char* name,
                       const char* ret, std::initializer_list<const char*> params,
                       api::MethodKind kind) {
    try {
        return md.Resolve(ns, cls, name, ret, params, kind);
    } catch (...) {
        return {};
    }
}

// Decodes IL2CPP's 7-byte "48 FF 25 <rel32>" (or 6-byte "FF 25 <rel32>") indirect icall jump thunk
// to obtain the live UnityPlayer.dll icall target invoked by both direct and inlined callsites.
void* ResolveIcallTargetSeh(const void* stub) noexcept {
    if (!stub)
        return nullptr;
    __try {
        const auto* b = static_cast<const std::uint8_t*>(stub);
        const std::uint8_t* slot_ptr = nullptr;
        if (b[0] == 0x48u && b[1] == 0xFFu && b[2] == 0x25u) {
            std::int32_t rel = 0;
            std::memcpy(&rel, b + 3, sizeof(rel));
            slot_ptr = b + 7 + rel;
        } else if (b[0] == 0xFFu && b[1] == 0x25u) {
            std::int32_t rel = 0;
            std::memcpy(&rel, b + 2, sizeof(rel));
            slot_ptr = b + 6 + rel;
        }
        if (slot_ptr) {
            void* target = nullptr;
            std::memcpy(&target, slot_ptr, sizeof(target));
            if (target)
                return target;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

void __fastcall DetourImUpdateInternal(const void* method_info) {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire))
        b->OnInControlUpdateInternalPre();
    if (g_orig_im_update_internal)
        g_orig_im_update_internal(method_info);
}

void __fastcall DetourIcamLockActionInput(void* self, bool is_lock, const void* method_info) {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire); b && b->ShouldSuppressIcamLock(is_lock))
        return;
    if (g_orig_icam_lock_action_input)
        g_orig_icam_lock_action_input(self, is_lock, method_info);
}

bool __fastcall DetourAppGetIsFocused() {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire);
        b && b->IsBackgroundControlActive() && b->IsVirtualMouseHooked()) {
        return true;
    }
    return g_orig_app_get_is_focused ? g_orig_app_get_is_focused() : false;
}

bool __fastcall DetourAppGetIsFgWindow() {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire); b && b->IsBackgroundControlActive())
        return true;
    return g_orig_app_get_is_fg_window ? g_orig_app_get_is_fg_window() : false;
}

std::int32_t __fastcall DetourCursorGetLockState() {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire); b && b->IsVirtualMouseOverrideActive())
        return 0; // CursorLockMode.None so UGUI does not discard virtual mousePosition with (-1, -1)
    return g_orig_cursor_get_lock_state ? g_orig_cursor_get_lock_state() : 0;
}

bool __fastcall DetourGetMouseButton(std::int32_t button) {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire)) {
        if (b->IsVirtualMouseOverrideActive()) {
            if (button == 0 || button == 1)
                return b->CurrentVirtualFrame().held[button];
            return false;
        }
        if (b->ShouldMaskDesktopMouse())
            return false;
    }
    return g_orig_get_mouse_btn ? g_orig_get_mouse_btn(button) : false;
}

bool __fastcall DetourGetMouseButtonDown(std::int32_t button) {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire)) {
        if (b->IsVirtualMouseOverrideActive()) {
            if (button == 0 || button == 1)
                return b->CurrentVirtualFrame().down[button];
            return false;
        }
        if (b->ShouldMaskDesktopMouse())
            return false;
    }
    return g_orig_get_mouse_btn_dn ? g_orig_get_mouse_btn_dn(button) : false;
}

bool __fastcall DetourGetMouseButtonUp(std::int32_t button) {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire)) {
        if (b->IsVirtualMouseOverrideActive()) {
            if (button == 0 || button == 1)
                return b->CurrentVirtualFrame().up[button];
            return false;
        }
        if (b->ShouldMaskDesktopMouse())
            return false;
    }
    return g_orig_get_mouse_btn_up ? g_orig_get_mouse_btn_up(button) : false;
}

bool __fastcall DetourGetMousePresent() {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire)) {
        if (b->IsVirtualMouseOverrideActive())
            return true;
        if (b->ShouldMaskDesktopMouse())
            return false;
    }
    return g_orig_get_mouse_present ? g_orig_get_mouse_present() : false;
}

void __fastcall DetourGetMousePositionInj(UnityVec3* out) {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire)) {
        if (b->IsVirtualMouseOverrideActive()) {
            if (out) {
                const auto& f = b->CurrentVirtualFrame();
                out->x = f.pos_x;
                out->y = f.pos_y;
                out->z = 0.0f;
            }
            return;
        }
        if (b->ShouldMaskDesktopMouse()) {
            if (out) {
                out->x = -10000.0f;
                out->y = -10000.0f;
                out->z = 0.0f;
            }
            return;
        }
    }
    if (g_orig_get_mouse_pos_inj)
        g_orig_get_mouse_pos_inj(out);
}

void __fastcall DetourGetMouseScrollInj(UnityVec2* out) {
    if (auto* b = g_input_bridge.load(std::memory_order_acquire)) {
        if (b->IsVirtualMouseOverrideActive()) {
            if (out) {
                out->x = 0.0f;
                out->y = b->CurrentVirtualFrame().scroll_y;
            }
            return;
        }
        if (b->ShouldMaskDesktopMouse()) {
            if (out) {
                out->x = 0.0f;
                out->y = 0.0f;
            }
            return;
        }
    }
    if (g_orig_get_mouse_scroll_inj)
        g_orig_get_mouse_scroll_inj(out);
}

} // namespace

InProcessMouseInjector::InProcessMouseInjector() {
    g_input_bridge.store(this, std::memory_order_release);
}

InProcessMouseInjector::~InProcessMouseInjector() {
    InProcessMouseInjector* expected = this;
    g_input_bridge.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void InProcessMouseInjector::Prepare(api::RuntimeMetadata& md, std::function<void(const std::string&)> log) {
    log_ = std::move(log);

    m_screen_get_width_ = TryResolve(md, "UnityEngine", "Screen", "get_width", "System.Int32", {}, api::MethodKind::Static);
    m_screen_get_height_ = TryResolve(md, "UnityEngine", "Screen", "get_height", "System.Int32", {}, api::MethodKind::Static);

    m_im_update_internal_ =
        TryResolve(md, "InControl", "InputManager", "UpdateInternal", "System.Void", {}, api::MethodKind::Static);

    m_icam_get_instance_ = TryResolve(md, "RPG.Client", "InControlActionsManager", "get_Instance",
                                      "RPG.Client.InControlActionsManager", {}, api::MethodKind::Static);
    m_icam_lock_action_input_ = TryResolve(md, "RPG.Client", "InControlActionsManager", "LockActionInput",
                                           "System.Void", {"System.Boolean"}, api::MethodKind::Instance);

    m_app_get_is_focused_ = TryResolve(md, "UnityEngine", "Application", "get_isFocused",
                                       "System.Boolean", {}, api::MethodKind::Static);
    m_app_get_is_fg_window_ = TryResolve(md, "UnityEngine", "Application", "get_isForegroundWindow",
                                         "System.Boolean", {}, api::MethodKind::Static);
    m_cursor_get_lock_state_ = TryResolve(md, "UnityEngine", "Cursor", "get_lockState",
                                          "UnityEngine.CursorLockMode", {}, api::MethodKind::Static);

    m_in_get_mouse_btn_ = TryResolve(md, "UnityEngine", "Input", "GetMouseButton", "System.Boolean",
                                     {"System.Int32"}, api::MethodKind::Static);
    m_in_get_mouse_btn_dn_ = TryResolve(md, "UnityEngine", "Input", "GetMouseButtonDown", "System.Boolean",
                                        {"System.Int32"}, api::MethodKind::Static);
    m_in_get_mouse_btn_up_ = TryResolve(md, "UnityEngine", "Input", "GetMouseButtonUp", "System.Boolean",
                                        {"System.Int32"}, api::MethodKind::Static);
    m_in_get_mouse_present_ = TryResolve(md, "UnityEngine", "Input", "get_mousePresent", "System.Boolean",
                                         {}, api::MethodKind::Static);
    m_in_get_mouse_pos_inj_ = TryResolve(md, "UnityEngine", "Input", "get_mousePosition_Injected", "System.Void",
                                         {"UnityEngine.Vector3&"}, api::MethodKind::Static);
    m_in_get_mouse_scroll_inj_ = TryResolve(md, "UnityEngine", "Input", "get_mouseScrollDelta_Injected", "System.Void",
                                            {"UnityEngine.Vector2&"}, api::MethodKind::Static);
}

void InProcessMouseInjector::InstallHooks() noexcept {
    if (virtual_mouse_hooked_ || icam_lock_hooked_ || app_focus_hooked_ || cursor_lock_hooked_)
        return;

    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
        return;

    // 1. Per-frame UpdateInternal pre-latch (require strict MH_OK ownership)
    if (m_im_update_internal_.code) {
        void* t = const_cast<void*>(m_im_update_internal_.code);
        if (MH_CreateHook(t, reinterpret_cast<void*>(&DetourImUpdateInternal),
                          reinterpret_cast<void**>(&g_orig_im_update_internal)) == MH_OK) {
            if (MH_EnableHook(t) == MH_OK) {
                hooked_im_update_internal_ = t;
            } else {
                (void)MH_RemoveHook(t);
            }
        }
    }

    // 2. Star Rail focus-loss input/UI lock suppression (InControlActionsManager.LockActionInput)
    if (m_icam_lock_action_input_.code) {
        void* t = const_cast<void*>(m_icam_lock_action_input_.code);
        if (MH_CreateHook(t, reinterpret_cast<void*>(&DetourIcamLockActionInput),
                          reinterpret_cast<void**>(&g_orig_icam_lock_action_input)) == MH_OK) {
            if (MH_EnableHook(t) == MH_OK) {
                hooked_icam_lock_action_input_ = t;
                icam_lock_hooked_ = true;
            } else {
                (void)MH_RemoveHook(t);
            }
        }
    }

    // 3. Managed UnityEngine.Application focus/foreground icall wrappers (strict MH_OK ownership, transactional pair)
    {
        void* t_foc = ResolveIcallTargetSeh(m_app_get_is_focused_.code);
        void* t_fg = ResolveIcallTargetSeh(m_app_get_is_fg_window_.code);
        if (t_foc && t_fg && t_foc != t_fg) {
            bool foc_created = false, foc_enabled = false, fg_created = false, fg_enabled = false;
            if (MH_CreateHook(t_foc, reinterpret_cast<void*>(&DetourAppGetIsFocused),
                              reinterpret_cast<void**>(&g_orig_app_get_is_focused)) == MH_OK) {
                foc_created = true;
                if (MH_EnableHook(t_foc) == MH_OK) {
                    foc_enabled = true;
                    if (MH_CreateHook(t_fg, reinterpret_cast<void*>(&DetourAppGetIsFgWindow),
                                      reinterpret_cast<void**>(&g_orig_app_get_is_fg_window)) == MH_OK) {
                        fg_created = true;
                        if (MH_EnableHook(t_fg) == MH_OK) {
                            fg_enabled = true;
                            hooked_app_is_focused_ = t_foc;
                            hooked_app_is_fg_window_ = t_fg;
                            app_focus_hooked_ = true;
                        }
                    }
                }
            }
            if (!app_focus_hooked_) {
                if (fg_enabled) (void)MH_DisableHook(t_fg);
                if (fg_created) (void)MH_RemoveHook(t_fg);
                if (foc_enabled) (void)MH_DisableHook(t_foc);
                if (foc_created) (void)MH_RemoveHook(t_foc);
                g_orig_app_get_is_focused = nullptr;
                g_orig_app_get_is_fg_window = nullptr;
            }
        }
    }

    // 4. UnityEngine.Cursor.get_lockState icall (keeps UGUI from discarding virtual mousePosition in Gamepad mode)
    if (void* t_lock = ResolveIcallTargetSeh(m_cursor_get_lock_state_.code)) {
        if (MH_CreateHook(t_lock, reinterpret_cast<void*>(&DetourCursorGetLockState),
                          reinterpret_cast<void**>(&g_orig_cursor_get_lock_state)) == MH_OK) {
            if (MH_EnableHook(t_lock) == MH_OK) {
                hooked_cursor_lock_state_ = t_lock;
                cursor_lock_hooked_ = true;
            } else {
                (void)MH_RemoveHook(t_lock);
                g_orig_cursor_get_lock_state = nullptr;
            }
        }
    }

    // 5. Transactional all-or-nothing install of the 6 Unity native mouse icalls
    struct HookSpec {
        const void* stub;
        void* detour;
        void** orig_out;
    };
    const HookSpec specs[6] = {
        {m_in_get_mouse_btn_.code, reinterpret_cast<void*>(&DetourGetMouseButton),
         reinterpret_cast<void**>(&g_orig_get_mouse_btn)},
        {m_in_get_mouse_btn_dn_.code, reinterpret_cast<void*>(&DetourGetMouseButtonDown),
         reinterpret_cast<void**>(&g_orig_get_mouse_btn_dn)},
        {m_in_get_mouse_btn_up_.code, reinterpret_cast<void*>(&DetourGetMouseButtonUp),
         reinterpret_cast<void**>(&g_orig_get_mouse_btn_up)},
        {m_in_get_mouse_present_.code, reinterpret_cast<void*>(&DetourGetMousePresent),
         reinterpret_cast<void**>(&g_orig_get_mouse_present)},
        {m_in_get_mouse_pos_inj_.code, reinterpret_cast<void*>(&DetourGetMousePositionInj),
         reinterpret_cast<void**>(&g_orig_get_mouse_pos_inj)},
        {m_in_get_mouse_scroll_inj_.code, reinterpret_cast<void*>(&DetourGetMouseScrollInj),
         reinterpret_cast<void**>(&g_orig_get_mouse_scroll_inj)},
    };

    void* resolved[6]{};
    bool all_resolved = true;
    for (int i = 0; i < 6; ++i) {
        resolved[i] = ResolveIcallTargetSeh(specs[i].stub);
        if (!resolved[i]) {
            all_resolved = false;
            break;
        }
        // Guard against duplicate target pointers across the 6 slots
        for (int j = 0; j < i; ++j) {
            if (resolved[j] == resolved[i]) {
                all_resolved = false;
                break;
            }
        }
        if (!all_resolved)
            break;
    }

    if (all_resolved) {
        bool created[6]{};
        bool enabled[6]{};
        bool ok = true;
        for (int i = 0; i < 6; ++i) {
            // Require strict MH_OK so we never claim ownership of, disable, or remove another component's hook.
            if (MH_CreateHook(resolved[i], specs[i].detour, specs[i].orig_out) != MH_OK) {
                ok = false;
                break;
            }
            created[i] = true;
            if (MH_EnableHook(resolved[i]) != MH_OK) {
                ok = false;
                break;
            }
            enabled[i] = true;
        }
        if (ok) {
            for (int i = 0; i < 6; ++i)
                hooked_mouse_targets_[i] = resolved[i];
            virtual_mouse_hooked_ = true;
        } else {
            for (int i = 0; i < 6; ++i) {
                if (enabled[i])
                    (void)MH_DisableHook(resolved[i]);
                if (created[i])
                    (void)MH_RemoveHook(resolved[i]);
            }
        }
    }

    if (log_) {
        log_("InProcessMouseInjector: icam_lock=" + std::to_string(icam_lock_hooked_ ? 1 : 0) +
             " app_focus=" + std::to_string(app_focus_hooked_ ? 1 : 0) +
             " cursor_lock=" + std::to_string(cursor_lock_hooked_ ? 1 : 0) +
             " virtual_mouse=" + std::to_string(virtual_mouse_hooked_ ? 1 : 0) +
             " im_pre_latch=" + std::to_string(hooked_im_update_internal_ ? 1 : 0));
    }
}

void InProcessMouseInjector::DisableHooks() noexcept {
    // Restore Star Rail's native unfocused focus-loss lock before removing hooks if still unfocused.
    if (bg_gamepad_active_.load(std::memory_order_acquire) && !QueryRealForeground(last_game_hwnd_))
        SyncIcamFocusLock(true);

    bg_gamepad_active_.store(false, std::memory_order_release);
    bg_unfocused_.store(false, std::memory_order_release);
    vm_override_active_.store(false, std::memory_order_release);
    active_unity_frame_ = {};
    if (overlay_publisher_)
        (void)overlay_publisher_(false, 0.0f, 0.0f, 0u, 0, 0u);
    icam_unlocked_for_bg_ = false;
    suppressed_focus_lock_ = false;

    if (hooked_im_update_internal_) {
        (void)MH_DisableHook(hooked_im_update_internal_);
        (void)MH_RemoveHook(hooked_im_update_internal_);
        hooked_im_update_internal_ = nullptr;
    }
    g_orig_im_update_internal = nullptr;

    if (hooked_icam_lock_action_input_) {
        (void)MH_DisableHook(hooked_icam_lock_action_input_);
        (void)MH_RemoveHook(hooked_icam_lock_action_input_);
        hooked_icam_lock_action_input_ = nullptr;
    }
    icam_lock_hooked_ = false;
    g_orig_icam_lock_action_input = nullptr;

    if (hooked_app_is_focused_) {
        (void)MH_DisableHook(hooked_app_is_focused_);
        (void)MH_RemoveHook(hooked_app_is_focused_);
        hooked_app_is_focused_ = nullptr;
    }
    if (hooked_app_is_fg_window_) {
        (void)MH_DisableHook(hooked_app_is_fg_window_);
        (void)MH_RemoveHook(hooked_app_is_fg_window_);
        hooked_app_is_fg_window_ = nullptr;
    }
    app_focus_hooked_ = false;
    g_orig_app_get_is_focused = nullptr;
    g_orig_app_get_is_fg_window = nullptr;

    if (hooked_cursor_lock_state_) {
        (void)MH_DisableHook(hooked_cursor_lock_state_);
        (void)MH_RemoveHook(hooked_cursor_lock_state_);
        hooked_cursor_lock_state_ = nullptr;
    }
    cursor_lock_hooked_ = false;
    g_orig_cursor_get_lock_state = nullptr;

    for (int i = 0; i < 6; ++i) {
        if (hooked_mouse_targets_[i]) {
            (void)MH_DisableHook(hooked_mouse_targets_[i]);
            (void)MH_RemoveHook(hooked_mouse_targets_[i]);
            hooked_mouse_targets_[i] = nullptr;
        }
    }
    virtual_mouse_hooked_ = false;
    g_orig_get_mouse_btn = nullptr;
    g_orig_get_mouse_btn_dn = nullptr;
    g_orig_get_mouse_btn_up = nullptr;
    g_orig_get_mouse_present = nullptr;
    g_orig_get_mouse_pos_inj = nullptr;
    g_orig_get_mouse_scroll_inj = nullptr;
}

bool InProcessMouseInjector::QueryRealForeground(HWND game_hwnd) const noexcept {
    if (game_hwnd != nullptr)
        return IsWindowVisible(game_hwnd) && (GetForegroundWindow() == game_hwnd);
    if (g_orig_app_get_is_fg_window)
        return g_orig_app_get_is_fg_window();
    return true;
}

void* InProcessMouseInjector::GetIcamInstance() const noexcept {
    if (!m_icam_get_instance_.code)
        return nullptr;
    void* inst = nullptr;
    if (!api::native::Call(m_icam_get_instance_, &inst).returned)
        return nullptr;
    return inst;
}

void InProcessMouseInjector::SyncIcamFocusLock(bool lock) noexcept {
    if (!icam_lock_hooked_ || !g_orig_icam_lock_action_input)
        return;
    void* inst = GetIcamInstance();
    if (!inst)
        return;
    // Call the original trampoline directly so our own detour never suppresses/recurses on it.
    g_orig_icam_lock_action_input(inst, lock, nullptr);
}

bool InProcessMouseInjector::ShouldSuppressIcamLock(bool is_lock) noexcept {
    if (!is_lock) {
        suppressed_focus_lock_ = false;
        return false;
    }
    if (!bg_gamepad_active_.load(std::memory_order_acquire))
        return false;
    suppressed_focus_lock_ = true;
    if (!logged_suppressed_lock_ && log_) {
        logged_suppressed_lock_ = true;
        log_("InProcessMouseInjector: suppressed StarRail focus-loss LockActionInput(true) while VR active");
    }
    return true;
}

void InProcessMouseInjector::SetBackgroundGamepadActive(bool active, HWND game_hwnd) noexcept {
    if (game_hwnd != nullptr)
        last_game_hwnd_ = game_hwnd;
    const bool real_fg = QueryRealForeground(last_game_hwnd_);
    last_game_fg_ = real_fg;

    const bool was_active = bg_gamepad_active_.exchange(active, std::memory_order_acq_rel);
    bg_unfocused_.store(active && !real_fg, std::memory_order_release);

    if (active) {
        if (!icam_unlocked_for_bg_ && icam_lock_hooked_) {
            if (void* inst = GetIcamInstance()) {
                // Idempotent: if StarRail was already unfocused (_BlockID != 0), unlocks gameplay ActionSets + UGUI.
                g_orig_icam_lock_action_input(inst, false, nullptr);
                icam_unlocked_for_bg_ = true;
                if (!real_fg && log_)
                    log_("InProcessMouseInjector: unlocked existing StarRail focus-loss lock for unfocused VR");
            }
        }
    } else {
        if (was_active) {
            icam_unlocked_for_bg_ = false;
            if (!real_fg) {
                SyncIcamFocusLock(true);
                if (log_)
                    log_("InProcessMouseInjector: restored StarRail focus-loss lock on VR inactive while unfocused");
            }
            suppressed_focus_lock_ = false;
        }
    }
}

void InProcessMouseInjector::OnInControlUpdateInternalPre() noexcept {
    if (on_input_update_pre_)
        on_input_update_pre_();
}

void InProcessMouseInjector::QueryScreenSize(HWND game_hwnd, float& out_w, float& out_h) const noexcept {
    std::int32_t sw = 0, sh = 0;
    if (m_screen_get_width_.code && m_screen_get_height_.code &&
        api::native::Call(m_screen_get_width_, &sw).returned &&
        api::native::Call(m_screen_get_height_, &sh).returned &&
        sw >= 64 && sh >= 64) {
        out_w = static_cast<float>(sw);
        out_h = static_cast<float>(sh);
        return;
    }
    RECT rc{};
    if (game_hwnd && GetClientRect(game_hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
        out_w = static_cast<float>(rc.right - rc.left);
        out_h = static_cast<float>(rc.bottom - rc.top);
        return;
    }
    out_w = 1920.0f;
    out_h = 1080.0f;
}

void InProcessMouseInjector::ServiceInactive(std::int32_t unity_frame) noexcept {
    if (!virtual_mouse_hooked_) {
        ReleaseAll();
        return;
    }
    if (unity_frame >= 0 && unity_frame == last_latched_unity_frame_)
        return;
    if (unity_frame >= 0)
        last_latched_unity_frame_ = unity_frame;

    if (overlay_publisher_)
        (void)overlay_publisher_(false, 0.0f, 0.0f, 0u, 0, 0u);

    // Step(false) emits one clean button-up frame if a drag/click was active before tracking loss or pause.
    const VirtualMouseFrame f = vm_state_.Step(false, 0.0f, 0.0f, 0u, 0, 1920.0f, 1080.0f);
    active_unity_frame_ = f;
    vm_override_active_.store(f.override_active, std::memory_order_release);
    if (lease_) {
        lease_->Service(f.override_active);
        if (f.override_active) {
            const std::string st = lease_->Status();
            last_lease_ok_ = (st.find("active") != std::string::npos);
        } else {
            last_lease_ok_ = false;
        }
    } else {
        last_lease_ok_ = false;
    }
}

void InProcessMouseInjector::ReleaseAll() noexcept {
    vm_override_active_.store(false, std::memory_order_release);
    vm_state_.Reset();
    active_unity_frame_ = {};
    last_latched_unity_frame_ = -1;
    if (overlay_publisher_)
        (void)overlay_publisher_(false, 0.0f, 0.0f, 0u, 0, 0u);

    if (lease_)
        lease_->Service(false);
    last_lease_ok_ = false;
}

void InProcessMouseInjector::ResetSession() noexcept {
    ReleaseAll();
}

void InProcessMouseInjector::Service(const BridgeToGamePayload& bp, HWND game_hwnd, std::int32_t unity_frame) noexcept {
    if (game_hwnd != nullptr)
        last_game_hwnd_ = game_hwnd;
    const bool want = (bp.request_mouse_mode != 0u);
    const bool fg = QueryRealForeground(last_game_hwnd_);
    last_game_fg_ = fg;
    bg_unfocused_.store(bg_gamepad_active_.load(std::memory_order_acquire) && !fg, std::memory_order_release);

    if (!virtual_mouse_hooked_) {
        if (overlay_publisher_)
            (void)overlay_publisher_(want, bp.mouse_u, bp.mouse_v, bp.mouse_buttons, bp.mouse_scroll_step, bp.mouse_seq);
        if (lease_)
            lease_->Service(false);
        last_lease_ok_ = false;
        return;
    }

    // Latch exactly once per Unity frame so ButtonDown/ButtonUp/ScrollDelta stay consistent for the whole frame!
    if (unity_frame >= 0 && unity_frame == last_latched_unity_frame_)
        return;
    if (unity_frame >= 0)
        last_latched_unity_frame_ = unity_frame;

    // With in-process virtual mouse icalls, HSR's official UseCursorMode works even when unfocused!
    if (lease_) {
        lease_->Service(want);
        if (want) {
            const std::string st = lease_->Status();
            last_lease_ok_ = (st.find("active") != std::string::npos);
        } else {
            last_lease_ok_ = false;
        }
    } else {
        last_lease_ok_ = false;
    }

    float sw = 1920.0f, sh = 1080.0f;
    if (want)
        QueryScreenSize(game_hwnd, sw, sh);

    // Publish to ModHost overlay router BEFORE Unity Input.* reads so overlay hits suppress Unity on frame 0.
    const bool overlay_captured =
        overlay_publisher_
            ? overlay_publisher_(want, bp.mouse_u, bp.mouse_v, bp.mouse_buttons, bp.mouse_scroll_step, bp.mouse_seq)
            : false;

    if (overlay_captured) {
        // Drain any active Unity drag with 1 clean button-up frame, then keep virtual override active with
        // offscreen neutral coordinates so real desktop mouse input stays masked while the overlay owns pointer.
        const VirtualMouseFrame rel = vm_state_.Step(false, 0.0f, 0.0f, 0u, 0, sw, sh);
        if (rel.up[0] || rel.up[1]) {
            active_unity_frame_ = rel;
        } else {
            active_unity_frame_ = {};
            active_unity_frame_.override_active = true;
            active_unity_frame_.pos_x = -10000.0f;
            active_unity_frame_.pos_y = -10000.0f;
        }
        vm_override_active_.store(true, std::memory_order_release);
        return;
    }

    const VirtualMouseFrame f =
        vm_state_.Step(want, bp.mouse_u, bp.mouse_v, bp.mouse_buttons, bp.mouse_scroll_step, sw, sh);
    active_unity_frame_ = f;
    vm_override_active_.store(f.override_active, std::memory_order_release);
    if (f.override_active && !fg && !logged_unfocused_vm_ && log_) {
        logged_unfocused_vm_ = true;
        log_("InProcessMouseInjector: virtual mouse active while StarRail is unfocused (cursor_lock_hooked=" +
             std::to_string(cursor_lock_hooked_ ? 1 : 0) + ")");
    }
}

} // namespace hksr::vr::plugin
