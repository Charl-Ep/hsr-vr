#include "adapters/CrpStereoAdapter.hpp"

#include <Windows.h>
#include <hksr/native/Invocation.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace hksr::vr::plugin {
namespace {

constexpr std::size_t kCrpManagerHistoryContainerOffset = 0x10;
constexpr std::size_t kRtEntryNameIdOffset = 0x04;
constexpr std::size_t kMinSaneRtCount = 16;
constexpr std::size_t kMaxSaneRtCount = 8192;

constexpr const char* kTemporalRtNames[] = {
    "_TAAHistory0",
    "_TAAHistory1",
    "_SMAATemporal0",
    "_SMAATemporal1",
    "_SSAOTemporalTex0",
    "_SSAOTemporalTex1",
    "_SSRTemporal0",
    "_SSRTemporal1",
    "_SSGIMoment0",
    "_SSGIMoment1",
    "_SSGIDenoiseTemporal0",
    "_SSGIDenoiseTemporal1",
    "_SSGIReducedGBufferTex0",
    "_SSGIReducedGBufferTex1",
    "_SSGIReducedDepthTex0",
    "_SSGIReducedDepthTex1",
    "_SSGIPostTAART0",
    "_SSGIPostTAART1",
    "_WaterSSRTemporal0",
    "_WaterSSRTemporal1",
    "_MotionMask0",
    "_MotionMask1",
    "_VolumetricHistory",
    "_VolumetricDepthHistory",
    "_VolumetricReliabilityHistory",
    "_VolumetricCloudSphereHistory",
    "_FogLightingTexTemporal0",
    "_FogLightingTexTemporal1",
    "_FrameBlendingRT",
};

std::string HexPtr(const void* p) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(p)));
    return buf;
}

api::Method TryResolve(api::RuntimeMetadata& md, const char* ns, const char* type, const char* name,
                       const char* ret, std::initializer_list<const char*> params,
                       api::MethodKind kind) {
    try {
        return md.Resolve(ns, type, name, ret, params, kind);
    } catch (...) {
        return {};
    }
}

std::size_t TryFieldOffset(api::RuntimeMetadata& md, const char* ns, const char* type, const char* field) {
    try {
        const auto fields = md.ReadFields(ns, type, true);
        for (const auto& f : fields) {
            if (f.name == field && f.offset > 0)
                return f.offset;
        }
    } catch (...) {
    }
    return 0;
}

std::size_t UnboxedOffset(std::size_t boxed_off) noexcept {
    return (boxed_off >= 0x10u) ? (boxed_off - 0x10u) : 0u;
}

bool GetModuleTextSection(HMODULE mod, const unsigned char*& begin_out, std::size_t& size_out) noexcept {
    begin_out = nullptr;
    size_out = 0;
    if (!mod)
        return false;
    __try {
        const auto* base = reinterpret_cast<const unsigned char*>(mod);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE)
            return false;
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE)
            return false;
        const auto* sec = IMAGE_FIRST_SECTION(nt);
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            if (std::memcmp(sec[i].Name, ".text", 5) == 0) {
                begin_out = base + sec[i].VirtualAddress;
                size_out = sec[i].Misc.VirtualSize;
                return size_out > 0x10000;
            }
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int ScanUniquePattern(const unsigned char* data, std::size_t size,
                      const int* pattern, std::size_t pat_len,
                      const unsigned char*& match_out) noexcept {
    match_out = nullptr;
    if (!data || size < pat_len || pat_len == 0)
        return 0;
    int count = 0;
    const std::size_t limit = size - pat_len;
    for (std::size_t i = 0; i <= limit; ++i) {
        bool ok = true;
        for (std::size_t j = 0; j < pat_len; ++j) {
            if (pattern[j] >= 0 && data[i + j] != static_cast<unsigned char>(pattern[j])) {
                ok = false;
                break;
            }
        }
        if (ok) {
            match_out = data + i;
            ++count;
            if (count > 1)
                return count;
        }
    }
    return count;
}

const unsigned char* ResolveRipRelative(const unsigned char* instr, std::size_t disp_off, std::size_t next_off) noexcept {
    std::int32_t disp = 0;
    std::memcpy(&disp, instr + disp_off, sizeof(disp));
    return instr + next_off + disp;
}

bool ReadPtrRaw(const void* addr, void*& out) noexcept {
    out = nullptr;
    if (!addr)
        return false;
    __try {
        std::memcpy(&out, addr, sizeof(out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WritePtrRaw(void* addr, void* val) noexcept {
    if (!addr)
        return false;
    __try {
        std::memcpy(addr, &val, sizeof(val));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadSizeTRaw(const void* addr, std::size_t& out) noexcept {
    out = 0;
    if (!addr)
        return false;
    __try {
        std::memcpy(&out, addr, sizeof(out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadByteRaw(const void* addr, std::uint8_t& out) noexcept {
    out = 0;
    if (!addr)
        return false;
    __try {
        std::memcpy(&out, addr, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteByteRaw(void* addr, std::uint8_t val) noexcept {
    if (!addr)
        return false;
    __try {
        std::memcpy(addr, &val, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadInt32Raw(const void* addr, std::int32_t& out) noexcept {
    out = 0;
    if (!addr)
        return false;
    __try {
        std::memcpy(&out, addr, sizeof(out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteInt32Raw(void* addr, std::int32_t val) noexcept {
    if (!addr)
        return false;
    __try {
        std::memcpy(addr, &val, sizeof(val));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadMatrixRaw(const void* addr, UnityMatrix4x4& out) noexcept {
    if (!addr)
        return false;
    __try {
        std::memcpy(out.m, addr, sizeof(out.m));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteMatrixRaw(void* addr, const UnityMatrix4x4& val) noexcept {
    if (!addr)
        return false;
    __try {
        std::memcpy(addr, val.m, sizeof(val.m));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool MatrixApproxEqual(const UnityMatrix4x4& a, const UnityMatrix4x4& b, float eps = 1e-4f) noexcept {
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(a.m[i]) || !std::isfinite(b.m[i]))
            return false;
        if (std::abs(a.m[i] - b.m[i]) > eps)
            return false;
    }
    return true;
}

bool MatrixIsFiniteNonZero(const UnityMatrix4x4& a) noexcept {
    float energy = 0.0f;
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(a.m[i]))
            return false;
        energy += std::abs(a.m[i]);
    }
    return energy > 0.1f && energy < 1e6f;
}

UnityMatrix4x4 MultiplyColMajor(const UnityMatrix4x4& a, const UnityMatrix4x4& b) noexcept {
    UnityMatrix4x4 r{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k)
                s += a.m[k * 4 + row] * b.m[col * 4 + k];
            r.m[col * 4 + row] = s;
        }
    }
    return r;
}

bool ReadWriteSpatialAssetTemporalRaw(void* cpp_pipeline,
                                      std::size_t off_asset,
                                      std::size_t off_ssgi,
                                      std::size_t off_ssr,
                                      std::size_t off_ssgi_post_taa,
                                      std::size_t off_ssgi_temp_cnt,
                                      std::size_t off_ssgi_temp_cnt_fast,
                                      std::size_t off_ssr_prev_color,
                                      std::size_t off_ssr_static,
                                      std::size_t off_ssr_dynamic,
                                      bool capture,
                                      std::uint8_t& io_post_taa,
                                      std::int32_t& io_temp_cnt,
                                      std::int32_t& io_temp_cnt_fast,
                                      std::uint8_t& io_prev_color,
                                      float& io_static,
                                      float& io_dynamic,
                                      bool write_disable) noexcept {
    if (!cpp_pipeline || off_asset == 0)
        return false;
    __try {
        auto* base = static_cast<unsigned char*>(cpp_pipeline) + off_asset;
        auto* ssgi = base + off_ssgi;
        auto* ssr = base + off_ssr;
        if (capture) {
            std::memcpy(&io_post_taa, ssgi + off_ssgi_post_taa, 1);
            std::memcpy(&io_temp_cnt, ssgi + off_ssgi_temp_cnt, sizeof(std::int32_t));
            std::memcpy(&io_temp_cnt_fast, ssgi + off_ssgi_temp_cnt_fast, sizeof(std::int32_t));
            std::memcpy(&io_prev_color, ssr + off_ssr_prev_color, 1);
            std::memcpy(&io_static, ssr + off_ssr_static, sizeof(float));
            std::memcpy(&io_dynamic, ssr + off_ssr_dynamic, sizeof(float));
        }
        const std::uint8_t pt = write_disable ? 0u : io_post_taa;
        const std::int32_t tc = write_disable ? 1 : io_temp_cnt;
        const std::int32_t tcf = write_disable ? 1 : io_temp_cnt_fast;
        const std::uint8_t pc = write_disable ? 0u : io_prev_color;
        const float sw = write_disable ? 0.0f : io_static;
        const float dw = write_disable ? 0.0f : io_dynamic;
        std::memcpy(ssgi + off_ssgi_post_taa, &pt, 1);
        std::memcpy(ssgi + off_ssgi_temp_cnt, &tc, sizeof(std::int32_t));
        std::memcpy(ssgi + off_ssgi_temp_cnt_fast, &tcf, sizeof(std::int32_t));
        std::memcpy(ssr + off_ssr_prev_color, &pc, 1);
        std::memcpy(ssr + off_ssr_static, &sw, sizeof(float));
        std::memcpy(ssr + off_ssr_dynamic, &dw, sizeof(float));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadWriteUiBlurRaw(void* cpp_pipeline,
                        std::size_t off_asset,
                        std::size_t off_uiblur,
                        std::size_t off_quality,
                        std::size_t off_alpha,
                        std::size_t off_partial_alpha,
                        std::size_t off_rect_count,
                        std::size_t off_circle_count,
                        std::size_t off_vignette,
                        std::size_t off_vignette_intensity,
                        bool capture,
                        std::int32_t& io_quality,
                        float& io_alpha,
                        float& io_partial_alpha,
                        std::int32_t& io_rect_count,
                        std::int32_t& io_circle_count,
                        std::uint8_t& io_vignette,
                        float& io_vignette_intensity,
                        bool write_zero) noexcept {
    if (!cpp_pipeline || off_asset == 0 || off_uiblur == 0)
        return false;
    __try {
        auto* blur = static_cast<unsigned char*>(cpp_pipeline) + off_asset + off_uiblur;
        if (capture) {
            std::memcpy(&io_quality, blur + off_quality, sizeof(std::int32_t));
            std::memcpy(&io_alpha, blur + off_alpha, sizeof(float));
            std::memcpy(&io_partial_alpha, blur + off_partial_alpha, sizeof(float));
            std::memcpy(&io_rect_count, blur + off_rect_count, sizeof(std::int32_t));
            std::memcpy(&io_circle_count, blur + off_circle_count, sizeof(std::int32_t));
            std::memcpy(&io_vignette, blur + off_vignette, sizeof(std::uint8_t));
            if (off_vignette_intensity != 0)
                std::memcpy(&io_vignette_intensity, blur + off_vignette_intensity, sizeof(float));
        }
        const std::int32_t q = write_zero ? 0 : io_quality;
        const float a = write_zero ? 0.0f : io_alpha;
        const float pa = write_zero ? 0.0f : io_partial_alpha;
        const std::int32_t rc = write_zero ? 0 : io_rect_count;
        const std::int32_t cc = write_zero ? 0 : io_circle_count;
        const std::uint8_t vig = write_zero ? 0u : io_vignette;
        const float v_int = write_zero ? 0.0f : io_vignette_intensity;
        std::memcpy(blur + off_quality, &q, sizeof(std::int32_t));
        std::memcpy(blur + off_alpha, &a, sizeof(float));
        std::memcpy(blur + off_partial_alpha, &pa, sizeof(float));
        std::memcpy(blur + off_rect_count, &rc, sizeof(std::int32_t));
        std::memcpy(blur + off_circle_count, &cc, sizeof(std::int32_t));
        std::memcpy(blur + off_vignette, &vig, sizeof(std::uint8_t));
        if (off_vignette_intensity != 0)
            std::memcpy(blur + off_vignette_intensity, &v_int, sizeof(float));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

CrpStereoAdapter::CrpStereoAdapter(std::function<void(const std::string&)> log)
    : log_(std::move(log)) {}

void CrpStereoAdapter::SafeReleaseRoot(api::ManagedRootId& id) noexcept {
    if (!id)
        return;
    // A16: Only Forget() when Release() reports complete == true!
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

api::ManagedRootId CrpStereoAdapter::KeepRootSafe(void* obj) noexcept {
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

void* CrpStereoAdapter::ResolveRootObject(api::ManagedRootId id) const noexcept {
    if (!id || !roots_)
        return nullptr;
    try {
        const auto obj = roots_->Target(id);
        if (obj.call.returned && obj.object)
            return obj.object;
    } catch (...) {
    }
    return nullptr;
}

void CrpStereoAdapter::ResolveUnityPlayerGlobals() {
    up_resolved_ = false;
    up_crp_manager_ptr_ = nullptr;
    up_rt_data_ptr_ = nullptr;
    up_rt_count_ptr_ = nullptr;

    HMODULE up = GetModuleHandleW(L"UnityPlayer.dll");
    const unsigned char* text = nullptr;
    std::size_t text_size = 0;
    if (!GetModuleTextSection(up, text, text_size)) {
        if (log_)
            log_("CrpStereoAdapter: UnityPlayer.dll .text not readable; A2-Lite -> A3+ fallback");
        return;
    }

    static constexpr int kSigRtTable[] = {
        0x48, 0x63, 0x01, 0x3B, 0x05, -1,   -1,   -1,   -1,   0x75, 0x0C, 0x48, 0x8D, 0x05,
        -1,   -1,   -1,   -1,   0x48, 0x8B, 0x40, 0x08, 0xC3, 0x85, 0xC0, 0x78, 0x21, 0x48,
        0x3B, 0x05, -1,   -1,   -1,   -1,   0x48, 0x8B, 0xC8, 0x73, 0x15, 0x48, 0x8B, 0x05,
        -1,   -1,   -1,   -1,
    };
    const unsigned char* rt_match = nullptr;
    const int rt_hits = ScanUniquePattern(text, text_size, kSigRtTable, std::size(kSigRtTable), rt_match);

    static constexpr int kSigCrpMgr[] = {
        0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x8B, 0x00, 0x48, 0x05, -1, -1, 0x00, 0x00, 0xC3,
    };
    const unsigned char* mgr_addr = nullptr;
    int mgr_hits = 0;
    bool mgr_ambiguous = false;
    if (text && text_size >= std::size(kSigCrpMgr)) {
        const std::size_t limit = text_size - std::size(kSigCrpMgr);
        for (std::size_t i = 0; i <= limit; ++i) {
            bool ok = true;
            for (std::size_t j = 0; j < std::size(kSigCrpMgr); ++j) {
                if (kSigCrpMgr[j] >= 0 && text[i + j] != static_cast<unsigned char>(kSigCrpMgr[j])) {
                    ok = false;
                    break;
                }
            }
            if (!ok)
                continue;
            const unsigned char* candidate = ResolveRipRelative(text + i, 3, 7);
            ++mgr_hits;
            if (!mgr_addr) {
                mgr_addr = candidate;
            } else if (mgr_addr != candidate) {
                mgr_ambiguous = true;
                break;
            }
        }
    }

    if (rt_hits != 1 || mgr_hits < 1 || mgr_ambiguous || !rt_match || !mgr_addr) {
        if (log_) {
            log_("CrpStereoAdapter: UnityPlayer signatures did not match uniquely (rt_hits=" +
                 std::to_string(rt_hits) + ", mgr_hits=" + std::to_string(mgr_hits) +
                 ", mgr_ambiguous=" + std::to_string(mgr_ambiguous ? 1 : 0) + "); falling back");
        }
        return;
    }

    const unsigned char* rt_count_addr = ResolveRipRelative(rt_match, 30, 34);
    const unsigned char* rt_data_addr = ResolveRipRelative(rt_match, 42, 46);

    const auto delta = reinterpret_cast<std::uintptr_t>(rt_count_addr) -
                       reinterpret_cast<std::uintptr_t>(rt_data_addr);
    if (delta != 0x10u) {
        if (log_)
            log_("CrpStereoAdapter: g_RTTable vector stride mismatch; A2-Lite -> A3+ fallback");
        return;
    }

    up_crp_manager_ptr_ = reinterpret_cast<void**>(const_cast<unsigned char*>(mgr_addr));
    up_rt_data_ptr_ = reinterpret_cast<void***>(const_cast<unsigned char*>(rt_data_addr));
    up_rt_count_ptr_ = reinterpret_cast<std::size_t*>(const_cast<unsigned char*>(rt_count_addr));
    up_resolved_ = true;

    if (log_) {
        log_("CrpStereoAdapter: UnityPlayer read-only globals resolved: g_CRPManager=" +
             HexPtr(up_crp_manager_ptr_) + ", g_RTTable=" + HexPtr(up_rt_data_ptr_));
    }
}

void CrpStereoAdapter::EnsureUiPassStaticFieldsOnMainThread() noexcept {
    if (uipass_static_init_attempted_ || !metadata_ || !roots_ || !m_get_field_.code)
        return;
    uipass_static_init_attempted_ = true;
    has_uipass_static_ctrl_ = false;

    try {
        const auto uipass_type = metadata_->ManagedType("RPG.CustomRP", "UIPassSettings");
        if (!uipass_type.call.returned || !uipass_type.object)
            return;

        const auto bf = metadata_->AllocateObject("System", "Boolean");
        const auto bt = metadata_->AllocateObject("System", "Boolean");
        if (!bf.call.returned || !bf.object || !bt.call.returned || !bt.object)
            return;
        if (!WriteByteRaw(static_cast<unsigned char*>(bf.object) + off_bool_value_, 0u) ||
            !WriteByteRaw(static_cast<unsigned char*>(bt.object) + off_bool_value_, 1u)) {
            return;
        }
        boxed_bool_false_root_ = KeepRootSafe(bf.object);
        boxed_bool_true_root_ = KeepRootSafe(bt.object);
        if (!boxed_bool_false_root_ || !boxed_bool_true_root_) {
            ReleaseUiPassStaticRoots();
            return;
        }

        constexpr const char* kFieldNames[kUiPassStaticFlagCount] = {
            "EnableBlurFull", "EnableBlurPartial", "EnableVignette"};
        constexpr std::int32_t kBindingFlagsStaticAll = 56;
        int resolved_cnt = 0;

        for (int i = 0; i < kUiPassStaticFlagCount; ++i) {
            const auto name_str = metadata_->NewStringUtf8(kFieldNames[i]);
            if (!name_str.call.returned || !name_str.object)
                continue;
            void* fi = nullptr;
            if (!api::native::Call(m_get_field_, &fi, uipass_type.object, name_str.object, kBindingFlagsStaticAll)
                     .returned ||
                !fi) {
                continue;
            }
            if (!m_fi_get_value_.code || !m_fi_set_value_.code) {
                const auto actual = metadata_->ReadObjectType(fi);
                api::MetadataResolver resolver({actual});
                m_fi_get_value_ = resolver.Resolve(actual.name_space.c_str(), actual.name.c_str(), "GetValue",
                                                   "System.Object", {"System.Object"});
                m_fi_set_value_ = resolver.Resolve(
                    actual.name_space.c_str(), actual.name.c_str(), "SetValue", "System.Void",
                    {"System.Object", "System.Object", "System.Reflection.BindingFlags", "System.Reflection.Binder",
                     "System.Globalization.CultureInfo"});
            }
            if (api::ManagedRootId rid = KeepRootSafe(fi)) {
                uipass_field_roots_[i] = rid;
                ++resolved_cnt;
            }
        }

        has_uipass_static_ctrl_ =
            (resolved_cnt > 0 && m_fi_get_value_.code != nullptr && m_fi_set_value_.code != nullptr);
        if (!has_uipass_static_ctrl_)
            ReleaseUiPassStaticRoots();
    } catch (...) {
        ReleaseUiPassStaticRoots();
    }
}

void CrpStereoAdapter::ReleaseUiPassStaticRoots() noexcept {
    for (int i = 0; i < kUiPassStaticFlagCount; ++i)
        SafeReleaseRoot(uipass_field_roots_[i]);
    SafeReleaseRoot(boxed_bool_false_root_);
    SafeReleaseRoot(boxed_bool_true_root_);
    has_uipass_static_ctrl_ = false;
}

CrpStereoAdapter::ScopedUiBlurMask CrpStereoAdapter::BeginScopedUiPassBlurSuppression() noexcept {
    EnsureUiPassStaticFieldsOnMainThread();
    ScopedUiBlurMask mask{};
    if (!has_uipass_static_ctrl_ || !roots_ || !m_fi_get_value_.code || !m_fi_set_value_.code)
        return mask;
    void* bf_obj = ResolveRootObject(boxed_bool_false_root_);
    if (!bf_obj)
        return mask;

    bool any_newly_suppressed = false;
    for (int i = 0; i < kUiPassStaticFlagCount; ++i) {
        void* fi_obj = ResolveRootObject(uipass_field_roots_[i]);
        if (!fi_obj)
            continue;
        void* val_obj = nullptr;
        if (!api::native::Call(m_fi_get_value_, &val_obj, fi_obj, static_cast<void*>(nullptr)).returned || !val_obj)
            continue;
        std::uint8_t cur_val = 0;
        if (!ReadByteRaw(static_cast<const unsigned char*>(val_obj) + off_bool_value_, cur_val) || cur_val == 0u)
            continue;
        if (api::native::CallVoid(m_fi_set_value_, fi_obj, static_cast<void*>(nullptr), bf_obj, 0,
                                  static_cast<void*>(nullptr), static_cast<void*>(nullptr))
                .returned) {
            mask.suppressed[i] = true;
            any_newly_suppressed = true;
        }
    }

    if (any_newly_suppressed && !logged_uipass_static_suppress_ && log_) {
        logged_uipass_static_suppress_ = true;
        log_("CrpStereoAdapter: suppressed RPG.CustomRP.UIPassSettings static blur flags (full=" +
             std::to_string(mask.suppressed[0] ? 1 : 0) +
             ", partial=" + std::to_string(mask.suppressed[1] ? 1 : 0) +
             ", vignette=" + std::to_string(mask.suppressed[2] ? 1 : 0) + ")");
    }
    return mask;
}

void CrpStereoAdapter::EndScopedUiPassBlurSuppression(const ScopedUiBlurMask& mask) noexcept {
    if (!mask.suppressed[0] && !mask.suppressed[1] && !mask.suppressed[2])
        return;
    if (!has_uipass_static_ctrl_ || !roots_ || !m_fi_set_value_.code)
        return;
    void* bt_obj = ResolveRootObject(boxed_bool_true_root_);
    if (!bt_obj)
        return;

    for (int i = 0; i < kUiPassStaticFlagCount; ++i) {
        if (!mask.suppressed[i])
            continue;
        void* fi_obj = ResolveRootObject(uipass_field_roots_[i]);
        if (!fi_obj)
            continue;
        (void)api::native::CallVoid(m_fi_set_value_, fi_obj, static_cast<void*>(nullptr), bt_obj, 0,
                                    static_cast<void*>(nullptr), static_cast<void*>(nullptr));
    }
}

void CrpStereoAdapter::SuppressUiPassSettingsBlur() noexcept {
    const ScopedUiBlurMask m = BeginScopedUiPassBlurSuppression();
    for (int i = 0; i < kUiPassStaticFlagCount; ++i) {
        if (m.suppressed[i])
            uipass_static_suppressed_[i] = true;
    }
}

void CrpStereoAdapter::RestoreUiPassSettingsBlur() noexcept {
    ScopedUiBlurMask m{};
    for (int i = 0; i < kUiPassStaticFlagCount; ++i) {
        m.suppressed[i] = uipass_static_suppressed_[i];
        uipass_static_suppressed_[i] = false;
    }
    EndScopedUiPassBlurSuppression(m);
}

void CrpStereoAdapter::Prepare(api::RuntimeMetadata& metadata, api::ManagedRoots* roots,
                               const api::CameraAccess* cameras, const api::RenderTargets* render_targets) {
    metadata_ = &metadata;
    roots_ = roots;
    cameras_ = cameras;
    render_targets_ = render_targets;

    // A17: Resolve metadata & offsets ONLY in Prepare() (zero managed allocations on worker thread!)
    off_bool_value_ = TryFieldOffset(metadata, "System", "Boolean", "m_value");
    if (off_bool_value_ < 0x10u || off_bool_value_ > 0x20u)
        off_bool_value_ = 0x10u;

    m_get_field_ = TryResolve(metadata, "System", "RuntimeType", "GetField", "System.Reflection.FieldInfo",
                              {"System.String", "System.Reflection.BindingFlags"}, api::MethodKind::Instance);
    if (!m_get_field_.code) {
        m_get_field_ = TryResolve(metadata, "System", "Type", "GetField", "System.Reflection.FieldInfo",
                                  {"System.String", "System.Reflection.BindingFlags"}, api::MethodKind::Instance);
    }

    off_cpp_internal_asset_ = TryFieldOffset(metadata, "RPG.CustomRP", "CPPPipeline", "_InternalAsset");
    off_asset_ssgi_ = UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "CRPipelineAsset", "ssgiSettings"));
    off_asset_ssr_ = UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "CRPipelineAsset", "ssrSettings"));
    off_ssgi_post_taa_ = UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "SSGISettings", "PostTAA"));
    off_ssgi_temp_count_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "SSGISettings", "TemporalSampleCount"));
    off_ssgi_temp_count_fast_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "SSGISettings", "TemporalSampleCountFast"));
    off_ssr_use_prev_color_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "SSRSettings", "UsePreviousFrameColor"));
    off_ssr_temp_static_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "SSRSettings", "TemporalStaticWeight"));
    off_ssr_temp_dynamic_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "SSRSettings", "TemporalDynamicWeight"));
    has_spatial_asset_ctrl_ = (off_cpp_internal_asset_ != 0 && off_asset_ssgi_ != 0 && off_asset_ssr_ != 0 &&
                               off_ssgi_post_taa_ != 0 && off_ssgi_temp_count_ != 0 &&
                               off_ssgi_temp_count_fast_ != 0 && off_ssr_use_prev_color_ != 0 &&
                               off_ssr_temp_static_ != 0 && off_ssr_temp_dynamic_ != 0);

    off_asset_ui_blur_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "CRPipelineAsset", "uiBlurSettings"));
    off_uiblur_quality_ = UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "UIBlurSettings", "Quality"));
    off_uiblur_alpha_ = UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "UIBlurSettings", "Alpha"));
    off_uiblur_partial_alpha_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "UIBlurSettings", "BlurPartialAlpha"));
    off_uiblur_rect_count_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "UIBlurSettings", "RectCount"));
    off_uiblur_circle_count_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "UIBlurSettings", "CircleCount"));
    off_uiblur_enable_vignette_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "UIBlurSettings", "EnableVignette"));
    off_uiblur_vignette_intensity_ =
        UnboxedOffset(TryFieldOffset(metadata, "UnityEngine.Rendering", "UIBlurSettings", "VignetteIntensity"));
    has_ui_blur_ctrl_ = (off_cpp_internal_asset_ != 0 && off_asset_ui_blur_ != 0 &&
                         off_uiblur_alpha_ != 0 && off_uiblur_partial_alpha_ != 0 &&
                         off_uiblur_rect_count_ != 0 && off_uiblur_circle_count_ != 0 &&
                         off_uiblur_enable_vignette_ != 0);

    ResolveUnityPlayerGlobals();

    if (log_) {
        log_("CrpStereoAdapter::Prepare a2_up=" + std::to_string(up_resolved_ ? 1 : 0) +
             ", spatial_asset=" + std::to_string(has_spatial_asset_ctrl_ ? 1 : 0) +
             ", ui_blur=" + std::to_string(has_ui_blur_ctrl_ ? 1 : 0) +
             ", uipass_static_ready=" + std::to_string(m_get_field_.code != nullptr ? 1 : 0));
    }
}

void CrpStereoAdapter::ResolveTemporalPropertyIds() {
    if (prop_ids_resolved_ || !render_targets_ || !render_targets_->HasShaderGlobals())
        return;

    temporal_prop_ids_.clear();
    dummy_mask_prop_id_ = render_targets_->PropertyToId("_HksrVrTempMask_Unused");
    for (const char* name : kTemporalRtNames) {
        const std::int32_t pid = render_targets_->PropertyToId(name);
        if (pid != 0 && pid != dummy_mask_prop_id_)
            temporal_prop_ids_.push_back(pid);
    }
    prop_ids_resolved_ = (!temporal_prop_ids_.empty() && dummy_mask_prop_id_ > 0);
}

void CrpStereoAdapter::UnmaskRtEntries() noexcept {
    if (masked_entries_.empty())
        return;
    std::size_t rt_count = 0;
    void* rt_data_raw = nullptr;
    const bool has_table = up_resolved_ && up_rt_count_ptr_ && up_rt_data_ptr_ &&
                           ReadSizeTRaw(up_rt_count_ptr_, rt_count) &&
                           ReadPtrRaw(up_rt_data_ptr_, rt_data_raw) && rt_data_raw &&
                           rt_count <= kMaxSaneRtCount;
    if (!has_table)
        return;

    // A21: Retain any entry whose write fails so the next pass retries restoring it!
    std::vector<MaskedRtEntry> remaining;
    auto** rt_data = static_cast<void**>(rt_data_raw);
    for (const auto& m : masked_entries_) {
        if (!m.entry)
            continue;
        bool still_in_table = false;
        for (std::size_t i = 0; i < rt_count; ++i) {
            void* cur_entry = nullptr;
            if (ReadPtrRaw(rt_data + i, cur_entry) && cur_entry == m.entry) {
                still_in_table = true;
                break;
            }
        }
        if (!still_in_table)
            continue;
        auto* name_id_ptr = static_cast<unsigned char*>(m.entry) + kRtEntryNameIdOffset;
        std::int32_t cur_nid = 0;
        if (!ReadInt32Raw(name_id_ptr, cur_nid)) {
            remaining.push_back(m);
        } else if (cur_nid == dummy_mask_prop_id_) {
            if (!WriteInt32Raw(name_id_ptr, m.orig_name_id))
                remaining.push_back(m);
        }
    }
    masked_entries_.swap(remaining);
}

void CrpStereoAdapter::RestoreLeftHistoryContainer() noexcept {
    UnmaskRtEntries();
    bootstrap_pending_ = false;
    bootstrap_expect_reuse_ = false;
    if (!up_resolved_ || !up_crp_manager_ptr_ || !container_L_)
        return;
    void* mgr = nullptr;
    if (!ReadPtrRaw(up_crp_manager_ptr_, mgr) || !mgr)
        return;
    if (owner_crp_manager_ && mgr != owner_crp_manager_) {
        owner_crp_manager_ = mgr;
        container_L_ = nullptr;
        container_R_ = nullptr;
        last_written_container_ = nullptr;
        owned_r_entries_.clear();
        return;
    }
    auto* slot = static_cast<unsigned char*>(mgr) + kCrpManagerHistoryContainerOffset;
    void* cur = nullptr;
    if (!ReadPtrRaw(slot, cur))
        return;
    if (cur == last_written_container_ && cur != container_L_) {
        if (WritePtrRaw(slot, container_L_))
            last_written_container_ = container_L_;
    } else if (cur != last_written_container_) {
        container_L_ = cur;
        container_R_ = nullptr;
        last_written_container_ = cur;
    }
}

bool CrpStereoAdapter::FinishBootstrap() noexcept {
    if (!bootstrap_pending_)
        return false;

    if (!up_resolved_ || !up_crp_manager_ptr_ || !up_rt_count_ptr_ || !up_rt_data_ptr_) {
        UnmaskRtEntries();
        bootstrap_pending_ = false;
        bootstrap_expect_reuse_ = false;
        return false;
    }

    void* mgr = nullptr;
    void* created = nullptr;
    std::size_t after_rt_count = 0;
    void* rt_data_raw = nullptr;
    if (!ReadPtrRaw(up_crp_manager_ptr_, mgr) || !mgr || (owner_crp_manager_ && mgr != owner_crp_manager_)) {
        UnmaskRtEntries();
        bootstrap_pending_ = false;
        bootstrap_expect_reuse_ = false;
        owner_crp_manager_ = mgr;
        container_L_ = nullptr;
        container_R_ = nullptr;
        last_written_container_ = nullptr;
        owned_r_entries_.clear();
        return false;
    }
    auto* slot = static_cast<unsigned char*>(mgr) + kCrpManagerHistoryContainerOffset;
    if (!ReadPtrRaw(slot, created) || !ReadSizeTRaw(up_rt_count_ptr_, after_rt_count) ||
        !ReadPtrRaw(up_rt_data_ptr_, rt_data_raw)) {
        UnmaskRtEntries();
        bootstrap_pending_ = false;
        bootstrap_expect_reuse_ = false;
        return false;
    }

    const std::size_t masked_cnt = masked_entries_.size();
    const bool reused_owned = bootstrap_expect_reuse_;
    UnmaskRtEntries();
    bootstrap_pending_ = false;
    bootstrap_expect_reuse_ = false;

    const bool grew_table = after_rt_count > bootstrap_rt_count_before_;
    if (created != nullptr && created != container_L_ && (grew_table || reused_owned)) {
        if (grew_table && rt_data_raw && after_rt_count <= kMaxSaneRtCount) {
            auto** rt_data = static_cast<void**>(rt_data_raw);
            for (std::size_t i = bootstrap_rt_count_before_; i < after_rt_count; ++i) {
                void* e = nullptr;
                if (ReadPtrRaw(rt_data + i, e) && e &&
                    std::find(owned_r_entries_.begin(), owned_r_entries_.end(), e) == owned_r_entries_.end()) {
                    owned_r_entries_.push_back(e);
                }
            }
        }
        container_R_ = created;
        if (WritePtrRaw(slot, container_L_))
            last_written_container_ = container_L_;
        a2_bootstrap_failures_ = 0;
        if (log_) {
            log_("CrpStereoAdapter[A2-Lite]: Right-Eye container ready L=" + HexPtr(container_L_) +
                 ", R=" + HexPtr(container_R_) + ", masked=" + std::to_string(masked_cnt) +
                 ", owned_r=" + std::to_string(owned_r_entries_.size()));
        }
        return true;
    }

    if (container_L_ && WritePtrRaw(slot, container_L_))
        last_written_container_ = container_L_;
    container_R_ = nullptr;
    ++a2_bootstrap_failures_;
    if (a2_bootstrap_failures_ >= 3) {
        a2_degraded_ = true;
        if (log_)
            log_("CrpStereoAdapter[A2-Lite]: degraded after 3 failed bootstraps -> falling back to A3+");
    }
    return false;
}

void CrpStereoAdapter::TryLocateCameraPrevVpOffset(void* main_cam) noexcept {
    if (cam_prev_vp_offset_ != 0 || cam_prev_vp_scan_attempts_ >= 5 || !main_cam || !cameras_)
        return;

    void* native_cam = nullptr;
    if (!ReadPtrRaw(static_cast<unsigned char*>(main_cam) + 0x10, native_cam) || !native_cam)
        return;

    api::Matrix4x4 api_target{};
    if (!cameras_->ReadPreviousViewProjection(main_cam, api_target))
        return;
    UnityMatrix4x4 target{};
    std::memcpy(target.m, api_target.m, sizeof(target.m));

    float energy = 0.0f;
    float diff_from_identity = 0.0f;
    for (int i = 0; i < 16; ++i) {
        energy += std::abs(target.m[i]);
        const float id = (i == 0 || i == 5 || i == 10 || i == 15) ? 1.0f : 0.0f;
        diff_from_identity += std::abs(target.m[i] - id);
    }
    if (energy < 0.1f || diff_from_identity < 0.05f)
        return;

    std::size_t matches[4]{};
    int match_count = 0;
    for (std::size_t off = 0x100; off <= 0x8C0; off += 4) {
        UnityMatrix4x4 cand{};
        if (!ReadMatrixRaw(static_cast<unsigned char*>(native_cam) + off, cand))
            break;
        if (MatrixApproxEqual(cand, target, 1e-4f)) {
            if (match_count < 4)
                matches[match_count] = off;
            ++match_count;
        }
    }

    if (match_count == 2 && (matches[1] - matches[0]) == 0x40u) {
        cam_prev_vp_scan_attempts_ = 5;
        cam_prev_vp_offset_ = matches[0];
        cam_curr_vp_offset_ = matches[1];
        if (log_) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf),
                          "CrpStereoAdapter: located stationary Camera._PreviousVP=0x%zX / _CurrentVP=0x%zX",
                          cam_prev_vp_offset_, cam_curr_vp_offset_);
            log_(buf);
        }
        return;
    }

    if (match_count > 1)
        return;

    ++cam_prev_vp_scan_attempts_;
    if (match_count == 1 && matches[0] != 0) {
        cam_prev_vp_offset_ = matches[0];
        // A19: Validate adjacent _CurrentVP candidate is a finite non-zero 4x4 matrix
        UnityMatrix4x4 next_blk{};
        if (ReadMatrixRaw(static_cast<unsigned char*>(native_cam) + matches[0] + 0x40, next_blk) &&
            MatrixIsFiniteNonZero(next_blk)) {
            cam_curr_vp_offset_ = matches[0] + 0x40;
        }
        if (log_) {
            char buf[128]{};
            std::snprintf(buf, sizeof(buf),
                          "CrpStereoAdapter: located Camera._PreviousVP=0x%zX (+0x%zX)",
                          cam_prev_vp_offset_, cam_curr_vp_offset_);
            log_(buf);
        }
    }
}

bool CrpStereoAdapter::ApplyCameraPrevVpForEye(std::uint32_t eye, void* main_cam,
                                               const UnityMatrix4x4& eye_proj) noexcept {
    if (!main_cam || !cameras_ || !render_targets_ || !render_targets_->HasGpuProjection())
        return false;
    if (cam_prev_vp_offset_ == 0)
        TryLocateCameraPrevVpOffset(main_cam);
    if (cam_prev_vp_offset_ == 0)
        return false;

    void* native_cam = nullptr;
    if (!ReadPtrRaw(static_cast<unsigned char*>(main_cam) + 0x10, native_cam) || !native_cam)
        return false;

    if (cam_history_owner_native_ != native_cam) {
        cam_history_owner_native_ = native_cam;
        cam_eye_prev_vp_valid_[0] = cam_eye_prev_vp_valid_[1] = false;
        cam_eye_pending_valid_[0] = cam_eye_pending_valid_[1] = false;
    }

    // A19: Snapshot native matrices + root managed Camera BEFORE writing; skip write if snapshot/root fails!
    if (!cam_has_saved_native_vp_ || cam_prev_vp_native_cam_ != native_cam) {
        RestoreCameraPrevVp(/*reset_eye_history=*/false);
        UnityMatrix4x4 snap_prev{};
        if (!ReadMatrixRaw(static_cast<unsigned char*>(native_cam) + cam_prev_vp_offset_, snap_prev))
            return false;
        UnityMatrix4x4 snap_curr{};
        bool has_curr = false;
        if (cam_curr_vp_offset_ != 0)
            has_curr = ReadMatrixRaw(static_cast<unsigned char*>(native_cam) + cam_curr_vp_offset_, snap_curr);
        api::ManagedRootId cam_root = KeepRootSafe(main_cam);
        if (!cam_root)
            return false;
        cam_prev_vp_managed_root_ = cam_root;
        cam_prev_vp_native_cam_ = native_cam;
        cam_saved_native_prev_vp_ = snap_prev;
        cam_saved_native_curr_vp_ = snap_curr;
        cam_has_saved_native_curr_vp_ = has_curr;
        cam_has_saved_native_vp_ = true;
    }

    api::Matrix4x4 w2c_api{}, gpu_proj_api{}, proj_api{};
    std::memcpy(proj_api.m, eye_proj.m, sizeof(proj_api.m));
    if (!cameras_->ReadWorldToCamera(main_cam, w2c_api))
        return false;
    if (!render_targets_->GetGpuProjectionMatrix(proj_api, true, gpu_proj_api))
        return false;

    UnityMatrix4x4 w2c{}, gpu_proj{};
    std::memcpy(w2c.m, w2c_api.m, sizeof(w2c.m));
    std::memcpy(gpu_proj.m, gpu_proj_api.m, sizeof(gpu_proj.m));

    const UnityMatrix4x4 curr_vp = MultiplyColMajor(gpu_proj, w2c);
    const std::uint32_t e = eye & 1u;
    const UnityMatrix4x4& prev_vp = cam_eye_prev_vp_valid_[e] ? cam_eye_prev_vp_[e] : curr_vp;

    if (!WriteMatrixRaw(static_cast<unsigned char*>(native_cam) + cam_prev_vp_offset_, prev_vp))
        return false;
    if (cam_curr_vp_offset_ != 0 && cam_has_saved_native_curr_vp_)
        (void)WriteMatrixRaw(static_cast<unsigned char*>(native_cam) + cam_curr_vp_offset_, curr_vp);
    cam_eye_pending_vp_[e] = curr_vp;
    cam_eye_pending_valid_[e] = true;
    cam_prev_vp_applied_ = true;
    return true;
}

void CrpStereoAdapter::CommitPendingEyeVp(std::uint32_t eye) noexcept {
    const std::uint32_t e = eye & 1u;
    if (cam_eye_pending_valid_[e]) {
        cam_eye_prev_vp_[e] = cam_eye_pending_vp_[e];
        cam_eye_prev_vp_valid_[e] = true;
        cam_eye_pending_valid_[e] = false;
    }
}

void CrpStereoAdapter::DiscardPendingVrEye(std::uint32_t eye) noexcept {
    // A22: Discard pending VP if Camera.Render() failed so stale matrices are never committed!
    cam_eye_pending_valid_[eye & 1u] = false;
}

void CrpStereoAdapter::BeginHudPass() noexcept {
    if (bootstrap_pending_)
        (void)FinishBootstrap();
    RestoreLeftHistoryContainer();
    RestoreCameraPrevVp(/*reset_eye_history=*/false);
    vr_frame_active_ = true;
    cpp_render_prepared_ = false;
    active_mode_ = TemporalMode::SpatialOnly;
}

void CrpStereoAdapter::EndHudPass() noexcept {
    RestorePass3UiBlur();
    RestoreAssetTemporal();
    vr_frame_active_ = false;
}

void CrpStereoAdapter::RestoreCameraPrevVp(bool reset_eye_history) noexcept {
    if (cam_has_saved_native_vp_ && cam_prev_vp_native_cam_ && cam_prev_vp_offset_ != 0) {
        void* managed_cam = ResolveRootObject(cam_prev_vp_managed_root_);
        void* cur_native = nullptr;
        const bool live = managed_cam && cameras_ && cameras_->IsUnityAlive(managed_cam) &&
                          ReadPtrRaw(static_cast<unsigned char*>(managed_cam) + 0x10, cur_native) &&
                          cur_native == cam_prev_vp_native_cam_;
        if (live) {
            (void)WriteMatrixRaw(static_cast<unsigned char*>(cam_prev_vp_native_cam_) + cam_prev_vp_offset_,
                                 cam_saved_native_prev_vp_);
            if (cam_curr_vp_offset_ != 0 && cam_has_saved_native_curr_vp_) {
                (void)WriteMatrixRaw(static_cast<unsigned char*>(cam_prev_vp_native_cam_) + cam_curr_vp_offset_,
                                     cam_saved_native_curr_vp_);
            }
        }
    }
    SafeReleaseRoot(cam_prev_vp_managed_root_);
    cam_has_saved_native_vp_ = false;
    cam_has_saved_native_curr_vp_ = false;
    cam_prev_vp_native_cam_ = nullptr;
    if (reset_eye_history) {
        cam_history_owner_native_ = nullptr;
        cam_prev_vp_applied_ = false;
        cam_eye_prev_vp_valid_[0] = cam_eye_prev_vp_valid_[1] = false;
        cam_eye_pending_valid_[0] = cam_eye_pending_valid_[1] = false;
    }
}

void CrpStereoAdapter::OnFrameStart() noexcept {
    RestoreUiPassSettingsBlur();
    for (std::uint32_t e = 0; e < 2u; ++e) {
        if (cam_eye_pending_valid_[e]) {
            cam_eye_prev_vp_[e] = cam_eye_pending_vp_[e];
            cam_eye_prev_vp_valid_[e] = true;
            cam_eye_pending_valid_[e] = false;
        }
    }
    (void)FinishBootstrap();
}

TemporalMode CrpStereoAdapter::BeginVrEye(TemporalMode requested_mode, std::uint32_t eye,
                                          void* main_cam, const UnityMatrix4x4& eye_proj) noexcept {
    if (bootstrap_pending_)
        (void)FinishBootstrap();
    vr_frame_active_ = true;
    cpp_render_prepared_ = false;
    active_eye_ = eye;

    const bool wants_a2 = (requested_mode == TemporalMode::IsolatePerEye);
    if (wants_a2 && up_resolved_ && !a2_degraded_ && !prop_ids_resolved_)
        ResolveTemporalPropertyIds();

    TemporalMode eff = requested_mode;
    if (wants_a2 && (!up_resolved_ || a2_degraded_ || !prop_ids_resolved_))
        eff = TemporalMode::SpatialOnly;

    active_mode_ = eff;
    if (eff == TemporalMode::IsolatePerEye) {
        RestoreAssetTemporal();
        if (!PrepareHeapHistoryForEye() || !ApplyCameraPrevVpForEye(eye, main_cam, eye_proj)) {
            eff = TemporalMode::SpatialOnly;
            active_mode_ = eff;
            active_mode_code_ = 2u;
            RestoreLeftHistoryContainer();
            RestoreCameraPrevVp(/*reset_eye_history=*/false);
            return eff;
        }
        active_mode_code_ = 1u;
    } else {
        active_mode_code_ = 2u;
        RestoreLeftHistoryContainer();
        RestoreCameraPrevVp();
    }
    return eff;
}

void CrpStereoAdapter::OnVrIdle() noexcept {
    vr_frame_active_ = false;
    active_mode_code_ = 0u;
    RestoreLeftHistoryContainer();
    RestoreCameraPrevVp();
    RestoreUiPassSettingsBlur();
    RestorePass3UiBlur();
    RestoreAssetTemporal();
}

void CrpStereoAdapter::ApplySpatialOnlyAssetTemporal(void* cpp_pipeline) noexcept {
    if (!has_spatial_asset_ctrl_ || !cpp_pipeline)
        return;
    void* prev_ptr = ResolveRootObject(saved_asset_.pipeline_root);
    const bool capture = !saved_asset_.valid || (prev_ptr != cpp_pipeline);
    if (capture && saved_asset_.valid)
        RestoreAssetTemporal();
    api::ManagedRootId new_root = capture ? KeepRootSafe(cpp_pipeline) : saved_asset_.pipeline_root;
    if (!new_root)
        return;
    if (ReadWriteSpatialAssetTemporalRaw(
            cpp_pipeline, off_cpp_internal_asset_, off_asset_ssgi_, off_asset_ssr_,
            off_ssgi_post_taa_, off_ssgi_temp_count_, off_ssgi_temp_count_fast_,
            off_ssr_use_prev_color_, off_ssr_temp_static_, off_ssr_temp_dynamic_,
            capture,
            saved_asset_.ssgi_post_taa, saved_asset_.ssgi_temp_samples, saved_asset_.ssgi_temp_samples_fast,
            saved_asset_.ssr_use_prev_color, saved_asset_.ssr_temp_static, saved_asset_.ssr_temp_dynamic,
            true)) {
        saved_asset_.valid = true;
        saved_asset_.pipeline_root = new_root;
    } else if (capture) {
        SafeReleaseRoot(new_root);
    }
}

void CrpStereoAdapter::RestoreAssetTemporal() noexcept {
    if (!saved_asset_.valid || !has_spatial_asset_ctrl_) {
        SafeReleaseRoot(saved_asset_.pipeline_root);
        saved_asset_.valid = false;
        return;
    }
    if (void* ptr = ResolveRootObject(saved_asset_.pipeline_root)) {
        (void)ReadWriteSpatialAssetTemporalRaw(
            ptr, off_cpp_internal_asset_, off_asset_ssgi_, off_asset_ssr_,
            off_ssgi_post_taa_, off_ssgi_temp_count_, off_ssgi_temp_count_fast_,
            off_ssr_use_prev_color_, off_ssr_temp_static_, off_ssr_temp_dynamic_,
            false,
            saved_asset_.ssgi_post_taa, saved_asset_.ssgi_temp_samples, saved_asset_.ssgi_temp_samples_fast,
            saved_asset_.ssr_use_prev_color, saved_asset_.ssr_temp_static, saved_asset_.ssr_temp_dynamic,
            false);
    }
    SafeReleaseRoot(saved_asset_.pipeline_root);
    saved_asset_.valid = false;
}

void CrpStereoAdapter::ApplyPass3UiBlurSuppression(void* cpp_pipeline) noexcept {
    if (!has_ui_blur_ctrl_ || !cpp_pipeline)
        return;
    void* prev_ptr = ResolveRootObject(saved_ui_blur_.pipeline_root);
    const bool capture = !saved_ui_blur_.valid || (prev_ptr != cpp_pipeline);
    if (capture && saved_ui_blur_.valid)
        RestorePass3UiBlur();
    api::ManagedRootId new_root = capture ? KeepRootSafe(cpp_pipeline) : saved_ui_blur_.pipeline_root;
    if (!new_root)
        return;
    if (ReadWriteUiBlurRaw(
            cpp_pipeline, off_cpp_internal_asset_, off_asset_ui_blur_,
            off_uiblur_quality_, off_uiblur_alpha_, off_uiblur_partial_alpha_,
            off_uiblur_rect_count_, off_uiblur_circle_count_, off_uiblur_enable_vignette_,
            off_uiblur_vignette_intensity_,
            capture,
            saved_ui_blur_.quality, saved_ui_blur_.alpha, saved_ui_blur_.partial_alpha,
            saved_ui_blur_.rect_count, saved_ui_blur_.circle_count, saved_ui_blur_.enable_vignette,
            saved_ui_blur_.vignette_intensity,
            true)) {
        saved_ui_blur_.valid = true;
        saved_ui_blur_.pipeline_root = new_root;
    } else if (capture) {
        SafeReleaseRoot(new_root);
    }
}

void CrpStereoAdapter::RestorePass3UiBlur() noexcept {
    if (!saved_ui_blur_.valid || !has_ui_blur_ctrl_) {
        SafeReleaseRoot(saved_ui_blur_.pipeline_root);
        saved_ui_blur_.valid = false;
        return;
    }
    if (void* ptr = ResolveRootObject(saved_ui_blur_.pipeline_root)) {
        (void)ReadWriteUiBlurRaw(
            ptr, off_cpp_internal_asset_, off_asset_ui_blur_,
            off_uiblur_quality_, off_uiblur_alpha_, off_uiblur_partial_alpha_,
            off_uiblur_rect_count_, off_uiblur_circle_count_, off_uiblur_enable_vignette_,
            off_uiblur_vignette_intensity_,
            false,
            saved_ui_blur_.quality, saved_ui_blur_.alpha, saved_ui_blur_.partial_alpha,
            saved_ui_blur_.rect_count, saved_ui_blur_.circle_count, saved_ui_blur_.enable_vignette,
            saved_ui_blur_.vignette_intensity,
            false);
    }
    SafeReleaseRoot(saved_ui_blur_.pipeline_root);
    saved_ui_blur_.valid = false;
}

void CrpStereoAdapter::OnBeforeCppRender(void* cpp_pipeline) noexcept {
    if (!vr_frame_active_)
        return;
    ApplyPass3UiBlurSuppression(cpp_pipeline);
    if (cpp_render_prepared_)
        return;
    cpp_render_prepared_ = true;
    if (active_mode_ == TemporalMode::SpatialOnly)
        ApplySpatialOnlyAssetTemporal(cpp_pipeline);
}

bool CrpStereoAdapter::PrepareHeapHistoryForEye() noexcept {
    if (active_mode_ != TemporalMode::IsolatePerEye || !up_resolved_ || a2_degraded_)
        return false;
    if (!up_crp_manager_ptr_ || !up_rt_data_ptr_ || !up_rt_count_ptr_)
        return false;

    void* mgr = nullptr;
    if (!ReadPtrRaw(up_crp_manager_ptr_, mgr) || !mgr)
        return false;
    auto* slot = static_cast<unsigned char*>(mgr) + kCrpManagerHistoryContainerOffset;
    void* actual = nullptr;
    if (!ReadPtrRaw(slot, actual))
        return false;

    if (owner_crp_manager_ != mgr) {
        owner_crp_manager_ = mgr;
        container_L_ = actual;
        container_R_ = nullptr;
        last_written_container_ = actual;
        owned_r_entries_.clear();
        if (!container_L_)
            return false;
    } else if (container_L_ == nullptr) {
        if (actual == nullptr)
            return false;
        container_L_ = actual;
        last_written_container_ = actual;
    } else if (actual != last_written_container_) {
        container_L_ = actual;
        container_R_ = nullptr;
        last_written_container_ = actual;
        if (!container_L_)
            return false;
    }

    if (active_eye_ == 0u) {
        if (actual != container_L_) {
            if (!WritePtrRaw(slot, container_L_))
                return false;
            last_written_container_ = container_L_;
        }
        return true;
    }

    if (container_R_ != nullptr) {
        if (actual != container_R_) {
            if (!WritePtrRaw(slot, container_R_))
                return false;
            last_written_container_ = container_R_;
        }
        return true;
    }

    std::size_t rt_count = 0;
    void* rt_data_raw = nullptr;
    if (!ReadSizeTRaw(up_rt_count_ptr_, rt_count) || !ReadPtrRaw(up_rt_data_ptr_, rt_data_raw) || !rt_data_raw)
        return false;
    if (rt_count < kMinSaneRtCount || rt_count > kMaxSaneRtCount) {
        a2_degraded_ = true;
        return false;
    }
    auto** rt_data = static_cast<void**>(rt_data_raw);

    std::vector<void*> live_owned_r;
    live_owned_r.reserve(owned_r_entries_.size());
    for (void* oe : owned_r_entries_) {
        for (std::size_t i = 0; i < rt_count; ++i) {
            void* cur = nullptr;
            if (ReadPtrRaw(rt_data + i, cur) && cur == oe) {
                live_owned_r.push_back(oe);
                break;
            }
        }
    }
    owned_r_entries_.swap(live_owned_r);

    if (!masked_entries_.empty()) {
        UnmaskRtEntries();
        if (!masked_entries_.empty())
            return false;
    }
    std::size_t reusable_r_temporal = 0;
    for (std::size_t i = 0; i < rt_count; ++i) {
        void* entry = nullptr;
        if (!ReadPtrRaw(rt_data + i, entry) || !entry)
            continue;
        std::int32_t nid = 0;
        if (!ReadInt32Raw(static_cast<unsigned char*>(entry) + kRtEntryNameIdOffset, nid))
            continue;
        if (std::find(temporal_prop_ids_.begin(), temporal_prop_ids_.end(), nid) == temporal_prop_ids_.end())
            continue;
        if (std::find(owned_r_entries_.begin(), owned_r_entries_.end(), entry) != owned_r_entries_.end()) {
            ++reusable_r_temporal;
            continue;
        }
        if (dummy_mask_prop_id_ > 0 &&
            WriteInt32Raw(static_cast<unsigned char*>(entry) + kRtEntryNameIdOffset, dummy_mask_prop_id_)) {
            masked_entries_.push_back({entry, nid});
        }
    }

    if (masked_entries_.size() < 2u) {
        UnmaskRtEntries();
        return false;
    }

    bootstrap_rt_count_before_ = rt_count;
    bootstrap_expect_reuse_ = (reusable_r_temporal >= 2u);
    if (!WritePtrRaw(slot, nullptr)) {
        UnmaskRtEntries();
        return false;
    }
    last_written_container_ = nullptr;
    bootstrap_pending_ = true;
    return true;
}

void CrpStereoAdapter::Shutdown() noexcept {
    OnVrIdle();
    ReleaseUiPassStaticRoots();
    owner_crp_manager_ = nullptr;
    container_L_ = nullptr;
    container_R_ = nullptr;
    last_written_container_ = nullptr;
    owned_r_entries_.clear();
}

} // namespace hksr::vr::plugin
