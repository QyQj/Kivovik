target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        audio.ixx
        pcm.ixx
        resampler.ixx
        encoder.ixx
        decoder.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        wasapi_apartment.cpp
        loopback_timeline.cpp
    PRIVATE
        wasapi.cpp
        frame_assembler.cpp
        resampler.cpp
        encoder.cpp
        decoder.cpp
)
target_link_libraries(kivovik_core PRIVATE Opus::opus "${FFMPEG_ROOT}/lib/swresample.lib")
