# 这些测试实现属于被测模块，可直接导入其私有分区。
target_sources(kivovik_core
    PRIVATE
        session/discovery_records.cpp
        session/protocol_version.cpp
        transport/v2_gso_transport.cpp
        video/chroma_gpu.cpp
        video/v2_drs.cpp
        video/v2_gpu_pipeline.cpp
        video/v2_roi_refiner.cpp
)

target_sources(kivovik_phase_one_tests
    PRIVATE FILE_SET CXX_MODULES FILES
        test_support.ixx
    PRIVATE
        phase_one.cpp
        settings.cpp
        test_support.cpp
        input/game_mouse_motion.cpp
        input/keyboard_route.cpp
        session/background_host.cpp
        session/file_transfer.cpp
        session/rate_guidance.cpp
        session/session_authorization.cpp
        session/session_lifecycle.cpp
        session/session_reconnect.cpp
        transport/input_lanes.cpp
        transport/v2_ejycc.cpp
        transport/v2_fec_pmtu.cpp
        transport/v2_wire_crypto.cpp
        video/desktop_startup.cpp
        video/presentation_queue.cpp
        video/v2_capture_pipeline.cpp
        video/v2_codec_backends.cpp
        video/v2_hw_codecs.cpp
        video/video_codecs.cpp
)
