get_filename_component(sdk_bin "${CMAKE_RC_COMPILER}" DIRECTORY)
find_program(FXC_EXECUTABLE fxc HINTS "${sdk_bin}" REQUIRED)

function(compile_video_shader name source entry)
    set(input "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source}.hlsl")
    set(output "${CMAKE_CURRENT_BINARY_DIR}/shaders/${name}.inc")
    add_custom_command(
        OUTPUT "${output}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
        COMMAND "${FXC_EXECUTABLE}" /nologo /T cs_5_0 /O3 /E "${entry}" ${ARGN}
                /Vn "${name}" /Fh "${output}" "${input}"
        DEPENDS "${input}"
        VERBATIM
    )
    set(video_shaders ${video_shaders} "${output}" PARENT_SCOPE)
endfunction()

compile_video_shader(desktopNv12 desktop convert)
compile_video_shader(desktopRgb desktop convert /D FULL_CHROMA=1)
compile_video_shader(filterNv12 filter filter)
compile_video_shader(displayNv12 display convert)
compile_video_shader(packLuma pack luma)
compile_video_shader(packChroma pack chroma)
compile_video_shader(compareTiles compare compare)
compile_video_shader(combineChroma combine combine)
compile_video_shader(combineFull combine combine /D FULL_FRAME_ONLY=1)
compile_video_shader(packAyuv ayuv packAyuv)
compile_video_shader(unpackAyuv ayuv unpackAyuv)
compile_video_shader(unpackPlanes ayuv unpackPlanes)

add_custom_target(kivovik_video_shaders DEPENDS ${video_shaders})
add_dependencies(kivovik_core kivovik_video_shaders)
target_include_directories(kivovik_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        video.ixx
        display/virtual_device.ixx
        codec/decoder_backend.ixx
        codec/encoder_backend.ixx
        congestion/ejycc.ixx
        preprocessing/tile_rectangles.ixx
        stream_transport/wire_protocol.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        capture/capture_apartment.cpp
        capture/capture_gpu.cpp
        capture/capture_source.cpp
        capture/chroma_updates.cpp
        capture/region_quality.cpp
        capture/refinement_policy.cpp
        capture/refinement_budget.cpp
        capture/desktop_cursor.cpp
        capture/dxgi_pipeline_source.cpp
        capture/encode_stage.cpp
        capture/encoded_frame_queue.cpp
        capture/encoder_cache.cpp
        capture/frame_slab_pool.cpp
        capture/graphics_capture.cpp
        capture/hardware_probe.cpp
        capture/ltr_tracker.cpp
        capture/pipeline_recovery.cpp
        capture/primary_display.cpp
        capture/wgc_pipeline_source.cpp
        display/display_layout.cpp
        display/display_topology.cpp
        display/driver_control.ixx
        display/virtual_output.cpp

        codec/encoding_session.cpp
        codec/native/paired_encoder.cpp
        codec/native/paired_weights.cpp
        codec/native/vpl_session.cpp
        codec/frame_payload.cpp
        codec/h264_au_tracker.cpp
        codec/amf/amf_output.cpp
        codec/amf/amf_roi.cpp
        codec/amf/amf_h264_encoder.cpp
        codec/amf/amf_hevc_encoder.cpp
        codec/amf/amf_av1_encoder.cpp
        codec/amf/codec_amf.cpp
        codec/d3d11/codec_d3d11.cpp
        codec/d3d11/codec_d3d11_decoder.cpp
        codec/d3d11/cuda_d3d11.cpp
        codec/d3d11/gpu_chroma444.cpp
        codec/d3d11/d3d11va_video_context_proxy.cpp
        codec/ffmpeg/codec_ffmpeg.cpp
        codec/ffmpeg/codec_ffmpeg_encoder.cpp
        codec/software/codec_cpu_pixels.cpp

        congestion/bw_sampler.cpp
        congestion/idle_budget.cpp
        congestion/trendline.cpp

        preprocessing/dirty_roi.cpp
        preprocessing/drs_controller.cpp
        preprocessing/gpu_nv12_fused.cpp
        preprocessing/gpu_preprocess_timing.cpp
        preprocessing/preprocess_readback.cpp
        preprocessing/roi_refiner.cpp
        preprocessing/surface_pool.cpp

        stream_transport/receiver/decode_queue.cpp
        stream_transport/receiver/frame_assembly.cpp
        stream_transport/receiver/receive_feedback.cpp
        stream_transport/recovery/loss_recovery.cpp
        stream_transport/sender/delivery_tracker.cpp
        stream_transport/sender/frame_packetizer.cpp
        stream_transport/sender/gso_batch_writer.cpp
        stream_transport/sender/sent_packet_ring.cpp
        stream_transport/sender/transport_send_state.cpp
    PRIVATE
        capture/capture_pipeline.cpp
        capture/video.cpp
        display/virtual_device.cpp

        codec/codec_decoder.cpp
        codec/codec_hardware_encoder.cpp
        codec/encoder_registry.cpp
        codec/amf/amf_provider.cpp
        codec/native/native_provider.cpp
        codec/native/nvenc_encoder.cpp
        codec/native/vpl_encoder.cpp
        codec/native/vpl_av1_decoder.cpp
        codec/d3d11/d3d11va_decoder.cpp
        codec/d3d11/hevc444_decoder.cpp
        codec/software/codec_software_encoder.cpp
        codec/software/sw_decoder.cpp
        codec/software/sw_provider.cpp
        codec/software/sw_x264_encoder.cpp
        codec/software/sw_ffmpeg_encoder.cpp

        congestion/rate_controller.cpp

        preprocessing/chroma.cpp
        preprocessing/preprocessing.cpp

        stream_transport/wire_codec.cpp
        stream_transport/network/pmtu_probe.cpp
        stream_transport/receiver/udp_receiver.cpp
        stream_transport/sender/udp_gso_sender.cpp
)
