module;
#include <windows.h>
#include <core/Factory.h>

module kivovik.video:amf_output;

import kivovik.video;
import std;

namespace kivovik::native_amf {
void checkAmf(AMF_RESULT result, const wchar_t* property)
{
    if (result == AMF_OK) return;
    const std::wstring_view name(property);
    throw std::runtime_error(std::format("AMF {} failed ({})", std::string(name.begin(), name.end()), int(result)));
}

struct AmfPicture {
    amf::AMFSurfacePtr surface;
    amf::AMFDataPtr output;
    bool refresh = false;
    bool roiAttached = false;
    AMF_RESULT surfaceStats = AMF_OK;
};

class AmfEncoder : public VideoEncoderBackend {
public:
    std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input, const EncodeFrameParams& params,
        std::span<std::byte> destination) final
    {
        if (!ready_ || !input.gpuD3d11Nv12Texture || !validParams(params)) return {};
        const auto start = Clock::now();
        auto picture = prepare(input.gpuD3d11Nv12Texture, sequence_, params);
        try {
            encodeOne(picture);
            return finish(picture, destination, start);
        } catch (...) {
            abortPending();
            throw;
        }
    }

    std::optional<std::array<EncodeFrameResult, 2>> encodeNv12Pair(void* mainTexture, void* auxTexture,
        const EncodeFrameParams& params, std::span<std::byte> destination) final
    {
        if (!fullPairs_ || !sequence_ || !ready_ || params.refMode != ReferenceMode::NormalP
            || !mainTexture || !auxTexture || !params.roiBlocks.empty() || !validParams(params)) return {};
        const auto start = Clock::now();
        auto main = prepare(mainTexture, sequence_, params);
        auto aux = prepare(auxTexture, sequence_ + 1, params);
        try {
            const auto deadline = Clock::now() + timeout;
            submit(main, deadline);
            const auto status = encoder_->SubmitInput(aux.surface.GetPtr());
            if (status != AMF_INPUT_FULL) checkAmf(status, L"Submit auxiliary encoder surface");

            receive(main, deadline);
            auto first = finish(main, destination, start);
            if (!first) throw std::runtime_error("AMF returned an incomplete main picture");
            main.output = nullptr;

            // The two durations add up to the pair's wall time, including the shared wait only once.
            const auto auxStart = Clock::now();
            if (status == AMF_INPUT_FULL) {
                // A one-picture queue can accept the auxiliary only after the main output is drained.
                encodeOne(aux);
            } else {
                receive(aux, deadline);
            }
            auto second = finish(aux, destination.subspan(first->payloadBytes), auxStart);
            if (!second) throw std::runtime_error("AMF returned an incomplete auxiliary picture");
            return std::array{*first, *second};
        } catch (...) {
            abortPending();
            throw;
        }
    }

protected:
    AmfEncoder(std::shared_ptr<amf::AMFContext> context, const EncoderConfig& config)
        : context_(std::move(context)), frameRate_(config.pictureRate()),
          fullPairs_(config.pairedChroma && !config.regionalChroma), h264_(config.codec == VideoCodec::h264) {}

    std::shared_ptr<amf::AMFContext> context_;
    amf::AMFComponentPtr encoder_;
    const int frameRate_;
    amf_pts sequence_ = 0;
    bool ready_ = false, waitsForOutput_ = false;

private:
    using Clock = std::chrono::steady_clock;
    static constexpr auto timeout = std::chrono::milliseconds(250);
    const bool fullPairs_, h264_;

    virtual void preparePicture(AmfPicture& picture, const EncodeFrameParams& params) = 0;
    virtual std::optional<EncodeFrameResult> writePicture(const AmfPicture& picture,
        std::span<std::byte> destination) = 0;

    bool validParams(const EncodeFrameParams& params) const
    {
        if (h264_ && params.minQp > 51) return false;
        return !params.targetBitrateBps
            || (params.targetBitrateBps >= minEncoderBitrate && params.targetBitrateBps <= maxVideoBitrate);
    }

    AmfPicture prepare(void* texture, amf_pts index, const EncodeFrameParams& params)
    {
        AmfPicture picture;
        checkAmf(context_->CreateSurfaceFromDX11Native(texture, &picture.surface, nullptr), L"Wrap NV12 texture");
        picture.surface->SetPts(index * AMF_SECOND / frameRate_);
        preparePicture(picture, params);
        return picture;
    }

    void submit(AmfPicture& picture, Clock::time_point deadline)
    {
        for (;;) {
            const auto status = encoder_->SubmitInput(picture.surface.GetPtr());
            if (status != AMF_INPUT_FULL) return checkAmf(status, L"Submit encoder surface");
            if (Clock::now() >= deadline) throw std::runtime_error("AMF input timed out");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    void receive(AmfPicture& picture, Clock::time_point deadline)
    {
        for (;;) {
            const auto status = encoder_->QueryOutput(&picture.output);
            if (status == AMF_OK && picture.output) break;
            if (status != AMF_REPEAT) checkAmf(status, L"Query encoder output");
            if (Clock::now() >= deadline) throw std::runtime_error("AMF output timed out");
            if (!waitsForOutput_) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (picture.output->GetPts() != picture.surface->GetPts())
            throw std::runtime_error("AMF reordered a low-delay access unit");
    }

    void encodeOne(AmfPicture& picture)
    {
        const auto deadline = Clock::now() + timeout;
        submit(picture, deadline);
        receive(picture, deadline);
    }

    std::optional<EncodeFrameResult> finish(AmfPicture& picture, std::span<std::byte> destination,
        Clock::time_point start)
    {
        picture.surface = nullptr;
        ++sequence_;
        auto result = writePicture(picture, destination);
        if (result) result->encodeTimeUs = static_cast<unsigned>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
        return result;
    }

    void abortPending()
    {
        // Both borrowed D3D11 textures must outlive any work the driver has accepted.
        encoder_->Terminate();
        ready_ = false;
    }
};
}
