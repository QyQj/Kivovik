module;
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
}

module kivovik.video;

import :encoder_backend;
import :ffmpeg;
import :frame_payload;
import :h264_au_tracker;
import std;

namespace kivovik {
std::optional<CpuNv12View> CpuNv12View::fromContiguous(
    std::span<const std::byte> bytes, int width, int height) noexcept
{
    if (!validVideoSize(width, height)) return {};
    const auto stride = static_cast<std::size_t>(width);
    const auto lumaBytes = stride * height;
    if (bytes.size() < lumaBytes + lumaBytes / 2) return {};
    return CpuNv12View{bytes.first(lumaBytes), bytes.subspan(lumaBytes, lumaBytes / 2),
        stride, stride, width, height};
}

namespace {
constexpr int roiBlockSize = 16;

bool hasPlaneRows(std::span<const std::byte> plane, std::size_t stride, int width, int rows)
{
    const auto rowBytes = static_cast<std::size_t>(width);
    return stride >= rowBytes && plane.size() >= rowBytes
        && stride <= (plane.size() - rowBytes) / (rows - 1);
}

void copyPlane(std::uint8_t* dst, int dstStride, std::span<const std::byte> src,
    std::size_t srcStride, int width, int rows)
{
    for (int row = 0; row < rows; ++row)
        std::memcpy(dst + row * dstStride, src.data() + row * srcStride, width);
}

std::span<const std::byte> withoutTrailingH264Filler(std::span<const std::byte> bytes)
{
    // Match the filler RBSP from the tail without scanning the coded picture.
    auto end = bytes.size();
    while (end) {
        auto offset = end;
        while (offset && bytes[offset - 1] == std::byte{0}) --offset;
        if (!offset || bytes[--offset] != std::byte{0x80}) break;
        while (offset && bytes[offset - 1] == std::byte{0xff}) --offset;
        if (offset < 4) break;
        if ((std::to_integer<unsigned>(bytes[offset - 1]) & 31) != 12
            || bytes[offset - 2] != std::byte{1}
            || bytes[offset - 3] != std::byte{0}
            || bytes[offset - 4] != std::byte{0}) break;
        end = offset - 4;
        if (end && bytes[end - 1] == std::byte{0}) --end;
    }
    return bytes.first(end);
}

bool setRoi(AVFrame& frame, std::span<const RoiBlockClass> blocks)
{
    av_frame_remove_side_data(&frame, AV_FRAME_DATA_REGIONS_OF_INTEREST);
    const int columns = (frame.width + roiBlockSize - 1) / roiBlockSize;
    const int rows = (frame.height + roiBlockSize - 1) / roiBlockSize;
    if (blocks.size() != static_cast<std::size_t>(columns * rows)) return true;
    if (std::ranges::all_of(blocks, [first = blocks.front()](RoiBlockClass block) { return block == first; }))
        return true;

    auto* data = av_frame_new_side_data(&frame, AV_FRAME_DATA_REGIONS_OF_INTEREST,
        blocks.size() * sizeof(AVRegionOfInterest));
    if (!data) return false;
    auto* regions = reinterpret_cast<AVRegionOfInterest*>(data->data);
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            const auto block = blocks[row * columns + column];
            const int x = column * roiBlockSize;
            const int y = row * roiBlockSize;
            const int offset = block == RoiBlockClass::MotionCompress ? 4
                : block == RoiBlockClass::StaticRefine ? -6 : 2;
            *regions++ = AVRegionOfInterest{
                .self_size = sizeof(AVRegionOfInterest),
                .top = y,
                .bottom = std::min(y + roiBlockSize, frame.height),
                .left = x,
                .right = std::min(x + roiBlockSize, frame.width),
                .qoffset = {offset, 51},
            };
        }
    }
    return true;
}

class Libx264Encoder final : public VideoEncoderBackend {
public:
    explicit Libx264Encoder(const AVCodec* codec)
        : context_(allocated(avcodec_alloc_context3(codec))),
          frame_(allocated(av_frame_alloc())), packet_(allocated(av_packet_alloc())) {}

    bool open(const AVCodec* codec, const EncoderConfig& config)
    {
        context_->width = config.width;
        context_->height = config.height;
        context_->time_base = {1, config.frameRate};
        context_->framerate = {config.frameRate, 1};
        context_->pix_fmt = AV_PIX_FMT_NV12;
        context_->max_b_frames = 0;
        context_->colorspace = AVCOL_SPC_BT709;
        context_->color_primaries = AVCOL_PRI_BT709;
        context_->color_trc = AVCOL_TRC_BT709;
        context_->color_range = AVCOL_RANGE_MPEG;
        const auto defaultVbv = std::max(config.bitrateBps * 3ull / config.frameRate, config.bitrateBps / 16ull);
        const auto bufferBits = config.vbvBufferBits ? config.vbvBufferBits : defaultVbv;
        if (bufferBits > std::numeric_limits<int>::max()) return false;
        setRate(config.bitrateBps, static_cast<int>(std::max(bufferBits, 1000ull)));

        void* options = context_->priv_data;
        // Keep HRD disabled because x264 cannot reconfigure a signaled HRD buffer.
        if (av_opt_set(options, "preset", config.frameRate >= 90 ? "superfast" : "veryfast", 0) < 0
            || av_opt_set(options, "tune", "zerolatency", 0) < 0
            || av_opt_set(options, "x264-params", "keyint=infinite:scenecut=0:repeat-headers=1:annexb=1:filler=1", 0) < 0
            || av_opt_set_int(options, "forced-idr", 1, 0) < 0
            || avcodec_open2(context_.get(), codec, nullptr) < 0) return false;

        frame_->format = context_->pix_fmt;
        frame_->width = config.width;
        frame_->height = config.height;
        return av_frame_get_buffer(frame_.get(), 0) >= 0;
    }

    EncoderBackendCaps caps() const noexcept override
    {
        return {.inputMemory = EncoderInputMemory::CpuNv12,
            .roiBlockSize = roiBlockSize, .supportsLiveBitrate = true, .reportsFrameQp = true};
    }

    std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input,
        const EncodeFrameParams& params, std::span<std::byte> dstBuffer) override
    {
        const auto start = Clock::now();
        const auto& nv12 = input.cpuNv12;
        const int width = frame_->width;
        const int height = frame_->height;
        if (nv12.width != width || nv12.height != height
            || !hasPlaneRows(nv12.yPlane, nv12.yStride, width, height)
            || !hasPlaneRows(nv12.uvPlane, nv12.uvStride, width, height / 2)
            || (params.targetBitrateBps && params.targetBitrateBps < 1000)
            || (params.vbvBufferBits && (params.vbvBufferBits < 1000
                || params.vbvBufferBits > std::numeric_limits<int>::max()))
            || av_frame_make_writable(frame_.get()) < 0 || !setRoi(*frame_, params.roiBlocks)) return {};

        copyPlane(frame_->data[0], frame_->linesize[0], nv12.yPlane, nv12.yStride, width, height);
        copyPlane(frame_->data[1], frame_->linesize[1], nv12.uvPlane, nv12.uvStride, width, height / 2);

        setRate(params.targetBitrateBps ? params.targetBitrateBps : context_->bit_rate,
            params.vbvBufferBits ? static_cast<int>(params.vbvBufferBits) : context_->rc_buffer_size);
        const bool forceIdr = needsIdr_ || params.refMode == ReferenceMode::ForceKeyFrame
            || params.refMode == ReferenceMode::RecoverFromLtr;
        frame_->pict_type = forceIdr ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_P;
        frame_->pts = nextPts_++;
        needsIdr_ = true;
        av_packet_unref(packet_.get());
        if (avcodec_send_frame(context_.get(), frame_.get()) < 0
            || avcodec_receive_packet(context_.get(), packet_.get()) < 0
            || packet_->pts != frame_->pts) return {};

        const auto bytes = withoutTrailingH264Filler(std::as_bytes(
            std::span(packet_->data, static_cast<std::size_t>(packet_->size))));
        const bool key = (packet_->flags & AV_PKT_FLAG_KEY) != 0;
        const bool isIdr = key && hasIndependentH264Picture(bytes);
        if (key != forceIdr || isIdr != forceIdr || bytes.empty() || bytes.size() > dstBuffer.size()) return {};
        std::memcpy(dstBuffer.data(), bytes.data(), bytes.size());
        needsIdr_ = false;
        const auto qp = qpTracker_.quantizers(bytes);
        return EncodeFrameResult{.payloadBytes = bytes.size(), .isKeyFrame = isIdr,
            .avgQp = qp ? qp->average : std::uint8_t{}, .maxQp = qp ? qp->maximum : std::uint8_t{},
            .encodeTimeUs = elapsedUs(start), .appliedBitrateBps = static_cast<std::uint32_t>(context_->bit_rate),
            .roiAttached = av_frame_get_side_data(frame_.get(), AV_FRAME_DATA_REGIONS_OF_INTEREST) != nullptr,
            .qpReported = qp.has_value()};
    }

private:
    void setRate(std::int64_t bitrateBps, int bufferBits)
    {
        context_->bit_rate = bitrateBps;
        context_->rc_max_rate = bitrateBps;
        context_->rc_buffer_size = bufferBits;
    }

    Context context_;
    Frame frame_;
    Packet packet_;
    H264AuTracker qpTracker_;
    std::int64_t nextPts_ = 0;
    bool needsIdr_ = true;
};
}

std::unique_ptr<VideoEncoderBackend> makeLibx264Encoder(const EncoderConfig& config)
{
    const auto* codec = avcodec_find_encoder_by_name("libx264");
    if (!codec || !validVideoSize(config.width, config.height)
        || config.frameRate <= 0 || config.bitrateBps < 1000) return {};
    auto encoder = std::make_unique<Libx264Encoder>(codec);
    if (!encoder->open(codec, config)) return {};
    return encoder;
}
}
