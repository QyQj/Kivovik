qt_add_executable(kivovik_video_test WIN32 main.cpp host.cpp client.cpp adapters.cpp pattern.cpp gpu_pattern.cpp)
set_target_properties(kivovik_video_test PROPERTIES
    OUTPUT_NAME Kivovik.VideoTest
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    CXX_SCAN_FOR_MODULES ON
)
target_sources(kivovik_video_test PRIVATE FILE_SET CXX_MODULES FILES
    adapters.ixx
    options.ixx
    run_result.ixx
    pattern.ixx
    source.ixx
)
target_link_libraries(kivovik_video_test PRIVATE kivovik_display Qt6::QuickControls2 Qt6::Network dxgi gdi32 d2d1 dwrite)
qt_add_qml_module(kivovik_video_test
    URI VideoLab
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/VideoLab"
    QML_FILES
        Sender.qml
        Receiver.qml
)
