set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_NAME HksrVr)
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "HksrVr-${PROJECT_VERSION}-win64")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
set(CPACK_PACKAGING_INSTALL_PREFIX "/HksrVr")
set(CPACK_COMPONENTS_ALL Unspecified)

configure_file(cmake/hksr-mod.json.in "${CMAKE_CURRENT_BINARY_DIR}/hksr-mod.json" @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/hksr-mod.json" DESTINATION .)
install(TARGETS HksrVrPlugin HksrVr RUNTIME DESTINATION .)
install(FILES LICENSE README.md DESTINATION .)
install(FILES "${openxr_sdk_SOURCE_DIR}/LICENSE" DESTINATION licenses/openxr)
install(FILES "${minhook_SOURCE_DIR}/LICENSE.txt" DESTINATION licenses/minhook)

include(CPack)

if(BUILD_TESTING)
    add_test(NAME vr.package COMMAND "${CMAKE_COMMAND}"
        "-DBUILD_ROOT=${CMAKE_CURRENT_BINARY_DIR}"
        "-DCONFIG=$<CONFIG>"
        "-DCPACK=${CMAKE_CPACK_COMMAND}"
        "-DARCHIVE_NAME=HksrVr-${PROJECT_VERSION}-win64.zip"
        -P "${CMAKE_CURRENT_LIST_DIR}/TestDistribution.cmake")
    set_tests_properties(vr.package PROPERTIES TIMEOUT 60)
endif()
