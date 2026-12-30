target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        desktop_geometry.ixx
        game_mouse_motion.ixx
        game_mouse_turn.ixx
        input.ixx
        pointer_mode.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        desktop_positions.cpp
        mouse_devices.cpp
    PRIVATE
        channel.cpp
        desktop_geometry.cpp
        pointer_observation.cpp
        playback.cpp
)
