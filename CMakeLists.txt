cmake_minimum_required(VERSION 3.28)

project(
    NetworkFlowMonitor
    VERSION 0.4.1
    DESCRIPTION "Lightweight native Windows 11 per-application network flow monitor"
    LANGUAGES C CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ProjectOptions)
include(StaticAnalysis)
include(CTest)

set(NFM_YYJSON_VERSION "0.12.0")
set(NFM_GITHUB_REPO "ygq-future/network-flow-monitor" CACHE STRING "GitHub owner/repo for release update checks")
configure_file(
    "${PROJECT_SOURCE_DIR}/cmake/dependencies.h.in"
    "${PROJECT_BINARY_DIR}/generated/network_flow_monitor/build/dependencies.h"
    @ONLY
)

add_subdirectory(third_party/yyjson)
add_subdirectory(src)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

include(GNUInstallDirs)

install(
    TARGETS nfm_host_executable
    RUNTIME DESTINATION .
    COMPONENT runtime
)
install(
    FILES README.md LICENSE
    DESTINATION .
    COMPONENT documentation
)
# Pre-0.4.0 updaters validate the staged archive for the retired split-process layout
# (nfm-collector.exe + ui/index.html) before applying an update. Ship inert compatibility copies so
# 0.3.x installations can complete the one-time migration; the runtime removes them on startup.
install(
    PROGRAMS "$<TARGET_FILE:nfm_host_executable>"
    DESTINATION .
    RENAME nfm-collector.exe
    COMPONENT runtime
)
install(
    FILES "${PROJECT_SOURCE_DIR}/resources/legacy-upgrade-ui/index.html"
    DESTINATION ui
    COMPONENT runtime
)

set(CPACK_PACKAGE_NAME "NetworkFlowMonitor")
set(CPACK_PACKAGE_VENDOR "Network Flow Monitor")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Lightweight native Windows 11 per-application network flow monitor")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "NetworkFlowMonitor-${PROJECT_VERSION}-win-x64")
set(CPACK_GENERATOR "ZIP")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
set(CPACK_ARCHIVE_COMPONENT_INSTALL OFF)
include(CPack)
