target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        transport.ixx
        packet.ixx
        protection.ixx
        fec.ixx
        udp_endpoint.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        replay_window.cpp
    PRIVATE
        packet.cpp
        cng_aead.cpp
        fec_simd.cpp
        udp_socket_options.cpp
        udp_endpoint.cpp
)
