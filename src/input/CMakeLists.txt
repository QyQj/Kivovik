target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        game_mouse_motion.ixx
        game_mouse_turn.ixx
        input.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        desktop_positions.cpp
    PRIVATE
        channel.cpp
        playback.cpp
)
