target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES sign_in.ixx startup.ixx session_display.ixx worker_display.ixx host_ipc.ixx desktop_exchange.ixx user_exchange.ixx worker_video.ixx
    PRIVATE windows_session.cpp boot_session.cpp desktop_client.cpp session_display.cpp host_ipc.cpp
            desktop_exchange.cpp user_exchange.cpp startup_files.cpp startup_services.cpp startup_task.cpp
)
target_link_libraries(kivovik_core PRIVATE wtsapi32 taskschd userenv)

function(kivovik_host_process target source)
    add_executable(${target} WIN32 ${source})
    set_target_properties(${target} PROPERTIES AUTOMOC OFF AUTOUIC OFF
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    target_link_libraries(${target} PRIVATE kivovik_core Qt6::Network)
    add_dependencies(Kivovik ${target})
endfunction()

kivovik_host_process(KivovikService host_service.cpp)
kivovik_host_process(KivovikStream stream_main.cpp)
kivovik_host_process(KivovikWorker worker_service.cpp)
target_sources(KivovikWorker PRIVATE FILE_SET CXX_MODULES FILES desktop_worker.ixx input_desktop.ixx
    display_broker.ixx desktop_layout.ixx)
target_link_libraries(KivovikWorker PRIVATE Qt6::Gui)
