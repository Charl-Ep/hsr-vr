#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef XR_USE_PLATFORM_WIN32
#define XR_USE_PLATFORM_WIN32
#endif
#ifndef XR_USE_GRAPHICS_API_D3D11
#define XR_USE_GRAPHICS_API_D3D11
#endif

#include "../src/DevSimIpc.hpp"

#include <Windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
using namespace hksr::vr;
using namespace hksr::vr::devsim;

struct Vec3 {
    float x, y, z;
};

struct Quat {
    float x, y, z, w;
};

Quat NormalizeQuat(const float q[4]) noexcept {
    const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (len < 1e-6f)
        return {0.0f, 0.0f, 0.0f, 1.0f};
    const float inv = 1.0f / len;
    return {q[0] * inv, q[1] * inv, q[2] * inv, q[3] * inv};
}

Vec3 RotateVec(const Quat& q, const Vec3& v) noexcept {
    const float tx = 2.0f * (q.y * v.z - q.z * v.y);
    const float ty = 2.0f * (q.z * v.x - q.x * v.z);
    const float tz = 2.0f * (q.x * v.y - q.y * v.x);
    return {
        v.x + q.w * tx + (q.y * tz - q.z * ty),
        v.y + q.w * ty + (q.z * tx - q.x * tz),
        v.z + q.w * tz + (q.x * ty - q.y * tx),
    };
}

Quat ConjQuat(const Quat& q) noexcept {
    return {-q.x, -q.y, -q.z, q.w};
}

Quat MulQuat(const Quat& a, const Quat& b) noexcept {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

XrPosef ComposePose(const XrPosef& parent, const XrPosef& child) noexcept {
    const Quat pq{parent.orientation.x, parent.orientation.y, parent.orientation.z, parent.orientation.w};
    const Quat cq{child.orientation.x, child.orientation.y, child.orientation.z, child.orientation.w};
    const Quat rq = MulQuat(pq, cq);
    const Vec3 rp = RotateVec(pq, {child.position.x, child.position.y, child.position.z});
    XrPosef out{};
    out.orientation = {rq.x, rq.y, rq.z, rq.w};
    out.position = {parent.position.x + rp.x, parent.position.y + rp.y, parent.position.z + rp.z};
    return out;
}

XrPosef RelativePose(const XrPosef& base, const XrPosef& target) noexcept {
    const Quat inv_bq = ConjQuat({base.orientation.x, base.orientation.y, base.orientation.z, base.orientation.w});
    const Quat tq{target.orientation.x, target.orientation.y, target.orientation.z, target.orientation.w};
    const Quat rq = MulQuat(inv_bq, tq);
    const Vec3 dp{
        target.position.x - base.position.x,
        target.position.y - base.position.y,
        target.position.z - base.position.z,
    };
    const Vec3 rp = RotateVec(inv_bq, dp);
    XrPosef out{};
    out.orientation = {rq.x, rq.y, rq.z, rq.w};
    out.position = {rp.x, rp.y, rp.z};
    return out;
}

DXGI_FORMAT ToTypelessColorFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    default:
        return fmt;
    }
}

XrTime NowXrTimeNs() noexcept {
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const double secs = static_cast<double>(now.QuadPart) / static_cast<double>(freq.QuadPart);
    return static_cast<XrTime>(secs * 1e9);
}

DevSimControlState MakeDefaultControl() noexcept {
    DevSimControlState st{};
    st.hmd_connected = 1u;
    st.ipd_m = 0.064f;
    st.fov_half_h_rad = 0.837758f;
    st.fov_half_v_rad = 0.785398f;
    st.stage_eye_height_m = 1.60f;
    st.rec_width = 1280u;
    st.rec_height = 1280u;
    st.refresh_hz = 72u;
    st.head_pos[0] = 0.0f;
    st.head_pos[1] = 0.0f;
    st.head_pos[2] = 0.0f;
    st.head_quat[3] = 1.0f;
    st.hands[0].active = 1u;
    st.hands[0].grip_pos[0] = -0.22f;
    st.hands[0].grip_pos[1] = -0.26f;
    st.hands[0].grip_pos[2] = -0.36f;
    st.hands[0].grip_quat[3] = 1.0f;
    st.hands[0].aim_pos[0] = -0.22f;
    st.hands[0].aim_pos[1] = -0.26f;
    st.hands[0].aim_pos[2] = -0.36f;
    st.hands[0].aim_quat[3] = 1.0f;

    st.hands[1].active = 1u;
    st.hands[1].grip_pos[0] = 0.22f;
    st.hands[1].grip_pos[1] = -0.26f;
    st.hands[1].grip_pos[2] = -0.36f;
    st.hands[1].grip_quat[3] = 1.0f;
    st.hands[1].aim_pos[0] = 0.22f;
    st.hands[1].aim_pos[1] = -0.26f;
    st.hands[1].aim_pos[2] = -0.36f;
    st.hands[1].aim_quat[3] = 1.0f;
    return st;
}

DevSimControlState MakeDisconnectedControl() noexcept {
    DevSimControlState st = MakeDefaultControl();
    st.hmd_connected = 0u;
    return st;
}

struct RuntimeAction;
struct RuntimeActionSet;
struct RuntimeSpace;
struct RuntimeSwapchain;
struct RuntimeSession;

struct RuntimeInstance {
    mutable std::mutex mutex;
    DevSimIpcRegion ipc;
    std::unordered_map<std::string, XrPath> str_to_path;
    std::vector<std::string> path_to_str{""}; // 1-based; 0 == XR_NULL_PATH
    std::unordered_map<XrAction, std::string> touch_bindings;
    std::unordered_map<XrAction, std::string> fallback_bindings;
    LUID selected_luid{};
    bool has_selected_luid = false;
    RuntimeSession* active_session = nullptr;
    std::uint32_t runtime_epoch = static_cast<std::uint32_t>((NowMonotonicMs() & 0xFFFFu) | 1u);
    DevSimControlState last_live_ctrl = MakeDisconnectedControl();
    std::uint64_t last_live_read_ms = 0;

    DevSimControlState ReadLiveControl() noexcept {
        std::lock_guard<std::mutex> lock(mutex);
        if (!ipc.IsOpen())
            (void)ipc.OpenOrCreate();
        const std::uint64_t now = NowMonotonicMs();
        DevSimControlState st{};
        if (ipc.ReadControl(st)) {
            if (st.sim_pid != 0) {
                const bool fresh = (now >= st.heartbeat_ms) ? ((now - st.heartbeat_ms) < 4000u) : true;
                if (fresh) {
                    last_live_ctrl = st;
                    last_live_read_ms = now;
                    return st;
                }
            }
            // IPC read succeeded but heartbeat expired or no live DevSim producer: HMD is offline.
            return MakeDisconnectedControl();
        }
        // Brief seqlock contention: reuse last live snapshot for up to 250ms before declaring offline.
        if (last_live_read_ms != 0 && now >= last_live_read_ms && (now - last_live_read_ms) <= 250u)
            return last_live_ctrl;
        return MakeDisconnectedControl();
    }

    XrPath InternPath(const std::string& s) {
        auto it = str_to_path.find(s);
        if (it != str_to_path.end())
            return it->second;
        const XrPath p = static_cast<XrPath>(path_to_str.size());
        path_to_str.push_back(s);
        str_to_path.emplace(s, p);
        return p;
    }

    std::string LookupPath(XrPath p) const {
        if (p == XR_NULL_PATH || p >= path_to_str.size())
            return {};
        return path_to_str[static_cast<std::size_t>(p)];
    }

    std::string ResolveBinding(XrAction act) const {
        std::lock_guard<std::mutex> lock(mutex);
        if (auto it = touch_bindings.find(act); it != touch_bindings.end())
            return it->second;
        if (auto it = fallback_bindings.find(act); it != fallback_bindings.end())
            return it->second;
        return {};
    }
};

struct RuntimeActionSet {
    RuntimeInstance* inst = nullptr;
    std::string name;
    std::vector<RuntimeAction*> actions;
};

struct RuntimeAction {
    RuntimeActionSet* set = nullptr;
    std::string name;
    XrActionType type = XR_ACTION_TYPE_BOOLEAN_INPUT;
};

struct RuntimeSpace {
    RuntimeSession* session = nullptr;
    bool is_action = false;
    XrReferenceSpaceType ref_type = XR_REFERENCE_SPACE_TYPE_LOCAL;
    RuntimeAction* action = nullptr;
    XrPosef offset{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
};

struct RuntimeSwapchain {
    RuntimeSession* session = nullptr;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    std::vector<ComPtr<ID3D11Texture2D>> images;
    std::uint32_t next_acquire = 0;
    std::uint32_t last_released = 0;
    bool has_released = false;
};

struct SharedMirrorEye {
    ComPtr<ID3D11Texture2D> tex;
    HANDLE shared_handle = nullptr;
    std::wstring handle_name;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;

    void Reset() noexcept {
        if (shared_handle) {
            CloseHandle(shared_handle);
            shared_handle = nullptr;
        }
        tex.Reset();
        handle_name.clear();
        width = height = 0;
        format = DXGI_FORMAT_UNKNOWN;
    }
    ~SharedMirrorEye() { Reset(); }
};

struct RuntimeSession {
    RuntimeInstance* inst = nullptr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    LUID device_luid{};
    XrSessionState state = XR_SESSION_STATE_IDLE;
    std::deque<XrSessionState> state_events;
    bool running = false;
    bool exit_requested_sent = false;
    std::vector<RuntimeActionSet*> attached_sets;
    DevSimControlState synced_ctrl = MakeDefaultControl();
    std::uint64_t submitted_frames = 0;
    std::uint32_t texture_generation = 0;
    SharedMirrorEye mirror[2];
    float last_haptic[2]{0.0f, 0.0f};
    std::uint64_t last_frame_qpc = 0;
    bool has_last_qpc = false;

    void QueueState(XrSessionState next) {
        state = next;
        state_events.push_back(next);
    }

    bool EnsureSharedMirror(int eye, std::uint32_t w, std::uint32_t h, DXGI_FORMAT swapchain_fmt) noexcept {
        if (eye < 0 || eye > 1 || !device)
            return false;
        SharedMirrorEye& dst = mirror[eye];
        const DXGI_FORMAT mirror_fmt = ToTypelessColorFormat(swapchain_fmt);
        if (dst.tex && dst.shared_handle && dst.width == w && dst.height == h && dst.format == mirror_fmt)
            return true;

        dst.Reset();
        if (eye == 0)
            ++texture_generation;
        else if (texture_generation == 0)
            texture_generation = 1;

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = mirror_fmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;

        if (FAILED(device->CreateTexture2D(&td, nullptr, &dst.tex)) || !dst.tex)
            return false;

        ComPtr<IDXGIResource1> dxgi_res;
        if (FAILED(dst.tex.As(&dxgi_res)) || !dxgi_res) {
            dst.Reset();
            return false;
        }

        wchar_t name_buf[96]{};
        std::swprintf(name_buf, 96, L"Local\\HksrVrDevSim_Eye_%c_%lu_%u", (eye == 0 ? L'L' : L'R'),
                      static_cast<unsigned long>(GetCurrentProcessId()),
                      static_cast<unsigned>(texture_generation));

        SessionSecurityAttributes sec;
        HANDLE shared_h = nullptr;
        if (FAILED(dxgi_res->CreateSharedHandle(sec.Get(), DXGI_SHARED_RESOURCE_READ, name_buf, &shared_h)) ||
            !shared_h) {
            dst.Reset();
            return false;
        }

        dst.shared_handle = shared_h;
        dst.handle_name = name_buf;
        dst.width = w;
        dst.height = h;
        dst.format = mirror_fmt;
        return true;
    }

    void PublishOutput(std::uint32_t w, std::uint32_t h, DXGI_FORMAT fmt, bool has_frame) noexcept {
        if (!inst)
            return;
        if (!inst->ipc.IsOpen())
            (void)inst->ipc.OpenOrCreate();
        DevSimRuntimeOutput out{};
        out.heartbeat_ms = NowMonotonicMs();
        out.bridge_pid = static_cast<std::uint32_t>(GetCurrentProcessId());
        out.runtime_epoch = inst->runtime_epoch;
        out.session_state = static_cast<std::uint32_t>(state);
        out.swapchain_width = w;
        out.swapchain_height = h;
        out.swapchain_dxgi_format = static_cast<std::uint32_t>(fmt);
        out.texture_generation = texture_generation;
        out.adapter_luid_low = static_cast<std::uint32_t>(device_luid.LowPart);
        out.adapter_luid_high = static_cast<std::int32_t>(device_luid.HighPart);
        out.has_submitted_frame = has_frame ? 1u : 0u;
        out.submitted_frames = submitted_frames;
        out.last_haptic_amp[0] = last_haptic[0];
        out.last_haptic_amp[1] = last_haptic[1];
        for (int e = 0; e < 2; ++e) {
            if (!mirror[e].handle_name.empty()) {
                wcsncpy_s(out.eye_handle_name[e], mirror[e].handle_name.c_str(), _TRUNCATE);
            }
        }
        inst->ipc.WriteOutput(out);
    }
};

constexpr XrSystemId kDevSimSystemId = 1ull;

bool ResolveHardwareAdapterLuid(const DevSimControlState& ctrl, LUID& out_luid) noexcept {
    if (ctrl.preferred_luid_valid) {
        out_luid.LowPart = ctrl.preferred_luid_low;
        out_luid.HighPart = ctrl.preferred_luid_high;
        return true;
    }
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory)
        return false;
    LUID fallback{};
    bool has_fallback = false;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND)
            break;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)))
            continue;
        if (!has_fallback) {
            fallback = desc.AdapterLuid;
            has_fallback = true;
        }
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            out_luid = desc.AdapterLuid;
            return true;
        }
    }
    if (has_fallback) {
        out_luid = fallback;
        return true;
    }
    return false;
}

XrPosef ComputeSpacePoseInLocal(const RuntimeSpace& sp, const DevSimControlState& ctrl, bool& out_valid) noexcept {
    out_valid = true;
    XrPosef base{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
    if (!sp.is_action) {
        if (sp.ref_type == XR_REFERENCE_SPACE_TYPE_LOCAL) {
            return ComposePose(base, sp.offset);
        }
        if (sp.ref_type == XR_REFERENCE_SPACE_TYPE_STAGE) {
            // STAGE origin sits on the floor (stage_eye_height_m below LOCAL origin).
            base.position = {0.0f, -ctrl.stage_eye_height_m, 0.0f};
            return ComposePose(base, sp.offset);
        }
        if (sp.ref_type == XR_REFERENCE_SPACE_TYPE_VIEW) {
            const Quat hq = NormalizeQuat(ctrl.head_quat);
            base.orientation = {hq.x, hq.y, hq.z, hq.w};
            base.position = {ctrl.head_pos[0], ctrl.head_pos[1], ctrl.head_pos[2]};
            return ComposePose(base, sp.offset);
        }
        out_valid = false;
        return base;
    }

    if (!sp.action || !sp.session || !sp.session->inst) {
        out_valid = false;
        return base;
    }
    const std::string b = sp.session->inst->ResolveBinding(reinterpret_cast<XrAction>(sp.action));
    int hand_idx = -1;
    bool is_aim = false;
    if (b.find("/user/hand/left/") == 0)
        hand_idx = 0;
    else if (b.find("/user/hand/right/") == 0)
        hand_idx = 1;
    if (b.find("/aim/pose") != std::string::npos)
        is_aim = true;

    if (hand_idx < 0 || !ctrl.hands[hand_idx].active) {
        out_valid = false;
        return base;
    }
    const DevSimHandInput& h = ctrl.hands[hand_idx];
    const float* p = is_aim ? h.aim_pos : h.grip_pos;
    const float* q = is_aim ? h.aim_quat : h.grip_quat;
    const Quat nq = NormalizeQuat(q);
    base.position = {p[0], p[1], p[2]};
    base.orientation = {nq.x, nq.y, nq.z, nq.w};
    return ComposePose(base, sp.offset);
}

// ===========================================================================
// OpenXR 1.0 + XR_KHR_D3D11_enable entry implementations
// ===========================================================================

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrEnumerateApiLayerProperties(uint32_t propertyCapacityInput,
                                                                    uint32_t* propertyCountOutput,
                                                                    XrApiLayerProperties* /*properties*/) {
    if (!propertyCountOutput)
        return XR_ERROR_VALIDATION_FAILURE;
    *propertyCountOutput = 0;
    (void)propertyCapacityInput;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrEnumerateInstanceExtensionProperties(const char* layerName,
                                                                             uint32_t propertyCapacityInput,
                                                                             uint32_t* propertyCountOutput,
                                                                             XrExtensionProperties* properties) {
    if (!propertyCountOutput)
        return XR_ERROR_VALIDATION_FAILURE;
    if (layerName && layerName[0] != '\0')
        return XR_ERROR_API_LAYER_NOT_PRESENT;

    *propertyCountOutput = 1;
    if (propertyCapacityInput == 0)
        return XR_SUCCESS;
    if (!properties)
        return XR_ERROR_VALIDATION_FAILURE;

    properties[0].type = XR_TYPE_EXTENSION_PROPERTIES;
    properties[0].next = nullptr;
    strcpy_s(properties[0].extensionName, XR_KHR_D3D11_ENABLE_EXTENSION_NAME);
    properties[0].extensionVersion = XR_KHR_D3D11_enable_SPEC_VERSION;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrCreateInstance(const XrInstanceCreateInfo* createInfo, XrInstance* instance) {
    if (!createInfo || !instance)
        return XR_ERROR_VALIDATION_FAILURE;
    for (uint32_t i = 0; i < createInfo->enabledExtensionCount; ++i) {
        const char* ext = createInfo->enabledExtensionNames[i];
        if (!ext || std::strcmp(ext, XR_KHR_D3D11_ENABLE_EXTENSION_NAME) != 0)
            return XR_ERROR_EXTENSION_NOT_PRESENT;
    }
    auto* inst = new RuntimeInstance();
    (void)inst->ipc.OpenOrCreate();
    *instance = reinterpret_cast<XrInstance>(inst);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrDestroyInstance(XrInstance instance) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    delete inst;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrGetInstanceProperties(XrInstance instance,
                                                              XrInstanceProperties* instanceProperties) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!instanceProperties)
        return XR_ERROR_VALIDATION_FAILURE;
    instanceProperties->runtimeVersion = XR_MAKE_VERSION(1, 0, 0);
    strcpy_s(instanceProperties->runtimeName, "HKSR DevSim OpenXR Runtime");
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrResultToString(XrInstance /*instance*/, XrResult value,
                                                       char buffer[XR_MAX_RESULT_STRING_SIZE]) {
    if (!buffer)
        return XR_ERROR_VALIDATION_FAILURE;
    switch (value) {
    case XR_SUCCESS:
        strcpy_s(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_SUCCESS");
        break;
    case XR_TIMEOUT_EXPIRED:
        strcpy_s(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_TIMEOUT_EXPIRED");
        break;
    case XR_SESSION_LOSS_PENDING:
        strcpy_s(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_SESSION_LOSS_PENDING");
        break;
    case XR_EVENT_UNAVAILABLE:
        strcpy_s(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_EVENT_UNAVAILABLE");
        break;
    case XR_FRAME_DISCARDED:
        strcpy_s(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_FRAME_DISCARDED");
        break;
    case XR_ERROR_FORM_FACTOR_UNAVAILABLE:
        strcpy_s(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_ERROR_FORM_FACTOR_UNAVAILABLE");
        break;
    case XR_ERROR_FUNCTION_UNSUPPORTED:
        strcpy_s(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_ERROR_FUNCTION_UNSUPPORTED");
        break;
    case XR_ERROR_HANDLE_INVALID:
        strcpy_s(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_ERROR_HANDLE_INVALID");
        break;
    default:
        std::snprintf(buffer, XR_MAX_RESULT_STRING_SIZE, "XR_RESULT_%d", static_cast<int>(value));
        break;
    }
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrStringToPath(XrInstance instance, const char* pathString, XrPath* path) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!pathString || !path || pathString[0] != '/')
        return XR_ERROR_PATH_FORMAT_INVALID;
    std::lock_guard<std::mutex> lock(inst->mutex);
    *path = inst->InternPath(pathString);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrPathToString(XrInstance instance, XrPath path, uint32_t bufferCapacityInput,
                                                     uint32_t* bufferCountOutput, char* buffer) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!bufferCountOutput)
        return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> lock(inst->mutex);
    const std::string s = inst->LookupPath(path);
    if (s.empty())
        return XR_ERROR_PATH_INVALID;
    *bufferCountOutput = static_cast<uint32_t>(s.size() + 1);
    if (bufferCapacityInput == 0)
        return XR_SUCCESS;
    if (!buffer || bufferCapacityInput < *bufferCountOutput)
        return XR_ERROR_SIZE_INSUFFICIENT;
    std::memcpy(buffer, s.c_str(), *bufferCountOutput);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrGetSystem(XrInstance instance, const XrSystemGetInfo* getInfo,
                                                  XrSystemId* systemId) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!getInfo || !systemId)
        return XR_ERROR_VALIDATION_FAILURE;
    if (getInfo->formFactor != XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY)
        return XR_ERROR_FORM_FACTOR_UNSUPPORTED;

    const DevSimControlState ctrl = inst->ReadLiveControl();
    if (!ctrl.hmd_connected)
        return XR_ERROR_FORM_FACTOR_UNAVAILABLE;

    *systemId = kDevSimSystemId;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrGetSystemProperties(XrInstance instance, XrSystemId systemId,
                                                            XrSystemProperties* properties) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (systemId != kDevSimSystemId)
        return XR_ERROR_SYSTEM_INVALID;
    if (!properties)
        return XR_ERROR_VALIDATION_FAILURE;
    properties->systemId = kDevSimSystemId;
    properties->vendorId = 0x2833; // Meta/Quest-like virtual device
    strcpy_s(properties->systemName, "HKSR Virtual Quest 3 (DevSim)");
    properties->graphicsProperties.maxSwapchainImageWidth = 4096;
    properties->graphicsProperties.maxSwapchainImageHeight = 4096;
    properties->graphicsProperties.maxLayerCount = 16;
    properties->trackingProperties.orientationTracking = XR_TRUE;
    properties->trackingProperties.positionTracking = XR_TRUE;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrEnumerateViewConfigurations(XrInstance instance, XrSystemId systemId,
                                                                    uint32_t viewConfigurationTypeCapacityInput,
                                                                    uint32_t* viewConfigurationTypeCountOutput,
                                                                    XrViewConfigurationType* viewConfigurationTypes) {
    if (!instance)
        return XR_ERROR_HANDLE_INVALID;
    if (systemId != kDevSimSystemId)
        return XR_ERROR_SYSTEM_INVALID;
    if (!viewConfigurationTypeCountOutput)
        return XR_ERROR_VALIDATION_FAILURE;
    *viewConfigurationTypeCountOutput = 1;
    if (viewConfigurationTypeCapacityInput == 0)
        return XR_SUCCESS;
    if (!viewConfigurationTypes)
        return XR_ERROR_VALIDATION_FAILURE;
    viewConfigurationTypes[0] = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrEnumerateViewConfigurationViews(XrInstance instance, XrSystemId systemId,
                                                                        XrViewConfigurationType viewConfigurationType,
                                                                        uint32_t viewCapacityInput,
                                                                        uint32_t* viewCountOutput,
                                                                        XrViewConfigurationView* views) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (systemId != kDevSimSystemId)
        return XR_ERROR_SYSTEM_INVALID;
    if (viewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO)
        return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    if (!viewCountOutput)
        return XR_ERROR_VALIDATION_FAILURE;

    *viewCountOutput = 2;
    if (viewCapacityInput == 0)
        return XR_SUCCESS;
    if (viewCapacityInput < 2 || !views)
        return XR_ERROR_SIZE_INSUFFICIENT;

    const DevSimControlState ctrl = inst->ReadLiveControl();
    const std::uint32_t rw = std::clamp(ctrl.rec_width ? ctrl.rec_width : 1280u, 512u, 4096u);
    const std::uint32_t rh = std::clamp(ctrl.rec_height ? ctrl.rec_height : 1280u, 512u, 4096u);
    for (int i = 0; i < 2; ++i) {
        views[i].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
        views[i].next = nullptr;
        views[i].recommendedImageRectWidth = rw;
        views[i].maxImageRectWidth = 4096;
        views[i].recommendedImageRectHeight = rh;
        views[i].maxImageRectHeight = 4096;
        views[i].recommendedSwapchainSampleCount = 1;
        views[i].maxSwapchainSampleCount = 1;
    }
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrEnumerateEnvironmentBlendModes(XrInstance instance, XrSystemId systemId,
                                                                       XrViewConfigurationType viewConfigurationType,
                                                                       uint32_t environmentBlendModeCapacityInput,
                                                                       uint32_t* environmentBlendModeCountOutput,
                                                                       XrEnvironmentBlendMode* environmentBlendModes) {
    if (!instance)
        return XR_ERROR_HANDLE_INVALID;
    if (systemId != kDevSimSystemId)
        return XR_ERROR_SYSTEM_INVALID;
    if (viewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO)
        return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    if (!environmentBlendModeCountOutput)
        return XR_ERROR_VALIDATION_FAILURE;
    *environmentBlendModeCountOutput = 1;
    if (environmentBlendModeCapacityInput == 0)
        return XR_SUCCESS;
    if (!environmentBlendModes)
        return XR_ERROR_VALIDATION_FAILURE;
    environmentBlendModes[0] = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrGetD3D11GraphicsRequirementsKHR(
    XrInstance instance, XrSystemId systemId, XrGraphicsRequirementsD3D11KHR* graphicsRequirements) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (systemId != kDevSimSystemId)
        return XR_ERROR_SYSTEM_INVALID;
    if (!graphicsRequirements)
        return XR_ERROR_VALIDATION_FAILURE;

    const DevSimControlState ctrl = inst->ReadLiveControl();
    LUID luid{};
    if (!ResolveHardwareAdapterLuid(ctrl, luid))
        return XR_ERROR_RUNTIME_FAILURE;
    inst->selected_luid = luid;
    inst->has_selected_luid = true;
    graphicsRequirements->adapterLuid = luid;
    graphicsRequirements->minFeatureLevel = D3D_FEATURE_LEVEL_11_0;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrCreateSession(XrInstance instance, const XrSessionCreateInfo* createInfo,
                                                      XrSession* session) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!createInfo || !session || createInfo->systemId != kDevSimSystemId)
        return XR_ERROR_VALIDATION_FAILURE;

    const XrGraphicsBindingD3D11KHR* binding = nullptr;
    for (const auto* hdr = static_cast<const XrBaseInStructure*>(createInfo->next); hdr; hdr = hdr->next) {
        if (hdr->type == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR) {
            binding = reinterpret_cast<const XrGraphicsBindingD3D11KHR*>(hdr);
            break;
        }
    }
    if (!binding || !binding->device)
        return XR_ERROR_GRAPHICS_DEVICE_INVALID;

    auto* sess = new RuntimeSession();
    sess->inst = inst;
    sess->device = binding->device;
    binding->device->GetImmediateContext(&sess->context);

    ComPtr<IDXGIDevice> dxgi_dev;
    ComPtr<IDXGIAdapter> adapter;
    if (SUCCEEDED(sess->device.As(&dxgi_dev)) && dxgi_dev && SUCCEEDED(dxgi_dev->GetAdapter(&adapter)) && adapter) {
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(adapter->GetDesc(&desc)))
            sess->device_luid = desc.AdapterLuid;
    }

    sess->QueueState(XR_SESSION_STATE_READY);
    inst->active_session = sess;
    sess->PublishOutput(0, 0, DXGI_FORMAT_UNKNOWN, false);
    *session = reinterpret_cast<XrSession>(sess);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrDestroySession(XrSession session) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess)
        return XR_ERROR_HANDLE_INVALID;
    if (sess->inst && sess->inst->active_session == sess) {
        sess->state = XR_SESSION_STATE_EXITING;
        sess->PublishOutput(0, 0, DXGI_FORMAT_UNKNOWN, false);
        sess->inst->active_session = nullptr;
    }
    delete sess;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrBeginSession(XrSession session, const XrSessionBeginInfo* beginInfo) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess)
        return XR_ERROR_HANDLE_INVALID;
    if (!beginInfo || beginInfo->primaryViewConfigurationType != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO)
        return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
    sess->running = true;
    sess->QueueState(XR_SESSION_STATE_SYNCHRONIZED);
    sess->QueueState(XR_SESSION_STATE_VISIBLE);
    sess->QueueState(XR_SESSION_STATE_FOCUSED);
    sess->PublishOutput(sess->mirror[0].width, sess->mirror[0].height, sess->mirror[0].format,
                        sess->submitted_frames > 0);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrEndSession(XrSession session) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess)
        return XR_ERROR_HANDLE_INVALID;
    sess->running = false;
    sess->QueueState(XR_SESSION_STATE_IDLE);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrRequestExitSession(XrSession session) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess)
        return XR_ERROR_HANDLE_INVALID;
    sess->QueueState(XR_SESSION_STATE_STOPPING);
    sess->QueueState(XR_SESSION_STATE_EXITING);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrPollEvent(XrInstance instance, XrEventDataBuffer* eventData) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!eventData)
        return XR_ERROR_VALIDATION_FAILURE;

    RuntimeSession* sess = inst->active_session;
    if (!sess)
        return XR_EVENT_UNAVAILABLE;

    const DevSimControlState ctrl = inst->ReadLiveControl();
    if ((!ctrl.hmd_connected || ctrl.request_exit) && !sess->exit_requested_sent) {
        sess->exit_requested_sent = true;
        // Emit STOPPING -> LOSS_PENDING (not EXITING) so HksrVrBridge cleanly tears down the
        // session and automatically reconnects when HMD Online is toggled back ON or DevSim restarts.
        sess->QueueState(XR_SESSION_STATE_STOPPING);
        sess->QueueState(XR_SESSION_STATE_LOSS_PENDING);
    }

    if (sess->state_events.empty())
        return XR_EVENT_UNAVAILABLE;

    const XrSessionState next = sess->state_events.front();
    sess->state_events.pop_front();
    auto* ev = reinterpret_cast<XrEventDataSessionStateChanged*>(eventData);
    std::memset(ev, 0, sizeof(*ev));
    ev->type = XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED;
    ev->session = reinterpret_cast<XrSession>(sess);
    ev->state = next;
    ev->time = NowXrTimeNs();
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrCreateReferenceSpace(XrSession session,
                                                             const XrReferenceSpaceCreateInfo* createInfo,
                                                             XrSpace* space) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess)
        return XR_ERROR_HANDLE_INVALID;
    if (!createInfo || !space)
        return XR_ERROR_VALIDATION_FAILURE;
    if (createInfo->referenceSpaceType != XR_REFERENCE_SPACE_TYPE_LOCAL &&
        createInfo->referenceSpaceType != XR_REFERENCE_SPACE_TYPE_STAGE &&
        createInfo->referenceSpaceType != XR_REFERENCE_SPACE_TYPE_VIEW) {
        return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
    }
    auto* sp = new RuntimeSpace();
    sp->session = sess;
    sp->is_action = false;
    sp->ref_type = createInfo->referenceSpaceType;
    sp->offset = createInfo->poseInReferenceSpace;
    *space = reinterpret_cast<XrSpace>(sp);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrCreateActionSpace(XrSession session, const XrActionSpaceCreateInfo* createInfo,
                                                          XrSpace* space) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess)
        return XR_ERROR_HANDLE_INVALID;
    if (!createInfo || !space || createInfo->action == XR_NULL_HANDLE)
        return XR_ERROR_VALIDATION_FAILURE;
    auto* sp = new RuntimeSpace();
    sp->session = sess;
    sp->is_action = true;
    sp->action = reinterpret_cast<RuntimeAction*>(createInfo->action);
    sp->offset = createInfo->poseInActionSpace;
    *space = reinterpret_cast<XrSpace>(sp);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrDestroySpace(XrSpace space) {
    auto* sp = reinterpret_cast<RuntimeSpace*>(space);
    if (!sp)
        return XR_ERROR_HANDLE_INVALID;
    delete sp;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrLocateSpace(XrSpace space, XrSpace baseSpace, XrTime /*time*/,
                                                    XrSpaceLocation* location) {
    auto* sp = reinterpret_cast<RuntimeSpace*>(space);
    auto* base = reinterpret_cast<RuntimeSpace*>(baseSpace);
    if (!sp || !base || !sp->session || !sp->session->inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!location)
        return XR_ERROR_VALIDATION_FAILURE;

    const DevSimControlState ctrl = sp->session->inst->ReadLiveControl();
    bool sp_ok = false, base_ok = false;
    const XrPosef sp_local = ComputeSpacePoseInLocal(*sp, ctrl, sp_ok);
    const XrPosef base_local = ComputeSpacePoseInLocal(*base, ctrl, base_ok);
    if (!sp_ok || !base_ok) {
        location->locationFlags = 0;
        location->pose = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
        return XR_SUCCESS;
    }

    location->pose = RelativePose(base_local, sp_local);
    location->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
                              XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrLocateViews(XrSession session, const XrViewLocateInfo* viewLocateInfo,
                                                    XrViewState* viewState, uint32_t viewCapacityInput,
                                                    uint32_t* viewCountOutput, XrView* views) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!viewLocateInfo || !viewState || !viewCountOutput)
        return XR_ERROR_VALIDATION_FAILURE;

    *viewCountOutput = 2;
    if (viewCapacityInput == 0)
        return XR_SUCCESS;
    if (viewCapacityInput < 2 || !views)
        return XR_ERROR_SIZE_INSUFFICIENT;

    const DevSimControlState ctrl = sess->inst->ReadLiveControl();
    auto* base_sp = reinterpret_cast<RuntimeSpace*>(viewLocateInfo->space);
    bool base_ok = false;
    const XrPosef base_local = base_sp ? ComputeSpacePoseInLocal(*base_sp, ctrl, base_ok)
                                       : XrPosef{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};

    const Quat hq = NormalizeQuat(ctrl.head_quat);
    const float half_ipd = std::clamp(ctrl.ipd_m, 0.045f, 0.085f) * 0.5f;
    const float hh = std::clamp(ctrl.fov_half_h_rad, 0.35f, 1.25f);
    const float hv = std::clamp(ctrl.fov_half_v_rad, 0.35f, 1.25f);

    for (int e = 0; e < 2; ++e) {
        const float side = (e == 0) ? -half_ipd : half_ipd;
        const Vec3 off = RotateVec(hq, {side, 0.0f, 0.0f});
        XrPosef eye_local{};
        eye_local.orientation = {hq.x, hq.y, hq.z, hq.w};
        eye_local.position = {ctrl.head_pos[0] + off.x, ctrl.head_pos[1] + off.y, ctrl.head_pos[2] + off.z};

        views[e].type = XR_TYPE_VIEW;
        views[e].next = nullptr;
        views[e].pose = base_ok ? RelativePose(base_local, eye_local) : eye_local;
        views[e].fov = {-hh, hh, hv, -hv};
    }
    viewState->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT |
                                XR_VIEW_STATE_ORIENTATION_TRACKED_BIT | XR_VIEW_STATE_POSITION_TRACKED_BIT;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrEnumerateSwapchainFormats(XrSession session, uint32_t formatCapacityInput,
                                                                  uint32_t* formatCountOutput, int64_t* formats) {
    if (!session)
        return XR_ERROR_HANDLE_INVALID;
    if (!formatCountOutput)
        return XR_ERROR_VALIDATION_FAILURE;
    static constexpr int64_t kFormats[] = {
        DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
        DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
        DXGI_FORMAT_R8G8B8A8_UNORM,
        DXGI_FORMAT_B8G8R8A8_UNORM,
    };
    *formatCountOutput = static_cast<uint32_t>(std::size(kFormats));
    if (formatCapacityInput == 0)
        return XR_SUCCESS;
    if (formatCapacityInput < *formatCountOutput || !formats)
        return XR_ERROR_SIZE_INSUFFICIENT;
    std::memcpy(formats, kFormats, sizeof(kFormats));
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrCreateSwapchain(XrSession session, const XrSwapchainCreateInfo* createInfo,
                                                        XrSwapchain* swapchain) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->device)
        return XR_ERROR_HANDLE_INVALID;
    if (!createInfo || !swapchain || createInfo->width == 0 || createInfo->height == 0)
        return XR_ERROR_VALIDATION_FAILURE;

    auto* sc = new RuntimeSwapchain();
    sc->session = sess;
    sc->width = createInfo->width;
    sc->height = createInfo->height;
    sc->format = static_cast<DXGI_FORMAT>(createInfo->format);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = sc->width;
    td.Height = sc->height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = sc->format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    sc->images.resize(2);
    for (int i = 0; i < 2; ++i) {
        if (FAILED(sess->device->CreateTexture2D(&td, nullptr, &sc->images[i])) || !sc->images[i]) {
            delete sc;
            return XR_ERROR_RUNTIME_FAILURE;
        }
    }
    *swapchain = reinterpret_cast<XrSwapchain>(sc);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrDestroySwapchain(XrSwapchain swapchain) {
    auto* sc = reinterpret_cast<RuntimeSwapchain*>(swapchain);
    if (!sc)
        return XR_ERROR_HANDLE_INVALID;
    delete sc;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrEnumerateSwapchainImages(XrSwapchain swapchain, uint32_t imageCapacityInput,
                                                                 uint32_t* imageCountOutput,
                                                                 XrSwapchainImageBaseHeader* images) {
    auto* sc = reinterpret_cast<RuntimeSwapchain*>(swapchain);
    if (!sc)
        return XR_ERROR_HANDLE_INVALID;
    if (!imageCountOutput)
        return XR_ERROR_VALIDATION_FAILURE;
    *imageCountOutput = static_cast<uint32_t>(sc->images.size());
    if (imageCapacityInput == 0)
        return XR_SUCCESS;
    if (imageCapacityInput < *imageCountOutput || !images)
        return XR_ERROR_SIZE_INSUFFICIENT;
    auto* dst = reinterpret_cast<XrSwapchainImageD3D11KHR*>(images);
    for (std::size_t i = 0; i < sc->images.size(); ++i) {
        dst[i].type = XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR;
        dst[i].next = nullptr;
        dst[i].texture = sc->images[i].Get();
    }
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrAcquireSwapchainImage(XrSwapchain swapchain,
                                                              const XrSwapchainImageAcquireInfo* /*acquireInfo*/,
                                                              uint32_t* index) {
    auto* sc = reinterpret_cast<RuntimeSwapchain*>(swapchain);
    if (!sc)
        return XR_ERROR_HANDLE_INVALID;
    if (!index || sc->images.empty())
        return XR_ERROR_VALIDATION_FAILURE;
    *index = sc->next_acquire % static_cast<uint32_t>(sc->images.size());
    sc->next_acquire = (*index + 1u) % static_cast<uint32_t>(sc->images.size());
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrWaitSwapchainImage(XrSwapchain swapchain,
                                                           const XrSwapchainImageWaitInfo* /*waitInfo*/) {
    if (!swapchain)
        return XR_ERROR_HANDLE_INVALID;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrReleaseSwapchainImage(XrSwapchain swapchain,
                                                              const XrSwapchainImageReleaseInfo* /*releaseInfo*/) {
    auto* sc = reinterpret_cast<RuntimeSwapchain*>(swapchain);
    if (!sc || sc->images.empty())
        return XR_ERROR_HANDLE_INVALID;
    const std::uint32_t n = static_cast<std::uint32_t>(sc->images.size());
    sc->last_released = (sc->next_acquire + n - 1u) % n;
    sc->has_released = true;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrWaitFrame(XrSession session, const XrFrameWaitInfo* /*frameWaitInfo*/,
                                                  XrFrameState* frameState) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!frameState)
        return XR_ERROR_VALIDATION_FAILURE;

    const DevSimControlState ctrl = sess->inst->ReadLiveControl();
    const std::uint32_t hz = std::clamp(ctrl.refresh_hz ? ctrl.refresh_hz : 72u, 30u, 144u);
    const std::int64_t period_ns = 1'000'000'000LL / static_cast<std::int64_t>(hz);

    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const std::uint64_t target_ticks =
        static_cast<std::uint64_t>(static_cast<double>(freq.QuadPart) / static_cast<double>(hz));
    if (sess->has_last_qpc) {
        const std::uint64_t elapsed = static_cast<std::uint64_t>(now.QuadPart) - sess->last_frame_qpc;
        if (elapsed < target_ticks) {
            const double rem_ms =
                static_cast<double>(target_ticks - elapsed) * 1000.0 / static_cast<double>(freq.QuadPart);
            if (rem_ms >= 1.5)
                Sleep(static_cast<DWORD>(rem_ms - 0.5));
        }
    }
    QueryPerformanceCounter(&now);
    sess->last_frame_qpc = static_cast<std::uint64_t>(now.QuadPart);
    sess->has_last_qpc = true;

    frameState->predictedDisplayTime = NowXrTimeNs() + period_ns;
    frameState->predictedDisplayPeriod = period_ns;
    frameState->shouldRender = sess->running ? XR_TRUE : XR_FALSE;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrBeginFrame(XrSession session, const XrFrameBeginInfo* /*frameBeginInfo*/) {
    if (!session)
        return XR_ERROR_HANDLE_INVALID;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrEndFrame(XrSession session, const XrFrameEndInfo* frameEndInfo) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess)
        return XR_ERROR_HANDLE_INVALID;
    if (!frameEndInfo)
        return XR_ERROR_VALIDATION_FAILURE;

    bool copied_any = false;
    std::uint32_t out_w = sess->mirror[0].width;
    std::uint32_t out_h = sess->mirror[0].height;
    DXGI_FORMAT out_fmt = sess->mirror[0].format;

    if (sess->context && frameEndInfo->layerCount > 0 && frameEndInfo->layers) {
        for (uint32_t i = 0; i < frameEndInfo->layerCount; ++i) {
            const auto* base = frameEndInfo->layers[i];
            if (!base || base->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION)
                continue;
            const auto* proj = reinterpret_cast<const XrCompositionLayerProjection*>(base);
            const uint32_t count = std::min<uint32_t>(proj->viewCount, 2u);
            for (uint32_t e = 0; e < count; ++e) {
                auto* sc = reinterpret_cast<RuntimeSwapchain*>(proj->views[e].subImage.swapchain);
                if (!sc || sc->images.empty())
                    continue;
                const std::uint32_t idx = sc->has_released ? sc->last_released : 0u;
                ID3D11Texture2D* src = sc->images[idx].Get();
                if (!src)
                    continue;
                if (sess->EnsureSharedMirror(static_cast<int>(e), sc->width, sc->height, sc->format)) {
                    sess->context->CopyResource(sess->mirror[e].tex.Get(), src);
                    copied_any = true;
                    out_w = sc->width;
                    out_h = sc->height;
                    out_fmt = sc->format;
                }
            }
        }
        if (copied_any)
            sess->context->Flush();
    }

    if (copied_any)
        ++sess->submitted_frames;
    sess->PublishOutput(out_w, out_h, out_fmt, copied_any || sess->submitted_frames > 0);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrCreateActionSet(XrInstance instance, const XrActionSetCreateInfo* createInfo,
                                                        XrActionSet* actionSet) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!createInfo || !actionSet)
        return XR_ERROR_VALIDATION_FAILURE;
    auto* as = new RuntimeActionSet();
    as->inst = inst;
    as->name = createInfo->actionSetName;
    *actionSet = reinterpret_cast<XrActionSet>(as);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrDestroyActionSet(XrActionSet actionSet) {
    auto* as = reinterpret_cast<RuntimeActionSet*>(actionSet);
    if (!as)
        return XR_ERROR_HANDLE_INVALID;
    if (as->inst) {
        std::lock_guard<std::mutex> lock(as->inst->mutex);
        for (RuntimeAction* act : as->actions) {
            if (!act)
                continue;
            const XrAction handle = reinterpret_cast<XrAction>(act);
            as->inst->touch_bindings.erase(handle);
            as->inst->fallback_bindings.erase(handle);
            delete act;
        }
        as->actions.clear();
    } else {
        for (RuntimeAction* act : as->actions)
            delete act;
        as->actions.clear();
    }
    delete as;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrCreateAction(XrActionSet actionSet, const XrActionCreateInfo* createInfo,
                                                     XrAction* action) {
    auto* as = reinterpret_cast<RuntimeActionSet*>(actionSet);
    if (!as)
        return XR_ERROR_HANDLE_INVALID;
    if (!createInfo || !action)
        return XR_ERROR_VALIDATION_FAILURE;
    auto* act = new RuntimeAction();
    act->set = as;
    act->name = createInfo->actionName;
    act->type = createInfo->actionType;
    if (as->inst) {
        std::lock_guard<std::mutex> lock(as->inst->mutex);
        as->actions.push_back(act);
    } else {
        as->actions.push_back(act);
    }
    *action = reinterpret_cast<XrAction>(act);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrDestroyAction(XrAction action) {
    auto* act = reinterpret_cast<RuntimeAction*>(action);
    if (!act)
        return XR_ERROR_HANDLE_INVALID;
    RuntimeActionSet* as = act->set;
    if (as && as->inst) {
        std::lock_guard<std::mutex> lock(as->inst->mutex);
        as->actions.erase(std::remove(as->actions.begin(), as->actions.end(), act), as->actions.end());
        as->inst->touch_bindings.erase(action);
        as->inst->fallback_bindings.erase(action);
    } else if (as) {
        as->actions.erase(std::remove(as->actions.begin(), as->actions.end(), act), as->actions.end());
    }
    delete act;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrSuggestInteractionProfileBindings(
    XrInstance instance, const XrInteractionProfileSuggestedBinding* suggestedBindings) {
    auto* inst = reinterpret_cast<RuntimeInstance*>(instance);
    if (!inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!suggestedBindings)
        return XR_ERROR_VALIDATION_FAILURE;

    std::lock_guard<std::mutex> lock(inst->mutex);
    const std::string prof = inst->LookupPath(suggestedBindings->interactionProfile);
    const bool is_touch = (prof == "/interaction_profiles/oculus/touch_controller");
    for (uint32_t i = 0; i < suggestedBindings->countSuggestedBindings; ++i) {
        const auto& b = suggestedBindings->suggestedBindings[i];
        const std::string pstr = inst->LookupPath(b.binding);
        if (is_touch)
            inst->touch_bindings[b.action] = pstr;
        else if (inst->fallback_bindings.find(b.action) == inst->fallback_bindings.end())
            inst->fallback_bindings[b.action] = pstr;
    }
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrAttachSessionActionSets(XrSession session,
                                                                const XrSessionActionSetsAttachInfo* attachInfo) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess)
        return XR_ERROR_HANDLE_INVALID;
    if (!attachInfo)
        return XR_ERROR_VALIDATION_FAILURE;
    sess->attached_sets.clear();
    for (uint32_t i = 0; i < attachInfo->countActionSets; ++i)
        sess->attached_sets.push_back(reinterpret_cast<RuntimeActionSet*>(attachInfo->actionSets[i]));
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrSyncActions(XrSession session, const XrActionsSyncInfo* /*syncInfo*/) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->inst)
        return XR_ERROR_HANDLE_INVALID;
    sess->synced_ctrl = sess->inst->ReadLiveControl();
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrGetActionStateBoolean(XrSession session, const XrActionStateGetInfo* getInfo,
                                                              XrActionStateBoolean* state) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!getInfo || !state)
        return XR_ERROR_VALIDATION_FAILURE;

    const std::string b = sess->inst->ResolveBinding(getInfo->action);
    int hi = (b.find("/user/hand/left/") == 0) ? 0 : ((b.find("/user/hand/right/") == 0) ? 1 : -1);
    state->isActive = XR_FALSE;
    state->currentState = XR_FALSE;
    state->changedSinceLastSync = XR_FALSE;
    state->lastChangeTime = 0;
    if (hi < 0 || !sess->synced_ctrl.hands[hi].active)
        return XR_SUCCESS;

    const DevSimHandInput& h = sess->synced_ctrl.hands[hi];
    state->isActive = XR_TRUE;
    bool pressed = false;
    if (b.find("/thumbstick/click") != std::string::npos)
        pressed = (h.buttons_mask & kBtnStickClick) != 0;
    else if (b.find("/thumbstick/touch") != std::string::npos)
        pressed = (h.buttons_mask & kBtnStickTouch) != 0;
    else if (b.find("/thumbrest/touch") != std::string::npos || b.find("/trackpad/touch") != std::string::npos)
        pressed = (h.buttons_mask & kBtnThumbrestTouch) != 0;
    else if (b.find("/x/click") != std::string::npos || b.find("/a/click") != std::string::npos)
        pressed = (h.buttons_mask & kBtnPrimary) != 0;
    else if (b.find("/y/click") != std::string::npos || b.find("/b/click") != std::string::npos)
        pressed = (h.buttons_mask & kBtnSecondary) != 0;
    else if (b.find("/menu/click") != std::string::npos)
        pressed = (h.buttons_mask & kBtnMenu) != 0;
    else if (b.find("/squeeze/click") != std::string::npos)
        pressed = h.grip > 0.5f;
    else if (b.find("/select/click") != std::string::npos)
        pressed = h.trigger > 0.5f;

    state->currentState = pressed ? XR_TRUE : XR_FALSE;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrGetActionStateFloat(XrSession session, const XrActionStateGetInfo* getInfo,
                                                            XrActionStateFloat* state) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!getInfo || !state)
        return XR_ERROR_VALIDATION_FAILURE;

    const std::string b = sess->inst->ResolveBinding(getInfo->action);
    int hi = (b.find("/user/hand/left/") == 0) ? 0 : ((b.find("/user/hand/right/") == 0) ? 1 : -1);
    state->isActive = XR_FALSE;
    state->currentState = 0.0f;
    state->changedSinceLastSync = XR_FALSE;
    state->lastChangeTime = 0;
    if (hi < 0 || !sess->synced_ctrl.hands[hi].active)
        return XR_SUCCESS;

    const DevSimHandInput& h = sess->synced_ctrl.hands[hi];
    state->isActive = XR_TRUE;
    if (b.find("/trigger/value") != std::string::npos || b.find("/select/click") != std::string::npos)
        state->currentState = std::clamp(h.trigger, 0.0f, 1.0f);
    else if (b.find("/squeeze/value") != std::string::npos || b.find("/squeeze/click") != std::string::npos)
        state->currentState = std::clamp(h.grip, 0.0f, 1.0f);
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrGetActionStateVector2f(XrSession session, const XrActionStateGetInfo* getInfo,
                                                               XrActionStateVector2f* state) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!getInfo || !state)
        return XR_ERROR_VALIDATION_FAILURE;

    const std::string b = sess->inst->ResolveBinding(getInfo->action);
    int hi = (b.find("/user/hand/left/") == 0) ? 0 : ((b.find("/user/hand/right/") == 0) ? 1 : -1);
    state->isActive = XR_FALSE;
    state->currentState = {0.0f, 0.0f};
    state->changedSinceLastSync = XR_FALSE;
    state->lastChangeTime = 0;
    if (hi < 0 || !sess->synced_ctrl.hands[hi].active)
        return XR_SUCCESS;

    const DevSimHandInput& h = sess->synced_ctrl.hands[hi];
    state->isActive = XR_TRUE;
    if (b.find("/thumbstick") != std::string::npos) {
        state->currentState.x = std::clamp(h.stick_x, -1.0f, 1.0f);
        state->currentState.y = std::clamp(h.stick_y, -1.0f, 1.0f);
    }
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrApplyHapticFeedback(XrSession session, const XrHapticActionInfo* hapticInfo,
                                                            const XrHapticBaseHeader* hapticFeedback) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!hapticInfo || !hapticFeedback)
        return XR_ERROR_VALIDATION_FAILURE;
    const std::string b = sess->inst->ResolveBinding(hapticInfo->action);
    int hi = (b.find("/user/hand/left/") == 0) ? 0 : ((b.find("/user/hand/right/") == 0) ? 1 : -1);
    if (hi >= 0 && hapticFeedback->type == XR_TYPE_HAPTIC_VIBRATION) {
        const auto* vib = reinterpret_cast<const XrHapticVibration*>(hapticFeedback);
        sess->last_haptic[hi] = std::clamp(vib->amplitude, 0.0f, 1.0f);
    }
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrStopHapticFeedback(XrSession session, const XrHapticActionInfo* hapticInfo) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!hapticInfo)
        return XR_ERROR_VALIDATION_FAILURE;
    const std::string b = sess->inst->ResolveBinding(hapticInfo->action);
    int hi = (b.find("/user/hand/left/") == 0) ? 0 : ((b.find("/user/hand/right/") == 0) ? 1 : -1);
    if (hi >= 0)
        sess->last_haptic[hi] = 0.0f;
    return XR_SUCCESS;
}

XRAPI_ATTR XrResult XRAPI_CALL DevSim_xrGetCurrentInteractionProfile(XrSession session, XrPath /*topLevelUserPath*/,
                                                                     XrInteractionProfileState* interactionProfile) {
    auto* sess = reinterpret_cast<RuntimeSession*>(session);
    if (!sess || !sess->inst)
        return XR_ERROR_HANDLE_INVALID;
    if (!interactionProfile)
        return XR_ERROR_VALIDATION_FAILURE;
    std::lock_guard<std::mutex> lock(sess->inst->mutex);
    interactionProfile->interactionProfile = sess->inst->InternPath("/interaction_profiles/oculus/touch_controller");
    return XR_SUCCESS;
}

} // namespace

extern "C" {

XRAPI_ATTR XrResult XRAPI_CALL xrGetInstanceProcAddr(XrInstance instance, const char* name,
                                                     PFN_xrVoidFunction* function) {
    if (!name || !function)
        return XR_ERROR_VALIDATION_FAILURE;
    *function = nullptr;

    auto match = [&](const char* fn_name, auto fn_ptr) -> bool {
        if (std::strcmp(name, fn_name) == 0) {
            *function = reinterpret_cast<PFN_xrVoidFunction>(fn_ptr);
            return true;
        }
        return false;
    };

    // Global functions allowed with instance == XR_NULL_HANDLE
    if (match("xrEnumerateApiLayerProperties", &DevSim_xrEnumerateApiLayerProperties) ||
        match("xrEnumerateInstanceExtensionProperties", &DevSim_xrEnumerateInstanceExtensionProperties) ||
        match("xrCreateInstance", &DevSim_xrCreateInstance)) {
        return XR_SUCCESS;
    }

    if (instance == XR_NULL_HANDLE)
        return XR_ERROR_HANDLE_INVALID;

    if (match("xrGetInstanceProcAddr", &xrGetInstanceProcAddr) ||
        match("xrDestroyInstance", &DevSim_xrDestroyInstance) ||
        match("xrGetInstanceProperties", &DevSim_xrGetInstanceProperties) ||
        match("xrResultToString", &DevSim_xrResultToString) ||
        match("xrStringToPath", &DevSim_xrStringToPath) ||
        match("xrPathToString", &DevSim_xrPathToString) ||
        match("xrGetSystem", &DevSim_xrGetSystem) ||
        match("xrGetSystemProperties", &DevSim_xrGetSystemProperties) ||
        match("xrEnumerateViewConfigurations", &DevSim_xrEnumerateViewConfigurations) ||
        match("xrEnumerateViewConfigurationViews", &DevSim_xrEnumerateViewConfigurationViews) ||
        match("xrEnumerateEnvironmentBlendModes", &DevSim_xrEnumerateEnvironmentBlendModes) ||
        match("xrGetD3D11GraphicsRequirementsKHR", &DevSim_xrGetD3D11GraphicsRequirementsKHR) ||
        match("xrCreateSession", &DevSim_xrCreateSession) ||
        match("xrDestroySession", &DevSim_xrDestroySession) ||
        match("xrBeginSession", &DevSim_xrBeginSession) ||
        match("xrEndSession", &DevSim_xrEndSession) ||
        match("xrRequestExitSession", &DevSim_xrRequestExitSession) ||
        match("xrPollEvent", &DevSim_xrPollEvent) ||
        match("xrCreateReferenceSpace", &DevSim_xrCreateReferenceSpace) ||
        match("xrCreateActionSpace", &DevSim_xrCreateActionSpace) ||
        match("xrDestroySpace", &DevSim_xrDestroySpace) ||
        match("xrLocateSpace", &DevSim_xrLocateSpace) ||
        match("xrLocateViews", &DevSim_xrLocateViews) ||
        match("xrEnumerateSwapchainFormats", &DevSim_xrEnumerateSwapchainFormats) ||
        match("xrCreateSwapchain", &DevSim_xrCreateSwapchain) ||
        match("xrDestroySwapchain", &DevSim_xrDestroySwapchain) ||
        match("xrEnumerateSwapchainImages", &DevSim_xrEnumerateSwapchainImages) ||
        match("xrAcquireSwapchainImage", &DevSim_xrAcquireSwapchainImage) ||
        match("xrWaitSwapchainImage", &DevSim_xrWaitSwapchainImage) ||
        match("xrReleaseSwapchainImage", &DevSim_xrReleaseSwapchainImage) ||
        match("xrWaitFrame", &DevSim_xrWaitFrame) ||
        match("xrBeginFrame", &DevSim_xrBeginFrame) ||
        match("xrEndFrame", &DevSim_xrEndFrame) ||
        match("xrCreateActionSet", &DevSim_xrCreateActionSet) ||
        match("xrDestroyActionSet", &DevSim_xrDestroyActionSet) ||
        match("xrCreateAction", &DevSim_xrCreateAction) ||
        match("xrDestroyAction", &DevSim_xrDestroyAction) ||
        match("xrSuggestInteractionProfileBindings", &DevSim_xrSuggestInteractionProfileBindings) ||
        match("xrAttachSessionActionSets", &DevSim_xrAttachSessionActionSets) ||
        match("xrSyncActions", &DevSim_xrSyncActions) ||
        match("xrGetActionStateBoolean", &DevSim_xrGetActionStateBoolean) ||
        match("xrGetActionStateFloat", &DevSim_xrGetActionStateFloat) ||
        match("xrGetActionStateVector2f", &DevSim_xrGetActionStateVector2f) ||
        match("xrApplyHapticFeedback", &DevSim_xrApplyHapticFeedback) ||
        match("xrStopHapticFeedback", &DevSim_xrStopHapticFeedback) ||
        match("xrGetCurrentInteractionProfile", &DevSim_xrGetCurrentInteractionProfile)) {
        return XR_SUCCESS;
    }

    return XR_ERROR_FUNCTION_UNSUPPORTED;
}

XRAPI_ATTR XrResult XRAPI_CALL xrNegotiateLoaderRuntimeInterface(const XrNegotiateLoaderInfo* loaderInfo,
                                                                 XrNegotiateRuntimeRequest* runtimeRequest) {
    if (!loaderInfo || !runtimeRequest)
        return XR_ERROR_INITIALIZATION_FAILED;
    if (loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        loaderInfo->structVersion != XR_LOADER_INFO_STRUCT_VERSION ||
        loaderInfo->structSize != sizeof(XrNegotiateLoaderInfo)) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (runtimeRequest->structType != XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST ||
        runtimeRequest->structVersion != XR_RUNTIME_INFO_STRUCT_VERSION ||
        runtimeRequest->structSize != sizeof(XrNegotiateRuntimeRequest)) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    if (loaderInfo->minInterfaceVersion > XR_CURRENT_LOADER_RUNTIME_VERSION ||
        loaderInfo->maxInterfaceVersion < XR_CURRENT_LOADER_RUNTIME_VERSION) {
        return XR_ERROR_INITIALIZATION_FAILED;
    }

    runtimeRequest->runtimeInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
    runtimeRequest->runtimeApiVersion = XR_API_VERSION_1_0;
    runtimeRequest->getInstanceProcAddr = &xrGetInstanceProcAddr;
    return XR_SUCCESS;
}

} // extern "C"
