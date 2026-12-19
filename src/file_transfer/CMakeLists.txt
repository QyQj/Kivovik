target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        files.ixx
        shell_folder.ixx
    PRIVATE
        shell_folder.cpp
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        file_channel.cpp
        file_exchange.cpp
        file_listing.cpp
        file_paths.cpp
        file_progress.cpp
        file_receiver.cpp
        file_sender.cpp
        file_stream.cpp
        incoming_file.cpp
)
