#include "XrControllerActions.hpp"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace hksr::vr::bridge {
namespace {

std::string XrErrText(XrInstance instance, XrResult r) {
    char buf[XR_MAX_RESULT_STRING_SIZE]{};
    if (instance != XR_NULL_HANDLE && XR_SUCCEEDED(xrResultToString(instance, r, buf)))
        return std::string(buf);
    return "XrResult=" + std::to_string(static_cast<int>(r));
}

} // namespace

void XrControllerActions::Destroy() noexcept {
    auto destroy_sp = [](XrSpace& sp) {
        if (sp != XR_NULL_HANDLE) {
            xrDestroySpace(sp);
            sp = XR_NULL_HANDLE;
        }
    };
    destroy_sp(left_grip_space_);
    destroy_sp(right_grip_space_);
    destroy_sp(left_aim_space_);
    destroy_sp(right_aim_space_);
    if (set_ != XR_NULL_HANDLE) {
        xrDestroyActionSet(set_);
        set_ = XR_NULL_HANDLE;
    }
    left_stick_ = right_stick_ = left_stick_click_ = right_stick_click_ = XR_NULL_HANDLE;
    left_stick_touch_ = right_stick_touch_ = left_thumbrest_touch_ = right_thumbrest_touch_ = XR_NULL_HANDLE;
    left_trigger_ = right_trigger_ = left_grip_ = right_grip_ = XR_NULL_HANDLE;
    btn_x_ = btn_y_ = btn_menu_ = btn_a_ = btn_b_ = XR_NULL_HANDLE;
    left_grip_pose_ = right_grip_pose_ = left_aim_pose_ = right_aim_pose_ = XR_NULL_HANDLE;
    left_haptic_ = right_haptic_ = XR_NULL_HANDLE;
    attached_ = false;
    init_diag_ = "未初始化";
}

bool XrControllerActions::InitAndAttach(XrInstance instance, XrSession session) {
    Destroy();

    XrActionSetCreateInfo asci{XR_TYPE_ACTION_SET_CREATE_INFO};
    strcpy_s(asci.actionSetName, "hksr_gamepad");
    strcpy_s(asci.localizedActionSetName, "HKSR VR Gamepad");
    asci.priority = 0;
    if (XR_FAILED(xrCreateActionSet(instance, &asci, &set_)))
        return false;

    auto make_action = [&](const char* name, const char* localized, XrActionType type, XrAction& out) -> bool {
        XrActionCreateInfo aci{XR_TYPE_ACTION_CREATE_INFO};
        aci.actionType = type;
        strcpy_s(aci.actionName, name);
        strcpy_s(aci.localizedActionName, localized);
        return XR_SUCCEEDED(xrCreateAction(set_, &aci, &out));
    };

    if (!make_action("left_stick", "Left Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, left_stick_) ||
        !make_action("right_stick", "Right Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, right_stick_) ||
        !make_action("left_stick_click", "Left Thumbstick Click", XR_ACTION_TYPE_BOOLEAN_INPUT, left_stick_click_) ||
        !make_action("right_stick_click", "Right Thumbstick Click", XR_ACTION_TYPE_BOOLEAN_INPUT, right_stick_click_) ||
        !make_action("left_stick_touch", "Left Thumbstick Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, left_stick_touch_) ||
        !make_action("right_stick_touch", "Right Thumbstick Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, right_stick_touch_) ||
        !make_action("left_thumbrest_touch", "Left Thumbrest Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, left_thumbrest_touch_) ||
        !make_action("right_thumbrest_touch", "Right Thumbrest Touch", XR_ACTION_TYPE_BOOLEAN_INPUT, right_thumbrest_touch_) ||
        !make_action("left_trigger", "Left Trigger", XR_ACTION_TYPE_FLOAT_INPUT, left_trigger_) ||
        !make_action("right_trigger", "Right Trigger", XR_ACTION_TYPE_FLOAT_INPUT, right_trigger_) ||
        !make_action("left_grip", "Left Grip", XR_ACTION_TYPE_FLOAT_INPUT, left_grip_) ||
        !make_action("right_grip", "Right Grip", XR_ACTION_TYPE_FLOAT_INPUT, right_grip_) ||
        !make_action("btn_x", "Button X", XR_ACTION_TYPE_BOOLEAN_INPUT, btn_x_) ||
        !make_action("btn_y", "Button Y", XR_ACTION_TYPE_BOOLEAN_INPUT, btn_y_) ||
        !make_action("btn_menu", "Left Menu", XR_ACTION_TYPE_BOOLEAN_INPUT, btn_menu_) ||
        !make_action("btn_a", "Button A", XR_ACTION_TYPE_BOOLEAN_INPUT, btn_a_) ||
        !make_action("btn_b", "Button B", XR_ACTION_TYPE_BOOLEAN_INPUT, btn_b_) ||
        !make_action("left_grip_pose", "Left Grip Pose", XR_ACTION_TYPE_POSE_INPUT, left_grip_pose_) ||
        !make_action("right_grip_pose", "Right Grip Pose", XR_ACTION_TYPE_POSE_INPUT, right_grip_pose_) ||
        !make_action("left_aim_pose", "Left Aim Pose", XR_ACTION_TYPE_POSE_INPUT, left_aim_pose_) ||
        !make_action("right_aim_pose", "Right Aim Pose", XR_ACTION_TYPE_POSE_INPUT, right_aim_pose_) ||
        !make_action("left_haptic", "Left Haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT, left_haptic_) ||
        !make_action("right_haptic", "Right Haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT, right_haptic_)) {
        Destroy();
        return false;
    }

    auto suggest_profile = [&](const char* profile_path,
                               const std::vector<std::pair<XrAction, const char*>>& pairs) -> XrResult {
        XrPath profile = XR_NULL_PATH;
        const XrResult pr = xrStringToPath(instance, profile_path, &profile);
        if (XR_FAILED(pr))
            return pr;
        std::vector<XrActionSuggestedBinding> bindings;
        bindings.reserve(pairs.size());
        for (const auto& [act, path_str] : pairs) {
            XrPath p = XR_NULL_PATH;
            if (XR_SUCCEEDED(xrStringToPath(instance, path_str, &p)))
                bindings.push_back({act, p});
        }
        if (bindings.empty())
            return XR_ERROR_PATH_INVALID;
        XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        sb.interactionProfile = profile;
        sb.countSuggestedBindings = static_cast<std::uint32_t>(bindings.size());
        sb.suggestedBindings = bindings.data();
        return xrSuggestInteractionProfileBindings(instance, &sb);
    };

    const XrResult touch_r = suggest_profile("/interaction_profiles/oculus/touch_controller", {
        {left_stick_, "/user/hand/left/input/thumbstick"},
        {right_stick_, "/user/hand/right/input/thumbstick"},
        {left_stick_click_, "/user/hand/left/input/thumbstick/click"},
        {right_stick_click_, "/user/hand/right/input/thumbstick/click"},
        {left_stick_touch_, "/user/hand/left/input/thumbstick/touch"},
        {right_stick_touch_, "/user/hand/right/input/thumbstick/touch"},
        {left_thumbrest_touch_, "/user/hand/left/input/thumbrest/touch"},
        {right_thumbrest_touch_, "/user/hand/right/input/thumbrest/touch"},
        {left_trigger_, "/user/hand/left/input/trigger/value"},
        {right_trigger_, "/user/hand/right/input/trigger/value"},
        {left_grip_, "/user/hand/left/input/squeeze/value"},
        {right_grip_, "/user/hand/right/input/squeeze/value"},
        {btn_x_, "/user/hand/left/input/x/click"},
        {btn_y_, "/user/hand/left/input/y/click"},
        {btn_menu_, "/user/hand/left/input/menu/click"},
        {btn_a_, "/user/hand/right/input/a/click"},
        {btn_b_, "/user/hand/right/input/b/click"},
        {left_grip_pose_, "/user/hand/left/input/grip/pose"},
        {right_grip_pose_, "/user/hand/right/input/grip/pose"},
        {left_aim_pose_, "/user/hand/left/input/aim/pose"},
        {right_aim_pose_, "/user/hand/right/input/aim/pose"},
        {left_haptic_, "/user/hand/left/output/haptic"},
        {right_haptic_, "/user/hand/right/output/haptic"},
    });

    (void)suggest_profile("/interaction_profiles/valve/index_controller", {
        {left_stick_, "/user/hand/left/input/thumbstick"},
        {right_stick_, "/user/hand/right/input/thumbstick"},
        {left_stick_click_, "/user/hand/left/input/thumbstick/click"},
        {right_stick_click_, "/user/hand/right/input/thumbstick/click"},
        {left_stick_touch_, "/user/hand/left/input/thumbstick/touch"},
        {right_stick_touch_, "/user/hand/right/input/thumbstick/touch"},
        {left_thumbrest_touch_, "/user/hand/left/input/trackpad/touch"},
        {right_thumbrest_touch_, "/user/hand/right/input/trackpad/touch"},
        {left_trigger_, "/user/hand/left/input/trigger/value"},
        {right_trigger_, "/user/hand/right/input/trigger/value"},
        {left_grip_, "/user/hand/left/input/squeeze/value"},
        {right_grip_, "/user/hand/right/input/squeeze/value"},
        {btn_x_, "/user/hand/left/input/a/click"},
        {btn_y_, "/user/hand/left/input/b/click"},
        {btn_a_, "/user/hand/right/input/a/click"},
        {btn_b_, "/user/hand/right/input/b/click"},
        {left_grip_pose_, "/user/hand/left/input/grip/pose"},
        {right_grip_pose_, "/user/hand/right/input/grip/pose"},
        {left_aim_pose_, "/user/hand/left/input/aim/pose"},
        {right_aim_pose_, "/user/hand/right/input/aim/pose"},
        {left_haptic_, "/user/hand/left/output/haptic"},
        {right_haptic_, "/user/hand/right/output/haptic"},
    });

    (void)suggest_profile("/interaction_profiles/microsoft/motion_controller", {
        {left_stick_, "/user/hand/left/input/thumbstick"},
        {right_stick_, "/user/hand/right/input/thumbstick"},
        {left_stick_click_, "/user/hand/left/input/thumbstick/click"},
        {right_stick_click_, "/user/hand/right/input/thumbstick/click"},
        {left_thumbrest_touch_, "/user/hand/left/input/trackpad/touch"},
        {right_thumbrest_touch_, "/user/hand/right/input/trackpad/touch"},
        {left_trigger_, "/user/hand/left/input/trigger/value"},
        {right_trigger_, "/user/hand/right/input/trigger/value"},
        {left_grip_, "/user/hand/left/input/squeeze/click"},
        {right_grip_, "/user/hand/right/input/squeeze/click"},
        {btn_menu_, "/user/hand/left/input/menu/click"},
        {left_grip_pose_, "/user/hand/left/input/grip/pose"},
        {right_grip_pose_, "/user/hand/right/input/grip/pose"},
        {left_aim_pose_, "/user/hand/left/input/aim/pose"},
        {right_aim_pose_, "/user/hand/right/input/aim/pose"},
        {left_haptic_, "/user/hand/left/output/haptic"},
        {right_haptic_, "/user/hand/right/output/haptic"},
    });

    (void)suggest_profile("/interaction_profiles/khr/simple_controller", {
        {left_trigger_, "/user/hand/left/input/select/click"},
        {right_trigger_, "/user/hand/right/input/select/click"},
        {btn_menu_, "/user/hand/left/input/menu/click"},
        {left_grip_pose_, "/user/hand/left/input/grip/pose"},
        {right_grip_pose_, "/user/hand/right/input/grip/pose"},
        {left_aim_pose_, "/user/hand/left/input/aim/pose"},
        {right_aim_pose_, "/user/hand/right/input/aim/pose"},
        {left_haptic_, "/user/hand/left/output/haptic"},
        {right_haptic_, "/user/hand/right/output/haptic"},
    });

    auto make_space = [&](XrAction act, XrSpace& out_sp) {
        XrActionSpaceCreateInfo asci_sp{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        asci_sp.action = act;
        asci_sp.subactionPath = XR_NULL_PATH;
        asci_sp.poseInActionSpace.orientation = {0.0f, 0.0f, 0.0f, 1.0f};
        asci_sp.poseInActionSpace.position = {0.0f, 0.0f, 0.0f};
        if (XR_FAILED(xrCreateActionSpace(session, &asci_sp, &out_sp)))
            out_sp = XR_NULL_HANDLE;
    };
    make_space(left_grip_pose_, left_grip_space_);
    make_space(right_grip_pose_, right_grip_space_);
    make_space(left_aim_pose_, left_aim_space_);
    make_space(right_aim_pose_, right_aim_space_);

    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attach.countActionSets = 1;
    attach.actionSets = &set_;
    const XrResult attach_r = xrAttachSessionActionSets(session, &attach);
    if (XR_FAILED(attach_r)) {
        const std::string err = "Attach失败(" + XrErrText(instance, attach_r) + ")";
        Destroy();
        init_diag_ = err;
        return false;
    }
    attached_ = true;
    init_diag_ = "Touch=" + XrErrText(instance, touch_r) + " Attach=OK";
    return true;
}

bool XrControllerActions::SyncAndRead(XrInstance instance, XrSession session, XrSpace local_space,
                                      XrTime display_time, VrControllerSnapshot& out,
                                      SpatialHandState out_hands[2], std::string& sync_diag) const {
    out = {};
    out_hands[0] = {};
    out_hands[1] = {};
    if (!attached_ || set_ == XR_NULL_HANDLE) {
        sync_diag = init_diag_;
        return false;
    }

    XrActiveActionSet active{};
    active.actionSet = set_;
    active.subactionPath = XR_NULL_PATH;
    XrActionsSyncInfo sync_info{XR_TYPE_ACTIONS_SYNC_INFO};
    sync_info.countActiveActionSets = 1;
    sync_info.activeActionSets = &active;

    const XrResult sr = xrSyncActions(session, &sync_info);
    if (sr != XR_SUCCESS) {
        sync_diag = init_diag_ + " Sync=" + XrErrText(instance, sr);
        return false;
    }
    sync_diag = init_diag_ + " Sync=OK";

    auto read_vec2 = [&](XrAction act, float& x, float& y, bool& hand_active) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        XrActionStateVector2f st{XR_TYPE_ACTION_STATE_VECTOR2F};
        if (XR_SUCCEEDED(xrGetActionStateVector2f(session, &gi, &st)) && st.isActive) {
            x = st.currentState.x;
            y = st.currentState.y;
            hand_active = true;
        }
    };
    auto read_float = [&](XrAction act, float& v, bool& hand_active) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        XrActionStateFloat st{XR_TYPE_ACTION_STATE_FLOAT};
        if (XR_SUCCEEDED(xrGetActionStateFloat(session, &gi, &st)) && st.isActive) {
            v = st.currentState;
            hand_active = true;
        }
    };
    auto read_bool = [&](XrAction act, bool& v, bool& hand_active) {
        XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
        gi.action = act;
        XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
        if (XR_SUCCEEDED(xrGetActionStateBoolean(session, &gi, &st)) && st.isActive) {
            v = (st.currentState == XR_TRUE);
            hand_active = true;
        }
    };
    auto locate_hand_pose = [&](XrSpace sp, XrPoseData& dst_pose, bool& dst_valid, bool& hand_active) {
        if (sp == XR_NULL_HANDLE || local_space == XR_NULL_HANDLE || display_time == 0)
            return;
        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        constexpr XrSpaceLocationFlags kNeed =
            XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
        if (XR_SUCCEEDED(xrLocateSpace(sp, local_space, display_time, &loc)) &&
            (loc.locationFlags & kNeed) == kNeed) {
            dst_pose.pos[0] = loc.pose.position.x;
            dst_pose.pos[1] = loc.pose.position.y;
            dst_pose.pos[2] = loc.pose.position.z;
            dst_pose.quat[0] = loc.pose.orientation.x;
            dst_pose.quat[1] = loc.pose.orientation.y;
            dst_pose.quat[2] = loc.pose.orientation.z;
            dst_pose.quat[3] = loc.pose.orientation.w;
            dst_valid = true;
            hand_active = true;
        }
    };

    read_vec2(left_stick_, out.left_stick_x, out.left_stick_y, out.left_active);
    read_bool(left_stick_click_, out.left_stick_click, out.left_active);
    read_bool(left_stick_touch_, out.left_thumbstick_touch, out.left_active);
    read_bool(left_thumbrest_touch_, out.left_thumbrest_touch, out.left_active);
    read_float(left_trigger_, out.left_trigger, out.left_active);
    read_float(left_grip_, out.left_grip, out.left_active);
    read_bool(btn_x_, out.btn_x, out.left_active);
    read_bool(btn_y_, out.btn_y, out.left_active);
    read_bool(btn_menu_, out.btn_menu, out.left_active);

    read_vec2(right_stick_, out.right_stick_x, out.right_stick_y, out.right_active);
    read_bool(right_stick_click_, out.right_stick_click, out.right_active);
    read_bool(right_stick_touch_, out.right_thumbstick_touch, out.right_active);
    read_bool(right_thumbrest_touch_, out.right_thumbrest_touch, out.right_active);
    read_float(right_trigger_, out.right_trigger, out.right_active);
    read_float(right_grip_, out.right_grip, out.right_active);
    read_bool(btn_a_, out.btn_a, out.right_active);
    read_bool(btn_b_, out.btn_b, out.right_active);

    locate_hand_pose(left_grip_space_, out_hands[0].grip_pose, out_hands[0].grip_valid, out.left_active);
    locate_hand_pose(left_aim_space_, out_hands[0].aim_pose, out_hands[0].aim_valid, out.left_active);
    locate_hand_pose(right_grip_space_, out_hands[1].grip_pose, out_hands[1].grip_valid, out.right_active);
    locate_hand_pose(right_aim_space_, out_hands[1].aim_pose, out_hands[1].aim_valid, out.right_active);

    if (out_hands[0].aim_valid || out_hands[0].grip_valid) {
        out.left_pose_valid = true;
        const auto& src_q = out_hands[0].aim_valid ? out_hands[0].aim_pose.quat : out_hands[0].grip_pose.quat;
        std::memcpy(out.left_grip_quat, src_q, sizeof(out.left_grip_quat));
    }
    if (out_hands[1].aim_valid || out_hands[1].grip_valid) {
        out.right_pose_valid = true;
        const auto& src_q = out_hands[1].aim_valid ? out_hands[1].aim_pose.quat : out_hands[1].grip_pose.quat;
        std::memcpy(out.right_grip_quat, src_q, sizeof(out.right_grip_quat));
    }

    out_hands[0].active = out.left_active;
    out_hands[0].trigger = out.left_trigger;
    out_hands[0].grip = out.left_grip;
    out_hands[0].stick_x = out.left_stick_x;
    out_hands[0].stick_y = out.left_stick_y;
    out_hands[0].stick_click = out.left_stick_click;
    out_hands[0].btn_primary = out.btn_x;
    out_hands[0].btn_secondary = out.btn_y;
    out_hands[0].btn_menu = out.btn_menu;
    out_hands[0].thumbrest_touch = out.left_thumbrest_touch;
    out_hands[0].thumbstick_touch = out.left_thumbstick_touch;

    out_hands[1].active = out.right_active;
    out_hands[1].trigger = out.right_trigger;
    out_hands[1].grip = out.right_grip;
    out_hands[1].stick_x = out.right_stick_x;
    out_hands[1].stick_y = out.right_stick_y;
    out_hands[1].stick_click = out.right_stick_click;
    out_hands[1].btn_primary = out.btn_a;
    out_hands[1].btn_secondary = out.btn_b;
    out_hands[1].btn_menu = false;
    out_hands[1].thumbrest_touch = out.right_thumbrest_touch;
    out_hands[1].thumbstick_touch = out.right_thumbstick_touch;
    return true;
}

void XrControllerActions::ApplyHaptic(XrSession session, int hand, float amplitude, float freq_hz,
                                      std::int64_t duration_ns) const noexcept {
    const XrAction act = (hand == 0) ? left_haptic_ : ((hand == 1) ? right_haptic_ : XR_NULL_HANDLE);
    if (!attached_ || act == XR_NULL_HANDLE)
        return;
    XrHapticActionInfo hi{XR_TYPE_HAPTIC_ACTION_INFO};
    hi.action = act;
    if (amplitude > 0.02f) {
        XrHapticVibration vib{XR_TYPE_HAPTIC_VIBRATION};
        vib.duration = duration_ns;
        vib.frequency = freq_hz;
        vib.amplitude = std::clamp(amplitude, 0.0f, 1.0f);
        (void)xrApplyHapticFeedback(session, &hi, reinterpret_cast<const XrHapticBaseHeader*>(&vib));
    } else {
        (void)xrStopHapticFeedback(session, &hi);
    }
}

} // namespace hksr::vr::bridge
