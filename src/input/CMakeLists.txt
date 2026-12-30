target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        desktop_geometry.ixx
        game_mouse_motion.ixx
        game_mouse_turn.ixx
        ../../drivers/windows/virtual_hid/reports.ixx
        virtual_hid.ixx
        input.ixx
        pointer_mode.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        desktop_positions.cpp
        hid_keyboard.cpp
        hid_pipe.cpp
        mouse_devices.cpp
    PRIVATE
        channel.cpp
        hid_packets.cpp
        hid_relay.cpp
        virtual_hid.cpp
        desktop_geometry.cpp
        pointer_observation.cpp
        playback.cpp
)
