target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        audio.ixx
        transport/audio_transport.ixx
        transport/feedback.ixx
        transport/adaptation.ixx
        pcm.ixx
        resampler.ixx
        encoder.ixx
        decoder.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        wasapi_apartment.cpp
        loopback_timeline.cpp
        loopback_clock.cpp
        transport/recovery_group.cpp
        transport/packetizer.cpp
        transport/report_codec.cpp
        transport/wire_stats.cpp
        transport/drift_controller.cpp
        transport/playout.cpp
    PRIVATE
        wasapi.cpp
        transport/audio_channel.cpp
        transport/adaptation.cpp
        frame_assembler.cpp
        resampler.cpp
        encoder.cpp
        decoder.cpp
)
target_link_libraries(kivovik_core PRIVATE Opus::opus "${FFMPEG_ROOT}/lib/swresample.lib")
