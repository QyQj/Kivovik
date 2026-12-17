module;
#if defined(_M_X64) || defined(_M_IX86)
#include <immintrin.h>
#include <intrin.h>
#endif

module kivovik.stream_transport;

import std;

namespace kivovik::stream {
namespace {
using Byte = std::uint8_t;
constexpr std::size_t maxData = 16;
constexpr std::size_t maxParity = 15;
using Row = std::array<Byte, maxData>;
using Matrix = std::array<Row, maxData>;

constexpr Byte doubleInField(Byte value)
{
    return static_cast<Byte>((value << 1) ^ ((value & 0x80) ? 0x11d : 0));
}

constexpr Byte multiply(Byte a, Byte b)
{
    Byte product = 0;
    for (; b != 0; b >>= 1, a = doubleInField(a)) {
        if (b & 1) product ^= a;
    }
    return product;
}

constexpr Byte reciprocal(Byte value)
{
    Byte result = 1;
    for (unsigned exponent = 254; exponent != 0; exponent >>= 1, value = multiply(value, value)) {
        if (exponent & 1) result = multiply(result, value);
    }
    return result;
}

constexpr auto parityRows = [] {
    std::array<Row, maxParity> rows{};
    for (std::size_t p = 0; p < maxParity; ++p) {
        for (std::size_t d = 0; d < maxData; ++d) {
            // Disjoint Cauchy coordinates, with each column scaled to make row zero XOR.
            const auto x = static_cast<Byte>(maxData + p);
            const auto y = static_cast<Byte>(d);
            rows[p][d] = multiply(static_cast<Byte>(maxData ^ y), reciprocal(x ^ y));
        }
    }
    return rows;
}();

constexpr auto splitTables = [] {
    std::array<std::array<Byte, 32>, 256> tables{};
    for (std::size_t c = 1; c < tables.size(); ++c) {
        auto low = static_cast<Byte>(c);
        auto high = doubleInField(doubleInField(doubleInField(doubleInField(low))));
        auto& table = tables[c];
        for (std::size_t bit = 1; bit < 16; bit *= 2) {
            for (std::size_t n = 0; n < bit; ++n) {
                table[bit + n] = table[n] ^ low;
                table[16 + bit + n] = table[16 + n] ^ high;
            }
            low = doubleInField(low);
            high = doubleInField(high);
        }
    }
    return tables;
}();

void scalarMulAdd(std::byte* dst, const std::byte* src, std::size_t len, Byte coeff)
{
    if (coeff == 1) {
        for (std::size_t i = 0; i < len; ++i) dst[i] ^= src[i];
        return;
    }
    const auto& table = splitTables[coeff];
    for (std::size_t i = 0; i < len; ++i) {
        const auto value = std::to_integer<Byte>(src[i]);
        dst[i] ^= static_cast<std::byte>(table[value & 0xf] ^ table[16 + (value >> 4)]);
    }
}

#if defined(_M_X64) || defined(_M_IX86)
__declspec(noinline) void ssse3MulAdd(std::byte* dst, const std::byte* src, std::size_t len, Byte coeff)
{
    const auto& table = splitTables[coeff];
    const auto low = _mm_loadu_si128(reinterpret_cast<const __m128i*>(table.data()));
    const auto high = _mm_loadu_si128(reinterpret_cast<const __m128i*>(table.data() + 16));
    const auto mask = _mm_set1_epi8(0xf);
    std::size_t i = 0;
    for (; len - i >= 16; i += 16) {
        const auto value = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        auto product = value;
        if (coeff != 1) {
            const auto lo = _mm_and_si128(value, mask);
            const auto hi = _mm_and_si128(_mm_srli_epi16(value, 4), mask);
            product = _mm_xor_si128(_mm_shuffle_epi8(low, lo), _mm_shuffle_epi8(high, hi));
        }
        auto* out = reinterpret_cast<__m128i*>(dst + i);
        _mm_storeu_si128(out, _mm_xor_si128(_mm_loadu_si128(out), product));
    }
    if (i < len) scalarMulAdd(dst + i, src + i, len - i, coeff);
}

// Keep AVX2 instructions in this function so the dispatcher can execute on baseline x64.
__declspec(noinline) void avx2MulAdd(std::byte* dst, const std::byte* src, std::size_t len, Byte coeff)
{
    const auto& table = splitTables[coeff];
    const auto low = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(table.data())));
    const auto high = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(table.data() + 16)));
    const auto mask = _mm256_set1_epi8(0xf);
    std::size_t i = 0;
    for (; len - i >= 32; i += 32) {
        const auto value = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i));
        auto product = value;
        if (coeff != 1) {
            const auto lo = _mm256_and_si256(value, mask);
            const auto hi = _mm256_and_si256(_mm256_srli_epi16(value, 4), mask);
            product = _mm256_xor_si256(_mm256_shuffle_epi8(low, lo), _mm256_shuffle_epi8(high, hi));
        }
        auto* out = reinterpret_cast<__m256i*>(dst + i);
        _mm256_storeu_si256(out, _mm256_xor_si256(_mm256_loadu_si256(out), product));
    }
    _mm256_zeroupper();
    if (i < len) scalarMulAdd(dst + i, src + i, len - i, coeff);
}

unsigned simdSupport()
{
    static const auto flags = [] {
        int registers[4]{};
        __cpuid(registers, 0);
        const int lastLeaf = registers[0];
        if (lastLeaf < 1) return 0u;
        __cpuid(registers, 1);
        unsigned supported = (registers[2] & (1 << 9)) ? 1u : 0u;
        constexpr int osxsaveAndAvx = (1 << 27) | (1 << 28);
        if (lastLeaf >= 7 && (registers[2] & osxsaveAndAvx) == osxsaveAndAvx
            && (_xgetbv(0) & 6) == 6) {
            __cpuidex(registers, 7, 0);
            if (registers[1] & (1 << 5)) supported |= 2u;
        }
        return supported;
    }();
    return flags;
}
#endif

bool validCounts(std::size_t dataCount, std::size_t parityCount)
{
    return dataCount > 0 && dataCount <= maxData && parityCount > 0 && parityCount <= maxParity;
}

bool invert(Matrix& matrix, Matrix& inverse, std::size_t k)
{
    for (std::size_t col = 0; col < k; ++col) {
        std::size_t pivot = col;
        while (pivot < k && matrix[pivot][col] == 0) ++pivot;
        if (pivot == k) return false;
        std::swap(matrix[col], matrix[pivot]);
        std::swap(inverse[col], inverse[pivot]);
        const auto scale = reciprocal(matrix[col][col]);
        for (std::size_t j = 0; j < k; ++j) {
            matrix[col][j] = multiply(matrix[col][j], scale);
            inverse[col][j] = multiply(inverse[col][j], scale);
        }
        for (std::size_t row = 0; row < k; ++row) {
            const auto factor = matrix[row][col];
            if (row == col || factor == 0) continue;
            for (std::size_t j = 0; j < k; ++j) {
                matrix[row][j] ^= multiply(matrix[col][j], factor);
                inverse[row][j] ^= multiply(inverse[col][j], factor);
            }
        }
    }
    return true;
}
}

bool RsFecCodec::supports(FecBackend backend)
{
    if (backend == FecBackend::Automatic || backend == FecBackend::Scalar) return true;
#if defined(_M_X64) || defined(_M_IX86)
    if (backend == FecBackend::Ssse3) return (simdSupport() & 1) != 0;
    if (backend == FecBackend::Avx2) return (simdSupport() & 2) != 0;
#endif
    return false;
}

RsFecCodec::RsFecCodec(FecBackend backend) : multiplyAdd_(nullptr)
{
    if (backend == FecBackend::Automatic) {
        backend = supports(FecBackend::Avx2) ? FecBackend::Avx2
            : supports(FecBackend::Ssse3) ? FecBackend::Ssse3 : FecBackend::Scalar;
    }
    if (!supports(backend)) return;
    multiplyAdd_ = scalarMulAdd;
#if defined(_M_X64) || defined(_M_IX86)
    if (backend == FecBackend::Avx2) multiplyAdd_ = avx2MulAdd;
    if (backend == FecBackend::Ssse3) multiplyAdd_ = ssse3MulAdd;
#endif
}

bool RsFecCodec::encode(std::span<const std::span<const std::byte>> dataShards,
                        std::span<const std::span<std::byte>> parityShards) const
{
    if (!multiplyAdd_ || !validCounts(dataShards.size(), parityShards.size())) return false;
    const auto stride = dataShards.front().size();
    const auto sameSize = [stride](const auto shard) { return shard.size() == stride; };
    if (stride == 0 || !std::ranges::all_of(dataShards, sameSize)
        || !std::ranges::all_of(parityShards, sameSize))
        return false;
    for (std::size_t p = 0; p < parityShards.size(); ++p) {
        auto out = parityShards[p];
        std::ranges::fill(out, std::byte{});
        for (std::size_t d = 0; d < dataShards.size(); ++d) {
            multiplyAdd_(out.data(), dataShards[d].data(), stride, parityRows[p][d]);
        }
    }
    return true;
}

bool RsFecCodec::reconstruct(std::size_t dataCount, std::size_t parityCount,
                             std::span<const std::span<std::byte>> shards, std::span<const bool> present) const
{
    if (!multiplyAdd_ || !validCounts(dataCount, parityCount) || shards.size() != dataCount + parityCount
        || present.size() != shards.size())
        return false;
    const auto stride = shards.front().size();
    if (stride == 0 || !std::ranges::all_of(shards, [stride](auto shard) { return shard.size() == stride; }))
        return false;
    if (std::ranges::all_of(present.first(dataCount), [](bool available) { return available; })) return true;

    std::array<std::span<std::byte>, maxData> inputs{};
    Matrix matrix{}, inverse{};
    std::size_t selected = 0;
    for (std::size_t i = 0; i < shards.size() && selected < dataCount; ++i) {
        if (!present[i]) continue;
        inputs[selected] = shards[i];
        if (i < dataCount) matrix[selected][i] = 1;
        else matrix[selected] = parityRows[i - dataCount];
        inverse[selected][selected] = 1;
        ++selected;
    }
    if (selected < dataCount) return false;
    if (parityCount != 1 && !invert(matrix, inverse, dataCount)) return false;

    for (std::size_t d = 0; d < dataCount; ++d) {
        if (present[d]) continue;
        auto out = shards[d];
        std::ranges::fill(out, std::byte{});
        for (std::size_t i = 0; i < dataCount; ++i) {
            const auto coeff = parityCount == 1 ? Byte{1} : inverse[d][i];
            if (coeff != 0) multiplyAdd_(out.data(), inputs[i].data(), stride, coeff);
        }
    }
    return true;
}
}
