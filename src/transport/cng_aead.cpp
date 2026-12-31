module;
#include <windows.h>
#include <bcrypt.h>

module kivovik.transport;

import :replay;

import std;

namespace kivovik::stream {
namespace {
void checkCng(NTSTATUS status)
{
    if (status < 0) throw std::runtime_error("EjyStream CNG setup failed: " + std::to_string(status));
}

// CNG uses mutable pointer types for input buffers throughout its API.
PUCHAR cngBytes(const void* data)
{
    return static_cast<PUCHAR>(const_cast<void*>(data));
}

bool authenticate(bool sealing, BCRYPT_KEY_HANDLE key, std::array<std::byte, 12> nonce,
                  std::uint64_t seq, std::span<const std::byte> aad, std::span<std::byte> tag,
                  std::span<const std::byte> input, std::span<std::byte> output)
{
    for (std::size_t i = 0; i < sizeof(seq); ++i) {
        nonce[nonce.size() - 1 - i] ^= static_cast<std::byte>((seq >> (i * 8)) & 0xff);
    }
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = cngBytes(nonce.data());
    info.cbNonce = static_cast<ULONG>(nonce.size());
    info.pbAuthData = cngBytes(aad.data());
    info.cbAuthData = static_cast<ULONG>(aad.size());
    info.pbTag = cngBytes(tag.data());
    info.cbTag = static_cast<ULONG>(tag.size());

    // CNG requires null input and output for authenticated operations on zero data bytes.
    const auto operation = sealing ? BCryptEncrypt : BCryptDecrypt;
    ULONG written = 0;
    const auto status = operation(key, input.empty() ? nullptr : cngBytes(input.data()),
                                  static_cast<ULONG>(input.size()), &info, nullptr, 0,
                                  output.empty() ? nullptr : cngBytes(output.data()),
                                  static_cast<ULONG>(output.size()), &written, 0);
    return status >= 0 && written == output.size();
}
}

SessionKeys deriveSessionKeys(std::span<const std::byte> masterKey)
{
    if (masterKey.empty() || masterKey.size() > std::numeric_limits<ULONG>::max())
        throw std::runtime_error("Invalid EjyStream master key size");

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    checkCng(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_HKDF_ALGORITHM, nullptr, 0));
    const auto closeAlgorithm = [](void* handle) { BCryptCloseAlgorithmProvider(handle, 0); };
    const std::unique_ptr<void, decltype(closeAlgorithm)> provider(algorithm, closeAlgorithm);

    BCRYPT_KEY_HANDLE secret = nullptr;
    checkCng(BCryptGenerateSymmetricKey(algorithm, &secret, nullptr, 0, cngBytes(masterKey.data()),
                                        static_cast<ULONG>(masterKey.size()), 0));
    const std::unique_ptr<void, decltype(&BCryptDestroyKey)> ikm(secret, BCryptDestroyKey);

    checkCng(BCryptSetProperty(secret, BCRYPT_HKDF_HASH_ALGORITHM, cngBytes(BCRYPT_SHA256_ALGORITHM),
                               sizeof(BCRYPT_SHA256_ALGORITHM), 0));
    const std::array<std::byte, 32> extractSalt{};
    checkCng(BCryptSetProperty(secret, BCRYPT_HKDF_SALT_AND_FINALIZE, cngBytes(extractSalt.data()),
                               static_cast<ULONG>(extractSalt.size()), 0));

    const auto expand = [&](std::string_view label, ChannelKeyMaterial& channel) {
        std::array<std::byte, 28> material;
        BCryptBuffer info{static_cast<ULONG>(label.size()), KDF_HKDF_INFO, const_cast<char*>(label.data())};
        BCryptBufferDesc params{BCRYPTBUFFER_VERSION, 1, &info};
        ULONG written = 0;
        const auto status = BCryptKeyDerivation(secret, &params, cngBytes(material.data()),
                                                static_cast<ULONG>(material.size()), &written, 0);
        if (status >= 0 && written == material.size()) {
            std::ranges::copy_n(material.begin(), channel.key.size(), channel.key.begin());
            std::ranges::copy(material | std::views::drop(channel.key.size()), channel.salt.begin());
        }
        SecureZeroMemory(material.data(), material.size());
        checkCng(status);
        if (written != material.size()) throw std::runtime_error("Incomplete EjyStream channel key");
    };

    SessionKeys keys;
    // 这些标签是 EjyStream 密钥派生的输入，两端必须逐字节一致。
    expand("kivovik-v2-video-h2c", keys.videoH2C);
    expand("kivovik-v2-video-c2h", keys.videoC2H);
    expand("kivovik-v2-input-c2h", keys.inputC2H);
    expand("kivovik-v2-input-h2c", keys.inputH2C);
    expand("kivovik-v2-audio-h2c", keys.audioH2C);
    expand("kivovik-v2-audio-c2h", keys.audioC2H);
    return keys;
}

struct PacketProtection::Impl {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_KEY_HANDLE sendKey = nullptr;
    BCRYPT_KEY_HANDLE receiveKey = nullptr;
    std::array<std::byte, 12> sendSalt{};
    std::array<std::byte, 12> receiveSalt{};
    ReplayWindow replay;

    ~Impl()
    {
        if (receiveKey) BCryptDestroyKey(receiveKey);
        if (sendKey) BCryptDestroyKey(sendKey);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    }
};

PacketProtection::PacketProtection(const ChannelKeyMaterial& sendKey, const ChannelKeyMaterial& receiveKey,
                                   std::uint64_t firstSendSeq)
    : impl_(std::make_unique<Impl>()), nextSendSeq_(firstSendSeq)
{
    if (sendKey.key == receiveKey.key || sendKey.salt == receiveKey.salt)
        throw std::runtime_error("EjyStream requires separate send and receive keys");

    checkCng(BCryptOpenAlgorithmProvider(&impl_->algorithm, BCRYPT_AES_ALGORITHM, nullptr, 0));
    checkCng(BCryptSetProperty(impl_->algorithm, BCRYPT_CHAINING_MODE, cngBytes(BCRYPT_CHAIN_MODE_GCM),
                               sizeof(BCRYPT_CHAIN_MODE_GCM), 0));
    const auto makeKey = [&](const ChannelKeyMaterial& material, BCRYPT_KEY_HANDLE& handle) {
        checkCng(BCryptGenerateSymmetricKey(impl_->algorithm, &handle, nullptr, 0,
                                            cngBytes(material.key.data()), static_cast<ULONG>(material.key.size()), 0));
    };
    makeKey(sendKey, impl_->sendKey);
    makeKey(receiveKey, impl_->receiveKey);
    impl_->sendSalt = sendKey.salt;
    impl_->receiveSalt = receiveKey.salt;
}

PacketProtection::~PacketProtection() = default;

std::size_t PacketProtection::seal(PacketHeader header, std::span<const std::byte> payload,
                                   std::span<std::byte> packet)
{
    if (payload.size() > maxIpv4UdpBytes - packetOverheadBytes
        || nextSendSeq_ == std::numeric_limits<std::uint64_t>::max())
        return 0;

    const auto size = packetOverheadBytes + payload.size();
    header.packetSeq = static_cast<std::uint32_t>(nextSendSeq_);
    if (packet.size() < size || !writePacketHeader(header, packet)) return 0;
    const auto seq = nextSendSeq_++;
    packet = packet.first(size);
    const auto body = packet.subspan(packetHeaderBytes, payload.size());
    const auto tag = packet.last(authTagBytes);
    const bool encrypted = (header.flags & encryptedFlag) != 0;
    if (!encrypted && !payload.empty()) std::memmove(body.data(), payload.data(), payload.size());

    const bool ok = encrypted
        ? authenticate(true, impl_->sendKey, impl_->sendSalt, seq, packet.first(packetHeaderBytes), tag, payload, body)
        : authenticate(true, impl_->sendKey, impl_->sendSalt, seq, packet.first(size - authTagBytes), tag, {}, {});
    return ok ? size : 0;
}

std::optional<OpenedPacket> PacketProtection::open(std::span<const std::byte> packet, std::span<std::byte> payload)
{
    if (packet.size() < packetOverheadBytes || packet.size() > maxIpv4UdpBytes
        || payload.size() < packet.size() - packetOverheadBytes)
        return std::nullopt;

    const auto header = readPacketHeader(packet);
    if (!header) return std::nullopt;
    const auto seq = impl_->replay.preview(header->packetSeq);
    if (!seq) return std::nullopt;

    const auto body = packet.subspan(packetHeaderBytes, packet.size() - packetOverheadBytes);
    payload = payload.first(body.size());
    std::array<std::byte, authTagBytes> tag;
    std::ranges::copy(packet.last(authTagBytes), tag.begin());
    const bool encrypted = (header->flags & encryptedFlag) != 0;
    const bool ok = encrypted
        ? authenticate(false, impl_->receiveKey, impl_->receiveSalt, *seq, packet.first(packetHeaderBytes),
                       tag, body, payload)
        : authenticate(false, impl_->receiveKey, impl_->receiveSalt, *seq, packet.first(packet.size() - authTagBytes),
                       tag, {}, {});
    if (!ok) return std::nullopt;

    if (!encrypted && !body.empty()) std::memmove(payload.data(), body.data(), body.size());
    impl_->replay.accept(*seq);
    return OpenedPacket{*header, *seq, payload};
}
}
