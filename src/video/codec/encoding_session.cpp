module;
#include <QLoggingCategory>

module kivovik.video:encoding_session;

import kivovik.video;
import :d3d11_encoder;
import :paired_encoder;
import :encoder_cache;
import std;

namespace kivovik {

// Reopen the software HEVC and AV1 encoders to apply a changed VBV target.
// Allow fast corrections for large changes but coalesce small EjyCC fluctuations.
bool restartSoftwareForRate(unsigned applied, unsigned target, std::chrono::steady_clock::duration elapsed)
{
    const auto delta = std::abs(std::int64_t(target) - applied);
    return target && delta && elapsed >= std::chrono::milliseconds(500)
        && (delta * 5 >= applied || elapsed >= std::chrono::seconds(3));
}

// Only the encode thread touches the backend. DesktopVideo keeps the fallback
// decision across capture restarts for the current codec and preference.
class EncodingSession {
    using Clock = std::chrono::steady_clock;
    std::shared_ptr<const EncoderRegistry> registry_;
    std::shared_ptr<std::atomic<bool>> softwareFallback_;
    std::unique_ptr<VideoEncoderBackend> backend_;
    EncoderConfig config_;
    Clock::time_point opened_{};
    bool hardware_ = false;
    const bool desktop_;

    std::vector<EncoderProvider*> candidates_;
    std::size_t nextCandidate_ = 0;

    void openNext()
    {
        backend_.reset();
        opened_ = Clock::now();
        while (nextCandidate_ < candidates_.size()) {
            auto* provider = candidates_[nextCandidate_++];
            try {
                auto request = config_;
                if (request.pairedChroma) {
                    request.width = chroma444Dimension(request.width);
                    request.height = chroma444Dimension(request.height);
                }
                backend_ = provider->create(request);
                if (backend_ && request.pairedChroma)
                    backend_ = std::make_unique<PairedEncoder>(std::move(backend_), request);
            } catch (const std::runtime_error& error) {
                qWarning("Hardware encoder startup failed: %s", error.what());
            }
            if (backend_) {
                hardware_ = true;
                return;
            }
        }
        if (desktop_ && config_.preference != EncoderPreference::software && !softwareFallback_->load())
            encoderCache().invalidate();
        if (config_.preference == EncoderPreference::hardware)
            throw std::runtime_error("No hardware encoder for the requested format");
        hardware_ = false;
        auto software = config_;
        software.preference = EncoderPreference::software;
        backend_ = registry_->create(software);
        if (!backend_) throw std::runtime_error("No software encoder for the requested format");
        if (config_.preference == EncoderPreference::automatic) softwareFallback_->store(true);
    }

public:
    explicit EncodingSession(const CapturePipelineOptions& options)
        : registry_(options.registry ? options.registry : std::make_shared<EncoderRegistry>()),
          softwareFallback_(options.softwareFallback ? options.softwareFallback : std::make_shared<std::atomic<bool>>(false)),
          desktop_(options.desktopSource.has_value()) {}

    explicit operator bool() const { return bool(backend_); }
    EncoderBackendCaps caps() const { return backend_->caps(); }

    bool needsRateRestart(unsigned target) const
    {
        return backend_ && !hardware_ && !caps().supportsLiveBitrate
            && restartSoftwareForRate(config_.bitrateBps, target, Clock::now() - opened_);
    }

    void open(EncoderConfig config)
    {
        config_ = config;
        nextCandidate_ = 0;
        candidates_.clear();
        if (config.preference == EncoderPreference::hardware
            || (config.preference == EncoderPreference::automatic && !softwareFallback_->load()))
            candidates_ = registry_->hardwareCandidates(config);
        openNext();
    }

    template<class PrepareInput>
    EncodeFrameResult encode(PrepareInput prepare, EncodeFrameParams params, std::span<std::byte> output,
                             bool& streamStart)
    {
        for (;;) {
            // Capture/readback failures must reach capture recovery, not consume a codec candidate.
            const auto input = prepare(caps().inputMemory);
            try {
                const auto result = backend_->encode(input, params, output);
                if (result && result->needsInput) return *result;
                if (!result || !result->payloadBytes || result->payloadBytes > output.size()
                    || (params.refMode == ReferenceMode::ForceKeyFrame && !result->isKeyFrame))
                    throw std::runtime_error("Missing or incomplete low-delay access unit");
                return *result;
            } catch (const std::runtime_error& error) {
                if (!hardware_) throw;
                if (nextCandidate_ == candidates_.size() && config_.preference == EncoderPreference::hardware) {
                    if (desktop_) encoderCache().invalidate();
                    throw;
                }
                qWarning("Hardware encoder failed for codec %u: %s", unsigned(config_.codec), error.what());
                if (params.targetBitrateBps) config_.bitrateBps = params.targetBitrateBps;
                openNext();
                streamStart = true;
                params = {.targetBitrateBps = config_.bitrateBps, .refMode = ReferenceMode::ForceKeyFrame};
            }
        }
    }
};
}
