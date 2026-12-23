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

#include "../bridge/src/XrControllerActions.hpp"
#include "../bridge/src/XrStereoSwapchains.hpp"
#include "../devsim/src/DevSimIpc.hpp"

#include <Windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <wrl/client.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

using Microsoft::WRL::ComPtr;
using namespace hksr::vr;
using namespace hksr::vr::bridge;
using namespace hksr::vr::devsim;

void Check(bool ok, const char* msg) {
    if (!ok)
        throw std::runtime_error(std::string("DevSimOpenXrTest FAILED: ") + msg);
}

std::string EscapeJson(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\')
            out += "\\\\";
        else if (c == '"')
            out += "\\\"";
        else
            out.push_back(c);
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    try {
        Check(argc >= 2, "Expected path to HksrVrDevSimRuntime.dll");
        const auto runtime_dll = std::filesystem::absolute(argv[1]);
        Check(std::filesystem::is_regular_file(runtime_dll), "HksrVrDevSimRuntime.dll missing");

        // Isolate test IPC region so running CTest never collides with a live HksrVrDevSim.exe!
        const std::wstring test_ipc_name =
            L"Local\\HksrVrDevSimRuntimeIpc_Test_" + std::to_wstring(GetCurrentProcessId());
        Check(SetEnvironmentVariableW(L"HKSR_DEVSIM_IPC_NAME", test_ipc_name.c_str()) != 0,
              "SetEnvironmentVariable HKSR_DEVSIM_IPC_NAME");

        // 1. Write temporary OpenXR runtime manifest and point official Khronos loader to it via XR_RUNTIME_JSON.
        wchar_t tmp_dir[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmp_dir);
        const auto manifest = std::filesystem::path(tmp_dir) /
                              (L"hksr_devsim_openxr_test_" + std::to_wstring(GetCurrentProcessId()) + L".json");
        {
            std::ofstream f(manifest, std::ios::binary | std::ios::trunc);
            f << "{\n"
              << "  \"file_format_version\": \"1.0.0\",\n"
              << "  \"runtime\": {\n"
              << "    \"name\": \"HKSR DevSim OpenXR Runtime\",\n"
              << "    \"library_path\": \"" << EscapeJson(runtime_dll.u8string()) << "\"\n"
              << "  }\n"
              << "}\n";
            Check(f.good(), "write temp devsim-openxr.json");
        }
        Check(SetEnvironmentVariableW(L"XR_RUNTIME_JSON", manifest.c_str()) != 0, "SetEnvironmentVariable XR_RUNTIME_JSON");

        // 2. Publish synthetic virtual Quest 3 + Touch controller inputs into DevSim IPC.
        DevSimIpcRegion ipc;
        std::string ipc_err;
        Check(ipc.OpenOrCreate(&ipc_err), ("DevSimIpc OpenOrCreate: " + ipc_err).c_str());

        DevSimControlState ctrl{};
        ctrl.heartbeat_ms = NowMonotonicMs();
        ctrl.sim_pid = static_cast<std::uint32_t>(GetCurrentProcessId());
        ctrl.session_epoch = 77u;
        ctrl.hmd_connected = 1u;
        ctrl.ipd_m = 0.066f;
        ctrl.fov_half_h_rad = 0.80f;
        ctrl.fov_half_v_rad = 0.75f;
        ctrl.stage_eye_height_m = 1.65f;
        ctrl.rec_width = 512u;
        ctrl.rec_height = 512u;
        ctrl.refresh_hz = 120u;
        ctrl.head_pos[0] = 0.10f;
        ctrl.head_pos[1] = 0.20f;
        ctrl.head_pos[2] = -0.30f;
        ctrl.head_quat[3] = 1.0f;
        ctrl.hands[0].active = 1u;
        ctrl.hands[0].grip_pos[0] = -0.20f;
        ctrl.hands[0].grip_pos[1] = -0.15f;
        ctrl.hands[0].grip_pos[2] = -0.35f;
        ctrl.hands[0].grip_quat[3] = 1.0f;
        ctrl.hands[0].aim_pos[0] = -0.20f;
        ctrl.hands[0].aim_pos[1] = -0.15f;
        ctrl.hands[0].aim_pos[2] = -0.35f;
        ctrl.hands[0].aim_quat[3] = 1.0f;
        ctrl.hands[0].buttons_mask = kBtnThumbrestTouch | kBtnMenu;
        ctrl.hands[0].trigger = 0.25f;

        ctrl.hands[1].active = 1u;
        ctrl.hands[1].grip_pos[0] = 0.20f;
        ctrl.hands[1].grip_pos[1] = -0.15f;
        ctrl.hands[1].grip_pos[2] = -0.35f;
        ctrl.hands[1].grip_quat[3] = 1.0f;
        ctrl.hands[1].aim_pos[0] = 0.20f;
        ctrl.hands[1].aim_pos[1] = -0.15f;
        ctrl.hands[1].aim_pos[2] = -0.35f;
        ctrl.hands[1].aim_quat[3] = 1.0f;
        ctrl.hands[1].buttons_mask = kBtnPrimary; // Button A
        ctrl.hands[1].trigger = 0.75f;
        ctrl.hands[1].stick_x = 0.50f;
        ctrl.hands[1].stick_y = -0.40f;
        ipc.WriteControl(ctrl);

        // 3. Drive official Khronos openxr_loader + production Bridge XrControllerActions & XrStereoSwapchains!
        const char* exts[] = {XR_KHR_D3D11_ENABLE_EXTENSION_NAME};
        XrInstanceCreateInfo ici{XR_TYPE_INSTANCE_CREATE_INFO};
        strcpy_s(ici.applicationInfo.applicationName, "DevSimOpenXrTest");
        ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
        ici.enabledExtensionCount = 1;
        ici.enabledExtensionNames = exts;

        XrInstance instance = XR_NULL_HANDLE;
        Check(XR_SUCCEEDED(xrCreateInstance(&ici, &instance)) && instance != XR_NULL_HANDLE, "xrCreateInstance");

        XrInstanceProperties iprops{XR_TYPE_INSTANCE_PROPERTIES};
        Check(XR_SUCCEEDED(xrGetInstanceProperties(instance, &iprops)), "xrGetInstanceProperties");
        Check(std::string(iprops.runtimeName) == "HKSR DevSim OpenXR Runtime", "unexpected runtimeName");

        XrSystemGetInfo sgi{XR_TYPE_SYSTEM_GET_INFO};
        sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        XrSystemId sys_id = XR_NULL_SYSTEM_ID;
        Check(XR_SUCCEEDED(xrGetSystem(instance, &sgi, &sys_id)) && sys_id != XR_NULL_SYSTEM_ID, "xrGetSystem");

        PFN_xrGetD3D11GraphicsRequirementsKHR pfn_reqs = nullptr;
        Check(XR_SUCCEEDED(xrGetInstanceProcAddr(instance, "xrGetD3D11GraphicsRequirementsKHR",
                                                 reinterpret_cast<PFN_xrVoidFunction*>(&pfn_reqs))) &&
                  pfn_reqs,
              "xrGetInstanceProcAddr(xrGetD3D11GraphicsRequirementsKHR)");
        XrGraphicsRequirementsD3D11KHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
        Check(XR_SUCCEEDED(pfn_reqs(instance, sys_id, &reqs)), "xrGetD3D11GraphicsRequirementsKHR");

        // Create D3D11 device on the advertised adapter (same path as HksrVrBridge.exe).
        ComPtr<IDXGIFactory1> factory;
        Check(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))), "CreateDXGIFactory1");
        ComPtr<IDXGIAdapter1> chosen;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> ad;
            if (factory->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND)
                break;
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(ad->GetDesc1(&desc)) && desc.AdapterLuid.LowPart == reqs.adapterLuid.LowPart &&
                desc.AdapterLuid.HighPart == reqs.adapterLuid.HighPart) {
                chosen = ad;
                break;
            }
        }
        Check(chosen != nullptr, "matching DXGI adapter");
        ComPtr<ID3D11Device> dev;
        ComPtr<ID3D11DeviceContext> ctx;
        const D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        Check(SUCCEEDED(D3D11CreateDevice(chosen.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                          D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls, 2, D3D11_SDK_VERSION, &dev, nullptr,
                                          &ctx)),
              "D3D11CreateDevice");

        XrGraphicsBindingD3D11KHR binding{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
        binding.device = dev.Get();
        XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
        sci.next = &binding;
        sci.systemId = sys_id;
        XrSession session = XR_NULL_HANDLE;
        Check(XR_SUCCEEDED(xrCreateSession(instance, &sci, &session)) && session != XR_NULL_HANDLE, "xrCreateSession");

        // Poll READY -> xrBeginSession -> FOCUSED
        XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
        Check(xrPollEvent(instance, &ev) == XR_SUCCESS && ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED,
              "poll READY event");
        Check(reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev)->state == XR_SESSION_STATE_READY,
              "state READY");
        XrSessionBeginInfo sbi{XR_TYPE_SESSION_BEGIN_INFO};
        sbi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        Check(XR_SUCCEEDED(xrBeginSession(session, &sbi)), "xrBeginSession");

        XrSpace local_space = XR_NULL_HANDLE;
        XrReferenceSpaceCreateInfo rsci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        rsci.poseInReferenceSpace.orientation = {0.0f, 0.0f, 0.0f, 1.0f};
        Check(XR_SUCCEEDED(xrCreateReferenceSpace(session, &rsci, &local_space)), "xrCreateReferenceSpace(LOCAL)");

        // Exercise Bridge's REAL production XrControllerActions & XrStereoSwapchains!
        XrControllerActions actions;
        Check(actions.InitAndAttach(instance, session), "XrControllerActions::InitAndAttach");

        XrStereoSwapchains swapchains;
        std::string sc_err;
        Check(swapchains.EnsureCreated(session, dev.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 512, 512, 4096, 4096,
                                       sc_err),
              ("XrStereoSwapchains::EnsureCreated: " + sc_err).c_str());

        XrFrameWaitInfo fwi{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState fst{XR_TYPE_FRAME_STATE};
        Check(XR_SUCCEEDED(xrWaitFrame(session, &fwi, &fst)) && fst.shouldRender == XR_TRUE, "xrWaitFrame");
        XrFrameBeginInfo fbi{XR_TYPE_FRAME_BEGIN_INFO};
        Check(XR_SUCCEEDED(xrBeginFrame(session, &fbi)), "xrBeginFrame");

        XrViewLocateInfo vli{XR_TYPE_VIEW_LOCATE_INFO};
        vli.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        vli.displayTime = fst.predictedDisplayTime;
        vli.space = local_space;
        XrViewState vst{XR_TYPE_VIEW_STATE};
        XrView views[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        uint32_t vcnt = 0;
        Check(XR_SUCCEEDED(xrLocateViews(session, &vli, &vst, 2, &vcnt, views)) && vcnt == 2, "xrLocateViews");
        Check(std::abs(views[0].pose.position.x - (0.10f - 0.033f)) < 1e-4f, "left eye X IPD offset");
        Check(std::abs(views[1].pose.position.x - (0.10f + 0.033f)) < 1e-4f, "right eye X IPD offset");

        VrControllerSnapshot snap{};
        SpatialHandState hands[2]{};
        std::string sync_diag;
        Check(actions.SyncAndRead(instance, session, local_space, fst.predictedDisplayTime, snap, hands, sync_diag),
              ("XrControllerActions::SyncAndRead: " + sync_diag).c_str());
        Check(snap.left_active && snap.right_active, "both controllers active");
        Check(snap.left_thumbrest_touch && snap.btn_menu && !snap.right_thumbrest_touch, "left thumbrest/menu");
        Check(snap.btn_a && std::abs(snap.right_trigger - 0.75f) < 1e-3f &&
                  std::abs(snap.right_stick_x - 0.50f) < 1e-3f && std::abs(snap.right_stick_y + 0.40f) < 1e-3f,
              "right A/trigger/stick");
        Check(hands[0].aim_valid && hands[1].aim_valid, "both hand aim poses valid");

        // Render & submit both eyes via xrEndFrame
        std::atomic<bool> stop_flag{false};
        XrCompositionLayerProjectionView proj_views[2]{};
        for (int e = 0; e < 2; ++e) {
            uint32_t img_idx = 0;
            Check(XR_SUCCEEDED(swapchains.AcquireAndWait(e, stop_flag, img_idx)), "AcquireAndWait");
            const float color[4] = {(e == 0) ? 0.2f : 0.8f, 0.5f, 0.3f, 1.0f};
            ctx->ClearRenderTargetView(swapchains.Rtv(e, img_idx), color);
            Check(XR_SUCCEEDED(swapchains.Release(e)), "Release");

            proj_views[e].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            proj_views[e].pose = views[e].pose;
            proj_views[e].fov = views[e].fov;
            proj_views[e].subImage.swapchain = swapchains.Handle(e);
            proj_views[e].subImage.imageRect = {{0, 0}, {512, 512}};
        }
        XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        layer.space = local_space;
        layer.viewCount = 2;
        layer.views = proj_views;
        const XrCompositionLayerBaseHeader* layers[1] = {reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer)};
        XrFrameEndInfo fei{XR_TYPE_FRAME_END_INFO};
        fei.displayTime = fst.predictedDisplayTime;
        fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        fei.layerCount = 1;
        fei.layers = layers;
        Check(XR_SUCCEEDED(xrEndFrame(session, &fei)), "xrEndFrame");

        // Verify cross-process shared mirror texture handle published back to DevSim!
        DevSimRuntimeOutput rt_out{};
        Check(ipc.ReadOutput(rt_out) && rt_out.submitted_frames >= 1 && rt_out.eye_handle_name[0][0] != L'\0',
              "DevSimRuntimeOutput published shared eye handles");
        ComPtr<ID3D11Device> consumer_dev;
        ComPtr<ID3D11DeviceContext> consumer_ctx;
        Check(SUCCEEDED(D3D11CreateDevice(chosen.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                          D3D11_CREATE_DEVICE_BGRA_SUPPORT, fls, 2, D3D11_SDK_VERSION, &consumer_dev,
                                          nullptr, &consumer_ctx)),
              "consumer D3D11CreateDevice");
        ComPtr<ID3D11Device1> consumer_dev1;
        Check(SUCCEEDED(consumer_dev.As(&consumer_dev1)), "ID3D11Device1");
        ComPtr<ID3D11Texture2D> shared_l, shared_r;
        Check(SUCCEEDED(consumer_dev1->OpenSharedResourceByName(rt_out.eye_handle_name[0], DXGI_SHARED_RESOURCE_READ,
                                                                IID_PPV_ARGS(&shared_l))),
              "OpenSharedResourceByName(L)");
        Check(SUCCEEDED(consumer_dev1->OpenSharedResourceByName(rt_out.eye_handle_name[1], DXGI_SHARED_RESOURCE_READ,
                                                                IID_PPV_ARGS(&shared_r))),
              "OpenSharedResourceByName(R)");

        // Verify disconnect emits STOPPING -> LOSS_PENDING (auto-reconnectable, NOT EXITING)
        // and that expired heartbeat does NOT fabricate an online HMD!
        ctrl.heartbeat_ms = NowMonotonicMs();
        ctrl.hmd_connected = 0u;
        ipc.WriteControl(ctrl);

        bool saw_stopping = false;
        bool saw_loss_pending = false;
        bool saw_exiting = false;
        for (int i = 0; i < 16; ++i) {
            XrEventDataBuffer dev_ev{XR_TYPE_EVENT_DATA_BUFFER};
            const XrResult pr = xrPollEvent(instance, &dev_ev);
            if (pr == XR_EVENT_UNAVAILABLE)
                break;
            Check(XR_SUCCEEDED(pr), "xrPollEvent during disconnect");
            if (dev_ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                const auto st = reinterpret_cast<const XrEventDataSessionStateChanged*>(&dev_ev)->state;
                if (st == XR_SESSION_STATE_STOPPING)
                    saw_stopping = true;
                else if (st == XR_SESSION_STATE_LOSS_PENDING)
                    saw_loss_pending = true;
                else if (st == XR_SESSION_STATE_EXITING)
                    saw_exiting = true;
            }
        }
        Check(saw_stopping && saw_loss_pending && !saw_exiting,
              "disconnect must emit STOPPING + LOSS_PENDING (not EXITING)");

        XrSystemId offline_sys = XR_NULL_SYSTEM_ID;
        Check(xrGetSystem(instance, &sgi, &offline_sys) == XR_ERROR_FORM_FACTOR_UNAVAILABLE,
              "xrGetSystem must fail while hmd_connected=0");

        ctrl.hmd_connected = 1u;
        ctrl.heartbeat_ms = (NowMonotonicMs() > 10000u) ? (NowMonotonicMs() - 10000u) : 1u;
        ipc.WriteControl(ctrl);
        Check(xrGetSystem(instance, &sgi, &offline_sys) == XR_ERROR_FORM_FACTOR_UNAVAILABLE,
              "xrGetSystem must fail when DevSim heartbeat has expired");

        swapchains.Destroy();
        actions.Destroy();
        xrDestroySpace(local_space);
        xrEndSession(session);
        xrDestroySession(session);
        xrDestroyInstance(instance);

        std::error_code ec;
        std::filesystem::remove(manifest, ec);
        std::cout << "DevSim virtual OpenXR Runtime end-to-end test passed (Khronos loader -> DevSimRuntime -> "
                     "XrControllerActions + XrStereoSwapchains + D3D11 shared eye preview).\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
