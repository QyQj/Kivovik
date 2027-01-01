cmake_minimum_required(VERSION 4.5)
project(Kivovik VERSION 0.7.0 LANGUAGES C CXX)
set(KIVOVIK_PRERELEASE "")
set(KIVOVIK_VERSION "${PROJECT_VERSION}${KIVOVIK_PRERELEASE}")

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_GENERATOR MATCHES "^Ninja")
    message(FATAL_ERROR "Kivovik requires Windows, MSVC and Ninja.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/utf-8>)
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE WINVER=0x0A00 _WIN32_WINNT=0x0A00)

find_package(Qt6 6.8 REQUIRED COMPONENTS Network Quick QuickControls2)
qt_standard_project_setup(REQUIRES 6.8)

include(FetchContent)
FetchContent_Declare(kcp
    GIT_REPOSITORY https://github.com/skywind3000/kcp.git
    GIT_TAG 1.7.1
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(kcp)
set_target_properties(kcp PROPERTIES AUTOMOC OFF AUTOUIC OFF)
target_include_directories(kcp SYSTEM INTERFACE "$<BUILD_INTERFACE:${kcp_SOURCE_DIR}>")
configure_file("${kcp_SOURCE_DIR}/LICENSE" "${CMAKE_CURRENT_BINARY_DIR}/licenses/KCP.txt" COPYONLY)

FetchContent_Declare(opus
    URL https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz
    EXCLUDE_FROM_ALL
)
block()
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTING OFF)
    set(OPUS_STATIC_RUNTIME OFF)
    set(CMAKE_AUTOMOC OFF)
    set(CMAKE_AUTOUIC OFF)
    FetchContent_MakeAvailable(opus)
    configure_file("${opus_SOURCE_DIR}/COPYING" "${CMAKE_CURRENT_BINARY_DIR}/licenses/Opus.txt" COPYONLY)
endblock()

set(FFMPEG_ROOT "" CACHE PATH "FFmpeg 8.1 Windows x64 shared SDK")
foreach(component IN ITEMS avcodec-62 avutil-60 swresample-6 swscale-9)
    configure_file("${FFMPEG_ROOT}/bin/${component}.dll" "${CMAKE_CURRENT_BINARY_DIR}/${component}.dll" COPYONLY)
endforeach()
configure_file("${FFMPEG_ROOT}/LICENSE.txt" "${CMAKE_CURRENT_BINARY_DIR}/licenses/FFmpeg.txt" COPYONLY)

find_package(Git REQUIRED)
FetchContent_Declare(amf_sdk
    DOWNLOAD_COMMAND "${GIT_EXECUTABLE}" clone --depth 1 --branch v1.5.3 --filter=blob:none --sparse
        https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git <SOURCE_DIR>
    COMMAND "${GIT_EXECUTABLE}" -C <SOURCE_DIR> sparse-checkout set amf/public/include
)
FetchContent_MakeAvailable(amf_sdk)
# FFmpeg's public hwcontext_amf.h includes the SDK under an AMF/ prefix.
file(COPY "${amf_sdk_SOURCE_DIR}/amf/public/include/" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/amf_include/AMF")
configure_file("${amf_sdk_SOURCE_DIR}/LICENSE.txt" "${CMAKE_CURRENT_BINARY_DIR}/licenses/AMF.txt" COPYONLY)

FetchContent_Declare(nvcodec
    GIT_REPOSITORY https://github.com/FFmpeg/nv-codec-headers.git
    GIT_TAG n12.1.14.1
    GIT_SHALLOW TRUE
    UPDATE_DISCONNECTED TRUE
)
FetchContent_MakeAvailable(nvcodec)
file(READ "${nvcodec_SOURCE_DIR}/include/ffnvcodec/nvEncodeAPI.h" nvenc_header LIMIT 2048)
string(FIND "${nvenc_header}" "*/" nvenc_notice_end)
math(EXPR nvenc_notice_end "${nvenc_notice_end} + 2")
string(SUBSTRING "${nvenc_header}" 0 ${nvenc_notice_end} nvenc_notice)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/licenses/NVENC.txt" "${nvenc_notice}\n")

# Link the dispatcher statically. The Intel media runtime comes from the display driver.
FetchContent_Declare(intel_vpl
    GIT_REPOSITORY https://github.com/intel/libvpl.git
    GIT_TAG v2.15.0
    GIT_SHALLOW TRUE
    UPDATE_DISCONNECTED TRUE
    EXCLUDE_FROM_ALL
)
block()
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TESTS OFF)
    set(CMAKE_AUTOMOC OFF)
    set(CMAKE_AUTOUIC OFF)
    set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
    FetchContent_MakeAvailable(intel_vpl)
    target_compile_options(VPL PRIVATE /UWIN32_LEAN_AND_MEAN)
    configure_file("${intel_vpl_SOURCE_DIR}/LICENSE" "${CMAKE_CURRENT_BINARY_DIR}/licenses/IntelVPL.txt" COPYONLY)
endblock()

add_library(kivovik_core STATIC)
target_compile_definitions(kivovik_core PRIVATE KIVOVIK_VERSION="${KIVOVIK_VERSION}")
target_include_directories(kivovik_core SYSTEM PRIVATE
    "${nvcodec_SOURCE_DIR}/include"
    "${FFMPEG_ROOT}/include"
    "${CMAKE_CURRENT_BINARY_DIR}/amf_include"
    "${CMAKE_CURRENT_BINARY_DIR}/amf_include/AMF"
)
target_link_libraries(kivovik_core PRIVATE "${FFMPEG_ROOT}/lib/avcodec.lib" "${FFMPEG_ROOT}/lib/avutil.lib" "${FFMPEG_ROOT}/lib/swscale.lib")
set_target_properties(kivovik_core PROPERTIES AUTOMOC OFF AUTOUIC OFF)
target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES src/settings.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(kivovik_core PRIVATE Qt6::Network VPL kcp advapi32 avrt bcrypt crypt32 d3d11 dnsapi dxgi gdi32 cfgmgr32 ncrypt ole32 oleaut32 runtimeobject shell32 user32 winmm ws2_32)

set(KIVOVIK_ICON "${CMAKE_CURRENT_SOURCE_DIR}/assets/Kivovik.ico")
configure_file(src/app/version.rc.in Kivovik.rc @ONLY)
set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/Kivovik.rc" PROPERTY OBJECT_DEPENDS "${KIVOVIK_ICON}")
qt_add_executable(Kivovik WIN32
    "${CMAKE_CURRENT_BINARY_DIR}/Kivovik.rc"
)
target_compile_definitions(Kivovik PRIVATE KIVOVIK_VERSION="${KIVOVIK_VERSION}")
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.11.1)
    set_property(TARGET Kivovik PROPERTY QT_WINDOWS_APP_PROJECT_EXECUTION_LEVEL asInvoker)
else()
    target_link_options(Kivovik PRIVATE "/MANIFESTUAC:level='asInvoker'")
endif()
target_link_libraries(Kivovik PRIVATE kivovik_core Qt6::Quick Qt6::QuickControls2 user32 comctl32 shell32 d3d11)

add_subdirectory(src/discovery)
add_subdirectory(src/transport)
add_subdirectory(src/input)
add_subdirectory(src/sign_in)
add_subdirectory(src/file_transfer)
add_subdirectory(src/session)
add_subdirectory(src/audio)
add_subdirectory(src/video)
add_subdirectory(src/app)

qt_add_resources(Kivovik "app_icon"
    PREFIX "/"
    FILES assets/Kivovik.svg
)
qt_add_qml_module(Kivovik
    URI Kivovik
    QML_FILES
        qml/Main.qml
        qml/MainNavigation.qml
        qml/DiscoveryPage.qml
        qml/DeviceDetails.qml
        qml/DesktopPreview.qml
        qml/SettingsPage.qml
        qml/SettingRow.qml
        qml/ConnectionPage.qml
        qml/ConnectionSection.qml
        qml/ConnectionSessionCard.qml
        qml/ConnectionApprovalDialog.qml
        qml/PairedDeviceRow.qml
        qml/remote/RemoteWindow.qml
        qml/remote/ScreenTabs.qml
        qml/remote/SessionCommands.qml
        qml/remote/SessionIndicators.qml
        qml/remote/ConnectionAlerts.qml
        qml/remote/ConnectionIllustration.qml
        qml/remote/ActivityIcon.qml
        qml/remote/ConnectionStatusBar.qml
        qml/remote/ConnectionAlertButton.qml
        qml/remote/ConnectionDetails.qml
        qml/remote/RecoveryOverlay.qml
        qml/remote/FloatingPanel.qml
        qml/remote/FullScreenBar.qml
        qml/remote/FileWindow.qml
        qml/remote/RemoteFileDrop.qml
        qml/remote/UploadConfirmation.qml
        qml/remote/FilePane.qml
        qml/remote/FileLocationBox.qml
        qml/remote/SharedPathView.qml
        qml/remote/TransferRow.qml
        qml/remote/ControlMenu.qml
        qml/remote/SettingMenuItem.qml
        qml/remote/SelectionMenu.qml
        qml/remote/BitrateMenu.qml
        qml/remote/FrameRateMenu.qml
        qml/remote/ResolutionMenu.qml
        qml/remote/VirtualDisplayDialog.qml
        qml/remote/MenuSectionLabel.qml
        qml/remote/NumericSettingMenu.qml
        qml/remote/QualityMenu.qml
        qml/remote/EncoderMenu.qml
        qml/remote/PeripheralsMenu.qml
        qml/remote/ControlCenterHeader.qml
        qml/remote/ControlCenterMenu.qml
        qml/remote/CaptionButton.qml
        qml/remote/RemoteDesktopSurface.qml
        qml/remote/TitleBarButton.qml
        qml/remote/TitleBarActions.qml
        qml/remote/RemoteTitleBar.qml
        qml/remote/StreamDebugPanel.qml
    RESOURCES
        qml/DeviceMonitor.svg
        qml/DeviceLaptop.svg
)
set_property(TARGET Kivovik PROPERTY CXX_SCAN_FOR_MODULES ON)

include(CTest)
if(BUILD_TESTING)
    add_executable(kivovik_phase_one_tests)
    add_subdirectory(tests)
    target_link_libraries(kivovik_phase_one_tests PRIVATE kivovik_core Qt6::Network ws2_32)
    add_test(NAME kivovik.phase_one COMMAND kivovik_phase_one_tests)
endif()
