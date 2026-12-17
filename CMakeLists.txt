cmake_minimum_required(VERSION 4.5)
project(Kivovik VERSION 0.5.33 LANGUAGES C CXX)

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

add_library(kivovik_core STATIC)
target_compile_definitions(kivovik_core PRIVATE KIVOVIK_VERSION="${PROJECT_VERSION}")
target_include_directories(kivovik_core SYSTEM PRIVATE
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
target_link_libraries(kivovik_core PRIVATE Qt6::Network kcp advapi32 avrt bcrypt crypt32 d3d11 d3dcompiler dnsapi dxgi gdi32 ncrypt ole32 oleaut32 runtimeobject user32 winmm ws2_32)

add_subdirectory(src/discovery)
add_subdirectory(src/input)
add_subdirectory(src/file_transfer)
add_subdirectory(src/session)
add_subdirectory(src/video)
