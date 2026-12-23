# 这些模块由应用和回归测试共用。
target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        connection_metrics.ixx
        files/paste_directory.ixx
        rate_guidance.ixx
        video_preferences.ixx
        display/amd_sync.ixx
        display/codec_load.ixx
        display/presentation_queue.ixx
        input/keyboard_route.ixx
    PRIVATE
        display/amd_sync.cpp
        input/keyboard_route.cpp
)

qt_add_library(kivovik_display STATIC)
target_sources(kivovik_display
    PUBLIC FILE_SET CXX_MODULES FILES
        display/display_refresh.ixx
        display/desktop_item.ixx
        display/desktop_presentation.ixx
    PRIVATE FILE_SET display_partitions TYPE CXX_MODULES FILES
        display/compositor_clock.cpp
        display/video_worker.cpp
    PRIVATE
        display/display_refresh.cpp
        display/desktop_node.cpp
        display/desktop_item.cpp
        display/desktop_presentation.cpp
)
set_property(TARGET kivovik_display PROPERTY CXX_SCAN_FOR_MODULES ON)
target_link_libraries(kivovik_display PUBLIC kivovik_core Qt6::Quick PRIVATE d3d11)
target_link_libraries(Kivovik PRIVATE kivovik_display)

target_sources(Kivovik
    PRIVATE FILE_SET CXX_MODULES FILES
        app.ixx
        clipboard_sync.ixx
        files/file_paste.cpp
        files/file_pane_data.ixx
        files/file_window_device.ixx
        files/shell_drop.ixx
        input/remote_input.ixx
        input/keyboard_capture.cpp
        window/remote_title_bar.ixx
        window/window_mode.ixx
    PRIVATE
        main.cpp
        app_bridge.cpp
        clipboard_sync.cpp
        system_tray.cpp
        files/file_panel.cpp
        files/file_window_device.cpp
        files/shell_drop.cpp
        input/remote_input.cpp
        window/remote_title_bar.cpp
)
