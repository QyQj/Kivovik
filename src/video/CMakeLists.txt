target_sources(kivovik_core
    PUBLIC FILE_SET CXX_MODULES FILES
        video.ixx
        codec/decoder_backend.ixx
        codec/encoder_backend.ixx
        congestion/ejycc.ixx
        stream_transport/wire_protocol.ixx
    PRIVATE FILE_SET implementation_modules TYPE CXX_MODULES FILES
        capture/capture_apartment.cpp
        capture/capture_gpu.cpp
        capture/capture_source.cpp
        capture/desktop_cursor.cpp
        capture/dxgi_pipeline_source.cpp
        capture/encode_stage.cpp
        capture/encoded_frame_queue.cpp
        capture/frame_slab_pool.cpp
        capture/graphics_capture.cpp
        capture/hardware_probe.cpp
        capture/ltr_tracker.cpp
        capture/pipeline_recovery.cpp
        capture/primary_display.cpp
        capture/wgc_pipeline_source.cpp

        codec/encoding_session.cpp
        codec/native/paired_encoder.cpp
        codec/native/vpl_session.cpp
        codec/frame_payload.cpp
        codec/h264_au_tracker.cpp
        codec/amf/amf_output.cpp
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

        stream_transport/replay_window.cpp
        stream_transport/network/udp_endpoint.cpp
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

        codec/codec_decoder.cpp
        codec/codec_hardware_encoder.cpp
        codec/encoder_registry.cpp
        codec/amf/amf_provider.cpp
        codec/native/native_provider.cpp
        codec/native/nvenc_encoder.cpp
        codec/native/vpl_encoder.cpp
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

        stream_transport/cng_aead.cpp
        stream_transport/wire_codec.cpp
        stream_transport/network/pmtu_probe.cpp
        stream_transport/network/udp_socket_options.cpp
        stream_transport/receiver/udp_receiver.cpp
        stream_transport/recovery/fec_simd.cpp
        stream_transport/sender/udp_gso_sender.cpp
)
