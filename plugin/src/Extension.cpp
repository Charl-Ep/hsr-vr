#include "Dx11FrameTransport.hpp"
#include "VrClient.hpp"
#include "hksr_mod_host.h"

#include <hksr/runtime/RuntimeAvailability.hpp>
#include <hksr/runtime/RuntimeHost.hpp>
#include <hksr_vr/SharedProtocol.hpp>

#include <Windows.h>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <share.h>
#include <string>

namespace {

using namespace hksr;

struct VrExtension {
    std::mutex log_mutex;
    FILE* log_file = nullptr;
    HMODULE self_module = nullptr;
    const HksrHostApi* host_api = nullptr;
    std::atomic<HksrCallbackToken> host_present_early_token{0};
    std::atomic<HksrCallbackToken> host_present_late_token{0};
    std::atomic<bool> stop{false};
    vr::SharedStateRegion shared;
    std::unique_ptr<vr::plugin::Dx11FrameTransport> exporter;
    api::RuntimeSubscription subscription;
    bool registered = false;

    void ReportHostStatus(HksrPluginState state, const std::string& detail) {
        if (host_api && host_api->report_status && host_api->plugin_id)
            host_api->report_status(host_api->plugin_id, state, detail.c_str());
    }

    static void OnHostPresentEarly(struct IDXGISwapChain* chain, void* user_data) {
        if (auto* self = static_cast<VrExtension*>(user_data)) {
            if (self->exporter)
                self->exporter->OnPresentEarly(chain);
        }
    }

    static void OnHostPresentLate(struct IDXGISwapChain* chain, void* user_data) {
        if (auto* self = static_cast<VrExtension*>(user_data)) {
            if (self->exporter)
                self->exporter->OnPresentLate(chain);
        }
    }

    static void OnHostResize(struct IDXGISwapChain* chain, void* user_data) {
        if (auto* self = static_cast<VrExtension*>(user_data)) {
            if (self->exporter)
                self->exporter->OnResizeBuffers(chain);
        }
    }

    void OpenLog(HMODULE self) {
        if ((host_api && host_api->log) || !self)
            return;
        wchar_t path[MAX_PATH]{};
        if (!GetModuleFileNameW(self, path, MAX_PATH))
            return;
        const auto dir = std::filesystem::path(path).parent_path();
        const auto log_path = dir / L"hksr-vr.log";
        log_file = _wfsopen(log_path.c_str(), L"w", _SH_DENYNO);
    }

    void Log(const std::string& msg) {
        if (host_api && host_api->log) {
            const char* pid = host_api->plugin_id ? host_api->plugin_id : "hsr-vr";
            host_api->log(pid, HKSR_LOG_INFO, msg.c_str());
            return;
        }
        std::lock_guard<std::mutex> lock(log_mutex);
        const auto t = GetTickCount64();
        const auto tid = GetCurrentThreadId();
        if (log_file) {
            std::fprintf(log_file, "[%llu thread=%lu] %s\n", static_cast<unsigned long long>(t), tid, msg.c_str());
            std::fflush(log_file);
        } else {
            OutputDebugStringA((msg + "\n").c_str());
        }
    }

    void Run() noexcept {
        try {
            RunImpl();
        } catch (const std::exception& e) {
            Log(std::string("Hksr.Vr.dll worker caught fatal exception (contained): ") + e.what());
        } catch (...) {
            Log("Hksr.Vr.dll worker caught unknown exception (contained)");
        }
    }

    void RunImpl() {
        OpenLog(self_module);
        Log("Hksr.Vr.dll worker started; pid=" + std::to_string(GetCurrentProcessId()));

        std::string shm_err;
        if (!shared.OpenOrCreate(&shm_err)) {
            Log("SharedStateRegion failed: " + shm_err);
        } else {
            Log("SharedStateRegion opened: Local\\HksrVrSharedState_v16 (protocol v" +
                std::to_string(vr::kProtocolVersion) + ")");
        }

        exporter = std::make_unique<vr::plugin::Dx11FrameTransport>(
            shared, [this](const std::string& m) { Log(m); });

        Log("Waiting for IL2CPP runtime availability (no bootstrap graphics device created)");
        ReportHostStatus(HKSR_PLUGIN_STATE_WAITING, "Waiting for IL2CPP runtime");
        while (!stop.load(std::memory_order_acquire)) {
            if (!shared.IsOpen())
                (void)shared.OpenOrCreate(&shm_err);
            const auto avail = api::ObserveRuntimeAvailability();
            if (avail.state == api::RuntimeAvailability::Available)
                break;
            Sleep(250);
        }

        if (stop.load(std::memory_order_acquire))
            return;

        ReportHostStatus(HKSR_PLUGIN_STATE_LOADING, "Preparing VrClient");
        auto client = std::make_shared<vr::plugin::VrClient>(
            shared, *exporter, [this](const std::string& m) { Log(m); });
        if (host_api && host_api->struct_size >= HKSR_HOST_API_VP_MIN_SIZE && host_api->publish_virtual_pointer) {
            const HksrHostApi* api = host_api;
            client->SetOverlayPointerPublisher(
                [api](bool active, float u, float v, std::uint32_t buttons, std::int32_t scroll_step,
                      std::uint32_t seq) -> bool {
                    HksrVirtualPointerPublish pub{};
                    pub.struct_size = sizeof(pub);
                    pub.active = active ? 1u : 0u;
                    pub.norm_u = u;
                    pub.norm_v = v;
                    pub.buttons = buttons;
                    pub.scroll_step = scroll_step;
                    pub.seq = seq;
                    return api->publish_virtual_pointer(&pub) != 0;
                });
        }
        subscription = api::RegisterRuntimeClient(std::move(client));
        registered = true;
        Log(host_api ? "VrClient registered with Hksr.Api RuntimeHost (ModHost managed; shared DXGI bus)"
                     : "VrClient registered with Hksr.Api RuntimeHost; waiting for first official engine/world frames before DXGI hook");

        api::RuntimeHostPhase last_phase = api::RuntimeHostPhase::Starting;
        std::string last_err;
        bool present_hook_attempted = false;
        while (!stop.load(std::memory_order_acquire)) {
            if (!shared.IsOpen())
                (void)shared.OpenOrCreate(&shm_err);
            const auto st = subscription.Status();
            if (st.phase != last_phase) {
                last_phase = st.phase;
                Log("VrClient phase=" + std::to_string(static_cast<int>(st.phase)));
                if (!st.preparation_error.empty()) {
                    Log("VrClient prep_error: " + st.preparation_error);
                    ReportHostStatus(HKSR_PLUGIN_STATE_ERROR, st.preparation_error);
                }
            }
            if (st.last_frame_error != last_err) {
                last_err = st.last_frame_error;
                Log("VrClient frame_error: " + last_err);
            }
            if (!present_hook_attempted && st.phase == api::RuntimeHostPhase::Running && st.frames >= 3) {
                present_hook_attempted = true;
                if (host_api && host_api->register_present) {
                    const auto early_tok = host_api->register_present(100, &VrExtension::OnHostPresentEarly,
                                                                      &VrExtension::OnHostResize, this);
                    const auto late_tok = host_api->register_present(1000, &VrExtension::OnHostPresentLate,
                                                                     nullptr, this);
                    host_present_early_token.store(early_tok, std::memory_order_release);
                    host_present_late_token.store(late_tok, std::memory_order_release);
                    const bool ok = (early_tok != 0 && late_tok != 0);
                    Log("Registered VR frame transport on shared ModHost DXGI bus (early=100 token=" +
                        std::to_string(early_tok) + ", late=1000 token=" + std::to_string(late_tok) + ")");
                    ReportHostStatus(ok ? HKSR_PLUGIN_STATE_READY : HKSR_PLUGIN_STATE_ERROR,
                                     ok ? "VR active (shared DXGI bus)" : "Failed to register shared DXGI callbacks");
                } else {
                    Log("Hksr.Vr.dll requires Hksr.ModHost.dll shared DXGI bus (host_api missing)");
                }
            }
            Sleep(200);
        }

        if (registered)
            subscription.RequestStop();
        if (host_api && host_api->unregister_present) {
            if (const auto tok = host_present_early_token.exchange(0, std::memory_order_acq_rel); tok)
                host_api->unregister_present(tok);
            if (const auto tok = host_present_late_token.exchange(0, std::memory_order_acq_rel); tok)
                host_api->unregister_present(tok);
        }
    }
};

VrExtension* g_ext = nullptr;
HMODULE g_self_module = nullptr;
std::atomic<bool> g_worker_started{false};

DWORD WINAPI WorkerThreadProc(LPVOID param) {
    if (auto* ext = static_cast<VrExtension*>(param))
        ext->Run();
    return 0;
}

bool StartVrWorker(HMODULE self, const HksrHostApi* host, void** out_ctx) {
    bool expected = false;
    if (!g_worker_started.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        if (out_ctx)
            *out_ctx = g_ext;
        return true;
    }
    g_ext = new VrExtension();
    g_ext->self_module = self;
    g_ext->host_api = host;
    if (out_ctx)
        *out_ctx = g_ext;
    HANDLE th = CreateThread(nullptr, 0, &WorkerThreadProc, g_ext, 0, nullptr);
    if (!th)
        return false;
    CloseHandle(th);
    return true;
}

} // namespace

extern "C" __declspec(dllexport) int __cdecl HksrPlugin_Init(const HksrHostApi* host, void** out_ctx) {
    if (!host || host->struct_size < HKSR_HOST_API_V1_MIN_SIZE || host->abi_version != HKSR_MOD_HOST_ABI_VERSION)
        return -1;
    return StartVrWorker(g_self_module, host, out_ctx) ? 0 : -2;
}

extern "C" __declspec(dllexport) void __cdecl HksrPlugin_Shutdown(void* ctx) {
    auto* ext = static_cast<VrExtension*>(ctx ? ctx : g_ext);
    if (!ext)
        return;
    ext->stop.store(true, std::memory_order_release);
    if (ext->host_api && ext->host_api->unregister_present) {
        if (const auto tok = ext->host_present_early_token.exchange(0, std::memory_order_acq_rel); tok)
            ext->host_api->unregister_present(tok);
        if (const auto tok = ext->host_present_late_token.exchange(0, std::memory_order_acq_rel); tok)
            ext->host_api->unregister_present(tok);
    }
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        g_self_module = module;
        HMODULE pinned = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
        // Hksr.Vr.dll is hosted by Hksr.ModHost.dll and initialized via HksrPlugin_Init.
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_ext)
            g_ext->stop.store(true, std::memory_order_release);
    }
    return TRUE;
}
