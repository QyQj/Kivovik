export module kivovik.transport:fec;

import std;

export namespace kivovik::stream {
enum class FecBackend { Automatic, Scalar, Ssse3, Avx2 };

class RsFecCodec {
public:
    explicit RsFecCodec(FecBackend backend = FecBackend::Automatic);
    static bool supports(FecBackend backend);

    // Data and parity spans must be disjoint, equal in size, and padded by the caller.
    // Unsupported backends and invalid shard counts/sizes return false.
    bool encode(std::span<const std::span<const std::byte>> dataShards,
                std::span<const std::span<std::byte>> parityShards) const;
    // Data shards precede parity shards. At least dataCount shards must be present.
    // Recovers missing data in place. Missing parity is left for the caller to regenerate.
    bool reconstruct(std::size_t dataCount, std::size_t parityCount,
                     std::span<const std::span<std::byte>> shards, std::span<const bool> present) const;

private:
    using MultiplyAdd = void (*)(std::byte*, const std::byte*, std::size_t, std::uint8_t);
    MultiplyAdd multiplyAdd_;
};
}
