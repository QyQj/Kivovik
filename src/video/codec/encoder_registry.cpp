module kivovik.video;

import :encoder_backend;
import std;

namespace kivovik {
static_assert(VideoCodec{} == VideoCodec::h264 && EncoderPreference{} == EncoderPreference::automatic);

EncoderRegistry::EncoderRegistry() : software_(makeSoftwareProvider()), amdAmf_(makeAmdAmfProvider()) {}

void EncoderRegistry::registerProvider(std::unique_ptr<EncoderProvider> provider)
{
    if (provider) providers_.push_back(std::move(provider));
}

std::vector<EncoderProvider*> EncoderRegistry::hardwareCandidates(const EncoderConfig& config) const
{
    std::vector<EncoderProvider*> candidates;
    if (config.preference == EncoderPreference::software || !config.nativeD3d11Device || !config.adapterVendorId)
        return candidates;
    const auto matches = [&](const auto& provider) {
        return provider->isHardware() && provider->supports(config.codec) && provider->vendorId() == config.adapterVendorId;
    };
    for (const auto& provider : providers_)
        if (matches(provider)) candidates.push_back(provider.get());
    // Injected providers own the matching device, including its native pointer type.
    if (candidates.empty() && matches(amdAmf_)) candidates.push_back(amdAmf_.get());
    return candidates;
}

std::unique_ptr<VideoEncoderBackend> EncoderRegistry::create(const EncoderConfig& config) const
{
    for (auto* provider : hardwareCandidates(config))
        if (auto encoder = provider->create(config)) return encoder;
    if (config.preference == EncoderPreference::hardware || !software_->supports(config.codec)) return {};
    return software_->create(config);
}
}
