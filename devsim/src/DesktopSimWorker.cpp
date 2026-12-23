#include "DesktopSimWorker.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <sstream>

namespace hksr::vr::devsim {
namespace {

std::filesystem::path ExeDirectory() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return std::filesystem::current_path();
    return std::filesystem::path(buf).parent_path();
}

std::vector<wchar_t> BuildChildEnvironmentWithOverride(const wchar_t* key, const std::wstring& value) {
    std::vector<wchar_t> block;
    const std::size_t key_len = std::wcslen(key);
    if (LPWCH raw_env = GetEnvironmentStringsW()) {
        for (const wchar_t* p = raw_env; *p != L'\0';) {
            const std::size_t len = std::wcslen(p);
            const bool is_match =
                (len > key_len && p[key_len] == L'=' && _wcsnicmp(p, key, key_len) == 0);
            if (!is_match) {
                block.insert(block.end(), p, p + len + 1);
            }
            p += len + 1;
        }
        FreeEnvironmentStringsW(raw_env);
    }
    const std::wstring entry = std::wstring(key) + L"=" + value;
    block.insert(block.end(), entry.begin(), entry.end());
    block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

std::string EscapeJsonString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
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

struct Quat4 {
    float x, y, z, w;
};

struct Vec3f {
    float x, y, z;
};

Quat4 QuatMul(const Quat4& a, const Quat4& b) noexcept {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

Vec3f QuatRotate(const Quat4& q, const Vec3f& v) noexcept {
    const float tx = 2.0f * (q.y * v.z - q.z * v.y);
    const float ty = 2.0f * (q.z * v.x - q.x * v.z);
    const float tz = 2.0f * (q.x * v.y - q.y * v.x);
    return {
        v.x + q.w * tx + (q.y * tz - q.z * ty),
        v.y + q.w * ty + (q.z * tx - q.x * tz),
        v.z + q.w * tz + (q.x * ty - q.y * tx),
    };
}

Quat4 QuatFromEulerYXZ(float yaw, float pitch, float roll) noexcept {
    const float cy = std::cos(yaw * 0.5f), sy = std::sin(yaw * 0.5f);
    const float cp = std::cos(pitch * 0.5f), sp = std::sin(pitch * 0.5f);
    const float cr = std::cos(roll * 0.5f), sr = std::sin(roll * 0.5f);
    const Quat4 qy{0.0f, sy, 0.0f, cy};
    const Quat4 qp{sp, 0.0f, 0.0f, cp};
    const Quat4 qr{0.0f, 0.0f, sr, cr};
    return QuatMul(QuatMul(qy, qp), qr);
}

DXGI_FORMAT ToLinearSrvFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    default:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

const char* SessionStateLabel(std::uint32_t st) noexcept {
    switch (st) {
    case 1:
        return "IDLE";
    case 2:
        return "READY";
    case 3:
        return "SYNCHRONIZED";
    case 4:
        return "VISIBLE";
    case 5:
        return "FOCUSED";
    case 6:
        return "STOPPING";
    case 7:
        return "LOSS_PENDING";
    case 8:
        return "EXITING";
    default:
        return "NONE";
    }
}

struct RuntimeEyeConsumer {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex[2];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv[2];
    std::wstring opened_name[2];
    std::uint32_t generation = 0;

    void Reset() noexcept {
        for (int i = 0; i < 2; ++i) {
            srv[i].Reset();
            tex[i].Reset();
            opened_name[i].clear();
        }
        generation = 0;
    }

    bool Sync(ID3D11Device1* dev1, const DevSimRuntimeOutput& out) noexcept {
        if (!dev1 || out.texture_generation == 0 || out.eye_handle_name[0][0] == L'\0' ||
            out.eye_handle_name[1][0] == L'\0') {
            Reset();
            return false;
        }
        const std::wstring n0(out.eye_handle_name[0]);
        const std::wstring n1(out.eye_handle_name[1]);
        if (generation == out.texture_generation && opened_name[0] == n0 && opened_name[1] == n1 && srv[0] && srv[1])
            return true;

        Reset();
        const DXGI_FORMAT srv_fmt = ToLinearSrvFormat(static_cast<DXGI_FORMAT>(out.swapchain_dxgi_format));
        const std::wstring names[2] = {n0, n1};
        for (int e = 0; e < 2; ++e) {
            if (FAILED(dev1->OpenSharedResourceByName(names[e].c_str(), DXGI_SHARED_RESOURCE_READ,
                                                      IID_PPV_ARGS(&tex[e]))) ||
                !tex[e]) {
                Reset();
                return false;
            }
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = srv_fmt;
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MipLevels = 1;
            if (FAILED(dev1->CreateShaderResourceView(tex[e].Get(), &sd, &srv[e])) || !srv[e]) {
                Reset();
                return false;
            }
            opened_name[e] = names[e];
        }
        generation = out.texture_generation;
        return true;
    }
};

} // namespace

DesktopSimWorker::DesktopSimWorker() {
    std::filesystem::path mpath;
    std::string err;
    if (EnsureRuntimeManifest(mpath, err))
        telemetry_.manifest_path = mpath.u8string();
}

DesktopSimWorker::~DesktopSimWorker() {
    Stop();
}

void DesktopSimWorker::Start() {
    if (worker_.joinable())
        return;
    stop_.store(false, std::memory_order_release);
    worker_ = std::thread([this]() { ThreadMain(); });
}

void DesktopSimWorker::Stop() {
    stop_.store(true, std::memory_order_release);
    if (worker_.joinable())
        worker_.join();
}

void DesktopSimWorker::SetPreviewHwnd(HWND hwnd) {
    std::lock_guard<std::mutex> lock(mutex_);
    preview_hwnd_ = hwnd;
}

DevSimConfig DesktopSimWorker::ModifyConfig(const std::function<void(DevSimConfig&)>& fn) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (fn)
        fn(config_);
    config_.sim_ipd_mm = std::clamp(config_.sim_ipd_mm, 50.0f, 78.0f);
    config_.eye_height_m = std::clamp(config_.eye_height_m, 1.0f, 2.2f);
    return config_;
}

DevSimConfig DesktopSimWorker::Config() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

DevSimTelemetry DesktopSimWorker::Telemetry() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return telemetry_;
}

void DesktopSimWorker::AdjustLook(float delta_yaw_rad, float delta_pitch_rad) {
    std::lock_guard<std::mutex> lock(mutex_);
    sim_pose_.yaw_rad += delta_yaw_rad;
    sim_pose_.pitch_rad = std::clamp(sim_pose_.pitch_rad + delta_pitch_rad, -1.35f, 1.35f);
}

void DesktopSimWorker::AdjustMoveLocal(float forward_m, float right_m, float up_m) {
    std::lock_guard<std::mutex> lock(mutex_);
    const float sy = std::sin(sim_pose_.yaw_rad);
    const float cy = std::cos(sim_pose_.yaw_rad);
    sim_pose_.pos_x += (-sy) * forward_m + cy * right_m;
    sim_pose_.pos_z += (-cy) * forward_m + (-sy) * right_m;
    sim_pose_.pos_y = std::clamp(sim_pose_.pos_y + up_m, -2.0f, 3.0f);
}

void DesktopSimWorker::ResetPose() {
    std::lock_guard<std::mutex> lock(mutex_);
    sim_pose_ = SimulatedHmdInput{};
}

bool DesktopSimWorker::EnsureRuntimeManifest(std::filesystem::path& out_manifest_path, std::string& out_error) const {
    const auto dir = ExeDirectory();
    const auto dll_path = dir / L"HksrVrDevSimRuntime.dll";
    out_manifest_path = dir / L"devsim-openxr.json";
    if (!std::filesystem::is_regular_file(dll_path)) {
        out_error = "Missing HksrVrDevSimRuntime.dll beside HksrVrDevSim.exe";
        return false;
    }

    std::ostringstream oss;
    oss << "{\n"
        << "  \"file_format_version\": \"1.0.0\",\n"
        << "  \"runtime\": {\n"
        << "    \"name\": \"HKSR DevSim OpenXR Runtime\",\n"
        << "    \"library_path\": \"" << EscapeJsonString(dll_path.u8string()) << "\"\n"
        << "  }\n"
        << "}\n";

    std::ofstream f(out_manifest_path, std::ios::binary | std::ios::trunc);
    if (!f) {
        out_error = "Failed writing devsim-openxr.json";
        return false;
    }
    const std::string text = oss.str();
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!f.good()) {
        out_error = "Failed flushing devsim-openxr.json";
        return false;
    }
    return true;
}

bool DesktopSimWorker::LaunchBridgeWithDevSimRuntime(std::string& out_message) {
    std::lock_guard<std::mutex> launch_lock(launch_mutex_);

    auto record_error = [&](const std::string& msg) {
        out_message = msg;
        std::lock_guard<std::mutex> lock(mutex_);
        last_launch_error_ = msg;
    };

    std::filesystem::path manifest;
    std::string err;
    if (!EnsureRuntimeManifest(manifest, err)) {
        record_error(err);
        return false;
    }

    const auto dir = ExeDirectory();
    const auto bridge_exe = dir / L"HksrVr.exe";
    if (!std::filesystem::is_regular_file(bridge_exe)) {
        record_error("HksrVr.exe not found beside HksrVrDevSim.exe");
        return false;
    }

    // Pass XR_RUNTIME_JSON only inside an isolated child environment block so neither the
    // global OpenXR registry nor DevSim's own process environment is mutated.
    std::vector<wchar_t> child_env = BuildChildEnvironmentWithOverride(L"XR_RUNTIME_JSON", manifest.wstring());

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + bridge_exe.wstring() + L"\"";
    const BOOL ok = CreateProcessW(bridge_exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                                   CREATE_UNICODE_ENVIRONMENT, child_env.data(), dir.c_str(), &si, &pi);
    const DWORD launch_err = ok ? 0 : GetLastError();

    if (!ok) {
        record_error("Failed launching HksrVr.exe (err=" + std::to_string(launch_err) + ")");
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_launch_error_.clear();
    }
    out_message = "Launched HksrVr.exe with XR_RUNTIME_JSON=" + manifest.u8string();
    return true;
}

DevSimControlState DesktopSimWorker::BuildControlSnapshot(const DevSimConfig& cfg, const SimulatedHmdInput& pose,
                                                          std::uint32_t epoch, const LUID* preview_luid) const noexcept {
    DevSimControlState st{};
    st.heartbeat_ms = NowMonotonicMs();
    st.sim_pid = static_cast<std::uint32_t>(GetCurrentProcessId());
    st.session_epoch = epoch;
    st.hmd_connected = cfg.hmd_connected ? 1u : 0u;
    st.request_exit = 0u;
    st.ipd_m = std::clamp(cfg.sim_ipd_mm, 50.0f, 78.0f) * 0.001f;
    st.fov_half_h_rad = 0.837758f;
    st.fov_half_v_rad = 0.785398f;
    st.stage_eye_height_m = cfg.eye_height_m;
    st.rec_width = cfg.rec_width;
    st.rec_height = cfg.rec_height;
    st.refresh_hz = 72u;
    if (preview_luid) {
        st.preferred_luid_valid = 1u;
        st.preferred_luid_low = static_cast<std::uint32_t>(preview_luid->LowPart);
        st.preferred_luid_high = static_cast<std::int32_t>(preview_luid->HighPart);
    }

    const Quat4 hq = QuatFromEulerYXZ(pose.yaw_rad, pose.pitch_rad, 0.0f);
    st.head_pos[0] = pose.pos_x;
    st.head_pos[1] = pose.pos_y;
    st.head_pos[2] = pose.pos_z;
    st.head_quat[0] = hq.x;
    st.head_quat[1] = hq.y;
    st.head_quat[2] = hq.z;
    st.head_quat[3] = hq.w;

    auto set_hand_local = [&](int hi, Vec3f rel_pos, float rel_yaw, float rel_pitch, float rel_roll) {
        const Vec3f world_off = QuatRotate(hq, rel_pos);
        const Quat4 world_q = QuatMul(hq, QuatFromEulerYXZ(rel_yaw, rel_pitch, rel_roll));
        auto& h = st.hands[hi];
        h.active = 1u;
        h.grip_pos[0] = h.aim_pos[0] = pose.pos_x + world_off.x;
        h.grip_pos[1] = h.aim_pos[1] = pose.pos_y + world_off.y;
        h.grip_pos[2] = h.aim_pos[2] = pose.pos_z + world_off.z;
        h.grip_quat[0] = h.aim_quat[0] = world_q.x;
        h.grip_quat[1] = h.aim_quat[1] = world_q.y;
        h.grip_quat[2] = h.aim_quat[2] = world_q.z;
        h.grip_quat[3] = h.aim_quat[3] = world_q.w;
    };

    switch (cfg.hand_preset) {
    case HandPosePreset::LookLeftArm:
        // Left inner forearm raised facing HMD to trigger the 3-button VR arm bar
        set_hand_local(0, {-0.14f, -0.10f, -0.34f}, 1.35f, 0.25f, 0.45f);
        set_hand_local(1, {0.22f, -0.22f, -0.34f}, 0.55f, 0.10f, 0.0f);
        break;
    case HandPosePreset::LookRightArm:
        set_hand_local(0, {-0.22f, -0.22f, -0.34f}, -0.55f, 0.10f, 0.0f);
        set_hand_local(1, {0.14f, -0.10f, -0.34f}, -1.35f, 0.25f, -0.45f);
        break;
    case HandPosePreset::AimLeftPanelWithRight:
        // Left hand holds tablet panel; right hand points directly at center of left panel
        set_hand_local(0, {-0.16f, -0.12f, -0.42f}, 0.35f, 0.12f, 0.0f);
        set_hand_local(1, {0.18f, -0.14f, -0.26f}, 0.85f, 0.05f, 0.0f);
        break;
    case HandPosePreset::AimRightPanelWithLeft:
        set_hand_local(0, {-0.18f, -0.14f, -0.26f}, -0.85f, 0.05f, 0.0f);
        set_hand_local(1, {0.16f, -0.12f, -0.42f}, -0.35f, 0.12f, 0.0f);
        break;
    case HandPosePreset::Neutral:
    default:
        set_hand_local(0, {-0.22f, -0.28f, -0.36f}, 0.0f, -0.2f, 0.0f);
        set_hand_local(1, {0.22f, -0.28f, -0.36f}, 0.0f, -0.2f, 0.0f);
        break;
    }

    st.hands[0].trigger = cfg.left_trigger ? 1.0f : 0.0f;
    st.hands[0].grip = cfg.left_grip ? 1.0f : 0.0f;
    if (cfg.btn_x)
        st.hands[0].buttons_mask |= kBtnPrimary;
    if (cfg.btn_y)
        st.hands[0].buttons_mask |= kBtnSecondary;
    if (cfg.btn_menu)
        st.hands[0].buttons_mask |= kBtnMenu;
    if (cfg.left_thumbrest)
        st.hands[0].buttons_mask |= kBtnThumbrestTouch;

    st.hands[1].trigger = cfg.right_trigger ? 1.0f : 0.0f;
    st.hands[1].grip = cfg.right_grip ? 1.0f : 0.0f;
    if (cfg.btn_a)
        st.hands[1].buttons_mask |= kBtnPrimary;
    if (cfg.btn_b)
        st.hands[1].buttons_mask |= kBtnSecondary;
    if (cfg.right_thumbrest)
        st.hands[1].buttons_mask |= kBtnThumbrestTouch;

    return st;
}

void DesktopSimWorker::ThreadMain() {
    DevSimIpcRegion ipc;
    (void)ipc.OpenOrCreate();

    DesktopStereoPreview preview;
    RuntimeEyeConsumer eye_consumer;

    const std::uint32_t session_epoch = static_cast<std::uint32_t>((NowMonotonicMs() & 0xFFFFu) | 1u);
    std::uint64_t rendered_frames = 0;

    // Automatically writes devsim-openxr.json and launches HksrVrBridge.exe on startup
    // if no Bridge instance is already running, so DevSim works in a single click.
    bool auto_launched_bridge = false;
    DevSimRuntimeOutput cached_rt_out{};
    std::uint64_t cached_rt_out_ms = 0;
    while (!stop_.load(std::memory_order_acquire)) {
        DevSimConfig cfg{};
        SimulatedHmdInput pose{};
        HWND hwnd = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cfg = config_;
            pose = sim_pose_;
            hwnd = preview_hwnd_;
        }

        if (!ipc.IsOpen())
            (void)ipc.OpenOrCreate();

        DevSimRuntimeOutput rt_out{};
        bool has_rt_out = false;
        const std::uint64_t now = NowMonotonicMs();
        if (ipc.ReadOutput(rt_out)) {
            cached_rt_out = rt_out;
            cached_rt_out_ms = now;
            has_rt_out = true;
        } else if (cached_rt_out_ms != 0 && (now >= cached_rt_out_ms ? (now - cached_rt_out_ms) <= 250u : true)) {
            rt_out = cached_rt_out;
            has_rt_out = true;
        }
        bool bridge_alive = false;
        if (has_rt_out && rt_out.bridge_pid != 0) {
            bridge_alive = (now >= rt_out.heartbeat_ms) ? ((now - rt_out.heartbeat_ms) < 2500u) : true;
        }

        LUID bridge_luid{};
        const LUID* pref_luid = nullptr;
        if (bridge_alive && (rt_out.adapter_luid_low != 0 || rt_out.adapter_luid_high != 0)) {
            bridge_luid.LowPart = rt_out.adapter_luid_low;
            bridge_luid.HighPart = rt_out.adapter_luid_high;
            pref_luid = &bridge_luid;
        }

        if (hwnd && IsWindow(hwnd)) {
            const bool luid_changed =
                preview.IsValid() && pref_luid &&
                (preview.AdapterLuid().LowPart != pref_luid->LowPart ||
                 preview.AdapterLuid().HighPart != pref_luid->HighPart);
            if (!preview.IsValid() || preview.NeedsRecreate() || preview.TargetHwnd() != hwnd || luid_changed) {
                eye_consumer.Reset();
                std::string perr;
                (void)preview.Init(hwnd, pref_luid, perr);
            }
        }

        LUID cur_preview_luid{};
        const LUID* advert_luid = nullptr;
        if (preview.IsValid()) {
            cur_preview_luid = preview.AdapterLuid();
            advert_luid = &cur_preview_luid;
        }

        const DevSimControlState ctrl = BuildControlSnapshot(cfg, pose, session_epoch, advert_luid);
        ipc.WriteControl(ctrl);

        if (ipc.IsOpen() && !auto_launched_bridge && cfg.hmd_connected && !bridge_alive) {
            auto_launched_bridge = true;
            // Check whether any HksrVrBridge.exe already holds the single-producer mutex.
            HANDLE existing_bridge = OpenMutexW(SYNCHRONIZE, FALSE, kSingleProducerMutexName);
            if (existing_bridge) {
                CloseHandle(existing_bridge);
            } else {
                std::string launch_msg;
                (void)LaunchBridgeWithDevSimRuntime(launch_msg);
            }
        }

        bool bound = false;
        if (preview.IsValid()) {
            if (bridge_alive && rt_out.has_submitted_frame)
                bound = eye_consumer.Sync(preview.Device1(), rt_out);
            else
                eye_consumer.Reset();

            if (preview.RenderAndPresent(eye_consumer.srv[0].Get(), eye_consumer.srv[1].Get(), bound, bound, 0u,
                                         cfg.preview_view)) {
                ++rendered_frames;
            }
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            telemetry_.bridge_connected = bridge_alive;
            telemetry_.preview_textures_bound = bound;
            telemetry_.bridge_pid = bridge_alive ? rt_out.bridge_pid : 0u;
            telemetry_.session_state = bridge_alive ? rt_out.session_state : 0u;
            telemetry_.eye_width = bridge_alive ? rt_out.swapchain_width : 0u;
            telemetry_.eye_height = bridge_alive ? rt_out.swapchain_height : 0u;
            telemetry_.submitted_frames = bridge_alive ? rt_out.submitted_frames : 0u;
            telemetry_.rendered_frames = rendered_frames;

            if (!cfg.hmd_connected) {
                telemetry_.status_text = "Virtual HMD DISCONNECTED (simulated). Click HMD Connected to resume.";
            } else if (!bridge_alive) {
                if (!last_launch_error_.empty()) {
                    telemetry_.status_text = last_launch_error_ + " | Click [Relaunch VR] to retry.";
                } else {
                    telemetry_.status_text =
                        "Virtual OpenXR Headset ready. Click [Relaunch VR] to attach HksrVr.exe.";
                }
            } else if (!bound) {
                telemetry_.status_text = "Bridge PID=" + std::to_string(rt_out.bridge_pid) + " [" +
                                         SessionStateLabel(rt_out.session_state) +
                                         "] attached — waiting for xrEndFrame stereo submission...";
            } else {
                telemetry_.status_text = "Bridge PID=" + std::to_string(rt_out.bridge_pid) + " [" +
                                         SessionStateLabel(rt_out.session_state) + "] " +
                                         std::to_string(rt_out.swapchain_width) + "x" +
                                         std::to_string(rt_out.swapchain_height) +
                                         " | xrEndFrame=" + std::to_string(rt_out.submitted_frames) +
                                         " | Drag=Look, WASD/QE=Move";
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(11));
    }

    // Signal clean HMD disconnect on exit so attached HksrVrBridge transitions cleanly to idle.
    DevSimControlState bye{};
    bye.heartbeat_ms = NowMonotonicMs();
    bye.sim_pid = static_cast<std::uint32_t>(GetCurrentProcessId());
    bye.session_epoch = session_epoch;
    bye.hmd_connected = 0u;
    bye.request_exit = 1u;
    ipc.WriteControl(bye);
}

} // namespace hksr::vr::devsim
