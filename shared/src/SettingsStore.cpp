#include <hksr_vr/SettingsStore.hpp>

#include <Windows.h>

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string_view>

namespace hksr::vr {
namespace {

constexpr int kSettingsSchemaVersion = 3;

std::string Trim(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n'))
        sv.remove_prefix(1);
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n'))
        sv.remove_suffix(1);
    return std::string(sv);
}

std::string StripInlineComment(std::string_view sv) {
    const std::size_t pos = sv.find_first_of("#;");
    if (pos != std::string_view::npos)
        sv = sv.substr(0, pos);
    return Trim(sv);
}

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

bool ParseBool(const std::string& v, bool& out) noexcept {
    const std::string low = ToLowerAscii(v);
    if (low == "1" || low == "true" || low == "yes" || low == "on") {
        out = true;
        return true;
    }
    if (low == "0" || low == "false" || low == "no" || low == "off") {
        out = false;
        return true;
    }
    return false;
}

bool ParseUInt(const std::string& v, std::uint32_t& out) noexcept {
    if (v.empty())
        return false;
    std::uint32_t val = 0;
    const auto res = std::from_chars(v.data(), v.data() + v.size(), val);
    if (res.ec != std::errc{} || res.ptr != v.data() + v.size())
        return false;
    out = val;
    return true;
}

bool ParseFloat(const std::string& v, float& out) noexcept {
    if (v.empty())
        return false;
    char* end = nullptr;
    const float val = std::strtof(v.c_str(), &end);
    if (!end || *end != '\0' || !std::isfinite(val))
        return false;
    out = val;
    return true;
}

template <typename EnumT>
struct EnumNamePair {
    EnumT value;
    const char* name;
};

template <typename EnumT, std::size_t N>
const char* FormatEnum(EnumT val, const EnumNamePair<EnumT> (&table)[N]) noexcept {
    for (const auto& entry : table) {
        if (entry.value == val)
            return entry.name;
    }
    return table[0].name;
}

template <typename EnumT, std::size_t N>
bool ParseEnum(const std::string& raw, const EnumNamePair<EnumT> (&table)[N], EnumT& out) noexcept {
    const std::string low = ToLowerAscii(raw);
    for (const auto& entry : table) {
        if (low == entry.name) {
            out = entry.value;
            return true;
        }
    }
    std::uint32_t u = 0;
    if (ParseUInt(low, u)) {
        for (const auto& entry : table) {
            if (static_cast<std::uint32_t>(entry.value) == u) {
                out = entry.value;
                return true;
            }
        }
    }
    return false;
}

constexpr EnumNamePair<AnchorMode> kAnchorModeNames[] = {
    {AnchorMode::PosFullRot, "pos_full_rot"},
    {AnchorMode::PosYaw, "pos_yaw"},
    {AnchorMode::Free, "free"},
};

constexpr EnumNamePair<TemporalMode> kTemporalModeNames[] = {
    {TemporalMode::IsolatePerEye, "a2_lite"},
    {TemporalMode::SpatialOnly, "a3_spatial"},
};

constexpr EnumNamePair<ScaleMode> kScaleModeNames[] = {
    {ScaleMode::Manual, "manual"},
    {ScaleMode::AutoCharacterOnce, "auto_once"},
    {ScaleMode::FirstPersonEmbodied, "embodied"},
};

constexpr EnumNamePair<GamepadLayout> kGamepadLayoutNames[] = {
    {GamepadLayout::ThumbTiltDpad, "thumb_tilt"},
    {GamepadLayout::LeftGripDpad, "left_grip"},
    {GamepadLayout::StandardMenuDpad, "menu_dpad"},
};

constexpr EnumNamePair<FpSubMode> kFpSubModeNames[] = {
    {FpSubMode::HeadDrivenEyeLocked, "eye_locked"},
    {FpSubMode::FollowHead6Dof, "follow_head_6dof"},
    {FpSubMode::HeadDrivenFixedHeight, "fixed_height"},
};

constexpr EnumNamePair<FpHeadHideMode> kFpHeadHideModeNames[] = {
    {FpHeadHideMode::Auto, "auto"},
    {FpHeadHideMode::HideFace, "hide_face"},
    {FpHeadHideMode::AlwaysHead, "always_head"},
};

constexpr EnumNamePair<std::uint32_t> kPanelHandNames[] = {
    {0u, "left"},
    {1u, "right"},
};

constexpr EnumNamePair<VrInteractMode> kInteractModeNames[] = {
    {VrInteractMode::ViewControl, "view"},
    {VrInteractMode::GameControl, "game"},
    {VrInteractMode::VrSettings, "vr_settings"},
};

} // namespace

SettingsStore::SettingsStore(std::filesystem::path file_path) : path_(std::move(file_path)) {}

std::filesystem::path SettingsStore::DefaultSettingsPath(const wchar_t* filename) {
    std::wstring buf(MAX_PATH, L'\0');
    for (int attempt = 0; attempt < 6; ++attempt) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0)
            break;
        if (len < buf.size()) {
            buf.resize(len);
            return std::filesystem::path(buf).parent_path() / (filename ? filename : L"hksr-vr-settings.ini");
        }
        buf.resize(buf.size() * 2u);
    }
    return std::filesystem::path(filename ? filename : L"hksr-vr-settings.ini");
}

SettingsStore::FileStamp SettingsStore::QueryFileStamp(const std::filesystem::path& p) noexcept {
    FileStamp st{};
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad) ||
        (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return st;
    }
    st.exists = true;
    st.write_time = (static_cast<std::uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                    static_cast<std::uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    st.file_size = (static_cast<std::uint64_t>(fad.nFileSizeHigh) << 32) |
                   static_cast<std::uint64_t>(fad.nFileSizeLow);
    return st;
}

bool SettingsStore::Load(VrSettings& out) const {
    const FileStamp pre_stamp = QueryFileStamp(path_);
    if (!pre_stamp.exists || pre_stamp.file_size == 0u)
        return false;

    std::ifstream in(path_, std::ios::in | std::ios::binary);
    if (!in.is_open())
        return false;

    VrSettings parsed{};
    bool saw_explicit_fp_enabled = false;
    bool legacy_anchor_was_fp = false;
    std::string line;
    bool first_line = true;
    while (std::getline(in, line)) {
        if (first_line) {
            first_line = false;
            // Strip optional UTF-8 BOM written by Windows Notepad/editors
            if (line.size() >= 3u && static_cast<unsigned char>(line[0]) == 0xEFu &&
                static_cast<unsigned char>(line[1]) == 0xBBu && static_cast<unsigned char>(line[2]) == 0xBFu) {
                line.erase(0, 3);
            }
        }
        const std::string trimmed = Trim(line);
        if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';' || trimmed[0] == '[')
            continue;
        const std::size_t eq = trimmed.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = ToLowerAscii(Trim(std::string_view(trimmed).substr(0, eq)));
        const std::string val = StripInlineComment(std::string_view(trimmed).substr(eq + 1));

        float f = 0.0f;
        bool b = false;

        if (key == "anchor_mode") {
            const std::string low_v = ToLowerAscii(val);
            if (low_v == "first_person" || low_v == "3") {
                legacy_anchor_was_fp = true;
                parsed.anchor_mode = AnchorMode::PosFullRot;
            } else {
                (void)ParseEnum(val, kAnchorModeNames, parsed.anchor_mode);
            }
        } else if (key == "fp_enabled" && ParseBool(val, b)) {
            parsed.fp_enabled = b;
            saw_explicit_fp_enabled = true;
        } else if (key == "vr_res_tier_scale" && ParseFloat(val, f)) {
            parsed.vr_res_tier_scale = f;
        } else if (key == "temporal_mode") {
            (void)ParseEnum(val, kTemporalModeNames, parsed.temporal_mode);
        } else if (key == "disable_capsule_ao" && ParseBool(val, b)) {
            parsed.disable_capsule_ao = b;
        } else if (key == "disable_close_dither" && ParseBool(val, b)) {
            parsed.disable_close_dither = b;
        } else if (key == "world_scale" && ParseFloat(val, f)) {
            parsed.world_scale = f;
        } else if (key == "scale_mode") {
            (void)ParseEnum(val, kScaleModeNames, parsed.scale_mode);
        } else if (key == "user_eye_height_m" && ParseFloat(val, f)) {
            parsed.user_eye_height_m = f;
        } else if (key == "user_height_calibrated" && ParseBool(val, b)) {
            parsed.user_height_calibrated = b;
        } else if (key == "near_clip" && ParseFloat(val, f)) {
            parsed.near_clip = f;
        } else if (key == "gamepad_layout") {
            (void)ParseEnum(val, kGamepadLayoutNames, parsed.gamepad_layout);
        } else if (key == "enable_haptics" && ParseBool(val, b)) {
            parsed.enable_haptics = b;
        } else if (key == "mouse_always_on" && ParseBool(val, b)) {
            parsed.mouse_always_on = b;
        } else if (key == "mouse_drag_deadzone_mm" && ParseFloat(val, f)) {
            parsed.mouse_drag_deadzone_mm = f;
        } else if (key == "view_move_speed_tier") {
            std::uint32_t tier = 1u;
            if (ParseUInt(val, tier))
                parsed.view_move_speed_tier = tier;
        } else if (key == "default_panel_hand") {
            (void)ParseEnum(val, kPanelHandNames, parsed.default_panel_hand);
        } else if (key == "default_interact_mode") {
            const std::string low_m = ToLowerAscii(val);
            if (low_m == "vr_control") {
                parsed.default_interact_mode = VrInteractMode::ViewControl;
            } else if (low_m == "3") {
                parsed.default_interact_mode = VrInteractMode::VrSettings;
            } else {
                (void)ParseEnum(val, kInteractModeNames, parsed.default_interact_mode);
            }
        } else if (key == "language") {
            UiLanguage lang = UiLanguage::Auto;
            if (ParseLanguageIniCode(val, lang))
                parsed.language = lang;
        } else if (key == "fp_sub_mode") {
            (void)ParseEnum(val, kFpSubModeNames, parsed.fp_sub_mode);
        } else if (key == "fp_head_hide_mode") {
            (void)ParseEnum(val, kFpHeadHideModeNames, parsed.fp_head_hide_mode);
        } else if (key == "fp_eye_forward_m" && ParseFloat(val, f)) {
            parsed.fp_eye_forward_m = f;
        } else if (key == "fp_eye_up_m" && ParseFloat(val, f)) {
            parsed.fp_eye_up_m = f;
        }
    }
    if (legacy_anchor_was_fp && !saw_explicit_fp_enabled)
        parsed.fp_enabled = true;

    const bool stream_bad = in.bad();
    in.close();
    if (stream_bad)
        return false;

    // Verify file remained stable throughout parsing (guards against truncate-and-rewrite mid-save).
    const FileStamp post_stamp = QueryFileStamp(path_);
    if (!post_stamp.exists || post_stamp != pre_stamp)
        return false;

    SanitizeVrSettings(parsed);
    out = parsed;
    observed_stamp_ = post_stamp;
    synced_ = parsed;
    has_synced_ = true;
    return true;
}

bool SettingsStore::SaveAtomic(const VrSettings& settings_in) const {
    VrSettings s = settings_in;
    SanitizeVrSettings(s);

    std::ostringstream os;
    auto fmt_f = [](float v) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%.4f", static_cast<double>(v));
        return std::string(buf);
    };
    auto fmt_b = [](bool v) { return v ? "true" : "false"; };

    os << "# HKSR VR Settings (auto-saved beside HksrVr.exe; edits hot-reload automatically)\r\n"
       << "# Enum values accept readable names (below) or legacy numeric indices.\r\n"
       << "[hksr_vr]\r\n"
       << "schema_version=" << kSettingsSchemaVersion << "\r\n"
       << "\r\n"
       << "# View & rendering\r\n"
       << "# anchor_mode: pos_full_rot | pos_yaw | free\r\n"
       << "anchor_mode=" << FormatEnum(s.anchor_mode, kAnchorModeNames) << "\r\n"
       << "fp_enabled=" << fmt_b(s.fp_enabled) << "\r\n"
       << "# vr_res_tier_scale: 0.60 .. 4.00 (snaps to nearest supported tier)\r\n"
       << "vr_res_tier_scale=" << fmt_f(s.vr_res_tier_scale) << "\r\n"
       << "# temporal_mode: a2_lite | a3_spatial\r\n"
       << "temporal_mode=" << FormatEnum(s.temporal_mode, kTemporalModeNames) << "\r\n"
       << "disable_capsule_ao=" << fmt_b(s.disable_capsule_ao) << "\r\n"
       << "disable_close_dither=" << fmt_b(s.disable_close_dither) << "\r\n"
       << "near_clip=" << fmt_f(s.near_clip) << "\r\n"
       << "\r\n"
       << "# World scale & player height\r\n"
       << "# scale_mode: manual | auto_once | embodied\r\n"
       << "scale_mode=" << FormatEnum(s.scale_mode, kScaleModeNames) << "\r\n"
       << "world_scale=" << fmt_f(s.world_scale) << "\r\n"
       << "user_eye_height_m=" << fmt_f(s.user_eye_height_m) << "\r\n"
       << "user_height_calibrated=" << fmt_b(s.user_height_calibrated) << "\r\n"
       << "\r\n"
       << "# Controls & spatial UI preferences\r\n"
       << "# gamepad_layout: thumb_tilt | left_grip | menu_dpad\r\n"
       << "gamepad_layout=" << FormatEnum(s.gamepad_layout, kGamepadLayoutNames) << "\r\n"
       << "enable_haptics=" << fmt_b(s.enable_haptics) << "\r\n"
       << "mouse_always_on=" << fmt_b(s.mouse_always_on) << "\r\n"
       << "# mouse_drag_deadzone_mm: 0.0 .. 35.0 (0 disables click-pinning drag deadzone)\r\n"
       << "mouse_drag_deadzone_mm=" << fmt_f(s.mouse_drag_deadzone_mm) << "\r\n"
       << "# view_move_speed_tier: 0 (0.5x) | 1 (1.5x) | 2 (4.0x)\r\n"
       << "view_move_speed_tier=" << s.view_move_speed_tier << "\r\n"
       << "# default_panel_hand: left | right\r\n"
       << "default_panel_hand=" << FormatEnum(s.default_panel_hand, kPanelHandNames) << "\r\n"
       << "# default_interact_mode: view | game | vr_settings\r\n"
       << "default_interact_mode=" << FormatEnum(s.default_interact_mode, kInteractModeNames) << "\r\n"
       << "# language: auto | zh-CN | zh-TW | en | ja | ko | de | es | fr | id | pt | ru | th | vi\r\n"
       << "language=" << LanguageIniCode(s.language) << "\r\n"
       << "\r\n"
       << "# Overworld first-person rig\r\n"
       << "# fp_sub_mode: eye_locked | follow_head_6dof | fixed_height\r\n"
       << "fp_sub_mode=" << FormatEnum(s.fp_sub_mode, kFpSubModeNames) << "\r\n"
       << "# fp_head_hide_mode: auto | hide_face | always_head\r\n"
       << "fp_head_hide_mode=" << FormatEnum(s.fp_head_hide_mode, kFpHeadHideModeNames) << "\r\n"
       << "fp_eye_forward_m=" << fmt_f(s.fp_eye_forward_m) << "\r\n"
       << "fp_eye_up_m=" << fmt_f(s.fp_eye_up_m) << "\r\n";

    const std::string data = os.str();
    std::error_code ec;
    if (path_.has_parent_path())
        std::filesystem::create_directories(path_.parent_path(), ec);

    std::filesystem::path tmp_path = path_;
    tmp_path += L".tmp";

    HANDLE h = CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;

    DWORD written = 0;
    const BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok || written != static_cast<DWORD>(data.size())) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }

    if (!MoveFileExW(tmp_path.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp_path.c_str());
        return false;
    }
    observed_stamp_ = QueryFileStamp(path_);
    synced_ = s;
    has_synced_ = true;
    return true;
}

VrSettings SettingsStore::MergeLocalDiffOntoDisk(const VrSettings& base, const VrSettings& local,
                                                 const VrSettings& disk) noexcept {
    VrSettings merged = disk;
    auto merge_field = [](auto base_v, auto local_v, auto& dst_v) {
        if (local_v != base_v)
            dst_v = local_v;
    };
    auto merge_float = [](float base_v, float local_v, float& dst_v) {
        if (std::fabs(local_v - base_v) > 1e-5f)
            dst_v = local_v;
    };
    merge_field(base.anchor_mode, local.anchor_mode, merged.anchor_mode);
    merge_field(base.fp_enabled, local.fp_enabled, merged.fp_enabled);
    merge_float(base.vr_res_tier_scale, local.vr_res_tier_scale, merged.vr_res_tier_scale);
    merge_field(base.temporal_mode, local.temporal_mode, merged.temporal_mode);
    merge_field(base.disable_capsule_ao, local.disable_capsule_ao, merged.disable_capsule_ao);
    merge_field(base.disable_close_dither, local.disable_close_dither, merged.disable_close_dither);
    merge_float(base.world_scale, local.world_scale, merged.world_scale);
    merge_field(base.scale_mode, local.scale_mode, merged.scale_mode);
    merge_float(base.user_eye_height_m, local.user_eye_height_m, merged.user_eye_height_m);
    merge_field(base.user_height_calibrated, local.user_height_calibrated, merged.user_height_calibrated);
    merge_float(base.near_clip, local.near_clip, merged.near_clip);
    merge_field(base.gamepad_layout, local.gamepad_layout, merged.gamepad_layout);
    merge_field(base.enable_haptics, local.enable_haptics, merged.enable_haptics);
    merge_field(base.mouse_always_on, local.mouse_always_on, merged.mouse_always_on);
    merge_float(base.mouse_drag_deadzone_mm, local.mouse_drag_deadzone_mm, merged.mouse_drag_deadzone_mm);
    merge_field(base.view_move_speed_tier, local.view_move_speed_tier, merged.view_move_speed_tier);
    merge_field(base.default_panel_hand, local.default_panel_hand, merged.default_panel_hand);
    merge_field(base.default_interact_mode, local.default_interact_mode, merged.default_interact_mode);
    merge_field(base.language, local.language, merged.language);
    merge_field(base.fp_sub_mode, local.fp_sub_mode, merged.fp_sub_mode);
    merge_field(base.fp_head_hide_mode, local.fp_head_hide_mode, merged.fp_head_hide_mode);
    merge_float(base.fp_eye_forward_m, local.fp_eye_forward_m, merged.fp_eye_forward_m);
    merge_float(base.fp_eye_up_m, local.fp_eye_up_m, merged.fp_eye_up_m);
    SanitizeVrSettings(merged);
    return merged;
}

void SettingsStore::MarkDirty(const VrSettings& settings, std::uint64_t now_ms) {
    pending_ = settings;
    SanitizeVrSettings(pending_);
    dirty_ = true;
    dirty_since_ms_ = now_ms;
}

bool SettingsStore::Tick(std::uint64_t now_ms, VrSettings* io_merged_out) {
    if (!dirty_)
        return false;
    if (now_ms < dirty_since_ms_ + 400u)
        return false;

    VrSettings to_write = pending_;
    bool merged_external = false;
    const FileStamp cur = QueryFileStamp(path_);
    if (cur.exists && cur != observed_stamp_) {
        const VrSettings base = synced_;
        const bool had_base = has_synced_;
        VrSettings disk{};
        if (!Load(disk)) {
            // File is mid-write or locked by external editor: defer flush instead of overwriting it.
            dirty_since_ms_ = now_ms + 500u;
            return false;
        }
        to_write = had_base ? MergeLocalDiffOntoDisk(base, pending_, disk) : pending_;
        merged_external = true;
    }

    if (SaveAtomic(to_write)) {
        pending_ = to_write;
        dirty_ = false;
        if (merged_external && io_merged_out) {
            *io_merged_out = to_write;
            return true;
        }
        return false;
    }

    // Bounded retry backoff on transient sharing violation (never silently drop edits)
    dirty_since_ms_ = now_ms + 1000u;
    return false;
}

void SettingsStore::FlushNow() {
    if (!dirty_)
        return;
    VrSettings to_write = pending_;
    const FileStamp cur = QueryFileStamp(path_);
    if (cur.exists && cur != observed_stamp_) {
        const VrSettings base = synced_;
        const bool had_base = has_synced_;
        VrSettings disk{};
        if (Load(disk))
            to_write = had_base ? MergeLocalDiffOntoDisk(base, pending_, disk) : pending_;
    }
    if (SaveAtomic(to_write)) {
        pending_ = to_write;
        dirty_ = false;
    }
}

bool SettingsStore::PollExternalReload(VrSettings& io_settings, std::uint64_t now_ms,
                                       std::uint64_t poll_interval_ms) {
    if (dirty_)
        return false;
    if (poll_interval_ms > 0u && last_poll_ms_ != 0u && now_ms < last_poll_ms_ + poll_interval_ms)
        return false;
    last_poll_ms_ = now_ms;

    const FileStamp cur = QueryFileStamp(path_);
    if (!cur.exists || cur == observed_stamp_)
        return false;

    VrSettings reloaded{};
    if (!Load(reloaded))
        return false;

    io_settings = reloaded;
    return true;
}

} // namespace hksr::vr
