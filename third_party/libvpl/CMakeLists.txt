# Intel Video Processing Library dispatcher (MIT, see LICENSE), static, for the Quick Sync encoder.
# Source: https://github.com/intel/libvpl tag v2.17.0, unmodified. Trimmed to the API headers and the
# dispatcher's Windows sources; this file replaces upstream's build. The dispatcher contains no
# encoder: it finds and loads the runtime Intel's graphics driver installs.
add_library(vpl STATIC
    libvpl/src/mfx_dispatcher_vpl.cpp
    libvpl/src/mfx_dispatcher_vpl_config.cpp
    libvpl/src/mfx_dispatcher_vpl_loader.cpp
    libvpl/src/mfx_dispatcher_vpl_log.cpp
    libvpl/src/mfx_dispatcher_vpl_lowlatency.cpp
    libvpl/src/mfx_dispatcher_vpl_msdk.cpp
    libvpl/src/mfx_config_interface/mfx_config_interface.cpp
    libvpl/src/mfx_config_interface/mfx_config_interface_string_api.cpp
    libvpl/src/windows/main.cpp
    libvpl/src/windows/mfx_critical_section.cpp
    libvpl/src/windows/mfx_dispatcher.cpp
    libvpl/src/windows/mfx_dispatcher_log.cpp
    libvpl/src/windows/mfx_driver_store_loader.cpp
    libvpl/src/windows/mfx_dxva2_device.cpp
    libvpl/src/windows/mfx_function_table.cpp
    libvpl/src/windows/mfx_library_iterator.cpp
    libvpl/src/windows/mfx_load_dll.cpp
    libvpl/src/windows/mfx_win_reg_key.cpp)
target_include_directories(vpl
    PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/api"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/libvpl")
# Upstream's own definition for the library, which implements the deprecated entry points too. Public:
# the API headers mark names this project's encoder needs for older drivers.
target_compile_definitions(vpl PUBLIC MFX_DEPRECATED_OFF)
# Third-party code, so no warnings. It throws and catches C++ exceptions.
target_compile_options(vpl PRIVATE /W0 /EHsc /utf-8)
