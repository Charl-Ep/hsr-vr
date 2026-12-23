cmake_minimum_required(VERSION 3.25)
project(HksrVr VERSION 1.0.0 LANGUAGES C CXX RC)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "HksrVr requires an x64 MSVC-compatible Windows toolchain")
endif()

include(CTest)
include(FetchContent)

option(HKSR_VR_BUILD_DEVSIM "Build standalone dev-only fake-headset simulator (HksrVrDevSim.exe)" ON)
set(HKSR_VERSION_PRERELEASE "" CACHE STRING "Optional prerelease label")

if(NOT HKSR_VERSION_PRERELEASE STREQUAL "")
    set(HKSR_VR_DISPLAY_VERSION "${PROJECT_VERSION}-${HKSR_VERSION_PRERELEASE}")
    set(HKSR_VR_FILE_FLAGS "VS_FF_PRERELEASE")
else()
    set(HKSR_VR_DISPLAY_VERSION "${PROJECT_VERSION}")
    set(HKSR_VR_FILE_FLAGS "0")
endif()

# Keep SEH + C++ exceptions intact for IL2CPP native calls in Hksr.Vr.dll.
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

# ---------------------------------------------------------------------------
# Third-party dependencies (pinned in dependencies.json)
# ---------------------------------------------------------------------------
include(cmake/SdkDependency.cmake)
string(JSON _vr_oxr_repo GET "${HKSR_VR_DEPS}" openxr_sdk repository)
string(JSON _vr_oxr_rev GET "${HKSR_VR_DEPS}" openxr_sdk revision)
string(JSON _vr_mh_repo GET "${HKSR_VR_DEPS}" minhook repository)
string(JSON _vr_mh_rev GET "${HKSR_VR_DEPS}" minhook revision)

set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_CONFORMANCE_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_API_LAYERS OFF CACHE BOOL "" FORCE)
set(BUILD_WITH_XLIB_HEADERS OFF CACHE BOOL "" FORCE)
set(DYNAMIC_LOADER OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    openxr_sdk
    URL "https://codeload.github.com/${_vr_oxr_repo}/tar.gz/${_vr_oxr_rev}"
    TLS_VERIFY TRUE
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(openxr_sdk)

FetchContent_Declare(
    minhook
    URL "https://codeload.github.com/${_vr_mh_repo}/tar.gz/${_vr_mh_rev}"
    TLS_VERIFY TRUE
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(minhook)

# ---------------------------------------------------------------------------
# Shared protocol, math, settings & spatial state machine (zero game/OpenXR dep)
# ---------------------------------------------------------------------------
add_library(HksrVrShared STATIC
    shared/src/SharedMemory.cpp
    shared/src/VrMath.cpp
    shared/src/SpatialUiMath.cpp
    shared/src/SpatialInteractionState.cpp
    shared/src/GamepadMapper.cpp
    shared/src/SettingsStore.cpp
    shared/src/VrLocalization.cpp
)
target_include_directories(HksrVrShared PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/shared/include"
)
target_compile_features(HksrVrShared PUBLIC cxx_std_17)
target_compile_options(HksrVrShared PRIVATE /W4 /WX /utf-8 /EHsc)
target_compile_definitions(HksrVrShared PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(HksrVrShared PUBLIC advapi32)

# ---------------------------------------------------------------------------
# Out-of-process D3D11 shared texture consumer (shared by Bridge & DevSim)
# ---------------------------------------------------------------------------
add_library(HksrVrDesktop STATIC
    desktop/src/SharedTextureConsumer.cpp
)
target_include_directories(HksrVrDesktop PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/desktop/include"
)
target_compile_features(HksrVrDesktop PUBLIC cxx_std_17)
target_compile_options(HksrVrDesktop PRIVATE /W4 /WX /utf-8 /EHsc)
target_link_libraries(HksrVrDesktop PUBLIC
    HksrVrShared
    d3d11
    dxgi
)

# ---------------------------------------------------------------------------
# Production always-on OpenXR + D3D11 + private ViGEmBus VR App (Status Window)
# ---------------------------------------------------------------------------
set(HKSR_VR_RC_FILETYPE "VFT_APP")
set(HKSR_VR_RC_DESCRIPTION "HKSR VR")
set(HKSR_VR_RC_FILENAME "HksrVr.exe")
set(HKSR_VR_RC_ICON_LINE "101 ICON \"${CMAKE_CURRENT_SOURCE_DIR}/bridge/resources/hksr_vr.ico\"")
configure_file(cmake/Version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/BridgeVersion.rc" @ONLY)

add_executable(HksrVr WIN32
    bridge/src/main.cpp
    bridge/src/StatusWindow.cpp
    bridge/src/OpenXrSession.cpp
    bridge/src/XrControllerActions.cpp
    bridge/src/XrStereoSwapchains.cpp
    bridge/src/SpatialUiRenderer.cpp
    bridge/src/VigemBusX360.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/BridgeVersion.rc"
)
target_include_directories(HksrVr PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/bridge/resources"
)
target_compile_features(HksrVr PRIVATE cxx_std_17)
target_compile_options(HksrVr PRIVATE /W4 /WX /utf-8 /EHsc)
target_compile_definitions(HksrVr PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    XR_USE_PLATFORM_WIN32
    XR_USE_GRAPHICS_API_D3D11
    UNICODE
    _UNICODE
)
target_link_libraries(HksrVr PRIVATE
    HksrVrDesktop
    openxr_loader
    d3d11
    d3dcompiler
    d2d1
    dwrite
    dxgi
    gdi32
    ole32
    windowscodecs
    setupapi
    shell32
)

# ---------------------------------------------------------------------------
# Standalone Dev-Only Virtual OpenXR Headset Simulator (zero coupling to Bridge)
# ---------------------------------------------------------------------------
if(HKSR_VR_BUILD_DEVSIM)
    add_library(HksrVrDevSimRuntime SHARED
        devsim/runtime/DevSimOpenXrRuntime.cpp
        devsim/runtime/DevSimOpenXrRuntime.def
    )
    target_include_directories(HksrVrDevSimRuntime PRIVATE
        "${openxr_sdk_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/devsim/src"
    )
    target_compile_features(HksrVrDevSimRuntime PRIVATE cxx_std_17)
    target_compile_options(HksrVrDevSimRuntime PRIVATE /W4 /WX /utf-8 /EHsc)
    target_compile_definitions(HksrVrDevSimRuntime PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        XR_USE_PLATFORM_WIN32
        XR_USE_GRAPHICS_API_D3D11
        XR_NO_PROTOTYPES
    )
    target_link_libraries(HksrVrDevSimRuntime PRIVATE
        HksrVrShared
        d3d11
        dxgi
    )

    add_executable(HksrVrDevSim WIN32
        devsim/src/main.cpp
        devsim/src/DebugWindow.cpp
        devsim/src/DesktopSimWorker.cpp
        devsim/src/DesktopStereoPreview.cpp
    )
    add_dependencies(HksrVrDevSim HksrVrDevSimRuntime)
    target_compile_features(HksrVrDevSim PRIVATE cxx_std_17)
    target_compile_options(HksrVrDevSim PRIVATE /W4 /WX /utf-8 /EHsc)
    target_compile_definitions(HksrVrDevSim PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
    )
    target_link_libraries(HksrVrDevSim PRIVATE
        HksrVrShared
        d3d11
        d3dcompiler
        dxgi
        gdi32
    )
endif()

# ---------------------------------------------------------------------------
# In-process thin game DLL: Hksr.Vr.dll (consumes Hksr::Api ABI 6)
# ---------------------------------------------------------------------------
set(HKSR_VR_RC_FILETYPE "VFT_DLL")
set(HKSR_VR_RC_DESCRIPTION "HKSR VR In-Process Plugin")
set(HKSR_VR_RC_FILENAME "Hksr.Vr.dll")
set(HKSR_VR_RC_ICON_LINE "")
configure_file(cmake/Version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/PluginVersion.rc" @ONLY)

add_library(HksrVrPlugin SHARED
    plugin/src/Extension.cpp
    plugin/src/SharedTexturePool.cpp
    plugin/src/Pass3HudCapture.cpp
    plugin/src/DesktopMirrorBlitter.cpp
    plugin/src/Dx11FrameTransport.cpp
    plugin/src/FirstPersonRig.cpp
    plugin/src/InProcessMouseInjector.cpp
    plugin/src/adapters/CrpStereoAdapter.cpp
    plugin/src/VrClient.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/PluginVersion.rc"
)
set_target_properties(HksrVrPlugin PROPERTIES OUTPUT_NAME Hksr.Vr)
target_include_directories(HksrVrPlugin PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/plugin/src"
)
target_compile_features(HksrVrPlugin PRIVATE cxx_std_17)
target_compile_options(HksrVrPlugin PRIVATE /W4 /WX /utf-8 /EHa)
target_compile_definitions(HksrVrPlugin PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(HksrVrPlugin PRIVATE
    HksrVrShared
    Hksr::Api
    Hksr::NativeSupport
    minhook
    d3d11
    d3dcompiler
    dxgi
)
add_custom_target(HksrVrSdkCopy ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:Hksr::Api>" "$<TARGET_FILE_DIR:HksrVrPlugin>"
)
add_dependencies(HksrVrPlugin HksrVrSdkCopy)

# ---------------------------------------------------------------------------
# Unit tests
# ---------------------------------------------------------------------------
if(BUILD_TESTING)
    add_executable(VrMathTests
        tests/VrMathTests.cpp
        plugin/src/SharedTexturePool.cpp
        plugin/src/Pass3HudCapture.cpp
        plugin/src/DesktopMirrorBlitter.cpp
        plugin/src/Dx11FrameTransport.cpp
    )
    target_include_directories(VrMathTests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/plugin/src"
    )
    target_compile_features(VrMathTests PRIVATE cxx_std_17)
    target_compile_options(VrMathTests PRIVATE /W4 /WX /utf-8 /EHsc)
    target_link_libraries(VrMathTests PRIVATE
        HksrVrShared
        minhook
        d3d11
        d3dcompiler
        dxgi
    )
    add_test(NAME vr.math-and-protocol COMMAND VrMathTests)

    if(HKSR_VR_BUILD_DEVSIM)
        add_executable(DevSimOpenXrTests
            tests/DevSimOpenXrTests.cpp
            bridge/src/XrControllerActions.cpp
            bridge/src/XrStereoSwapchains.cpp
        )
        add_dependencies(DevSimOpenXrTests HksrVrDevSimRuntime)
        target_include_directories(DevSimOpenXrTests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/bridge/src"
            "${CMAKE_CURRENT_SOURCE_DIR}/devsim/src"
        )
        target_compile_features(DevSimOpenXrTests PRIVATE cxx_std_17)
        target_compile_options(DevSimOpenXrTests PRIVATE /W4 /WX /utf-8 /EHsc)
        target_compile_definitions(DevSimOpenXrTests PRIVATE
            WIN32_LEAN_AND_MEAN
            NOMINMAX
            XR_USE_PLATFORM_WIN32
            XR_USE_GRAPHICS_API_D3D11
        )
        target_link_libraries(DevSimOpenXrTests PRIVATE
            HksrVrShared
            openxr_loader
            d3d11
            d3dcompiler
            dxgi
        )
        add_test(NAME vr.devsim-openxr-runtime COMMAND DevSimOpenXrTests "$<TARGET_FILE:HksrVrDevSimRuntime>")
    endif()
endif()

include(cmake/Distribution.cmake)
