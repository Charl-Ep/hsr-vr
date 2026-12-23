#include "OpenXrSession.hpp"
#include "SpatialUiRenderer.hpp"
#include "VigemBusX360.hpp"
#include "XrControllerActions.hpp"
#include "XrStereoSwapchains.hpp"

#include <hksr_vr/GamepadMapper.hpp>
#include <hksr_vr/SpatialInteractionState.hpp>
#include <hksr_vr/VrMath.hpp>
#include <hksr_vr/VrPresets.hpp>
#include <hksr_vr/desktop/SharedTextureConsumer.hpp>

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <share.h>
#include <vector>

namespace hksr::vr::bridge {
namespace {

using Microsoft::WRL::ComPtr;

class BridgeLogger {
  public:
    BridgeLogger() : start_tick_(GetTickCount64()) {
        wchar_t exe_path[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exe_path, MAX_PATH)) {
            const auto dir = std::filesystem::path(exe_path).parent_path();
            const auto cur = dir / L"hksr-vr.log";
            const auto prev = dir / L"hksr-vr-prev.log";
            std::error_code ec;
            std::filesystem::remove(prev, ec);
            if (std::filesystem::exists(cur, ec) && !ec)
                std::filesystem::rename(cur, prev, ec);
            file_ = _wfsopen(cur.c_str(), L"w", _SH_DENYNO);
        }
    }

    ~BridgeLogger() {
        if (file_) {
            std::fclose(file_);
            file_ = nullptr;
        }
    }

    void Write(const char* level, const std::string& msg) noexcept {
        constexpr std::size_t kCap = 8u * 1024u * 1024u;
        if (!file_ || bytes_ >= kCap)
            return;
        SYSTEMTIME st{};
        GetLocalTime(&st);
        const auto now_tick = GetTickCount64();
        const auto rel_ms = (now_tick >= start_tick_) ? (now_tick - start_tick_) : 0ull;
        const int n = std::fprintf(file_, "[%04u-%02u-%02u %02u:%02u:%02u.%03u +%llums tid=%lu %s vr] %s\n",
                                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                                   static_cast<unsigned long long>(rel_ms), GetCurrentThreadId(), level, msg.c_str());
        if (n > 0)
            bytes_ += static_cast<std::size_t>(n);
        std::fflush(file_);
    }

    void LogOnChange(std::string& slot, const char* tag, const std::string& value) noexcept {
        if (slot == value)
            return;
        slot = value;
        Write("INF", std::string(tag) + ": " + value);
    }

  private:
    FILE* file_ = nullptr;
    std::uint64_t start_tick_ = 0;
    std::size_t bytes_ = 0;
};

std::string XrErrorText(XrInstance instance, XrResult r) {
    char buf[XR_MAX_RESULT_STRING_SIZE]{};
    if (instance != XR_NULL_HANDLE && XR_SUCCEEDED(xrResultToString(instance, r, buf)))
        return std::string(buf);
    return "XrResult=" + std::to_string(static_cast<int>(r));
}

bool CreateD3D11ForAdapter(const LUID& luid, D3D_FEATURE_LEVEL min_level,
                           ComPtr<ID3D11Device>& out_dev,
                           ComPtr<ID3D11DeviceContext>& out_ctx,
                           std::string& err) {
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        err = "CreateDXGIFactory1 failed hr=" + std::to_string(static_cast<unsigned long>(hr));
        return false;
    }

    ComPtr<IDXGIAdapter1> chosen;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND)
            break;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) &&
            desc.AdapterLuid.HighPart == luid.HighPart &&
            desc.AdapterLuid.LowPart == luid.LowPart) {
            chosen = adapter;
            break;
        }
    }
    if (!chosen) {
        err = "Matching DXGI adapter for OpenXR LUID not found";
        return false;
    }

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL actual = D3D_FEATURE_LEVEL_11_0;
    hr = D3D11CreateDevice(chosen.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                           D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                           static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                           &out_dev, &actual, &out_ctx);
    if (FAILED(hr) || actual < min_level) {
        err = "D3D11CreateDevice failed hr=" + std::to_string(static_cast<unsigned long>(hr));
        return false;
    }
    return true;
}

} // namespace

OpenXrBridgeWorker::OpenXrBridgeWorker() {
    if (!settings_store_.Load(settings_) && !settings_store_.FileExists()) {
        // Persist initial default INI beside HksrVr.exe ONLY when genuinely missing (never clobber locked INI).
        (void)settings_store_.SaveAtomic(settings_);
    }
    telemetry_.settings_path = settings_store_.FilePath().string();
    telemetry_.effective_language = ResolveEffectiveLanguage(settings_.language, 0u);
}

OpenXrBridgeWorker::~OpenXrBridgeWorker() {
    Stop();
}

void OpenXrBridgeWorker::Start() {
    if (worker_.joinable())
        return;
    stop_.store(false, std::memory_order_release);
    worker_ = std::thread([this]() { ThreadMain(); });
}

void OpenXrBridgeWorker::Stop() {
    stop_.store(true, std::memory_order_release);
    if (worker_.joinable())
        worker_.join();
}

void OpenXrBridgeWorker::RequestRecenter() noexcept {
    external_recenter_counter_.fetch_add(1u, std::memory_order_acq_rel);
}

void OpenXrBridgeWorker::RequestReconnect() noexcept {
    reconnect_counter_.fetch_add(1u, std::memory_order_acq_rel);
}

BridgeTelemetry OpenXrBridgeWorker::Telemetry() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return telemetry_;
}

std::wstring OpenXrBridgeWorker::SettingsFilePath() const {
    return settings_store_.FilePath().wstring();
}

void OpenXrBridgeWorker::ThreadMain() {
    SharedStateRegion shared;
    std::string shm_err;
    (void)shared.OpenOrCreate(&shm_err);

    VigemBusX360 virtual_gamepad;
    VrGamepadMapper gamepad_mapper;
    SpatialInteractionState spatial_state;

    const std::uint32_t self_pid = static_cast<std::uint32_t>(GetCurrentProcessId());
    std::uint64_t pose_seq = 0;
    std::uint32_t tracking_epoch = static_cast<std::uint32_t>((NowMonotonicMs() & 0xFFFFu) | 1u);
    std::uint32_t local_recenter_counter = 0;
    std::uint32_t local_free_reset_counter = 0;
    std::uint32_t last_seen_ext_recenter = external_recenter_counter_.load(std::memory_order_acquire);
    std::uint32_t last_seen_reconnect = reconnect_counter_.load(std::memory_order_acquire);
    bool waiting_user_reconnect = false;

    VrSettings cfg{};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cfg = settings_;
    }

    BridgeLogger blog;
    blog.Write("INF", "HksrVr worker started; pid=" + std::to_string(self_pid));
    std::string logged_xr_status;
    std::string logged_tex_status;
    std::string logged_gp_status;

    auto publish_idle = [&](const std::string& xr_status, const std::string& runtime_name,
                            bool openxr_ready, bool wait_reconnect) {
        blog.LogOnChange(logged_xr_status, "xr", xr_status + (runtime_name.empty() ? "" : (" [" + runtime_name + "]")));
        if (!shared.IsOpen())
            (void)shared.OpenOrCreate(&shm_err);
        const std::uint64_t now = NowMonotonicMs();
        GameToBridgePayload gp{};
        bool game_alive = false;
        if (shared.IsOpen()) {
            shared.ClearAllConsumerLockedSlots();
            if (shared.ReadGame(gp) && gp.game_pid != 0 &&
                (now >= gp.heartbeat_ms ? (now - gp.heartbeat_ms) < 2500u : true)) {
                game_alive = true;
            }
            BridgeToGamePayload bp{};
            bp.bridge_pid = self_pid;
            bp.tracking_session_epoch = tracking_epoch;
            bp.anchor_mode = static_cast<std::uint32_t>(cfg.anchor_mode);
            bp.vr_res_tier_scale = cfg.vr_res_tier_scale;
            bp.recenter_counter = local_recenter_counter;
            bp.free_reset_counter = local_free_reset_counter;
            bp.hud_visible = 1u;
            bp.disable_capsule_ao = cfg.disable_capsule_ao ? 1u : 0u;
            bp.disable_close_dither = cfg.disable_close_dither ? 1u : 0u;
            bp.temporal_mode = static_cast<std::uint32_t>(cfg.temporal_mode);
            bp.world_scale = cfg.world_scale;
            bp.scale_mode = static_cast<std::uint32_t>(cfg.scale_mode);
            bp.user_eye_height_m = cfg.user_eye_height_m;
            bp.near_clip = cfg.near_clip;
            bp.hmd_valid = 0u;
            bp.openxr_session_running = 0u;
            bp.should_render = 0u;
            bp.heartbeat_ms = now;
            bp.fp_enabled = cfg.fp_enabled ? 1u : 0u;
            bp.fp_sub_mode = static_cast<std::uint32_t>(cfg.fp_sub_mode);
            bp.fp_head_hide_mode = static_cast<std::uint32_t>(cfg.fp_head_hide_mode);
            bp.fp_eye_forward_m = cfg.fp_eye_forward_m;
            bp.fp_eye_up_m = cfg.fp_eye_up_m;
            shared.WriteBridge(bp);
        }

        if (virtual_gamepad.IsPluggedIn()) {
            gamepad_mapper.Reset();
            (void)virtual_gamepad.SubmitNeutral();
        }

        std::lock_guard<std::mutex> lock(mutex_);
        telemetry_.openxr_ready = openxr_ready;
        telemetry_.session_running = false;
        telemetry_.hmd_tracking = false;
        telemetry_.waiting_reconnect = wait_reconnect;
        telemetry_.runtime_name = runtime_name;
        telemetry_.xr_status = xr_status;
        telemetry_.gamepad_plugged = virtual_gamepad.IsPluggedIn();
        telemetry_.gamepad_status = virtual_gamepad.StatusText();
        telemetry_.game_connected = game_alive;
        telemetry_.shared_textures_bound = false;
        telemetry_.active_swapchain_w = 0;
        telemetry_.active_swapchain_h = 0;
        telemetry_.texture_status = game_alive ? "Game connected (VR standby)" : "Waiting for StarRail + Hksr.Vr.dll";
        telemetry_.effective_language =
            ResolveEffectiveLanguage(cfg.language, game_alive ? gp.game_language : 0u);
        blog.LogOnChange(logged_tex_status, "tex", telemetry_.texture_status);
        blog.LogOnChange(logged_gp_status, "gamepad", telemetry_.gamepad_status);
    };

    while (!stop_.load(std::memory_order_acquire)) {
        const std::uint64_t idle_now = NowMonotonicMs();
        const bool merged_idle = settings_store_.Tick(idle_now, &cfg);
        const bool reloaded_idle = settings_store_.PollExternalReload(cfg, idle_now);
        if (merged_idle || reloaded_idle) {
            std::lock_guard<std::mutex> lock(mutex_);
            settings_ = cfg;
        }

        const std::uint32_t cur_reconn = reconnect_counter_.load(std::memory_order_acquire);
        if (cur_reconn != last_seen_reconnect) {
            last_seen_reconnect = cur_reconn;
            waiting_user_reconnect = false;
        }

        // After explicit XR_SESSION_STATE_EXITING, remain idle until the user requests reconnect.
        if (waiting_user_reconnect) {
            publish_idle("OpenXR exited by headset (click Reconnect to resume)", "", false, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            continue;
        }

        // 1. Create OpenXR instance with XR_KHR_D3D11_enable
        const char* exts[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
        XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
        strcpy_s(ici.applicationInfo.applicationName, "HKSR VR");
        ici.applicationInfo.applicationVersion = 17;
        strcpy_s(ici.applicationInfo.engineName, "HKSR-VR");
        ici.applicationInfo.engineVersion = 17;
        ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
        ici.enabledExtensionCount = 1;
        ici.enabledExtensionNames = exts;

        XrInstance instance = XR_NULL_HANDLE;
        XrResult res = xrCreateInstance(&ici, &instance);
        if (XR_FAILED(res) || instance == XR_NULL_HANDLE) {
            publish_idle("Waiting for OpenXR runtime (" + XrErrorText(XR_NULL_HANDLE, res) + ")", "", false, false);
            for (int i = 0; i < 10 && !stop_.load(std::memory_order_acquire); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        XrInstanceProperties inst_props{XR_TYPE_INSTANCE_PROPERTIES};
        std::string runtime_name = "OpenXR";
        if (XR_SUCCEEDED(xrGetInstanceProperties(instance, &inst_props)))
            runtime_name = inst_props.runtimeName;

        XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
        sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        XrSystemId sys_id = XR_NULL_SYSTEM_ID;
        res = xrGetSystem(instance, &sgi, &sys_id);
        if (XR_FAILED(res) || sys_id == XR_NULL_SYSTEM_ID) {
            xrDestroyInstance(instance);
            publish_idle("No HMD detected (" + XrErrorText(XR_NULL_HANDLE, res) + ")", runtime_name, false, false);
            for (int i = 0; i < 10 && !stop_.load(std::memory_order_acquire); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        std::uint32_t view_count = 0;
        XrViewConfigurationView cfg_views[2]{{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
        res = xrEnumerateViewConfigurationViews(instance, sys_id, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2,
                                                &view_count, cfg_views);
        if (XR_FAILED(res) || view_count < 2) {
            xrDestroyInstance(instance);
            publish_idle("OpenXR stereo view config unavailable", runtime_name, false, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        const std::uint32_t rec_w = cfg_views[0].recommendedImageRectWidth;
        const std::uint32_t rec_h = cfg_views[0].recommendedImageRectHeight;
        const std::uint32_t max_w = std::min(cfg_views[0].maxImageRectWidth, cfg_views[1].maxImageRectWidth);
        const std::uint32_t max_h = std::min(cfg_views[0].maxImageRectHeight, cfg_views[1].maxImageRectHeight);

        PFN_xrGetD3D11GraphicsRequirementsKHR pfn_reqs = nullptr;
        res = xrGetInstanceProcAddr(instance, "xrGetD3D11GraphicsRequirementsKHR",
                                    reinterpret_cast<PFN_xrVoidFunction*>(&pfn_reqs));
        XrGraphicsRequirementsD3D11KHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
        if (XR_FAILED(res) || !pfn_reqs || XR_FAILED(pfn_reqs(instance, sys_id, &reqs))) {
            xrDestroyInstance(instance);
            publish_idle("xrGetD3D11GraphicsRequirementsKHR failed", runtime_name, false, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        ComPtr<ID3D11Device> d3d_dev;
        ComPtr<ID3D11DeviceContext> d3d_ctx;
        std::string d3d_err;
        if (!CreateD3D11ForAdapter(reqs.adapterLuid, reqs.minFeatureLevel, d3d_dev, d3d_ctx, d3d_err)) {
            xrDestroyInstance(instance);
            publish_idle(d3d_err, runtime_name, false, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        ComPtr<ID3D11Device1> d3d_dev1;
        if (FAILED(d3d_dev.As(&d3d_dev1))) {
            xrDestroyInstance(instance);
            publish_idle("ID3D11Device1 unavailable", runtime_name, false, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
        binding.device = d3d_dev.Get();
        XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
        sci.next = &binding;
        sci.systemId = sys_id;

        XrSession session = XR_NULL_HANDLE;
        res = xrCreateSession(instance, &sci, &session);
        if (XR_FAILED(res) || session == XR_NULL_HANDLE) {
            xrDestroyInstance(instance);
            publish_idle("xrCreateSession failed (" + XrErrorText(XR_NULL_HANDLE, res) + ")", runtime_name, false,
                         false);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        XrSpace local_space = XR_NULL_HANDLE;
        XrSpace stage_space = XR_NULL_HANDLE;
        XrSpace view_space = XR_NULL_HANDLE;
        auto create_ref_space = [&](XrReferenceSpaceType type, XrSpace& out) {
            XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
            rsci.referenceSpaceType = type;
            rsci.poseInReferenceSpace.orientation = {0.0f, 0.0f, 0.0f, 1.0f};
            rsci.poseInReferenceSpace.position = {0.0f, 0.0f, 0.0f};
            if (XR_FAILED(xrCreateReferenceSpace(session, &rsci, &out)))
                out = XR_NULL_HANDLE;
        };
        create_ref_space(XR_REFERENCE_SPACE_TYPE_LOCAL, local_space);
        create_ref_space(XR_REFERENCE_SPACE_TYPE_STAGE, stage_space);
        create_ref_space(XR_REFERENCE_SPACE_TYPE_VIEW, view_space);

        std::uint32_t fmt_count = 0;
        (void)xrEnumerateSwapchainFormats(session, 0, &fmt_count, nullptr);
        std::vector<std::int64_t> fmts(fmt_count);
        if (fmt_count > 0)
            (void)xrEnumerateSwapchainFormats(session, fmt_count, &fmt_count, fmts.data());
        std::int64_t chosen_fmt = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        const DXGI_FORMAT prefs[] = {
            DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
            DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
            DXGI_FORMAT_R8G8B8A8_UNORM,
            DXGI_FORMAT_B8G8R8A8_UNORM,
        };
        for (DXGI_FORMAT pf : prefs) {
            if (std::find(fmts.begin(), fmts.end(), static_cast<std::int64_t>(pf)) != fmts.end()) {
                chosen_fmt = static_cast<std::int64_t>(pf);
                break;
            }
        }

        XrStereoSwapchains swapchains;
        StereoBlitter blitter;
        std::string blitter_err;
        (void)blitter.Init(d3d_dev.Get(), blitter_err);

        XrControllerActions xr_actions;
        (void)xr_actions.InitAndAttach(instance, session);

        SpatialUiRenderer spatial_renderer;
        (void)spatial_renderer.Initialize(d3d_dev.Get(), d3d_ctx.Get());

        desktop::SharedTextureConsumer consumer;
        std::string tex_status = "Waiting for StarRail + Hksr.Vr.dll";

        Microsoft::WRL::ComPtr<ID3D11Query> gpu_read_query;
        {
            D3D11_QUERY_DESC qd{};
            qd.Query = D3D11_QUERY_EVENT;
            (void)d3d_dev->CreateQuery(&qd, &gpu_read_query);
        }
        bool gpu_read_pending = false;

        // Bump tracking session epoch so StarRail resets anchor/mouse latches cleanly for this new session!
        ++tracking_epoch;
        spatial_state.Reset(cfg);

        auto wait_prev_gpu_reads = [&](std::uint64_t timeout_ms = 4u) noexcept -> bool {
            if (!gpu_read_pending || !gpu_read_query)
                return true;
            const std::uint64_t t0 = NowMonotonicMs();
            for (;;) {
                const HRESULT hr = d3d_ctx->GetData(gpu_read_query.Get(), nullptr, 0, 0);
                if (hr != S_FALSE) {
                    gpu_read_pending = false;
                    return true;
                }
                if (NowMonotonicMs() - t0 >= timeout_ms)
                    return false;
                SwitchToThread();
            }
        };

        auto cleanup = [&]() {
            (void)wait_prev_gpu_reads(250u);
            shared.ClearAllConsumerLockedSlots();
            gpu_read_query.Reset();
            spatial_renderer.Shutdown();
            consumer.Reset();
            blitter.Reset();
            swapchains.Destroy();
            xr_actions.Destroy();
            if (view_space != XR_NULL_HANDLE)
                xrDestroySpace(view_space);
            if (stage_space != XR_NULL_HANDLE)
                xrDestroySpace(stage_space);
            if (local_space != XR_NULL_HANDLE)
                xrDestroySpace(local_space);
            if (session != XR_NULL_HANDLE)
                xrDestroySession(session);
            if (instance != XR_NULL_HANDLE)
                xrDestroyInstance(instance);
            gamepad_mapper.Reset();
            if (virtual_gamepad.IsPluggedIn())
                (void)virtual_gamepad.SubmitNeutral();
            settings_store_.FlushNow();
        };

        if (local_space == XR_NULL_HANDLE) {
            cleanup();
            publish_idle("OpenXR LOCAL reference space unavailable", runtime_name, false, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        XrSessionState session_state = XR_SESSION_STATE_UNKNOWN;
        bool session_running = false;
        bool exit_session_loop = false;
        bool pending_ref_space_recenter = false;
        XrTime pending_ref_change_time = 0;
        std::uint64_t submitted = 0;
        std::uint64_t last_haptic_ms = 0;
        bool left_haptic_was_on = false;
        bool right_haptic_was_on = false;
        std::uint64_t last_frame_ms = NowMonotonicMs();
        GameToBridgePayload cached_gp{};
        std::uint64_t cached_gp_ms = 0;
        bool has_locked_frame = false;
        GameToBridgePayload locked_gp{};
        std::uint32_t reused_busy_cnt = 0;
        std::uint32_t reserve_fail_cnt = 0;
        std::uint32_t blank_fallback_cnt = 0;
        std::uint64_t last_sync_diag_ms = 0;

        while (!stop_.load(std::memory_order_acquire) && !exit_session_loop) {
            const std::uint32_t rc_now = reconnect_counter_.load(std::memory_order_acquire);
            if (rc_now != last_seen_reconnect) {
                last_seen_reconnect = rc_now;
                exit_session_loop = true;
                break;
            }

            // Poll OpenXR session and reference-space events.
            XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
            while (true) {
                const XrResult pr = xrPollEvent(instance, &ev);
                if (pr == XR_EVENT_UNAVAILABLE)
                    break;
                if (XR_FAILED(pr)) {
                    exit_session_loop = true;
                    break;
                }
                if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                    const auto* sc = reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev);
                    session_state = sc->state;
                    if (session_state == XR_SESSION_STATE_READY) {
                        XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
                        bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        const XrResult br = xrBeginSession(session, &bi);
                        if (XR_SUCCEEDED(br)) {
                            session_running = true;
                        } else {
                            exit_session_loop = true;
                            break;
                        }
                    } else if (session_state == XR_SESSION_STATE_STOPPING) {
                        (void)xrEndSession(session);
                        session_running = false;
                    } else if (session_state == XR_SESSION_STATE_EXITING) {
                        session_running = false;
                        waiting_user_reconnect = true;
                        exit_session_loop = true;
                        break;
                    } else if (session_state == XR_SESSION_STATE_LOSS_PENDING) {
                        session_running = false;
                        exit_session_loop = true;
                        break;
                    }
                } else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
                    const auto* rsc = reinterpret_cast<const XrEventDataReferenceSpaceChangePending*>(&ev);
                    if (rsc->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL ||
                        rsc->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE) {
                        pending_ref_space_recenter = true;
                        pending_ref_change_time = rsc->changeTime;
                    }
                } else if (ev.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
                    exit_session_loop = true;
                    break;
                }
                ev = {XR_TYPE_EVENT_DATA_BUFFER};
            }
            if (exit_session_loop)
                break;

            const std::uint64_t poll_ms = NowMonotonicMs();
            {
                const std::uint32_t prev_hand = cfg.default_panel_hand;
                const VrInteractMode prev_mode = cfg.default_interact_mode;
                const bool merged_tick = settings_store_.Tick(poll_ms, &cfg);
                const bool reloaded = settings_store_.PollExternalReload(cfg, poll_ms);
                if (merged_tick || reloaded) {
                    if (cfg.default_panel_hand != prev_hand || cfg.default_interact_mode != prev_mode)
                        spatial_state.ApplyPersistedPreferences(cfg);
                    std::lock_guard<std::mutex> lock(mutex_);
                    settings_ = cfg;
                }
            }

            std::uint32_t desired_w = rec_w;
            std::uint32_t desired_h = rec_h;
            ComputeVrTierResolution(rec_w, rec_h, cfg.vr_res_tier_scale, desired_w, desired_h, 256u, 10240u, 10240u);

            if (!session_running) {
                publish_idle("OpenXR connected; waiting for HMD awake (state=" +
                                 std::to_string(static_cast<int>(session_state)) + ")",
                             runtime_name, true, false);
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }

            std::string sc_err;
            if (!swapchains.EnsureCreated(session, d3d_dev.Get(), chosen_fmt, desired_w, desired_h, max_w, max_h,
                                          sc_err)) {
                exit_session_loop = true;
                break;
            }

            XrFrameWaitInfo fwi{XR_TYPE_FRAME_WAIT_INFO};
            XrFrameState fs{XR_TYPE_FRAME_STATE};
            if (XR_FAILED(xrWaitFrame(session, &fwi, &fs))) {
                exit_session_loop = true;
                break;
            }

            XrFrameBeginInfo fbi{XR_TYPE_FRAME_BEGIN_INFO};
            if (XR_FAILED(xrBeginFrame(session, &fbi))) {
                exit_session_loop = true;
                break;
            }

            // Apply deferred reference space change once predictedDisplayTime reaches changeTime.
            if (pending_ref_space_recenter &&
                (pending_ref_change_time == 0 || fs.predictedDisplayTime >= pending_ref_change_time)) {
                ++local_recenter_counter;
                pending_ref_space_recenter = false;
                pending_ref_change_time = 0;
            }

            const std::uint64_t frame_ms = NowMonotonicMs();
            {
                const std::uint32_t prev_hand = cfg.default_panel_hand;
                const VrInteractMode prev_mode = cfg.default_interact_mode;
                if (settings_store_.Tick(frame_ms, &cfg)) {
                    if (cfg.default_panel_hand != prev_hand || cfg.default_interact_mode != prev_mode)
                        spatial_state.ApplyPersistedPreferences(cfg);
                    std::lock_guard<std::mutex> lock(mutex_);
                    settings_ = cfg;
                }
            }

            GameToBridgePayload gp{};
            bool has_game = false;
            if (shared.IsOpen() && shared.ReadGame(gp)) {
                cached_gp = gp;
                cached_gp_ms = frame_ms;
                has_game = true;
            } else if (cached_gp_ms != 0 && (frame_ms - cached_gp_ms) <= 250u) {
                gp = cached_gp;
                has_game = true;
            }
            const float dt_seconds = std::clamp(
                (frame_ms > last_frame_ms) ? (static_cast<float>(frame_ms - last_frame_ms) * 0.001f) : 0.011f,
                0.001f, 0.10f);
            last_frame_ms = frame_ms;
            const bool game_alive =
                has_game && gp.game_pid != 0 && (frame_ms >= gp.heartbeat_ms ? (frame_ms - gp.heartbeat_ms) < 2500u : true);

            // Sync shared textures before SpatialInteractionState::Update so hud_renderable is current.
            const bool want_binding = (game_alive && gp.textures_ready && gp.texture_generation != 0);
            const bool binding_changing =
                consumer.Valid() &&
                (!want_binding || consumer.GamePid() != gp.game_pid || consumer.Generation() != gp.texture_generation);
            if (binding_changing) {
                (void)wait_prev_gpu_reads(50u);
                shared.ClearAllConsumerLockedSlots();
                has_locked_frame = false;
            }
            if (want_binding) {
                (void)consumer.SyncBinding(d3d_dev.Get(), d3d_dev1.Get(), gp, frame_ms, tex_status);
            } else {
                if (consumer.Valid())
                    consumer.Reset();
                has_locked_frame = false;
                tex_status = game_alive ? "Game connected (VR rendering idle)" : "Waiting for StarRail + Hksr.Vr.dll";
            }

            // Locate stereo views + head pose + STAGE eye height
            XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
            vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            vli.displayTime = fs.predictedDisplayTime;
            vli.space = local_space;
            XrViewState vs{XR_TYPE_VIEW_STATE};
            XrView views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
            std::uint32_t out_view_count = 0;
            const XrResult vr = xrLocateViews(session, &vli, &vs, 2, &out_view_count, views);
            const bool tracking_ok =
                XR_SUCCEEDED(vr) && out_view_count == 2 &&
                ((vs.viewStateFlags & (XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT)) ==
                 (XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT));

            bool stage_ok = false;
            float stage_eye_y = 0.0f;
            if (stage_space != XR_NULL_HANDLE && view_space != XR_NULL_HANDLE) {
                XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
                if (XR_SUCCEEDED(xrLocateSpace(view_space, stage_space, fs.predictedDisplayTime, &loc)) &&
                    (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
                    stage_ok = true;
                    stage_eye_y = loc.pose.position.y;
                }
            }

            float live_ipd_mm = 64.0f;
            XrPoseData head_pose{};
            if (tracking_ok) {
                XrPoseData lp{}, rp{};
                lp.pos[0] = views[0].pose.position.x;
                lp.pos[1] = views[0].pose.position.y;
                lp.pos[2] = views[0].pose.position.z;
                rp.pos[0] = views[1].pose.position.x;
                rp.pos[1] = views[1].pose.position.y;
                rp.pos[2] = views[1].pose.position.z;
                const float ipd_m = ComputePhysicalIpdMeters(lp, rp);
                if (ipd_m > 0.040f && ipd_m < 0.090f)
                    live_ipd_mm = ipd_m * 1000.0f;

                bool have_view_head = false;
                if (view_space != XR_NULL_HANDLE && local_space != XR_NULL_HANDLE) {
                    XrSpaceLocation hloc{XR_TYPE_SPACE_LOCATION};
                    constexpr XrSpaceLocationFlags kNeed =
                        XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
                    if (XR_SUCCEEDED(xrLocateSpace(view_space, local_space, fs.predictedDisplayTime, &hloc)) &&
                        (hloc.locationFlags & kNeed) == kNeed) {
                        head_pose.pos[0] = hloc.pose.position.x;
                        head_pose.pos[1] = hloc.pose.position.y;
                        head_pose.pos[2] = hloc.pose.position.z;
                        head_pose.quat[0] = hloc.pose.orientation.x;
                        head_pose.quat[1] = hloc.pose.orientation.y;
                        head_pose.quat[2] = hloc.pose.orientation.z;
                        head_pose.quat[3] = hloc.pose.orientation.w;
                        have_view_head = true;
                    }
                }
                if (!have_view_head) {
                    head_pose.pos[0] = 0.5f * (views[0].pose.position.x + views[1].pose.position.x);
                    head_pose.pos[1] = 0.5f * (views[0].pose.position.y + views[1].pose.position.y);
                    head_pose.pos[2] = 0.5f * (views[0].pose.position.z + views[1].pose.position.z);
                    head_pose.quat[0] = views[0].pose.orientation.x;
                    head_pose.quat[1] = views[0].pose.orientation.y;
                    head_pose.quat[2] = views[0].pose.orientation.z;
                    head_pose.quat[3] = views[0].pose.orientation.w;
                }
            }

            // Read OpenXR controller actions
            VrControllerSnapshot ctrl_snap{};
            SpatialHandState spatial_hands[2]{};
            std::string sync_diag;
            const bool actions_focused =
                xr_actions.SyncAndRead(instance, session, local_space, fs.predictedDisplayTime, ctrl_snap,
                                       spatial_hands, sync_diag);

            // Latch physical standing eye height once from valid OpenXR STAGE floor when embodied scale is active.
            if (cfg.scale_mode == ScaleMode::FirstPersonEmbodied && !cfg.user_height_calibrated &&
                TryCapturePhysicalEyeHeight(stage_ok, stage_eye_y, cfg.user_eye_height_m, cfg.user_height_calibrated)) {
                settings_store_.MarkDirty(cfg, frame_ms);
            }

            const bool use_game = game_alive && gp.vr_rendering_active && consumer.Valid() && blitter.Valid();
            ID3D11ShaderResourceView* bound_hud_srv =
                (use_game && gp.hud.ready != 0u && gp.hud.width >= 64u && gp.hud.height >= 64u)
                    ? consumer.HudSrv(gp.hud.slot)
                    : nullptr;

            SpatialFrameInput sp_in{};
            sp_in.dt_seconds = dt_seconds;
            sp_in.now_ms = frame_ms;
            sp_in.head_valid = tracking_ok;
            sp_in.head_pose = head_pose;
            sp_in.hand[0] = spatial_hands[0];
            sp_in.hand[1] = spatial_hands[1];
            sp_in.rec_w = rec_w;
            sp_in.rec_h = rec_h;
            sp_in.stage_floor_valid = stage_ok;
            sp_in.stage_eye_height_m = stage_eye_y;
            sp_in.game_connected = game_alive;
            sp_in.hud_renderable = spatial_renderer.IsReady() && (bound_hud_srv != nullptr);
            if (game_alive)
                sp_in.game = gp;

            const std::uint32_t ext_rec = external_recenter_counter_.load(std::memory_order_acquire);
            if (ext_rec != last_seen_ext_recenter) {
                last_seen_ext_recenter = ext_rec;
                spatial_state.RequestRecenterMode();
            }

            const SpatialFrameOutput sp_out =
                spatial_state.Update(sp_in, cfg, local_recenter_counter, local_free_reset_counter);
            if (sp_out.settings_mutated) {
                SanitizeVrSettings(cfg);
                settings_store_.MarkDirty(cfg, frame_ms);
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    settings_ = cfg;
                }
                ComputeVrTierResolution(rec_w, rec_h, cfg.vr_res_tier_scale, desired_w, desired_h, 256u, 10240u, 10240u);
            }
            if (sp_out.haptic_hand >= 0 && cfg.enable_haptics) {
                if (sp_out.haptic_hand == 2) {
                    xr_actions.ApplyHaptic(session, 0, sp_out.haptic_amp, 175.0f, 65'000'000LL);
                    xr_actions.ApplyHaptic(session, 1, sp_out.haptic_amp, 175.0f, 65'000'000LL);
                } else {
                    xr_actions.ApplyHaptic(session, sp_out.haptic_hand, sp_out.haptic_amp, 210.0f, 35'000'000LL);
                }
            }

            // Virtual Xbox 360 gamepad via direct ViGEmBus IOCTL client (always enabled in production app)
            virtual_gamepad.SetEnabled(true, frame_ms);
            GamepadMapOutput map_out{};
            if (actions_focused && !sp_out.suppress_gamepad) {
                VrControllerSnapshot gp_snap = ctrl_snap;
                if (sp_out.mask_gp_trig[0])
                    gp_snap.left_trigger = 0.0f;
                if (sp_out.mask_gp_sec[0])
                    gp_snap.btn_y = false;
                if (sp_out.mask_gp_trig[1])
                    gp_snap.right_trigger = 0.0f;
                if (sp_out.mask_gp_sec[1])
                    gp_snap.btn_b = false;

                GamepadMapperConfig mcfg{};
                mcfg.layout = cfg.gamepad_layout;
                map_out = gamepad_mapper.Update(gp_snap, mcfg, frame_ms);
                if (map_out.recenter_requested) {
                    spatial_state.RequestRecenterMode();
                    if (cfg.enable_haptics) {
                        xr_actions.ApplyHaptic(session, 0, 0.45f, 180.0f, 45'000'000LL);
                        xr_actions.ApplyHaptic(session, 1, 0.45f, 180.0f, 45'000'000LL);
                    }
                }
                if (map_out.tilt_dpad_edge && map_out.tilt_dpad_hand >= 0 && cfg.enable_haptics) {
                    xr_actions.ApplyHaptic(session, map_out.tilt_dpad_hand, 0.42f, 230.0f, 18'000'000LL);
                }
                if (virtual_gamepad.IsPluggedIn())
                    (void)virtual_gamepad.SubmitReport(map_out.report);
            } else {
                gamepad_mapper.Reset();
                if (virtual_gamepad.IsPluggedIn())
                    (void)virtual_gamepad.SubmitNeutral();
            }

            // Forward Xbox 360 rumble back to OpenXR controllers
            if (cfg.enable_haptics && actions_focused && !sp_out.suppress_gamepad && virtual_gamepad.IsPluggedIn()) {
                float large_m = 0.0f, small_m = 0.0f;
                virtual_gamepad.ReadRumble(large_m, small_m);
                const float left_amp = std::max(large_m, small_m * 0.4f);
                const float right_amp = std::max(small_m, large_m * 0.4f);
                const bool need_pulse = (left_amp > 0.02f || right_amp > 0.02f);
                if ((need_pulse && (frame_ms - last_haptic_ms) >= 45u) ||
                    (!need_pulse && (left_haptic_was_on || right_haptic_was_on))) {
                    last_haptic_ms = frame_ms;
                    if (left_amp > 0.02f || left_haptic_was_on) {
                        xr_actions.ApplyHaptic(session, 0, left_amp, 120.0f, 100'000'000LL);
                        left_haptic_was_on = (left_amp > 0.02f);
                    }
                    if (right_amp > 0.02f || right_haptic_was_on) {
                        xr_actions.ApplyHaptic(session, 1, right_amp, 240.0f, 100'000'000LL);
                        right_haptic_was_on = (right_amp > 0.02f);
                    }
                }
            } else if (left_haptic_was_on || right_haptic_was_on) {
                xr_actions.ApplyHaptic(session, 0, 0.0f, 0.0f, 0);
                xr_actions.ApplyHaptic(session, 1, 0.0f, 0.0f, 0);
                left_haptic_was_on = false;
                right_haptic_was_on = false;
            }

            // Publish BridgeToGamePayload (always-on VR when openxr_session_running && should_render && hmd_valid)
            if (shared.IsOpen()) {
                BridgeToGamePayload bp{};
                bp.bridge_pid = self_pid;
                bp.tracking_session_epoch = tracking_epoch;
                bp.anchor_mode = static_cast<std::uint32_t>(cfg.anchor_mode);
                bp.eye_width = desired_w;
                bp.eye_height = desired_h;
                bp.vr_res_tier_scale = cfg.vr_res_tier_scale;
                bp.recenter_counter = local_recenter_counter;
                bp.free_reset_counter = local_free_reset_counter;
                bp.hud_visible = sp_out.hud_visible ? 1u : 0u;
                bp.disable_capsule_ao = cfg.disable_capsule_ao ? 1u : 0u;
                bp.disable_close_dither = cfg.disable_close_dither ? 1u : 0u;
                bp.temporal_mode = static_cast<std::uint32_t>(cfg.temporal_mode);
                bp.world_scale = cfg.world_scale;
                bp.scale_mode = static_cast<std::uint32_t>(cfg.scale_mode);
                bp.user_eye_height_m = cfg.user_eye_height_m;
                bp.near_clip = cfg.near_clip;
                bp.vr_cam_offset[0] = sp_out.vr_cam_offset[0];
                bp.vr_cam_offset[1] = sp_out.vr_cam_offset[1];
                bp.vr_cam_offset[2] = sp_out.vr_cam_offset[2];
                bp.vr_cam_yaw_offset = sp_out.vr_cam_yaw_offset;
                bp.request_mouse_mode = sp_out.request_mouse_mode ? 1u : 0u;
                bp.mouse_u = sp_out.mouse_u;
                bp.mouse_v = sp_out.mouse_v;
                bp.mouse_buttons = sp_out.mouse_buttons;
                bp.mouse_scroll_step = sp_out.mouse_scroll_step;
                bp.mouse_seq = sp_out.mouse_seq;
                bp.hmd_valid = tracking_ok ? 1u : 0u;
                bp.openxr_session_running = 1u;
                bp.should_render = fs.shouldRender ? 1u : 0u;
                bp.stage_floor_valid = stage_ok ? 1u : 0u;
                bp.stage_eye_height_m = stage_eye_y;
                bp.hmd_ipd_mm = live_ipd_mm;
                bp.heartbeat_ms = NowMonotonicMs();
                bp.hmd_pose_seq = ++pose_seq;
                bp.fp_enabled = cfg.fp_enabled ? 1u : 0u;
                bp.fp_sub_mode = static_cast<std::uint32_t>(cfg.fp_sub_mode);
                bp.fp_head_hide_mode = static_cast<std::uint32_t>(cfg.fp_head_hide_mode);
                bp.fp_eye_forward_m = cfg.fp_eye_forward_m;
                bp.fp_eye_up_m = cfg.fp_eye_up_m;

                if (tracking_ok) {
                    bp.head_pose = head_pose;
                    for (int e = 0; e < 2; ++e) {
                        bp.eye_pose[e].pos[0] = views[e].pose.position.x;
                        bp.eye_pose[e].pos[1] = views[e].pose.position.y;
                        bp.eye_pose[e].pos[2] = views[e].pose.position.z;
                        bp.eye_pose[e].quat[0] = views[e].pose.orientation.x;
                        bp.eye_pose[e].quat[1] = views[e].pose.orientation.y;
                        bp.eye_pose[e].quat[2] = views[e].pose.orientation.z;
                        bp.eye_pose[e].quat[3] = views[e].pose.orientation.w;
                        bp.eye_fov[e].angle_left = views[e].fov.angleLeft;
                        bp.eye_fov[e].angle_right = views[e].fov.angleRight;
                        bp.eye_fov[e].angle_up = views[e].fov.angleUp;
                        bp.eye_fov[e].angle_down = views[e].fov.angleDown;
                    }
                }
                shared.WriteBridge(bp);
            }

            // Render stereo swapchains using non-blocking 3-slot consumer locks.
            XrCompositionLayerProjection proj_layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
            XrCompositionLayerProjectionView proj_views[2]{
                {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
            };
            const XrCompositionLayerBaseHeader* layers[1]{};
            std::uint32_t layer_count = 0;

            if (fs.shouldRender && tracking_ok) {
                auto fill_hud_input = [&](const GameToBridgePayload& src, bool enabled) -> SpatialRenderHudInput {
                    SpatialRenderHudInput out{};
                    if (!enabled || !consumer.Valid() || src.hud.ready == 0u || src.hud.width < 64u ||
                        src.hud.height < 64u) {
                        return out;
                    }
                    ID3D11ShaderResourceView* hsrv = consumer.HudSrv(src.hud.slot);
                    if (!hsrv)
                        return out;
                    const float crop_w = std::max(0.05f, src.hud.crop_u1 - src.hud.crop_u0);
                    const float crop_h = std::max(0.05f, src.hud.crop_v1 - src.hud.crop_v0);
                    out.srv = hsrv;
                    out.ready = true;
                    out.flip_y = (src.hud.flip_y != 0u);
                    out.is_srgb = (src.hud.is_srgb != 0u);
                    out.true_alpha = (src.hud.true_alpha != 0u);
                    out.crop_u0 = src.hud.crop_u0;
                    out.crop_v0 = src.hud.crop_v0;
                    out.crop_u1 = src.hud.crop_u1;
                    out.crop_v1 = src.hud.crop_v1;
                    out.hud_px_w =
                        static_cast<std::uint32_t>(std::max(1.0f, static_cast<float>(src.hud.width) * crop_w));
                    out.hud_px_h =
                        static_cast<std::uint32_t>(std::max(1.0f, static_cast<float>(src.hud.height) * crop_h));
                    out.aspect =
                        static_cast<float>(out.hud_px_w) / std::max(1.0f, static_cast<float>(out.hud_px_h));
                    out.game_foreground = (src.game_hwnd_foreground != 0u);
                    return out;
                };

                // Ensure previous frame's GPU sampling has finished before changing 3-slot reservations!
                const bool prev_gpu_reads_done = wait_prev_gpu_reads(8u);

                GameToBridgePayload render_gp = gp;
                SpatialRenderHudInput hud_render_in{};
                bool draw_game = false;

                if (!prev_gpu_reads_done) {
                    // Previous GPU commands are still reading the previously locked slots:
                    // keep existing consumer slot locks intact and seamlessly re-blit the already-locked
                    // stereo frame (with its matching rendered pose for ATW) instead of flashing dark blue.
                    if (use_game && has_locked_frame &&
                        locked_gp.game_pid == consumer.GamePid() &&
                        locked_gp.texture_generation == consumer.Generation()) {
                        render_gp = locked_gp;
                        draw_game = true;
                        hud_render_in = fill_hud_input(render_gp, sp_out.show_game_hud);
                        ++reused_busy_cnt;
                    }
                } else if (use_game) {
                    // Reserve-then-reverify (fixes read-before-reservation race on 3-slot shared texture pool):
                    draw_game = true;
                    hud_render_in = fill_hud_input(gp, sp_out.show_game_hud);
                    bool reserved_ok = false;
                    for (int attempt = 0; attempt < 6; ++attempt) {
                        shared.SetConsumerLockedSlot(kSharedEyeLeft,
                                                     gp.eye_has_frame[0] ? gp.published_eye_slot[0] : kUnlockedSlot);
                        shared.SetConsumerLockedSlot(kSharedEyeRight,
                                                     gp.eye_has_frame[1] ? gp.published_eye_slot[1] : kUnlockedSlot);
                        shared.SetConsumerLockedSlot(kSharedHudLayer,
                                                     hud_render_in.ready ? gp.hud.slot : kUnlockedSlot);

                        GameToBridgePayload verify{};
                        if (!shared.ReadGame(verify)) {
                            SwitchToThread();
                            continue;
                        }
                        if (verify.game_pid == gp.game_pid &&
                            verify.texture_generation == gp.texture_generation &&
                            verify.published_pair_id == gp.published_pair_id &&
                            verify.published_eye_slot[0] == gp.published_eye_slot[0] &&
                            verify.published_eye_slot[1] == gp.published_eye_slot[1] &&
                            (!hud_render_in.ready || verify.hud.slot == gp.hud.slot)) {
                            reserved_ok = true;
                            break;
                        }
                        gp = verify;
                        if (!gp.vr_rendering_active || !gp.textures_ready) {
                            draw_game = false;
                            break;
                        }
                        if (consumer.Generation() != gp.texture_generation ||
                            consumer.GamePid() != gp.game_pid) {
                            has_locked_frame = false;
                            if (!consumer.SyncBinding(d3d_dev.Get(), d3d_dev1.Get(), gp, frame_ms, tex_status)) {
                                draw_game = false;
                                break;
                            }
                        }
                        hud_render_in = fill_hud_input(gp, sp_out.show_game_hud);
                    }
                    if (!reserved_ok) {
                        draw_game = false;
                        ++reserve_fail_cnt;
                    }

                    if (draw_game) {
                        const desktop::FenceWaitStatus fws = consumer.WaitGpuFence(d3d_ctx.Get(), gp);
                        // Skip frame only on an explicit GPU fence wait error; allow Unavailable (e.g. legacy producer).
                        if (fws == desktop::FenceWaitStatus::WaitFailed)
                            draw_game = false;
                    }
                    if (draw_game) {
                        render_gp = gp;
                        locked_gp = gp;
                        has_locked_frame = true;
                    } else {
                        shared.ClearAllConsumerLockedSlots();
                        has_locked_frame = false;
                        hud_render_in = {};
                    }
                } else {
                    shared.ClearAllConsumerLockedSlots();
                    has_locked_frame = false;
                }

                spatial_renderer.PrepareFrame(sp_out, hud_render_in);

                bool eye_ok[2]{false, false};
                for (int e = 0; e < 2; ++e) {
                    const bool eye_ready = draw_game && (render_gp.eye_has_frame[e] != 0u);
                    const auto& q = render_gp.rendered_eye_pose[e].quat;
                    const float qnorm2 = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
                    XrPoseData submit_pose{};
                    XrFovData submit_fov{};
                    if (eye_ready && qnorm2 > 0.25f) {
                        submit_pose = render_gp.rendered_eye_pose[e];
                        submit_fov = render_gp.rendered_eye_fov[e];
                        proj_views[e].pose.position = {submit_pose.pos[0], submit_pose.pos[1], submit_pose.pos[2]};
                        proj_views[e].pose.orientation = {q[0], q[1], q[2], q[3]};
                        proj_views[e].fov.angleLeft = submit_fov.angle_left;
                        proj_views[e].fov.angleRight = submit_fov.angle_right;
                        proj_views[e].fov.angleUp = submit_fov.angle_up;
                        proj_views[e].fov.angleDown = submit_fov.angle_down;
                    } else {
                        proj_views[e].pose = views[e].pose;
                        proj_views[e].fov = views[e].fov;
                        submit_pose.pos[0] = views[e].pose.position.x;
                        submit_pose.pos[1] = views[e].pose.position.y;
                        submit_pose.pos[2] = views[e].pose.position.z;
                        submit_pose.quat[0] = views[e].pose.orientation.x;
                        submit_pose.quat[1] = views[e].pose.orientation.y;
                        submit_pose.quat[2] = views[e].pose.orientation.z;
                        submit_pose.quat[3] = views[e].pose.orientation.w;
                        submit_fov.angle_left = views[e].fov.angleLeft;
                        submit_fov.angle_right = views[e].fov.angleRight;
                        submit_fov.angle_up = views[e].fov.angleUp;
                        submit_fov.angle_down = views[e].fov.angleDown;
                    }

                    std::uint32_t img_idx = 0;
                    const XrResult wr = swapchains.AcquireAndWait(e, stop_, img_idx);
                    if (wr == XR_TIMEOUT_EXPIRED)
                        continue;
                    if (XR_FAILED(wr)) {
                        exit_session_loop = true;
                        break;
                    }

                    ID3D11RenderTargetView* rtv = swapchains.Rtv(e, img_idx);
                    if (rtv) {
                        const bool eye_flip_y = ((render_gp.flip_y & (1u << e)) != 0u);
                        const bool eye_is_srgb = ((render_gp.is_srgb & (1u << e)) != 0u);
                        const bool sc_is_srgb = IsSrgbDxgiFormat(swapchains.Format(e));
                        // OpenXR treats both _SRGB and UNORM swapchains as linear shader output (RTV encodes if _SRGB).
                        const float color_xform = eye_is_srgb ? 1.0f : 0.0f;
                        ID3D11ShaderResourceView* srv =
                            eye_ready ? consumer.EyeSrv(render_gp.published_eye_slot[e], static_cast<std::uint32_t>(e))
                                      : nullptr;
                        if (srv) {
                            eye_ok[e] = blitter.Draw(d3d_ctx.Get(), srv, rtv, swapchains.Width(e),
                                                     swapchains.Height(e), color_xform, eye_flip_y);
                        } else {
                            if (use_game && e == 0)
                                ++blank_fallback_cnt;
                            const float clear_col[4] = {0.03f, 0.04f, 0.07f, 1.0f};
                            d3d_ctx->ClearRenderTargetView(rtv, clear_col);
                            eye_ok[e] = true;
                        }
                        if (eye_ok[e]) {
                            spatial_renderer.RenderEye(d3d_ctx.Get(), rtv, swapchains.Width(e),
                                                       swapchains.Height(e), sc_is_srgb, submit_pose, submit_fov,
                                                       sp_out, hud_render_in);
                        }
                    }

                    if (XR_FAILED(swapchains.Release(e)))
                        eye_ok[e] = false;
                    if (!eye_ok[e])
                        continue;

                    proj_views[e].subImage.swapchain = swapchains.Handle(e);
                    proj_views[e].subImage.imageRect.offset = {0, 0};
                    proj_views[e].subImage.imageRect.extent = {
                        static_cast<std::int32_t>(swapchains.Width(e)),
                        static_cast<std::int32_t>(swapchains.Height(e)),
                    };
                    proj_views[e].subImage.imageArrayIndex = 0;
                }

                if (eye_ok[0] && eye_ok[1]) {
                    proj_layer.space = local_space;
                    proj_layer.viewCount = 2;
                    proj_layer.views = proj_views;
                    layers[layer_count++] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&proj_layer);
                }

                if (draw_game && gpu_read_query) {
                    d3d_ctx->End(gpu_read_query.Get());
                    gpu_read_pending = true;
                } else if (prev_gpu_reads_done) {
                    shared.ClearAllConsumerLockedSlots();
                    has_locked_frame = false;
                }
                d3d_ctx->Flush();
                if (layer_count > 0)
                    ++submitted;

                if ((reserve_fail_cnt > 0 || blank_fallback_cnt > 0) &&
                    (last_sync_diag_ms == 0 || frame_ms >= last_sync_diag_ms + 5000u)) {
                    last_sync_diag_ms = frame_ms;
                    blog.Write("INF", "sync-diag: reused_busy=" + std::to_string(reused_busy_cnt) +
                                          " reserve_fail=" + std::to_string(reserve_fail_cnt) +
                                          " blank_fallback=" + std::to_string(blank_fallback_cnt) +
                                          " fence=" + std::string(consumer.HasFence() ? "OK" : "Off"));
                    reused_busy_cnt = 0;
                    reserve_fail_cnt = 0;
                    blank_fallback_cnt = 0;
                }
            }

            XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
            fei.displayTime = fs.predictedDisplayTime;
            fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
            fei.layerCount = layer_count;
            fei.layers = layers;
            if (XR_FAILED(xrEndFrame(session, &fei))) {
                exit_session_loop = true;
                break;
            }

            {
                std::lock_guard<std::mutex> lock(mutex_);
                settings_ = cfg;
                telemetry_.openxr_ready = true;
                telemetry_.session_running = true;
                telemetry_.hmd_tracking = tracking_ok;
                telemetry_.waiting_reconnect = false;
                telemetry_.runtime_name = runtime_name;
                telemetry_.xr_status = tracking_ok ? "OpenXR Running (Tracking OK)" : "OpenXR Running (No HMD Pose)";
                telemetry_.gamepad_plugged = virtual_gamepad.IsPluggedIn();
                telemetry_.gamepad_status = virtual_gamepad.StatusText();
                telemetry_.game_connected = game_alive;
                telemetry_.shared_textures_bound = consumer.Valid();
                telemetry_.active_swapchain_w = swapchains.Width(0);
                telemetry_.active_swapchain_h = swapchains.Height(0);
                telemetry_.submitted_frames = submitted;
                telemetry_.texture_status =
                    (blitter.Valid() && blitter_err.empty()) ? tex_status : ("Blitter error: " + blitter_err);
                telemetry_.effective_language = sp_out.effective_language;
                blog.LogOnChange(logged_xr_status, "xr", telemetry_.xr_status + " [" + runtime_name + "]");
                blog.LogOnChange(logged_tex_status, "tex", telemetry_.texture_status);
                blog.LogOnChange(logged_gp_status, "gamepad", telemetry_.gamepad_status);
            }
        }

        cleanup();
        if (!stop_.load(std::memory_order_acquire) && !waiting_user_reconnect) {
            publish_idle("OpenXR session lost; reconnecting...", runtime_name, false, false);
            for (int i = 0; i < 10 && !stop_.load(std::memory_order_acquire); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    blog.Write("INF", "HksrVr worker shutting down cleanly");
    settings_store_.FlushNow();
    virtual_gamepad.Shutdown();

    // Clear session running flag on clean bridge exit so game stops stereo rendering immediately.
    if (shared.IsOpen()) {
        shared.ClearAllConsumerLockedSlots();
        BridgeToGamePayload off{};
        off.bridge_pid = 0;
        off.openxr_session_running = 0;
        off.should_render = 0;
        off.hmd_valid = 0;
        off.heartbeat_ms = 0;
        shared.WriteBridge(off);
    }
}

} // namespace hksr::vr::bridge
