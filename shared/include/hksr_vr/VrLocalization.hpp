#pragma once

#include <cstdint>
#include <string_view>

namespace hksr::vr {

// Matches all 13 official Honkai: Star Rail text languages, plus Auto (follow game).
enum class UiLanguage : std::uint32_t {
    Auto = 0, // Follow game text language (fallback to Windows UI language -> English)
    ZhCn = 1, // 简体中文 (cn)
    ZhTw = 2, // 繁體中文 (cht)
    En = 3,   // English (en)
    Ja = 4,   // 日本語 (jp)
    Ko = 5,   // 한국어 (kr)
    De = 6,   // Deutsch (de)
    Es = 7,   // Español (es)
    Fr = 8,   // Français (fr)
    Id = 9,   // Bahasa Indonesia (id)
    Pt = 10,  // Português (pt)
    Ru = 11,  // Русский (ru)
    Th = 12,  // ภาษาไทย (th)
    Vi = 13,  // Tiếng Việt (vi)
    Count = 14,
};

enum class UiStr : std::uint32_t {
    // App & Tabs
    AppTitle = 0,
    TabCamera,
    TabDisplay,
    TabControls,
    TabSystem,

    // Live Status Pills
    StatusConnected,
    StatusStandby,
    StatusFpActive,
    StatusFpStandby,
    StatusScaleLabel,
    StatusCharDetected,
    StatusCharPending,

    // Camera & 1P Tab
    SecGeneralCamera,
    DescGeneralCamera,
    ModeFollow,
    ModeHorizon,
    ModeFree,
    BtnRecenter,
    BtnResetOffset,

    SecOverworldFp,
    DescOverworldFp,
    LblFpStyle,
    FpStyleHeadDriven,
    FpStyleFollowAnim,
    FpStyleFixedHeight,
    LblFpHeadHide,
    FpHideAuto,
    FpHideFace,
    FpHideHead,
    LblFpEyeFwd,
    LblFpEyeUp,

    // Display & Scale Tab
    SecRenderRes,
    DescRenderRes,
    SecWorldScale,
    DescWorldScale,
    BtnMatchCharHeight,
    LblAutoFitChar,
    LblManualScale,
    SecClarity,
    LblStereoAa,
    AaDualEyeTaa,
    AaCleanFxaa,
    LblCloseFade,
    DescCloseFade,
    LblContactShadow,
    DescContactShadow,
    LblNearCutoff,
    DescNearCutoff,

    // Controls Tab
    SecGamepadLayout,
    DescGamepadLayout,
    GpThumbTilt,
    GpLeftGrip,
    GpMenuStick,
    SecPointerClick,
    LblMouseAlwaysOn,
    DescMouseAlwaysOn,
    LblClickDeadzone,
    DescClickDeadzone,
    LblHaptics,
    SecViewControls,
    LblMoveSpeed,
    SpeedSlow,
    SpeedNormal,
    SpeedFast,
    DescViewCheatSheet,

    // System & Language Tab
    SecLanguage,
    DescLanguage,
    LangAutoFollow,
    SecPanelPref,
    LblPanelHand,
    HandLeft,
    HandRight,

    // Common ON / OFF
    StateOn,
    StateOff,

    // Two-Step Recenter Overlay
    RecenterTitle,
    RecenterHint,
    RecenterReleaseHint,

    // Brief View-Mode HUD Toasts
    ToastRecentered,
    ToastOffsetReset,
    ToastModePrefix,
    ToastFpOn,
    ToastFpOff,
    ToastSpeedPrefix,

    // Desktop Status Window
    WinTitle,
    WinHintLine1,
    WinHintLine2,
    WinBtnRecenter,
    WinBtnReconnect,
    WinBtnOpenIni,
    WinLblOpenXr,
    WinLblGame,
    WinLblSwapchain,
    WinLblGamepad,
    WinLblConfig,
    WinGameConnected,
    WinGameWaiting,
    WinSwapStandby,
    WinFramesSubmitted,
    WinGamepadInit,
    WinAlreadyRunning,

    Count
};

// Maps official HSR text-language codes (cn/cht/en/jp/kr/de/es/fr/id/pt/ru/th/vi) or BCP-47 tags.
// Returns UiLanguage::Auto when unrecognized or empty.
UiLanguage ParseGameLanguageTag(std::string_view tag) noexcept;

// Detects best matching supported language from the Windows user UI language (defaults to En).
UiLanguage DetectSystemUiLanguage() noexcept;

// Resolves effective concrete language in [ZhCn .. Vi].
UiLanguage ResolveEffectiveLanguage(UiLanguage pref, std::uint32_t game_lang_code) noexcept;

// Returns INI code (e.g. "auto", "zh-CN", "zh-TW", "en", "ja", "ko", ...).
const char* LanguageIniCode(UiLanguage lang) noexcept;

// Parses INI value ("auto", "zh-CN", "cn", "ja", "jp", numeric index, ...).
bool ParseLanguageIniCode(std::string_view val, UiLanguage& out) noexcept;

// Returns native display name (e.g. L"简体中文", L"English", L"日本語", L"한국어", ...).
const wchar_t* LanguageNativeName(UiLanguage lang) noexcept;

// Looks up localized UTF-16 string for concrete language (falls back to En if Auto/out-of-range).
const wchar_t* Tr(UiStr id, UiLanguage lang) noexcept;

} // namespace hksr::vr
