add_library(
    nfm_config
    STATIC
        config/app_config.cpp
        config/config_codec.cpp
        config/config_paths.cpp
        config/config_store.cpp
        config/config_validation.cpp
)
target_include_directories(
    nfm_config
    PUBLIC
        "${PROJECT_SOURCE_DIR}/include"
        "${PROJECT_BINARY_DIR}/generated"
)
target_link_libraries(nfm_config PRIVATE nfm_yyjson)
nfm_configure_target(nfm_config)
nfm_enable_shared_pch(nfm_config)
nfm_enable_static_analysis(nfm_config)

add_library(
    nfm_process
    STATIC
        process/identity_resolver.cpp
        process/process_tracker.cpp
        process/windows_process_probe.cpp
)
target_include_directories(nfm_process PUBLIC "${PROJECT_SOURCE_DIR}/include")
nfm_configure_target(nfm_process)
nfm_enable_shared_pch(nfm_process)
nfm_enable_static_analysis(nfm_process)

add_library(
    nfm_ranking
    STATIC
        ranking/application_accumulator.cpp
        ranking/ranking_engine.cpp
)
target_include_directories(nfm_ranking PUBLIC "${PROJECT_SOURCE_DIR}/include")
nfm_configure_target(nfm_ranking)
nfm_enable_shared_pch(nfm_ranking)
nfm_enable_static_analysis(nfm_ranking)

add_library(
    nfm_collector
    STATIC
        collector/collector_core.cpp
        collector/collector_log.cpp
        collector/etw_authorization.cpp
        collector/network_event_decoder.cpp
        collector/windows_etw_record_decoder.cpp
        collector/windows_etw_session.cpp
        collector/windows_process_probe_adapter.cpp
)
target_include_directories(nfm_collector PUBLIC "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(nfm_collector PUBLIC nfm_process nfm_ranking PRIVATE Advapi32 Tdh Netapi32 Iphlpapi)
nfm_configure_target(nfm_collector)
nfm_enable_shared_pch(nfm_collector)
nfm_enable_static_analysis(nfm_collector)

add_library(
    nfm_host
    STATIC
        host/coordinator/dock_capsule_coordinator.cpp
        host/history/traffic_history_store.cpp
        host/lifecycle/data_liveness_monitor.cpp
        host/lifecycle/in_process_collector.cpp
        host/platform/app_updater.cpp
        host/platform/atomic_file.cpp
        host/platform/rotating_file_logger.cpp
        host/platform/startup_registration.cpp
        host/platform/system_telemetry_sampler.cpp
        host/platform/taskbar_speed_window.cpp
        host/platform/win32_window.cpp
        host/surface/monitor_surface_model.cpp
        host/surface/native_icon_cache.cpp
        host/surface/native_monitor_surface.cpp
        host/surface/native_settings_window.cpp
        host/surface/settings_view_model.cpp
        host/surface/surface_animation.cpp
        host/app/product_host.cpp
)
target_include_directories(
    nfm_host
    PUBLIC
        "${PROJECT_SOURCE_DIR}/include"
        "${PROJECT_BINARY_DIR}/generated"
)
target_link_libraries(
    nfm_host
    PUBLIC
        nfm_collector
        nfm_config
        nfm_process
        nfm_ranking
    PRIVATE
        nfm_yyjson
        User32
        Gdi32
        Shell32
        Ole32
        Advapi32
        Comctl32
        D2d1
        Dwmapi
        Dwrite
        Winhttp
        Pdh
        Dxgi
        Iphlpapi
)
nfm_configure_target(nfm_host)
nfm_enable_shared_pch(nfm_host)
nfm_enable_static_analysis(nfm_host)

add_executable(
    nfm_host_executable
    WIN32
        host/app/main.cpp
        "${PROJECT_SOURCE_DIR}/resources/network_flow_monitor.rc"
)
set_target_properties(nfm_host_executable PROPERTIES OUTPUT_NAME "NetworkFlowMonitor")
nfm_configure_target(nfm_host_executable)
nfm_enable_shared_pch(nfm_host_executable)
nfm_enable_static_analysis(nfm_host_executable)
target_link_libraries(nfm_host_executable PRIVATE nfm_host Shell32 Ole32 Comctl32 Dwmapi)
