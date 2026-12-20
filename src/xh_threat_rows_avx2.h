#ifndef XH_THREAT_ROWS_AVX2_H
#define XH_THREAT_ROWS_AVX2_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <immintrin.h>

namespace XH::ThreatRowsAVX2 {

inline constexpr unsigned Width = 512;
inline constexpr unsigned MaxRows = 16;

template<bool Remove>
inline __m256i apply(__m256i sum, const int8_t* bytes) {
    const auto row = _mm256_cvtepi8_epi16(_mm_loadu_si128(
      reinterpret_cast<const __m128i*>(bytes)));
    if constexpr (Remove)
        return _mm256_sub_epi16(sum, row);
    else
        return _mm256_add_epi16(sum, row);
}

// src and dst may be identical or disjoint. Indices are validated by the
// feature lookup. An unhandled batch leaves dst untouched.
inline bool tryApply(int16_t* dst, const int16_t* src, const int8_t* weights,
                     const uint32_t* removed, unsigned nr, const uint32_t* added, unsigned na) {
    if (nr > MaxRows || na > MaxRows - nr)
        return false;
    if (nr + na == 0) {
        if (dst != src)
            std::memcpy(dst, src, Width * sizeof(*dst));
        return true;
    }

    const int8_t* rows[MaxRows];
    for (unsigned j = 0; j < nr; ++j)
        rows[j] = weights + std::size_t(removed[j]) * Width;
    for (unsigned j = 0; j < na; ++j)
        rows[nr + j] = weights + std::size_t(added[j]) * Width;

    for (unsigned lane = 0; lane < Width; lane += 64) {
        auto a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + lane));
        auto b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + lane + 16));
        auto c = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + lane + 32));
        auto d = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + lane + 48));
        for (unsigned j = 0; j < nr; ++j) {
            const auto* row = rows[j] + lane;
            a = apply<true>(a, row);
            b = apply<true>(b, row + 16);
            c = apply<true>(c, row + 32);
            d = apply<true>(d, row + 48);
        }
        for (unsigned j = nr; j < nr + na; ++j) {
            const auto* row = rows[j] + lane;
            a = apply<false>(a, row);
            b = apply<false>(b, row + 16);
            c = apply<false>(c, row + 32);
            d = apply<false>(d, row + 48);
        }
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + lane), a);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + lane + 16), b);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + lane + 32), c);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + lane + 48), d);
    }
    return true;
}

}  // namespace XH::ThreatRowsAVX2

#endif  // XH_THREAT_ROWS_AVX2_H
