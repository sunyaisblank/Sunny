# Native Windows delivery: the SunnyRuntime install component and its package.
#
# The component holds everything the installed server needs on a machine
# without build tools: sunny-mcp.exe, the app-local Visual C++ runtime it
# imports, the paired Remote Script bundle (same bridge hash as the binary),
# the PowerShell operators, the operator guides and the Live qualification kit
# with the two Python helpers it authenticates, as in the Docker image. The Universal CRT and the
# other imported system DLLs are part of Windows 10 and 11.
#
# `cmake --build --preset release --target sunny-windows-package` stages that
# component, checks the server's imported DLLs and writes a versioned zip with
# an embedded SHA-256 manifest plus a separate checksum file.

set(_sunny_crt_dir "")
if(DEFINED ENV{VCToolsRedistDir})
    file(GLOB _sunny_crt_candidates LIST_DIRECTORIES true
        "$ENV{VCToolsRedistDir}/x64/Microsoft.VC*.CRT")
    list(SORT _sunny_crt_candidates)
    list(LENGTH _sunny_crt_candidates _sunny_crt_count)
    if(_sunny_crt_count EQUAL 1)
        set(_sunny_crt_dir "${_sunny_crt_candidates}")
    endif()
endif()
set(SUNNY_WINDOWS_CRT_DIR "${_sunny_crt_dir}" CACHE PATH
    "Visual C++ x64 redistributable CRT folder bundled beside sunny-mcp.exe")
if(NOT SUNNY_WINDOWS_CRT_DIR OR NOT EXISTS "${SUNNY_WINDOWS_CRT_DIR}/vcruntime140.dll")
    message(STATUS "Sunny Windows package: no Visual C++ redistributable folder; "
        "run CMake from a vcvars64 shell or set SUNNY_WINDOWS_CRT_DIR to package")
else()
    file(GLOB _sunny_crt_files "${SUNNY_WINDOWS_CRT_DIR}/*.dll")
    install(FILES ${_sunny_crt_files} DESTINATION bin COMPONENT SunnyRuntime)
endif()

install(DIRECTORY "${PROJECT_BINARY_DIR}/remote_script/Sunny/"
    DESTINATION remote_script/Sunny COMPONENT SunnyRuntime
    PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
install(FILES
        "${PROJECT_SOURCE_DIR}/tools/windows/Sunny.ps1"
        "${PROJECT_SOURCE_DIR}/tools/windows/SunnyClient.ps1"
        "${PROJECT_SOURCE_DIR}/tools/windows/SunnyDoctor.ps1"
        "${PROJECT_SOURCE_DIR}/tools/windows/SunnyHost.ps1"
        "${PROJECT_SOURCE_DIR}/tools/windows/SunnyRemote.ps1"
        "${PROJECT_SOURCE_DIR}/tools/windows/SunnyTransfer.ps1"
    DESTINATION installer/windows COMPONENT SunnyRuntime)
install(FILES
        "${PROJECT_SOURCE_DIR}/README.md"
        "${PROJECT_SOURCE_DIR}/LICENSE"
        "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
    DESTINATION operator COMPONENT SunnyRuntime)
install(FILES
        "${PROJECT_SOURCE_DIR}/docs/authoring.md"
        "${PROJECT_SOURCE_DIR}/docs/development.md"
        "${PROJECT_SOURCE_DIR}/docs/operations.md"
        "${PROJECT_SOURCE_DIR}/docs/qualification.md"
    DESTINATION operator/docs COMPONENT SunnyRuntime)
install(FILES
        "${PROJECT_SOURCE_DIR}/tools/doctor.py"
        "${PROJECT_SOURCE_DIR}/tools/release.py"
    DESTINATION operator COMPONENT SunnyRuntime)
install(DIRECTORY "${PROJECT_SOURCE_DIR}/tools/live_qualification"
    DESTINATION operator COMPONENT SunnyRuntime
    PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)

find_program(SUNNY_DUMPBIN NAMES dumpbin llvm-readobj
    HINTS "$ENV{VCToolsInstallDir}/bin/Hostx64/x64")
add_custom_target(sunny-windows-package
    COMMAND "${CMAKE_COMMAND}"
        "-DSUNNY_BUILD_DIR=${PROJECT_BINARY_DIR}"
        "-DSUNNY_SOURCE_DIR=${PROJECT_SOURCE_DIR}"
        "-DSUNNY_OUTPUT_DIR=${PROJECT_BINARY_DIR}/package"
        "-DSUNNY_VERSION=${PROJECT_VERSION}"
        "-DSUNNY_BRIDGE_SOURCE_SHA256=${SUNNY_BRIDGE_SOURCE_SHA256_VALUE}"
        "-DSUNNY_DUMPBIN=${SUNNY_DUMPBIN}"
        -P "${PROJECT_SOURCE_DIR}/cmake/MakeWindowsPackage.cmake"
    DEPENDS sunny-mcp
    USES_TERMINAL
    VERBATIM)
