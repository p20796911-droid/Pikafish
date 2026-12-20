#include "xh_threat_rows_avx2.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <random>
#include <vector>

using namespace XH::ThreatRowsAVX2;

struct Delta {
    uint32_t removed[MaxRows], added[MaxRows];
};

void check(bool ok) {
    if (!ok) {
        std::cerr << "threat row mismatch\n";
        std::abort();
    }
}

void reference(int16_t* dst, const int16_t* src, const int8_t* w,
               const Delta& delta, unsigned nr, unsigned na) {
    for (unsigned i = 0; i < Width; ++i) {
        uint16_t sum = uint16_t(src[i]);
        for (unsigned j = 0; j < nr; ++j)
            sum = uint16_t(sum - w[std::size_t(delta.removed[j]) * Width + i]);
        for (unsigned j = 0; j < na; ++j)
            sum = uint16_t(sum + w[std::size_t(delta.added[j]) * Width + i]);
        dst[i] = int16_t(sum);
    }
}

#if defined(_MSC_VER)
#define TEST_NOINLINE __declspec(noinline)
#else
#define TEST_NOINLINE __attribute__((noinline))
#endif

// A compiler-vectorized, row-at-a-time comparison, independent of the engine.
TEST_NOINLINE void rowWise(int16_t* dst, const int16_t* src, const int8_t* w,
                          const Delta& delta, unsigned nr, unsigned na) {
    if (dst != src)
        std::copy_n(src, Width, dst);
    for (unsigned j = 0; j < nr; ++j) {
        const auto* row = w + std::size_t(delta.removed[j]) * Width;
        for (unsigned i = 0; i < Width; ++i)
            dst[i] = int16_t(dst[i] - row[i]);
    }
    for (unsigned j = 0; j < na; ++j) {
        const auto* row = w + std::size_t(delta.added[j]) * Width;
        for (unsigned i = 0; i < Width; ++i)
            dst[i] = int16_t(dst[i] + row[i]);
    }
}

TEST_NOINLINE void tiled(int16_t* dst, const int16_t* src, const int8_t* w,
                        const Delta& delta, unsigned nr, unsigned na) {
    check(tryApply(dst, src, w, delta.removed, nr, delta.added, na));
}

int main(int argc, char**) {
    constexpr unsigned rowCount = 109265;
    std::mt19937 rng(253);
    std::vector<int8_t> weights(std::size_t(rowCount) * Width + 1);
    for (auto& v : weights)
        v = int8_t(int(rng() % 256) - 128);
    const auto* w = weights.data() + 1;

    std::array<int16_t, Width + 2> src{}, out{}, expected{}, inverse{};
    unsigned trials = 0;
    for (unsigned nr = 0; nr <= MaxRows; ++nr) {
        for (unsigned na = 0; na <= MaxRows - nr; ++na) {
            for (unsigned run = 0; run < 64; ++run) {
                Delta delta{};
                for (auto& id : delta.removed) id = rng() % rowCount;
                for (auto& id : delta.added) id = rng() % rowCount;
                if (run % 3 == 0) {
                    delta.removed[0] = delta.added[0] = rowCount - 1;
                    delta.removed[1] = rowCount - 1;
                }
                for (auto& v : src) v = int16_t(int(rng() % 65536) - 32768);
                src.front() = src.back() = 713;
                src[1] = 32767;
                src[2] = -32768;
                expected = out = src;
                reference(expected.data() + 1, src.data() + 1, w, delta, nr, na);
                check(tryApply(out.data() + 1, src.data() + 1, w,
                               nr ? delta.removed : nullptr, nr, na ? delta.added : nullptr, na));
                check(out == expected);
                inverse = out;
                check(tryApply(inverse.data() + 1, inverse.data() + 1, w,
                               delta.added, na, delta.removed, nr));
                check(inverse == src);
                ++trials;
            }
        }
    }
    out = src;
    check(!tryApply(out.data() + 1, src.data() + 1, nullptr, nullptr, MaxRows, nullptr, 1));
    check(!tryApply(out.data() + 1, src.data() + 1, nullptr, nullptr, UINT32_MAX, nullptr, 0));
    check(out == src);
    std::cout << trials << " out-of-place + " << trials
              << " in-place reverse cases, bounds and guards: PASS\n";
    if (argc == 1)
        return 0;

    for (unsigned activeRows : {2048u, rowCount}) {
        std::vector<Delta> deltas(32768);
        for (auto& delta : deltas) {
            for (auto& id : delta.removed) id = rng() % activeRows;
            for (auto& id : delta.added) id = rng() % activeRows;
        }
        for (unsigned count : {2u, 6u, 16u}) {
            using Kernel = decltype(&tiled);
            const auto run = [&](Kernel kernel) {
                out = src;
                uint64_t checksum = 0;
                auto start = std::chrono::steady_clock::now();
                for (std::size_t i = 0; i < deltas.size(); ++i) {
                    kernel(out.data() + 1, out.data() + 1, w, deltas[i], count / 2, count / 2);
                    checksum += uint16_t(out[1 + i % Width]);
                }
                auto elapsed = std::chrono::steady_clock::now() - start;
                return std::pair{std::chrono::duration<double, std::nano>(elapsed).count()
                                   / double(deltas.size()), checksum};
            };
            std::array<double, 9> original{}, candidate{};
            for (unsigned round = 0; round < original.size(); ++round) {
                auto first = run(round % 2 == 0 ? rowWise : tiled);
                auto second = run(round % 2 == 0 ? tiled : rowWise);
                check(first.second == second.second);
                original[round] = (round % 2 == 0 ? first : second).first;
                candidate[round] = (round % 2 == 0 ? second : first).first;
            }
            std::sort(original.begin(), original.end());
            std::sort(candidate.begin(), candidate.end());
            std::cout << activeRows << " active rows, " << count << " rows/call: row-wise "
                      << original[4] << " ns, tiled " << candidate[4] << " ns\n";
        }
    }
}
