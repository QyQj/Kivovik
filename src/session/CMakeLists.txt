target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        session.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        session_state.cpp
        control/reconnect_plan.cpp
        control/session_identity.cpp
        control/session_listener.cpp
        diagnostics/stream_log.cpp
        service/capture_worker.cpp
        service/service_loop.cpp
    PRIVATE
        session.cpp
        control/session_audio.cpp
        control/audio_allocation.cpp
        control/session_clipboard.cpp
        control/session_control.cpp
        control/session_files.cpp
        control/session_input.cpp
        control/session_reconnect.cpp
        diagnostics/diagnostics.cpp
        diagnostics/session_diagnostics.cpp
        service/service.cpp
        video/session_udp.cpp
        video/session_video_feedback.cpp
        video/session_video_frames.cpp
        video/session_video_settings.cpp
)
