target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        game_mouse_motion.ixx
        input.ixx
    PRIVATE
        channel.cpp
        playback.cpp
)
