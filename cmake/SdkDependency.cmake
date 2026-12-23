include(FetchContent)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../dependencies.json")
file(READ "${CMAKE_CURRENT_LIST_DIR}/../dependencies.json" HKSR_VR_DEPS)
string(JSON _vr_sdk_ver GET "${HKSR_VR_DEPS}" sdk version)
string(JSON _vr_sdk_iface GET "${HKSR_VR_DEPS}" sdk interface)
string(JSON _vr_sdk_repo GET "${HKSR_VR_DEPS}" sdk repository)

set(HKSR_SDK_ROOT "" CACHE PATH "Optional HksrApi install root override")
set(HKSR_SDK_ARCHIVE "" CACHE FILEPATH "Optional HksrApi ZIP archive override")
if(HKSR_SDK_ROOT AND HKSR_SDK_ARCHIVE)
    message(FATAL_ERROR "Choose HKSR_SDK_ROOT or HKSR_SDK_ARCHIVE, not both")
endif()

unset(HksrApi_DIR CACHE)
unset(HksrApi_DIR)
unset(HksrApiNative_DIR CACHE)
unset(HksrApiNative_DIR)

if(HKSR_SDK_ROOT)
    set(_vr_sdk_pkg_root "${HKSR_SDK_ROOT}")
elseif(HKSR_SDK_ARCHIVE)
    get_filename_component(_vr_sdk_zip "${HKSR_SDK_ARCHIVE}" ABSOLUTE)
    set(_vr_sdk_pkg_root "${CMAKE_CURRENT_BINARY_DIR}/sdk-archive")
    file(REMOVE_RECURSE "${_vr_sdk_pkg_root}")
    file(ARCHIVE_EXTRACT INPUT "${_vr_sdk_zip}" DESTINATION "${_vr_sdk_pkg_root}")
else()
    set(_vr_sdk_archive_name "HksrApi-${_vr_sdk_ver}-win64-Release.zip")
    set(_vr_sdk_url "https://github.com/${_vr_sdk_repo}/releases/download/v${_vr_sdk_ver}/${_vr_sdk_archive_name}")
    FetchContent_Declare(hksr_vr_sdk
        URL "${_vr_sdk_url}"
        TLS_VERIFY TRUE
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR _hksr_binary_package
    )
    FetchContent_MakeAvailable(hksr_vr_sdk)
    set(_vr_sdk_pkg_root "${hksr_vr_sdk_SOURCE_DIR}")
endif()

find_package(HksrApi ${_vr_sdk_ver} CONFIG REQUIRED COMPONENTS abi${_vr_sdk_iface}
    PATHS "${_vr_sdk_pkg_root}" NO_DEFAULT_PATH)
find_package(HksrApiNative ${_vr_sdk_ver} EXACT CONFIG REQUIRED
    PATHS "${_vr_sdk_pkg_root}" NO_DEFAULT_PATH)
message(STATUS "HksrVr SDK ${HksrApi_VERSION} (abi${HksrApi_INTERFACE_GENERATION}): ${HksrApi_DIR}")
