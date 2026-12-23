#include "VrClient.hpp"

#include <MinHook.h>
#include <Windows.h>
#include <hksr_vr/VrPresets.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace hksr::vr::plugin {
namespace {

using CppUpdateUiFn = void (*)(void*, void*, const void*);
using CacdUpdateDynamicDataFn = void (*)(void*, const void*);

std::atomic<VrClient*> g_vr_client{nullptr};
CppUpdateUiFn g_orig_cpp_update_ui = nullptr;
CacdUpdateDynamicDataFn g_orig_cacd_update_dynamic_data = nullptr;

constexpr std::uint64_t kBridgeTimeoutMs = 3000u;
constexpr std::uint64_t kPresentWatchdogTimeoutMs = 3000u;
constexpr std::uint32_t kRenderBarrierTimeoutMs = 1500u;

bool IsTimestampFresh(std::uint64_t now_ms, std::uint64_t stamp_ms, std::uint64_t timeout_ms) noexcept {
    return stamp_ms != 0u && (now_ms <= stamp_ms || (now_ms - stamp_ms) <= timeout_ms);
}

void CopyStatusText(char (&dst)[128], const std::string& src) noexcept {
    std::memset(dst, 0, sizeof(dst));
    const std::size_t n = std::min(src.size(), sizeof(dst) - 1u);
    std::memcpy(dst, src.data(), n);
}

api::Method TryResolveMethod(api::RuntimeMetadata& md, const char* ns, const char* type, const char* name,
                             const char* ret, std::initializer_list<const char*> params,
                             api::MethodKind kind) {
    try {
        return md.Resolve(ns, type, name, ret, params, kind);
    } catch (...) {
        return {};
    }
}

api::Position3 ToPos3(const Vec3& v) noexcept { return {v.x, v.y, v.z}; }
api::Rotation4 ToRot4(const Quat& q) noexcept { return {q.x, q.y, q.z, q.w}; }
Vec3 FromPos3(const api::Position3& p) noexcept { return {p.x, p.y, p.z}; }
Quat FromRot4(const api::Rotation4& r) noexcept { return {r.x, r.y, r.z, r.w}; }

api::Matrix4x4 ToApiMat(const UnityMatrix4x4& m) noexcept {
    api::Matrix4x4 out{};
    std::memcpy(out.m, m.m, sizeof(out.m));
    return out;
}

void OnPlayerLoopPreSkinning() noexcept {
    if (auto* c = g_vr_client.load(std::memory_order_acquire))
        c->OnAnimationStageHook();
}

void OnPlayerLoopPreRender() noexcept {
    if (auto* c = g_vr_client.load(std::memory_order_acquire))
        c->OnPreRenderHook();
}

void OnPlayerLoopPostFinishFrame() noexcept {
    if (auto* c = g_vr_client.load(std::memory_order_acquire))
        c->OnPostFinishFrameHook();
}

void DetourCppUpdateUi(void* self, void* gset, const void* method_info) {
    if (g_orig_cpp_update_ui)
        g_orig_cpp_update_ui(self, gset, method_info);
    if (auto* c = g_vr_client.load(std::memory_order_acquire))
        c->OnCppUpdateUiPost(self);
}

void DetourCacdUpdateDynamicData(void* self, const void* method_info) {
    auto* c = g_vr_client.load(std::memory_order_acquire);
    CrpStereoAdapter::ScopedUiBlurMask mask{};
    const bool guard = (c && c->ShouldSuppressUiBlur());
    if (guard)
        mask = c->BeginScopedUiBlurSuppression();
    if (g_orig_cacd_update_dynamic_data)
        g_orig_cacd_update_dynamic_data(self, method_info);
    if (guard)
        c->EndScopedUiBlurSuppression(mask);
}

} // namespace

VrClient::VrClient(SharedStateRegion& shared, Dx11FrameTransport& transport,
                   std::function<void(const std::string&)> log)
    : shared_(shared), transport_(transport), log_(std::move(log)), temporal_(log_) {
    g_vr_client.store(this, std::memory_order_release);
}

VrClient::~VrClient() {
    VrClient* expected = this;
    g_vr_client.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void VrClient::Prepare(api::RuntimeMetadata& metadata) {
    metadata_ = &metadata;

    // 1. Official Hksr::Api GC & core Unity/rendering services
    api::ReferenceMethods gc_methods{};
    try {
        gc_methods = api::ResolveGcMethods(metadata);
    } catch (...) {
    }
    if (gc_methods.retain.code && gc_methods.get.code && gc_methods.free.code)
        roots_ = std::make_unique<api::ManagedRoots>(gc_methods);

    player_loop_ = std::make_unique<api::PlayerLoopCallbacks>(metadata);
    cameras_ = std::make_unique<api::CameraAccess>(metadata);
    render_targets_ = std::make_unique<api::RenderTargets>(metadata);
    graphics_ = std::make_unique<api::GraphicsOverrides>(metadata, log_);

    // 2. Official Hksr::Api entity / actor / scene / array services for Overworld 1P & standing height
    try {
        auto wp = api::ResolveWorldPlacementMethods(metadata);
        if (wp.binding_errors.empty())
            world_placement_ = std::make_unique<api::WorldPlacement>(std::move(wp));
    } catch (...) {
    }
    try {
        auto ea = api::ResolveEntityAccessMethods(metadata);
        if (ea.binding_errors.empty())
            entity_access_ = std::make_unique<api::EntityAccess>(std::move(ea));
    } catch (...) {
    }
    try {
        auto ac = api::ResolveActorControlMethods(metadata);
        if (ac.model_attach_point.code)
            actor_control_ = std::make_unique<api::ActorControl>(std::move(ac));
    } catch (...) {
    }
    try {
        auto so = api::ResolveSceneObjectMethods(metadata);
        if (so.components.code)
            scene_objects_ = std::make_unique<api::SceneObjects>(std::move(so));
    } catch (...) {
    }
    try {
        auto vo = api::ResolveVisualObjectMethods(metadata);
        if (vo.parent_transform.code)
            visual_objects_ = std::make_unique<api::VisualObjects>(std::move(vo));
    } catch (...) {
    }
    try {
        auto ma = api::ResolveArrayMethods(metadata);
        if (ma.length.code && ma.get.code)
            managed_arrays_ = std::make_unique<api::ManagedArrays>(std::move(ma));
    } catch (...) {
    }
    if (roots_ && managed_arrays_) {
        try {
            auto cc = api::ResolveComponentConfigMethods(metadata);
            if (cc.string_length.code && cc.string_character.code) {
                official_catalog_ = std::make_unique<api::OfficialCatalog>(
                    metadata, metadata, metadata, gc_methods, *managed_arrays_, api::ComponentConfig(std::move(cc)));
            }
        } catch (...) {
        }
    }

    // 3. Official Hksr::Api MouseModeLease + in-process unfocused VR input bridge
    mouse_injector_.Prepare(metadata, log_);
    mouse_injector_.BindFrameCallback([this]() { OnInputUpdatePre(); });
    if (roots_) {
        try {
            auto mm = api::ResolveMouseMode(metadata);
            if (mm.instance.code) {
                api::ObserveMouseModeOwners(mm);
                mouse_mode_lease_ = std::make_unique<api::MouseModeLease>(mm, gc_methods);
                mouse_injector_.BindLease(mouse_mode_lease_.get());
            }
        } catch (const std::exception& e) {
            if (log_)
                log_(std::string("VrClient::Prepare MouseModeLease failed: ") + e.what());
        }
    }

    // 4. VR-specific modules (CrpStereoAdapter + FirstPersonRig)
    temporal_.Prepare(metadata, roots_.get(), cameras_.get(), render_targets_.get());

    FirstPersonRigServices fp_svc{};
    fp_svc.metadata = metadata_;
    fp_svc.roots = roots_.get();
    fp_svc.cameras = cameras_.get();
    fp_svc.render_targets = render_targets_.get();
    fp_svc.world_placement = world_placement_.get();
    fp_svc.entity_access = entity_access_.get();
    fp_svc.actor_control = actor_control_.get();
    fp_svc.scene_objects = scene_objects_.get();
    fp_svc.visual_objects = visual_objects_.get();
    fp_svc.managed_arrays = managed_arrays_.get();
    fp_svc.log = log_;
    fp_rig_.Initialize(fp_svc);

    // 5. Only 2 VR-specific private CRP detours
    cpp_update_ui_ = TryResolveMethod(
        metadata, "RPG.CustomRP", "CPPPipeline", "_UpdateUI", "System.Void",
        {"RPG.CustomRP.CRPGraphicsSettingsData"}, api::MethodKind::Instance);
    cacd_update_dynamic_data_ = TryResolveMethod(
        metadata, "RPG.CustomRP", "CustomAdditionalCameraData", "_UpdateDynamicData", "System.Void",
        {}, api::MethodKind::Instance);

    const auto cam_caps = cameras_->Capabilities();
    core_ready_ = cam_caps.has_camera_core &&
                  render_targets_->HasOffscreenRt() &&
                  render_targets_->HasFrameCount() &&
                  render_targets_->HasPluginEvent() &&
                  player_loop_->IsAvailable() &&
                  (roots_ != nullptr);

    if (log_) {
        log_("VrClient::Prepare core_ready=" + std::to_string(core_ready_ ? 1 : 0) +
             " cam=" + std::to_string(cam_caps.has_camera_core ? 1 : 0) +
             " hud_cam=" + std::to_string(cam_caps.has_hud_cameras ? 1 : 0) +
             " rt=" + std::to_string(render_targets_->HasOffscreenRt() ? 1 : 0) +
             " ploop=" + std::to_string(player_loop_->IsAvailable() ? 1 : 0) +
             " hiz=" + std::to_string(graphics_->HasStereoHiz() ? 1 : 0) +
             " aa=" + std::to_string(graphics_->HasAntiAliasing() ? 1 : 0) +
             " rs=" + std::to_string(graphics_->HasRenderScale() ? 1 : 0) +
             " dlss=" + std::to_string(graphics_->HasDlss() ? 1 : 0) +
             " dither=" + std::to_string(graphics_->HasDither() ? 1 : 0) +
             " mouse_lease=" + std::to_string(mouse_mode_lease_ ? 1 : 0) +
             " ui_detour=" + std::to_string(cpp_update_ui_.code ? 1 : 0) +
             " cacd_detour=" + std::to_string(cacd_update_dynamic_data_.code ? 1 : 0));
        for (const auto& err : cam_caps.errors)
            log_("  CameraAccess error: " + err);
    }
}

void VrClient::SafeReleaseRoot(api::ManagedRootId& id) noexcept {
    if (!id)
        return;
    if (roots_) {
        try {
            const auto r = roots_->Release(id);
            if (r.complete)
                (void)roots_->Forget(id);
        } catch (...) {
        }
    }
    id = 0;
}

api::ManagedRootId VrClient::KeepRootSafe(void* obj) noexcept {
    if (!obj || !roots_)
        return 0;
    try {
        api::ManagedRootId id = roots_->Keep(obj);
        if (id && roots_->Status(id).ready)
            return id;
        if (id)
            SafeReleaseRoot(id);
    } catch (...) {
    }
    return 0;
}

void* VrClient::ResolveRootAlive(api::ManagedRootId id) const noexcept {
    if (!id || !roots_ || !cameras_)
        return nullptr;
    try {
        const auto obj = roots_->Target(id);
        if (obj.call.returned && obj.object && cameras_->IsUnityAlive(obj.object))
            return obj.object;
    } catch (...) {
    }
    return nullptr;
}

bool VrClient::InstallHooks() noexcept {
    if (player_loop_active_ || ui_hook_installed_ || cacd_hook_installed_)
        return player_loop_active_;

    if (graphics_ && roots_)
        graphics_->BindRoots(roots_.get());

    if (player_loop_) {
        const auto caps = player_loop_->Install(&OnPlayerLoopPreSkinning, &OnPlayerLoopPreRender,
                                                &OnPlayerLoopPostFinishFrame);
        player_loop_active_ = caps.ready;
        fp_rig_.SetPlayerLoopReady(caps.pre_skinning);
        if (log_) {
            log_("VrClient: SDK PlayerLoopCallbacks installed (ready=" + std::to_string(caps.ready ? 1 : 0) +
                 ", pre_skinning=" + std::to_string(caps.pre_skinning ? 1 : 0) +
                 ", skin_idx=" + std::to_string(caps.skin_index) +
                 ", finish_idx=" + std::to_string(caps.finish_index) + ")");
        }
    }

    const bool want_mh = (cpp_update_ui_.code != nullptr) || (cacd_update_dynamic_data_.code != nullptr);
    if (want_mh) {
        const MH_STATUS init = MH_Initialize();
        if (init == MH_OK || init == MH_ERROR_ALREADY_INITIALIZED) {
            if (cpp_update_ui_.code) {
                void* target = const_cast<void*>(cpp_update_ui_.code);
                const MH_STATUS c =
                    MH_CreateHook(target, reinterpret_cast<void*>(&DetourCppUpdateUi),
                                  reinterpret_cast<void**>(&g_orig_cpp_update_ui));
                if (c == MH_OK) {
                    const MH_STATUS e = MH_EnableHook(target);
                    if (e == MH_OK) {
                        ui_hook_installed_ = true;
                    } else {
                        (void)MH_RemoveHook(target);
                        if (log_)
                            log_(std::string("VrClient MH_EnableHook(CPPPipeline._UpdateUI) failed: ") + MH_StatusToString(e));
                    }
                } else if (log_) {
                    log_(std::string("VrClient MH_CreateHook(CPPPipeline._UpdateUI) failed: ") + MH_StatusToString(c));
                }
            }
            if (cacd_update_dynamic_data_.code) {
                void* target = const_cast<void*>(cacd_update_dynamic_data_.code);
                const MH_STATUS c =
                    MH_CreateHook(target, reinterpret_cast<void*>(&DetourCacdUpdateDynamicData),
                                  reinterpret_cast<void**>(&g_orig_cacd_update_dynamic_data));
                if (c == MH_OK) {
                    const MH_STATUS e = MH_EnableHook(target);
                    if (e == MH_OK) {
                        cacd_hook_installed_ = true;
                    } else {
                        (void)MH_RemoveHook(target);
                        if (log_) {
                            log_(std::string("VrClient MH_EnableHook(CustomAdditionalCameraData._UpdateDynamicData) failed: ") +
                                 MH_StatusToString(e));
                        }
                    }
                } else if (log_) {
                    log_(std::string("VrClient MH_CreateHook(CustomAdditionalCameraData._UpdateDynamicData) failed: ") +
                         MH_StatusToString(c));
                }
            }
        }
    }

    mouse_injector_.InstallHooks();

    return player_loop_active_;
}

void VrClient::DisableHooks() noexcept {
    mouse_injector_.DisableHooks();
    fp_rig_.SetPlayerLoopReady(false);
    if (player_loop_ && player_loop_active_) {
        (void)player_loop_->Uninstall();
        player_loop_active_ = false;
    }
    if (ui_hook_installed_ && cpp_update_ui_.code) {
        (void)MH_DisableHook(const_cast<void*>(cpp_update_ui_.code));
        (void)MH_RemoveHook(const_cast<void*>(cpp_update_ui_.code));
        ui_hook_installed_ = false;
    }
    if (cacd_hook_installed_ && cacd_update_dynamic_data_.code) {
        (void)MH_DisableHook(const_cast<void*>(cacd_update_dynamic_data_.code));
        (void)MH_RemoveHook(const_cast<void*>(cacd_update_dynamic_data_.code));
        cacd_hook_installed_ = false;
    }
}

void VrClient::ShutdownOnGameThread() noexcept {
    VrClient* expected = this;
    g_vr_client.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);

    RestoreAllVrState();
    mouse_injector_.ReleaseAll();
    fp_rig_.Shutdown();
    ReleaseAllVrRts();
    temporal_.Shutdown();
    DisableHooks();
    transport_.RequestRelease();

    if (shared_.IsOpen()) {
        GameToBridgePayload gp{};
        gp.game_pid = GetCurrentProcessId();
        gp.game_ready = 0;
        gp.heartbeat_ms = NowMonotonicMs();
        CopyStatusText(gp.status_text, "Game VR client stopped");
        shared_.WriteGame(gp);
    }
}

bool VrClient::ResolvePersistentRtNativeTex(PersistentRt& slot, void* rt_obj) noexcept {
    if (slot.d3d_tex)
        return true;
    if (!rt_obj || !render_targets_)
        return false;

    void* native_ptr = render_targets_->GetNativeTexturePtr(rt_obj);
    if (!native_ptr)
        return false;

    auto* raw_unk = reinterpret_cast<IUnknown*>(native_ptr);
    Microsoft::WRL::ComPtr<ID3D11Texture2D> d3d_tex;
    if (FAILED(raw_unk->QueryInterface(IID_PPV_ARGS(&d3d_tex))) || !d3d_tex) {
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        if (SUCCEEDED(raw_unk->QueryInterface(IID_PPV_ARGS(&srv))) && srv) {
            Microsoft::WRL::ComPtr<ID3D11Resource> res;
            srv->GetResource(&res);
            if (res)
                (void)res.As(&d3d_tex);
        }
    }
    if (!d3d_tex) {
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        if (SUCCEEDED(raw_unk->QueryInterface(IID_PPV_ARGS(&rtv))) && rtv) {
            Microsoft::WRL::ComPtr<ID3D11Resource> res;
            rtv->GetResource(&res);
            if (res)
                (void)res.As(&d3d_tex);
        }
    }
    if (!d3d_tex) {
        if (!logged_rt_err_ && log_) {
            logged_rt_err_ = true;
            log_("VrClient: GetNativeTexturePtr returned non-D3D11Texture2D/SRV/RTV COM object");
        }
        return false;
    }

    slot.d3d_tex = d3d_tex;
    return true;
}

bool VrClient::EnsurePersistentRt(PersistentRt& slot, std::uint32_t width, std::uint32_t height) noexcept {
    if (!render_targets_ || !render_targets_->HasOffscreenRt() || !roots_ || width < 64u || height < 64u)
        return false;

    if (slot.root && slot.width == width && slot.height == height) {
        if (void* rt_obj = ResolveRootAlive(slot.root)) {
            if (!slot.d3d_tex)
                (void)ResolvePersistentRtNativeTex(slot, rt_obj);
            return true;
        }
    }

    ReleasePersistentRt(slot);

    void* rt = render_targets_->GetTemporaryArgb32Linear(
        static_cast<std::int32_t>(width), static_cast<std::int32_t>(height), /*force_create=*/true);
    if (!rt) {
        if (!logged_rt_err_ && log_) {
            logged_rt_err_ = true;
            log_("VrClient: RenderTargets::GetTemporaryArgb32Linear failed for " +
                 std::to_string(width) + "x" + std::to_string(height));
        }
        return false;
    }

    const api::ManagedRootId root_id = KeepRootSafe(rt);
    if (!root_id) {
        if (!logged_rt_err_ && log_) {
            logged_rt_err_ = true;
            log_("VrClient: ManagedRoots::Keep failed for persistent VR RT");
        }
        (void)render_targets_->ReleaseTemporary(rt);
        return false;
    }

    slot.root = root_id;
    slot.width = width;
    slot.height = height;
    (void)ResolvePersistentRtNativeTex(slot, rt);
    return true;
}

void VrClient::ReleasePersistentRt(PersistentRt& slot) noexcept {
    slot.d3d_tex.Reset();
    if (slot.root && roots_) {
        if (void* rt_obj = ResolveRootAlive(slot.root); rt_obj && render_targets_)
            (void)render_targets_->ReleaseTemporary(rt_obj);
        SafeReleaseRoot(slot.root);
    }
    slot.root = 0;
    slot.width = 0;
    slot.height = 0;
}

void VrClient::ReleaseAllVrRts() noexcept {
    ReleasePersistentRt(left_rt_);
    ReleasePersistentRt(right_rt_);
    vr_rts_allocated_ = false;
}

void VrClient::ApplyHudCamerasVisible(bool visible) noexcept {
    if (!cameras_ || !cameras_->Capabilities().has_hud_cameras)
        return;

    if (!visible) {
        auto hide = [&](void* cam, api::ManagedRootId& tracked_root) {
            void* cur_tracked = ResolveRootAlive(tracked_root);
            if (cur_tracked && cur_tracked != cam) {
                // Re-enable previously hidden live camera before switching away!
                (void)cameras_->WriteBehaviourEnabled(cur_tracked, true);
                SafeReleaseRoot(tracked_root);
            } else if (!cur_tracked && tracked_root) {
                SafeReleaseRoot(tracked_root);
            }
            if (!cam || cur_tracked == cam)
                return;
            bool en = false;
            if (cameras_->ReadBehaviourEnabled(cam, en) && en) {
                // A26: Root BEFORE disabling so scene swaps/GC can never leave an unrooted restore handle.
                api::ManagedRootId id = KeepRootSafe(cam);
                if (id) {
                    if (cameras_->WriteBehaviourEnabled(cam, false))
                        tracked_root = id;
                    else
                        SafeReleaseRoot(id);
                }
            }
        };
        hide(cameras_->UiCamera(), hid_ui_cam_root_);
        hide(cameras_->Ui3dCamera(), hid_ui3d_cam_root_);
    } else {
        if (!hid_ui_cam_root_ && !hid_ui3d_cam_root_)
            return;
        auto restore = [&](api::ManagedRootId& tracked_root) {
            if (!tracked_root)
                return;
            if (void* tracked = ResolveRootAlive(tracked_root))
                (void)cameras_->WriteBehaviourEnabled(tracked, true);
            SafeReleaseRoot(tracked_root);
        };
        restore(hid_ui_cam_root_);
        restore(hid_ui3d_cam_root_);
    }
}

void VrClient::RestoreMainCameraState() noexcept {
    if (!main_cam_saved_)
        return;

    if (cameras_) {
        if (void* tr = ResolveRootAlive(saved_main_tr_root_))
            (void)cameras_->WriteTransformPose(tr, ToPos3(saved_native_pose_.pos), ToRot4(saved_native_pose_.rot));
        if (void* cam = ResolveRootAlive(saved_main_cam_root_)) {
            if (has_saved_target_tex_) {
                void* saved_rt = saved_target_tex_root_ ? ResolveRootAlive(saved_target_tex_root_) : nullptr;
                (void)cameras_->WriteTargetTexture(cam, saved_rt);
            }
            if (has_saved_mask_)
                (void)cameras_->WriteCullingMask(cam, saved_culling_mask_);
            if (has_saved_near_)
                (void)cameras_->WriteNearClip(cam, saved_near_clip_);
            if (projection_modified_) {
                // ResetProjectionMatrix() sets m_ProjectionMatrixMode = 1 (Implicit/non-physical)
                // and restores m_ImplicitCullingMatrix = 1. If MainCamera originally ran in
                // PhysicalPropertiesBased mode (m_ProjectionMatrixMode == 2), restore
                // usePhysicalProperties = true AFTER WriteTargetTexture + ResetProjection so
                // Unity recalculates the physical lens FOV & projection for the native 16:9 aspect!
                (void)cameras_->ResetProjection(cam);
                if (has_saved_physical_ && saved_use_physical_)
                    (void)cameras_->WriteUsePhysicalProperties(cam, true);
            }
        }
    }

    SafeReleaseRoot(saved_main_cam_root_);
    SafeReleaseRoot(saved_main_tr_root_);
    SafeReleaseRoot(saved_target_tex_root_);
    main_cam_saved_ = false;
    has_saved_target_tex_ = false;
    has_saved_near_ = false;
    has_saved_mask_ = false;
    has_saved_physical_ = false;
    saved_use_physical_ = false;
    projection_modified_ = false;
}

void VrClient::FinishPendingVrPass(bool delayed_fp_cleanup) noexcept {
    temporal_.RestoreUiPassSettingsBlur();
    temporal_.EndHudPass();
    if (pass3_aa_overridden_ && graphics_) {
        (void)graphics_->SetAntiAliasing(pass3_prev_aa_);
        pass3_aa_overridden_ = false;
    }
    fp_rig_.RestorePerFrameState(delayed_fp_cleanup);
    RestoreMainCameraState();
}

void VrClient::RestoreAllVrState() noexcept {
    fp_rig_.ResetSession();
    FinishPendingVrPass(/*delayed_fp_cleanup=*/false);
    ApplyHudCamerasVisible(true);
    mouse_injector_.SetBackgroundGamepadActive(false, transport_.GameWindowHandle());
    std::int32_t unity_frame = -1;
    if (render_targets_)
        (void)render_targets_->FrameCount(unity_frame);
    mouse_injector_.ServiceInactive(unity_frame);
    if (graphics_)
        graphics_->RestoreAll();
    temporal_.OnVrIdle();
    vr_hud_blur_suppress_active_ = false;
    vr_session_active_ = false;
    ++vr_session_epoch_;
    pending_barrier_ = {};
}

RenderWaitResult VrClient::SyncRenderThreadNow(std::int32_t* out_token) noexcept {
    if (out_token)
        *out_token = 0;
    if (!render_targets_ || !render_targets_->HasPluginEvent())
        return RenderWaitResult::InvalidToken;
    const std::int32_t sync_tok = transport_.SubmitSyncBarrier();
    if (sync_tok <= 0)
        return RenderWaitResult::InvalidToken;
    if (!render_targets_->IssuePluginEvent(Dx11FrameTransport::RenderEventCallback(), sync_tok))
        return RenderWaitResult::InvalidToken;
    if (out_token)
        *out_token = sync_tok;
    return transport_.WaitForRenderEvent(sync_tok, kRenderBarrierTimeoutMs);
}

void VrClient::CheckBridgeSessionChange(const BridgeToGamePayload& bp) noexcept {
    if (bp.bridge_pid == 0u)
        return;
    if (last_bridge_pid_ == 0u) {
        last_bridge_pid_ = bp.bridge_pid;
        last_tracking_epoch_ = bp.tracking_session_epoch;
        return;
    }
    if (bp.bridge_pid != last_bridge_pid_ || bp.tracking_session_epoch != last_tracking_epoch_) {
        if (log_) {
            log_("VrClient: Bridge session change (pid " + std::to_string(last_bridge_pid_) + "->" +
                 std::to_string(bp.bridge_pid) + ", epoch " + std::to_string(last_tracking_epoch_) + "->" +
                 std::to_string(bp.tracking_session_epoch) + ") -> resetting anchor, 1P, and mouse state");
        }
        last_bridge_pid_ = bp.bridge_pid;
        last_tracking_epoch_ = bp.tracking_session_epoch;
        anchor_state_ = {};
        fp_rig_.ResetSession();
        ++vr_session_epoch_;
        pending_barrier_ = {};
        std::int32_t unity_frame = -1;
        if (render_targets_)
            (void)render_targets_->FrameCount(unity_frame);
        mouse_injector_.ServiceInactive(unity_frame);
    }
}

bool VrClient::ReadBridgeCached(BridgeToGamePayload& out) noexcept {
    const std::uint64_t now = NowMonotonicMs();
    BridgeToGamePayload fresh{};
    if (shared_.ReadBridge(fresh)) {
        cached_bridge_ = fresh;
        cached_bridge_ms_ = now;
        out = fresh;
        return true;
    }
    if (cached_bridge_ms_ != 0 && (now - cached_bridge_ms_) <= 250u) {
        out = cached_bridge_;
        return true;
    }
    return false;
}

void VrClient::PollGameLanguage(std::uint64_t now_ms) noexcept {
    if (!official_catalog_)
        return;
    if (last_lang_poll_ms_ != 0u && now_ms < last_lang_poll_ms_ + 2000u)
        return;
    last_lang_poll_ms_ = now_ms;
    try {
        const auto res = official_catalog_->ReadTextLanguage();
        if (res.available && !res.value.empty()) {
            const UiLanguage parsed = ParseGameLanguageTag(res.value);
            if (parsed != UiLanguage::Auto)
                cached_game_language_ = static_cast<std::uint32_t>(parsed);
        }
    } catch (...) {
    }
}

void VrClient::PublishIdleHeartbeat(const std::string& status) noexcept {
    const std::uint64_t now = NowMonotonicMs();
    if (now - last_idle_heartbeat_ms_ < 200u)
        return;
    last_idle_heartbeat_ms_ = now;
    if (!shared_.IsOpen())
        return;

    GameToBridgePayload gp{};
    gp.game_pid = GetCurrentProcessId();
    gp.game_ready = core_ready_ ? 1u : 0u;
    gp.vr_rendering_active = 0u;
    gp.textures_ready = 0u;
    gp.heartbeat_ms = now;
    gp.native_fov_deg = last_native_fov_deg_;
    gp.character_eye_height_m = fp_rig_.CharacterEyeHeightM();
    gp.has_character_height = fp_rig_.HasCharacterHeight() ? 1u : 0u;
    gp.character_runtime_id = fp_rig_.CharacterRuntimeId();
    gp.dither_suppressed = (graphics_ && graphics_->IsDitherSuppressed()) ? 1u : 0u;
    gp.game_language = cached_game_language_;
    CopyStatusText(gp.status_text, status);
    shared_.WriteGame(gp);
}

float VrClient::ResolveEffectiveWorldScale(const BridgeToGamePayload& bp) const noexcept {
    if (bp.scale_mode == static_cast<std::uint32_t>(ScaleMode::FirstPersonEmbodied)) {
        if (fp_rig_.HasCharacterHeight()) {
            const float char_h = fp_rig_.CharacterEyeHeightM();
            if (char_h >= 0.70f && char_h <= 2.40f) {
                const float user_h = (bp.user_eye_height_m >= 0.90f && bp.user_eye_height_m <= 2.30f)
                                         ? bp.user_eye_height_m
                                         : 1.60f;
                return ComputeHeightMappedScale(char_h, user_h, 0.30f, 3.00f);
            }
        }
    }
    return std::clamp(bp.world_scale, 0.30f, 3.00f);
}

void VrClient::OnInputUpdatePre() noexcept {
    if (!core_ready_ || !hooks_attempted_ || in_sync_eye_render_)
        return;

    std::int32_t unity_frame = -1;
    if (render_targets_)
        (void)render_targets_->FrameCount(unity_frame);

    BridgeToGamePayload bp{};
    const bool has_bridge = ReadBridgeCached(bp);
    const std::uint64_t now = NowMonotonicMs();
    const std::uint64_t last_present = transport_.LastPresentSeenMs();
    if (!IsTimestampFresh(now, last_present, kPresentWatchdogTimeoutMs)) {
        mouse_injector_.SetBackgroundGamepadActive(false, transport_.GameWindowHandle());
        mouse_injector_.ServiceInactive(unity_frame);
        return;
    }

    const bool bridge_alive = has_bridge && IsTimestampFresh(now, bp.heartbeat_ms, kBridgeTimeoutMs);
    if (bridge_alive)
        CheckBridgeSessionChange(bp);

    if (!bridge_alive || !bp.openxr_session_running || !bp.hmd_valid || !bp.should_render) {
        mouse_injector_.SetBackgroundGamepadActive(false, transport_.GameWindowHandle());
        mouse_injector_.ServiceInactive(unity_frame);
        return;
    }

    mouse_injector_.SetBackgroundGamepadActive(true, transport_.GameWindowHandle());
    mouse_injector_.Service(bp, transport_.GameWindowHandle(), unity_frame);
}

void VrClient::OnAnimationStageHook() noexcept {
    if (!core_ready_ || !hooks_attempted_ || in_sync_eye_render_)
        return;

    BridgeToGamePayload bp{};
    const bool has_bridge = ReadBridgeCached(bp);
    const std::uint64_t now = NowMonotonicMs();
    const std::uint64_t last_present = transport_.LastPresentSeenMs();
    if (!IsTimestampFresh(now, last_present, kPresentWatchdogTimeoutMs)) {
        if (fp_rig_.HasPendingRestore())
            fp_rig_.RestorePerFrameState(/*delayed_cleanup=*/true);
        return;
    }

    const bool bridge_alive = has_bridge && IsTimestampFresh(now, bp.heartbeat_ms, kBridgeTimeoutMs);
    if (bridge_alive)
        CheckBridgeSessionChange(bp);

    const bool want_fp_anim = (bp.fp_enabled != 0u) ||
                              (bp.anchor_mode == static_cast<std::uint32_t>(AnchorMode::FirstPersonOverworld));
    if (!bridge_alive || !bp.openxr_session_running || !bp.hmd_valid || !bp.should_render || !want_fp_anim) {
        if (fp_rig_.HasPendingRestore())
            fp_rig_.RestorePerFrameState(/*delayed_cleanup=*/true);
        return;
    }

    const float eff_scale = ResolveEffectiveWorldScale(bp);
    fp_rig_.OnAnimationStage(bp, anchor_state_, eff_scale);
}

bool VrClient::Frame(const api::WorldFrame& frame, bool stop_requested) {
    if (stop_requested) {
        ShutdownOnGameThread();
        return true;
    }

    // Safety-net restore in case a loading/cutscene frame skipped PostFinishFrame restoration
    FinishPendingVrPass(/*delayed_fp_cleanup=*/true);
    temporal_.OnFrameStart();

    if (!core_ready_) {
        PublishIdleHeartbeat("SDK bindings incomplete");
        return false;
    }

    if (!hooks_attempted_) {
        hooks_attempted_ = true;
        const bool vr_ok = InstallHooks();
        if (log_) {
            log_("VrClient::Frame main-thread hooks initialized (player_loop=" + std::to_string(vr_ok) +
                 ", ui_hook=" + std::to_string(ui_hook_installed_) +
                 ", cacd_hook=" + std::to_string(cacd_hook_installed_) +
                 ", bg_gamepad=" + std::to_string(mouse_injector_.IsBackgroundGamepadHooked() ? 1 : 0) +
                 ", virtual_mouse=" + std::to_string(mouse_injector_.IsVirtualMouseHooked() ? 1 : 0) + ")");
        }
    }

    BridgeToGamePayload bp{};
    const bool has_bridge = ReadBridgeCached(bp);
    const std::uint64_t now = NowMonotonicMs();
    PollGameLanguage(now);
    const bool bridge_alive = has_bridge && IsTimestampFresh(now, bp.heartbeat_ms, kBridgeTimeoutMs);
    if (bridge_alive)
        CheckBridgeSessionChange(bp);

    // A15: Present-loss watchdog — if DXGI Present stops firing for >3s, restore native state & release RTs!
    const std::uint64_t last_present = transport_.LastPresentSeenMs();
    const bool present_lost = (last_present != 0u && !IsTimestampFresh(now, last_present, kPresentWatchdogTimeoutMs));

    // Always-on VR: activates automatically when HksrVr has an active OpenXR session.
    const bool hard_stop = (!bridge_alive || !bp.openxr_session_running);
    const bool transient_pause = !hard_stop && (!bp.hmd_valid || !bp.should_render || present_lost);
    const bool want_fp = !hard_stop && !transient_pause &&
                         ((bp.fp_enabled != 0u) ||
                          (bp.anchor_mode == static_cast<std::uint32_t>(AnchorMode::FirstPersonOverworld)));

    fp_rig_.UpdateWorldFrame(frame, want_fp);

    std::int32_t cur_unity_frame = -1;
    if ((hard_stop || transient_pause) && render_targets_)
        (void)render_targets_->FrameCount(cur_unity_frame);

    if (hard_stop) {
        vr_suspend_since_ms_ = 0;
        mouse_injector_.SetBackgroundGamepadActive(false, transport_.GameWindowHandle());
        if (vr_session_active_ || vr_rts_allocated_) {
            RestoreAllVrState();
            ReleaseAllVrRts();
            transport_.RequestRelease();
            if (log_)
                log_("VrClient: VR session stopped -> restored native camera, RenderScale, Dither, and released RTs");
        } else {
            mouse_injector_.ServiceInactive(cur_unity_frame);
        }
        PublishIdleHeartbeat(!bridge_alive ? "Waiting for HksrVr.exe" : "HKSR VR connected (waiting OpenXR)");
    } else if (transient_pause) {
        mouse_injector_.SetBackgroundGamepadActive(false, transport_.GameWindowHandle());
        if (vr_session_active_)
            RestoreAllVrState();
        else
            mouse_injector_.ServiceInactive(cur_unity_frame);
        if (vr_rts_allocated_) {
            if (vr_suspend_since_ms_ == 0) {
                vr_suspend_since_ms_ = now;
            } else if ((now - vr_suspend_since_ms_) >= 3000u) {
                ReleaseAllVrRts();
                transport_.RequestRelease();
                vr_suspend_since_ms_ = 0;
                if (log_)
                    log_("VrClient: VR suspended >3s -> released persistent RTs & shared textures");
            }
        }
        if (present_lost)
            PublishIdleHeartbeat("DXGI Present stalled -> native state restored");
        else
            PublishIdleHeartbeat(!bp.hmd_valid ? "HKSR VR connected (waiting HMD)" : "HKSR VR connected (HMD overlay paused)");
    } else {
        vr_suspend_since_ms_ = 0;
    }
    return false;
}

void VrClient::OnPostFinishFrameHook() noexcept {
    FinishPendingVrPass(/*delayed_fp_cleanup=*/false);
}

void VrClient::OnCppUpdateUiPost(void* cpp_pipeline) noexcept {
    if (vr_session_active_)
        temporal_.OnBeforeCppRender(cpp_pipeline);
}

void VrClient::ExecuteRouteB2(void* main_cam, void* main_tr, const BridgeToGamePayload& bp,
                              const SolvedStereoEyes& solved, const XrPoseData (&used_pose)[2],
                              const XrFovData (&used_fov)[2], std::uint64_t used_pose_seq,
                              std::uint32_t effective_anchor_mode, bool fp_active_commit,
                              bool fp_head_hidden_commit, bool fp_over_limit_commit,
                              float near_clip, float far_clip, float eff_scale, float eff_ipd_mm,
                              std::uint64_t pair_id, std::uint64_t unity_frame,
                              const std::string& status_base) noexcept {
    const std::uint32_t vr_w = std::clamp(bp.eye_width, 256u, 10240u) & ~1u;
    const std::uint32_t vr_h = std::clamp(bp.eye_height, 256u, 10240u) & ~1u;

    // A24: Allocate & validate persistent RT pair BEFORE mutating RenderScale/DLSS/HUD visibility.
    if (!EnsurePersistentRt(left_rt_, vr_w, vr_h) || !EnsurePersistentRt(right_rt_, vr_w, vr_h)) {
        ReleaseAllVrRts();
        FinishPendingVrPass(/*delayed_fp_cleanup=*/false);
        return;
    }
    vr_rts_allocated_ = true;

    void* left_obj = ResolveRootAlive(left_rt_.root);
    void* right_obj = ResolveRootAlive(right_rt_.root);
    if (!left_obj || !right_obj) {
        ReleaseAllVrRts();
        FinishPendingVrPass(/*delayed_fp_cleanup=*/false);
        return;
    }

    // Star Rail's GrassManager (PostLateUpdate.UpdateAllRenderers, UnityPlayer+0xD2C620 -> 0x9F9770)
    // runs BETWEEN frame N-1 PostFinish and frame N OnPreRenderHook, enqueuing raw-pointer GfxCmd 0x2828
    // uploads into GfxDeviceWorker without copying. When Eye 0/Eye 1 call Camera.Render(), GrassManager
    // runs again and can grow/decommit its VirtualAlloc staging pages while GfxDeviceWorker is still
    // reading the UpdateAllRenderers command! Always issue a FRESH FIFO barrier right here (never reuse
    // a stale PostFinish token from before UpdateAllRenderers) and after each stereo eye.
    auto drain_before_eye0 = [&]() noexcept -> bool {
        if (pending_barrier_.token > 0) {
            if (pending_barrier_.session_epoch == vr_session_epoch_) {
                const RenderWaitResult prev_res =
                    transport_.WaitForRenderEvent(pending_barrier_.token, kRenderBarrierTimeoutMs);
                if (prev_res == RenderWaitResult::TimedOut)
                    return false;
                pending_barrier_ = {};
                if (prev_res == RenderWaitResult::Cancelled)
                    return false;
            } else {
                pending_barrier_ = {};
            }
        }
        std::int32_t sync_tok = 0;
        const RenderWaitResult res = SyncRenderThreadNow(&sync_tok);
        if (res == RenderWaitResult::Completed)
            return true;
        if (res == RenderWaitResult::TimedOut && sync_tok > 0)
            pending_barrier_ = PendingRenderBarrier{sync_tok, vr_session_epoch_};
        return false;
    };

    if (!drain_before_eye0()) {
        // Abort stereo eyes for this frame so native Pass 3 runs as 1 normal single-eye render.
        FinishPendingVrPass(/*delayed_fp_cleanup=*/false);
        return;
    }

    if (graphics_) {
        (void)graphics_->SetRenderScale(true, 1.0f);
        (void)graphics_->SetDlssSuppressed(true);
    }

    const bool want_hud = (bp.hud_visible != 0u);
    ApplyHudCamerasVisible(want_hud);

    const TemporalMode req_temporal =
        (bp.temporal_mode <= 1u) ? static_cast<TemporalMode>(bp.temporal_mode) : TemporalMode::IsolatePerEye;

    if (graphics_)
        (void)graphics_->SetStereoHizDisabled(true);

    vr_hud_blur_suppress_active_ = want_hud;
    if (want_hud && !cacd_hook_installed_)
        temporal_.SuppressUiPassSettingsBlur();

    // Pass 1 (Left Eye) & Pass 2 (Right Eye)
    api::AntiAliasingMode last_eye_aa = api::AntiAliasingMode::Native;
    bool aborted_after_eye0 = false;
    for (std::uint32_t eye = 0; eye < 2u; ++eye) {
        PersistentRt& eye_slot = (eye == 0u) ? left_rt_ : right_rt_;
        void* eye_rt = (eye == 0u) ? left_obj : right_obj;

        const UnityMatrix4x4 proj = BuildUnityAsymmetricProjection(used_fov[eye], near_clip, far_clip);
        const api::Matrix4x4 api_proj = ToApiMat(proj);

        // A28: Validate every required camera write before calling RenderCamera!
        if (!cameras_->WriteTransformPose(main_tr, ToPos3(solved.eye[eye].pos), ToRot4(solved.eye[eye].rot)) ||
            (has_saved_near_ && !cameras_->WriteNearClip(main_cam, near_clip)) ||
            !cameras_->WriteProjection(main_cam, api_proj) ||
            !cameras_->WriteTargetTexture(main_cam, eye_rt)) {
            continue;
        }
        projection_modified_ = true;
        // Do NOT call WriteNonJitteredProjection here!
        // In UnityPlayer.dll, SetNonJitteredProjectionMatrix latches m_ExplicitNonJitteredProjectionMatrix (+0x51C) = 1
        // which ResetProjectionMatrix() does NOT clear (and SRP/CRP never runs built-in Camera::EndRendering to clear it).
        // When +0x51C stays 0 (Star Rail's native state), GetNonJitteredProjectionMatrix() automatically returns
        // GetProjectionMatrix() (our stereo api_proj during Eye 0/1, and native projection after ResetProjection()).

        const TemporalMode eff_t = temporal_.BeginVrEye(req_temporal, eye, main_cam, proj);
        last_eye_aa =
            (eff_t == TemporalMode::SpatialOnly) ? api::AntiAliasingMode::SpatialFxaa : api::AntiAliasingMode::Native;
        if (graphics_)
            (void)graphics_->SetAntiAliasing(last_eye_aa);

        in_sync_eye_render_ = true;
        const bool rendered = cameras_->RenderCamera(main_cam);
        in_sync_eye_render_ = false;
        if (!rendered) {
            temporal_.DiscardPendingVrEye(eye); // A22: never promote failed render into prev-VP history!
            std::int32_t fail_tok = 0;
            const RenderWaitResult res = SyncRenderThreadNow(&fail_tok);
            if (res != RenderWaitResult::Completed) {
                if (res == RenderWaitResult::TimedOut && fail_tok > 0)
                    pending_barrier_ = PendingRenderBarrier{fail_tok, vr_session_epoch_};
                if (eye == 0u)
                    aborted_after_eye0 = true;
                break;
            }
            continue;
        }
        temporal_.CommitPendingEyeVp(eye);

        std::int32_t waited_tok = 0;
        RenderWaitResult wait_res = RenderWaitResult::InvalidToken;
        if (ResolvePersistentRtNativeTex(eye_slot, eye_rt) && eye_slot.d3d_tex) {
            FrameSubmission sub{};
            sub.active = true;
            sub.kind = SubmitKind::OffscreenEye;
            sub.pair_id = pair_id;
            sub.unity_frame = unity_frame;
            sub.pose_seq = used_pose_seq;
            sub.eye = eye;
            sub.flip_y = true;  // Unity D3D11 offscreen RT is bottom-up
            sub.is_srgb = true; // HSR CRP outputs sRGB-encoded gamma bytes into ARGB32 Linear RT
            sub.source_texture = eye_slot.d3d_tex;
            sub.eye_pose = used_pose[eye];
            sub.eye_fov = used_fov[eye];
            const std::int32_t tok = transport_.SubmitFromGameThread(std::move(sub));
            if (tok > 0 && render_targets_->IssuePluginEvent(Dx11FrameTransport::RenderEventCallback(), tok)) {
                waited_tok = tok;
                wait_res = transport_.WaitForRenderEvent(tok, kRenderBarrierTimeoutMs);
            }
        }
        if (waited_tok == 0)
            wait_res = SyncRenderThreadNow(&waited_tok);

        if (wait_res != RenderWaitResult::Completed) {
            if (wait_res == RenderWaitResult::TimedOut && waited_tok > 0)
                pending_barrier_ = PendingRenderBarrier{waited_tok, vr_session_epoch_};
            if (eye == 0u) {
                // Eye 0 used ping-pong slot s and has not drained yet; skip Eye 1 so Pass 3 uses
                // slot (1-s) and slot s never wraps while GfxDeviceWorker still holds raw pointers.
                aborted_after_eye0 = true;
                break;
            }
        }
    }

    if (aborted_after_eye0) {
        vr_hud_blur_suppress_active_ = false;
        FinishPendingVrPass(/*delayed_fp_cleanup=*/false);
        ApplyHudCamerasVisible(true);
        return;
    }

    // Restore 1P head bone & Face SMRs IMMEDIATELY after stereo eyes finish, BEFORE Pass 3 / UI3DCamera!
    fp_rig_.RestorePerFrameState(/*delayed_cleanup=*/false);

    const std::uint32_t stereo_temporal_code = temporal_.ActiveModeCode();
    const std::uint32_t stereo_prev_vp = temporal_.IsCamPrevVpIsolated() ? 1u : 0u;

    // Pass 3 (FinishFrameRendering -> native 16:9 backbuffer):
    // Restore MainCamera native pose, targetTexture, and centered projection,
    // clear cullingMask = 0 so MainCamera draws 0 3D triangles while letting UICamera draw crisp HUD.
    void* saved_rt = saved_target_tex_root_ ? ResolveRootAlive(saved_target_tex_root_) : nullptr;
    (void)cameras_->WriteTransformPose(main_tr, ToPos3(saved_native_pose_.pos), ToRot4(saved_native_pose_.rot));
    (void)cameras_->WriteTargetTexture(main_cam, saved_rt);
    if (has_saved_near_)
        (void)cameras_->WriteNearClip(main_cam, saved_near_clip_);
    if (projection_modified_) {
        (void)cameras_->ResetProjection(main_cam);
        if (has_saved_physical_ && saved_use_physical_)
            (void)cameras_->WriteUsePhysicalProperties(main_cam, true);
        projection_modified_ = false;
    }

    bool mask_cleared = false;
    if (has_saved_mask_)
        mask_cleared = cameras_->WriteCullingMask(main_cam, 0);

    const bool capture_bb_hud = want_hud && mask_cleared && (saved_rt == nullptr);

    temporal_.BeginHudPass();
    pass3_prev_aa_ = last_eye_aa;
    pass3_aa_overridden_ = true;
    if (graphics_)
        (void)graphics_->SetAntiAliasing(api::AntiAliasingMode::DisableAll);

    FrameSubmission commit{};
    commit.active = true;
    commit.kind = SubmitKind::PresentCommitB2;
    commit.pair_id = pair_id;
    commit.unity_frame = unity_frame;
    commit.pose_seq = used_pose_seq;
    commit.hud_enabled = capture_bb_hud;
    commit.hud_flip_y = false; // DXGI backbuffer is top-down
    commit.hud_is_srgb = true;
    commit.hud_crop_u0 = 0.0f;
    commit.hud_crop_v0 = 0.0f;
    commit.hud_crop_u1 = 1.0f;
    commit.hud_crop_v1 = 1.0f;
    commit.active_anchor_mode = effective_anchor_mode;
    commit.active_temporal_mode = stereo_temporal_code;
    commit.cam_prev_vp_isolated = stereo_prev_vp;
    commit.dither_suppressed = (graphics_ && graphics_->IsDitherSuppressed()) ? 1u : 0u;
    commit.mouse_lease_active = mouse_injector_.IsLeaseActive() ? 1u : 0u;
    commit.game_hwnd_foreground = mouse_injector_.IsGameForeground() ? 1u : 0u;
    commit.fp_active = fp_active_commit ? 1u : 0u;
    commit.fp_head_hidden = fp_head_hidden_commit ? 1u : 0u;
    commit.fp_over_limit = fp_over_limit_commit ? 1u : 0u;
    commit.game_language = cached_game_language_;
    commit.native_fov_deg = last_native_fov_deg_;
    commit.effective_world_scale = eff_scale;
    commit.effective_game_ipd_mm = eff_ipd_mm;
    commit.character_eye_height_m = fp_rig_.CharacterEyeHeightM();
    commit.has_character_height = fp_rig_.HasCharacterHeight();
    commit.character_runtime_id = fp_rig_.CharacterRuntimeId();
    commit.status_text = status_base;

    const std::int32_t commit_tok = transport_.SubmitFromGameThread(std::move(commit));
    if (commit_tok > 0)
        (void)render_targets_->IssuePluginEvent(Dx11FrameTransport::RenderEventCallback(), commit_tok);
}

void VrClient::OnPreRenderHook() noexcept {
    if (!core_ready_ || !hooks_attempted_ || in_sync_eye_render_)
        return;

    BridgeToGamePayload bp{};
    const bool has_bridge = ReadBridgeCached(bp);
    const std::uint64_t now = NowMonotonicMs();
    const std::uint64_t last_present = transport_.LastPresentSeenMs();
    if (!IsTimestampFresh(now, last_present, kPresentWatchdogTimeoutMs))
        return;

    std::int32_t unity_frame = 0;
    if (!render_targets_->FrameCount(unity_frame))
        return;
    if (unity_frame == last_unity_frame_)
        return;

    if (main_cam_saved_)
        RestoreMainCameraState();

    const bool bridge_alive = has_bridge && IsTimestampFresh(now, bp.heartbeat_ms, kBridgeTimeoutMs);
    if (bridge_alive)
        CheckBridgeSessionChange(bp);

    if (!bridge_alive || !bp.openxr_session_running || !bp.hmd_valid || !bp.should_render) {
        fp_rig_.RestorePerFrameState(/*delayed_cleanup=*/false);
        mouse_injector_.SetBackgroundGamepadActive(false, transport_.GameWindowHandle());
        mouse_injector_.ServiceInactive(unity_frame);
        return;
    }

    // Service background gamepad & virtual mouse BEFORE camera-dependent early returns (idempotent if UpdateInternal already latched this frame).
    mouse_injector_.SetBackgroundGamepadActive(true, transport_.GameWindowHandle());
    mouse_injector_.Service(bp, transport_.GameWindowHandle(), unity_frame);

    void* main_cam = cameras_->MainCamera();
    if (!main_cam) {
        fp_rig_.RestorePerFrameState(/*delayed_cleanup=*/false);
        return;
    }

    void* main_tr = nullptr;
    api::Position3 cam_pos{};
    api::Rotation4 cam_rot{};
    if (!cameras_->ReadCameraPose(main_cam, cam_pos, cam_rot, &main_tr) || !main_tr) {
        fp_rig_.RestorePerFrameState(/*delayed_cleanup=*/false);
        return;
    }

    // A26: Root MainCamera, Transform, and original targetTexture BEFORE modifying camera state.
    void* orig_rt = nullptr;
    if (!cameras_->ReadTargetTexture(main_cam, orig_rt)) {
        fp_rig_.RestorePerFrameState(/*delayed_cleanup=*/false);
        return;
    }
    api::ManagedRootId cam_root = KeepRootSafe(main_cam);
    api::ManagedRootId tr_root = KeepRootSafe(main_tr);
    api::ManagedRootId orig_rt_root = orig_rt ? KeepRootSafe(orig_rt) : 0;
    if (!cam_root || !tr_root || (orig_rt && !orig_rt_root)) {
        SafeReleaseRoot(cam_root);
        SafeReleaseRoot(tr_root);
        SafeReleaseRoot(orig_rt_root);
        fp_rig_.RestorePerFrameState(/*delayed_cleanup=*/false);
        return;
    }

    last_unity_frame_ = unity_frame;
    vr_session_active_ = true;

    saved_main_cam_root_ = cam_root;
    saved_main_tr_root_ = tr_root;
    saved_target_tex_root_ = orig_rt_root;
    has_saved_target_tex_ = true;
    saved_native_pose_ = UnityPose{FromPos3(cam_pos), FromRot4(cam_rot)};

    float native_fov = 45.0f;
    float native_near = 0.05f;
    float native_far = 3000.0f;
    if (cameras_->ReadFov(main_cam, native_fov) && native_fov > 5.0f && native_fov < 160.0f)
        last_native_fov_deg_ = native_fov;
    has_saved_near_ = cameras_->ReadNearClip(main_cam, native_near) && (native_near > 1e-4f && native_near < 10.0f);
    saved_near_clip_ = has_saved_near_ ? native_near : 0.05f;
    if (!cameras_->ReadFarClip(main_cam, native_far) || native_far < 10.0f)
        native_far = 3000.0f;

    has_saved_mask_ = cameras_->ReadCullingMask(main_cam, saved_culling_mask_);
    saved_use_physical_ = false;
    has_saved_physical_ = cameras_->ReadUsePhysicalProperties(main_cam, saved_use_physical_);
    if (!logged_native_cam_mode_ && log_) {
        logged_native_cam_mode_ = true;
        log_("VrClient: native MainCamera captured (physical=" +
             std::to_string((has_saved_physical_ && saved_use_physical_) ? 1 : 0) +
             ", has_physical_api=" + std::to_string(has_saved_physical_ ? 1 : 0) +
             ", fov=" + std::to_string(last_native_fov_deg_) +
             ", near=" + std::to_string(saved_near_clip_) + ")");
    }
    main_cam_saved_ = true;

    if (graphics_) {
        (void)graphics_->SetCloseCameraDitherSuppressed(bp.disable_close_dither != 0u);
        (void)graphics_->SetCapsuleAoDisabled(bp.disable_capsule_ao != 0u);
    }

    FirstPersonFrameResult fp_res{};
    const bool want_fp = (bp.fp_enabled != 0u) ||
                         (bp.anchor_mode == static_cast<std::uint32_t>(AnchorMode::FirstPersonOverworld));
    const bool use_fp = want_fp && fp_rig_.TryConsumeFrameResult(unity_frame, fp_res);

    float eff_scale = ResolveEffectiveWorldScale(bp);
    float eff_ipd_mm =
        (std::max(ComputePhysicalIpdMeters(bp.eye_pose[0], bp.eye_pose[1]), 0.045f) / eff_scale) * 1000.0f;
    XrPoseData used_pose[2] = {bp.eye_pose[0], bp.eye_pose[1]};
    XrFovData used_fov[2] = {bp.eye_fov[0], bp.eye_fov[1]};
    std::uint64_t used_pose_seq = bp.hmd_pose_seq;

    SolvedStereoEyes solved{};
    std::string status_base = "VR Active";
    std::uint32_t effective_anchor_mode = bp.anchor_mode;
    bool fp_active_commit = false;
    bool fp_head_hidden_commit = false;
    bool fp_over_limit_commit = false;

    if (use_fp) {
        solved.anchor = UnityPose{fp_res.solved.eye_center, fp_res.solved.eye[0].rot};
        solved.eye[0] = fp_res.solved.eye[0];
        solved.eye[1] = fp_res.solved.eye[1];
        used_pose[0] = fp_res.used_pose[0];
        used_pose[1] = fp_res.used_pose[1];
        used_fov[0] = fp_res.used_fov[0];
        used_fov[1] = fp_res.used_fov[1];
        used_pose_seq = fp_res.used_pose_seq;
        eff_scale = fp_res.used_world_scale;
        eff_ipd_mm = fp_res.used_ipd_mm;
        effective_anchor_mode = static_cast<std::uint32_t>(AnchorMode::FirstPersonOverworld);
        fp_active_commit = true;
        fp_head_hidden_commit = fp_res.head_hidden;
        fp_over_limit_commit = fp_res.over_limit;
        status_base = fp_res.over_limit ? "VR 1P (Over-Limit)" : "VR 1P Active";
    } else {
        if (fp_rig_.HasPendingRestore())
            fp_rig_.RestorePerFrameState(/*delayed_cleanup=*/false);
        AnchorInput a_in{};
        a_in.mode = (bp.anchor_mode <= 2u) ? static_cast<AnchorMode>(bp.anchor_mode) : AnchorMode::PosFullRot;
        effective_anchor_mode = static_cast<std::uint32_t>(a_in.mode);
        a_in.native_cam = saved_native_pose_;
        a_in.native_vfov_deg = last_native_fov_deg_;
        a_in.world_scale = eff_scale;
        a_in.vr_cam_offset = Vec3{bp.vr_cam_offset[0], bp.vr_cam_offset[1], bp.vr_cam_offset[2]};
        a_in.vr_cam_yaw_offset = bp.vr_cam_yaw_offset;
        a_in.recenter_counter = bp.recenter_counter;
        a_in.free_reset_counter = bp.free_reset_counter;
        a_in.hmd_head = bp.head_pose;
        a_in.hmd_eye[0] = bp.eye_pose[0];
        a_in.hmd_eye[1] = bp.eye_pose[1];
        a_in.hmd_fov[0] = bp.eye_fov[0];
        a_in.hmd_fov[1] = bp.eye_fov[1];
        solved = SolveStereoEyes(anchor_state_, a_in);
        if (want_fp)
            status_base = "VR Active (1P Auto-Fallback)";
    }

    const float near_clip = std::clamp(bp.near_clip, 0.01f, 0.50f);
    const float far_clip = std::max(native_far, 100.0f);
    const std::uint64_t pair_id = ++next_pair_id_;

    ExecuteRouteB2(main_cam, main_tr, bp, solved, used_pose, used_fov, used_pose_seq,
                   effective_anchor_mode, fp_active_commit, fp_head_hidden_commit, fp_over_limit_commit,
                   near_clip, far_clip, eff_scale, eff_ipd_mm, pair_id, static_cast<std::uint64_t>(unity_frame),
                   status_base);
}

} // namespace hksr::vr::plugin
