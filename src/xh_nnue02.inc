// Included inside XH's anonymous namespace, after the endian helpers.
// Experiment format: fixed 128-byte header, LE, no padding in packed parameters.
struct Head02 {
    std::array<int32_t, 65> bias{};
    std::array<int8_t, 18560> w{};
#if (defined(__AVX2__) || (defined(__ARM_NEON) && defined(__ARM_FEATURE_DOTPROD))) \
    && !defined(XH02_FORCE_SCALAR)
    // 4 consecutive inputs, with one block of four weights per output lane.
    alignas(32) std::array<int8_t, 16384> packed{};
#if defined(__AVX2__)
    alignas(32) std::array<int8_t, 2048> packedSecond{};
#endif
#endif
};
struct Net02 {
    int blocks = 0;
    std::array<int16_t, 512> bias{};
    std::vector<int8_t> psq;
    std::vector<int8_t> threat;
    std::array<Head02, 8> head{};
};
Net02 g_net02;
uint64_t netGeneration=0;
constexpr uint32_t kRule02 = 0x58480101, kFeature02 = 0x4b364801, kArch02 = 0x32325231;
int8_t signedByte(uint8_t x) { return int8_t(x < 128 ? int(x) : int(x) - 256); }

bool decode02(const std::vector<uint8_t>& d, std::string& err) {
    const auto error = [&](const char* msg) { err = msg; return false; };
    if (d.size() < 128) return error("XHNNUE02 short header");
    const auto field = [&](int n) { return readU32LE(d.data() + 8 + 4*n); };
    const auto blocks = field(3);
    const bool ft = std::memcmp(d.data(),"XHNNUE04",8)==0;
    const uint32_t threatDim=ft?FTSchema::dimension:0;
    if(ft && (blocks!=4 || std::memcmp(d.data()+80,FTSchema::digest,32)))
        return error("XHNNUE04 incompatible FullThreats SHA-256");
    if (field(0) != 1 || field(1) != 128 || field(2) != 108
        || (blocks != 1 && blocks != 4) || field(4) != blocks*6750+threatDim || field(5) != 512
        || field(6) != 32 || field(7) != 32 || field(8) != 8 || field(9) != 255
        || field(10) != 6 || field(11) != 600 || field(12) != kRule02
        || field(13) != kFeature02 || field(14) != kArch02 || field(15) != (ft?0x46544831u:0u))
        return error("XHNNUE02 incompatible architecture, feature schema or rule family");
    if (d.size() != 128u + 1024u + field(4)*512u + 8u*(65u*4u+18560u)
        || d.size() != 128u + field(16))
        return error("XHNNUE02 invalid size");
    for (unsigned i = ft?112:80; i < 128; ++i)
        if (d[i]) return error("XHNNUE02 nonzero reserved header");
    uint32_t hash = 0x811c9dc5u;
    for (size_t i = 128; i < d.size(); ++i) { hash ^= d[i]; hash *= 0x01000193u; }
    if (hash != field(17)) return error("XHNNUE02 checksum mismatch");

    Net02 tmp;
    tmp.blocks = int(blocks);
    auto p = d.data() + 128;
    for (auto& b : tmp.bias) {
        b = readI16LE(p); p += 2;
        // <=40 active pieces, int8 rows. Bound every intermediate by design.
        if (b < -20000 || b > 20000) return error("XHNNUE02 FT bias overflow risk");
    }
    tmp.psq.resize(blocks*6750u*512u);
    for (auto& w : tmp.psq) w = signedByte(*p++);
    tmp.threat.resize(size_t(threatDim)*512);
    for(auto& w:tmp.threat)w=signedByte(*p++);
    for (auto& head : tmp.head) {
        for (auto& b : head.bias) {
            b = readI32LE(p); p += 4;
            if (b < -10000000 || b > 10000000) return error("XHNNUE02 head bias overflow risk");
        }
        for (auto& w : head.w) w = signedByte(*p++);
#if (defined(__AVX2__) || (defined(__ARM_NEON) && defined(__ARM_FEATURE_DOTPROD))) \
    && !defined(XH02_FORCE_SCALAR)
        for (int g = 0; g < 128; ++g)
            for (int j = 0; j < 32; ++j)
                std::memcpy(head.packed.data()+g*128+j*4, head.w.data()+j*512+g*4, 4);
#if defined(__AVX2__)
        for (int g = 0; g < 16; ++g)
            for (int j = 0; j < 32; ++j)
                std::memcpy(head.packedSecond.data() + g*128 + j*4,
                            head.w.data() + 16384 + j*64 + g*4, 4);
#endif
#endif
    }
    g_net02 = std::move(tmp);
    ++netGeneration;
    g_net = Net{};
    err.clear();
    return true;
}

void addRow02(int16_t* a, const int8_t* w, int sign) {
#if defined(__AVX2__) && !defined(XH02_FORCE_SCALAR)
    for (int i = 0; i < 512; i += 16) {
        const auto old = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a+i));
        const auto v = _mm256_cvtepi8_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(w+i)));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(a+i),
                          sign > 0 ? _mm256_add_epi16(old,v) : _mm256_sub_epi16(old,v));
    }
#elif defined(__ARM_NEON) && !defined(XH02_FORCE_SCALAR)
    for (int i = 0; i < 512; i += 8) {
        const auto old = vld1q_s16(a+i);
        const auto v = vmovl_s8(vld1_s8(w+i));
        vst1q_s16(a+i,sign > 0 ? vaddq_s16(old,v) : vsubq_s16(old,v));
    }
#else
    for (int i = 0; i < 512; ++i) a[i] = int16_t(a[i] + sign * w[i]);
#endif
}

// Apply a batch of signed int8 rows, loading and storing each accumulator
// lane once. src may alias dst for an in-place threat update.
template<int FixedRemoved = -1, int FixedAdded = -1>
void applyRows02(int16_t* dst, const int16_t* src, const int8_t* weights,
                 const uint32_t* removed, unsigned removedCount,
                 const uint32_t* added, unsigned addedCount) {
    const unsigned nr = FixedRemoved >= 0 ? unsigned(FixedRemoved) : removedCount;
    const unsigned na = FixedAdded >= 0 ? unsigned(FixedAdded) : addedCount;
    if (!(nr || na)) {
        if (dst != src)
            std::copy_n(src, kAccDim, dst);
        return;
    }
#if defined(__AVX512BW__) && !defined(XH02_FORCE_SCALAR)
    constexpr int Lanes = 32;
    constexpr int Vectors = 8;
    for (int i = 0; i < kAccDim; i += Lanes * Vectors) {
        __m512i sums[Vectors];
        for (int k = 0; k < Vectors; ++k)
            sums[k] = _mm512_loadu_si512(src + i + Lanes*k);
        for (unsigned j = 0; j < nr; ++j) {
            const auto* row = weights + size_t(removed[j]) * kAccDim + i;
            for (int k = 0; k < Vectors; ++k)
                sums[k] = _mm512_sub_epi16(sums[k], _mm512_cvtepi8_epi16(
                  _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + Lanes*k))));
        }
        for (unsigned j = 0; j < na; ++j) {
            const auto* row = weights + size_t(added[j]) * kAccDim + i;
            for (int k = 0; k < Vectors; ++k)
                sums[k] = _mm512_add_epi16(sums[k], _mm512_cvtepi8_epi16(
                  _mm256_loadu_si256(reinterpret_cast<const __m256i*>(row + Lanes*k))));
        }
        for (int k = 0; k < Vectors; ++k)
            _mm512_storeu_si512(dst + i + Lanes*k, sums[k]);
    }
#elif defined(__AVX2__) && !defined(XH02_FORCE_SCALAR)
    for (int i = 0; i < kAccDim; i += 64) {
        __m256i a[4];
        for (int k = 0; k < 4; ++k)
            a[k] = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i + 16 * k));
        for (unsigned j = 0; j < nr; ++j) {
            const auto* row = weights + size_t(removed[j]) * kAccDim + i;
            for (int k = 0; k < 4; ++k)
                a[k] = _mm256_sub_epi16(a[k], _mm256_cvtepi8_epi16(
                  _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + 16 * k))));
        }
        for (unsigned j = 0; j < na; ++j) {
            const auto* row = weights + size_t(added[j]) * kAccDim + i;
            for (int k = 0; k < 4; ++k)
                a[k] = _mm256_add_epi16(a[k], _mm256_cvtepi8_epi16(
                  _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + 16 * k))));
        }
        for (int k = 0; k < 4; ++k)
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst + i + 16 * k), a[k]);
    }
#elif defined(__aarch64__) && defined(__ARM_NEON) && !defined(XH02_FORCE_SCALAR)
    for (int i = 0; i < kAccDim; i += 64) {
        int16x8_t a[8];
        for (int k = 0; k < 8; ++k)
            a[k] = vld1q_s16(src + i + 8 * k);
        for (unsigned j = 0; j < nr; ++j) {
            const auto* row = weights + size_t(removed[j]) * kAccDim + i;
            for (int k = 0; k < 4; ++k) {
                const auto w = vld1q_s8(row + 16 * k);
                a[2*k] = vsubw_s8(a[2*k], vget_low_s8(w));
                a[2*k+1] = vsubw_high_s8(a[2*k+1], w);
            }
        }
        for (unsigned j = 0; j < na; ++j) {
            const auto* row = weights + size_t(added[j]) * kAccDim + i;
            for (int k = 0; k < 4; ++k) {
                const auto w = vld1q_s8(row + 16 * k);
                a[2*k] = vaddw_s8(a[2*k], vget_low_s8(w));
                a[2*k+1] = vaddw_high_s8(a[2*k+1], w);
            }
        }
        for (int k = 0; k < 8; ++k)
            vst1q_s16(dst + i + 8 * k, a[k]);
    }
#else
    if (dst != src)
        std::copy_n(src, kAccDim, dst);
    for (unsigned j = 0; j < nr; ++j)
        addRow02(dst, weights + size_t(removed[j]) * kAccDim, -1);
    for (unsigned j = 0; j < na; ++j)
        addRow02(dst, weights + size_t(added[j]) * kAccDim, 1);
#endif
}

int dot02(const uint8_t* a, const int8_t* w, int n) {
#if defined(__AVX2__) && !defined(XH02_FORCE_SCALAR)
    auto sum = _mm256_setzero_si256();
    const auto ones = _mm256_set1_epi16(1);
    for (int i = 0; i < n; i += 32) {
        const auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a+i));
        const auto y = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(w+i));
        // Inputs <=127, each adjacent pair fits signed i16 even at full range.
        sum = _mm256_add_epi32(sum, _mm256_madd_epi16(_mm256_maddubs_epi16(x,y),ones));
    }
    int32_t v[8]; _mm256_storeu_si256(reinterpret_cast<__m256i*>(v),sum);
    int s = 0; for (int x : v) s += x; return s;
#elif defined(__ARM_NEON) && !defined(XH02_FORCE_SCALAR)
    auto sum = vdupq_n_s32(0);
    for (int i = 0; i < n; i += 16) {
        const auto x = vreinterpretq_s8_u8(vld1q_u8(a+i));
        const auto y = vld1q_s8(w+i);
#if defined(__ARM_FEATURE_DOTPROD)
        sum = vdotq_s32(sum,x,y);
#else
        sum = vpadalq_s16(sum,vmull_s8(vget_low_s8(x),vget_low_s8(y)));
        sum = vpadalq_s16(sum,vmull_s8(vget_high_s8(x),vget_high_s8(y)));
#endif
    }
    int32_t v[4]; vst1q_s32(v,sum); return v[0]+v[1]+v[2]+v[3];
#else
    int s = 0; for (int i = 0; i < n; ++i) s += a[i]*w[i]; return s;
#endif
}

#if defined(__AVX2__) && !defined(XH02_FORCE_SCALAR)
template<int Groups, bool Sparse>
void affine02(const int32_t* bias, const int8_t* weights, const uint8_t* input, int* out) {
#if defined(__AVX512VNNI__)
    auto a0 = _mm512_loadu_si512(bias);
    auto a1 = _mm512_loadu_si512(bias + 16);
    for (int i = 0; i < Groups; ++i) {
        int32_t x;
        std::memcpy(&x, input + i*4, 4);
        if constexpr (Sparse)
            if (!x) continue;
        const auto v = _mm512_set1_epi32(x);
        const auto* w = weights + i*128;
        a0 = _mm512_dpbusd_epi32(a0, v, _mm512_loadu_si512(w));
        a1 = _mm512_dpbusd_epi32(a1, v, _mm512_loadu_si512(w + 64));
    }
    _mm512_storeu_si512(out, a0);
    _mm512_storeu_si512(out + 16, a1);
#else
    auto a0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(bias));
    auto a1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(bias+8));
    auto a2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(bias+16));
    auto a3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(bias+24));
    const auto dot = [](__m256i sum, __m256i x, __m256i w) {
#if defined(__AVXVNNI__)
        return _mm256_dpbusd_avx_epi32(sum, x, w);
#else
        const auto ones = _mm256_set1_epi16(1);
        return _mm256_add_epi32(sum, _mm256_madd_epi16(_mm256_maddubs_epi16(x, w), ones));
#endif
    };
    for (int i = 0; i < Groups; ++i) {
        int32_t x;
        std::memcpy(&x,input+i*4,4);
        if constexpr (Sparse)
            if (!x) continue;
        const auto v = _mm256_set1_epi32(x);
        const auto* w = reinterpret_cast<const __m256i*>(weights + i*128);
        a0 = dot(a0, v, _mm256_load_si256(w + 0));
        a1 = dot(a1, v, _mm256_load_si256(w + 1));
        a2 = dot(a2, v, _mm256_load_si256(w + 2));
        a3 = dot(a3, v, _mm256_load_si256(w + 3));
    }
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out),a0);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out+8),a1);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out+16),a2);
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(out+24),a3);
#endif
}

// Clamp before squaring: at 128 << Shift both activation outputs already
// saturate. The clamped square fits in signed 32 bits for Shift = 6 or 7.
template<int Shift>
void activates02(const int* input, uint8_t* output) {
    const auto zero = _mm256_setzero_si256();
    const auto limit = _mm256_set1_epi32(128 << Shift);
    const auto pack = [](__m256i a, __m256i b, __m256i c, __m256i d) {
        const auto words = _mm256_packs_epi16(_mm256_packs_epi32(a, b),
                                              _mm256_packs_epi32(c, d));
        return _mm256_permutevar8x32_epi32(words, _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7));
    };
    __m256i quadratic[4], linear[4];
    for (int i = 0; i < 4; ++i) {
        const auto x = _mm256_min_epi32(limit, _mm256_max_epi32(zero,
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(input + 8*i))));
        quadratic[i] = _mm256_srli_epi32(_mm256_mullo_epi32(x, x), 2*Shift + 7);
        linear[i] = _mm256_srli_epi32(x, Shift);
    }
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(output),
                        pack(quadratic[0], quadratic[1], quadratic[2], quadratic[3]));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(output + 32),
                        pack(linear[0], linear[1], linear[2], linear[3]));
}
#endif

void first02(const Head02& h, const uint8_t input[512], int out[32]) {
#if defined(__AVX2__) && !defined(XH02_FORCE_SCALAR)
    affine02<128, true>(h.bias.data(), h.packed.data(), input, out);
#elif defined(__ARM_NEON) && defined(__ARM_FEATURE_DOTPROD) && !defined(XH02_FORCE_SCALAR)
    int32x4_t sum[8];
    for (int k = 0; k < 8; ++k)
        sum[k] = vld1q_s32(h.bias.data() + 4 * k);
    for (int i = 0; i < 128; ++i) {
        int32_t x;
        std::memcpy(&x, input + 4 * i, 4);
        if (!x)
            continue;
        const auto v = vreinterpretq_s8_s32(vdupq_n_s32(x));
        const auto* w = h.packed.data() + i * 128;
        for (int k = 0; k < 8; ++k)
            sum[k] = vdotq_s32(sum[k], v, vld1q_s8(w + 16 * k));
    }
    for (int k = 0; k < 8; ++k)
        vst1q_s32(out + 4 * k, sum[k]);
#else
    for (int j = 0; j < 32; ++j)
        out[j] = h.bias[j] + dot02(input,h.w.data()+j*512,512);
#endif
}

// Saturated i16 addition followed by [0,255] clipping is exactly equivalent
// to widening both sums before clipping. 255*255 fits unsigned i16, and the
// logical right shift produces the original floor division by 512.
template<bool Threats>
void transform02(const Accumulator& acc, int me, uint8_t* input) {
    for (int t = 0; t < 2; ++t) {
        const auto* a = acc.acc[me ^ t];
        const auto* b = acc.threat[me ^ t];
#if defined(__AVX2__) && !defined(XH02_FORCE_SCALAR)
        const auto zero = _mm256_setzero_si256();
        const auto max = _mm256_set1_epi16(255);
        const auto product = [&](int j) {
            auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + j));
            auto y = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(a + j + 256));
            if constexpr (Threats) {
                x = _mm256_adds_epi16(x, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b+j)));
                y = _mm256_adds_epi16(y, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(b+j+256)));
            }
            x = _mm256_min_epi16(max, _mm256_max_epi16(zero, x));
            y = _mm256_min_epi16(max, _mm256_max_epi16(zero, y));
            return _mm256_srli_epi16(_mm256_mullo_epi16(x, y), 9);
        };
        for (int j = 0; j < 256; j += 32) {
            const auto packed = _mm256_packus_epi16(product(j), product(j + 16));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(input + 256*t + j),
                                _mm256_permute4x64_epi64(packed, 0xd8));
        }
#elif defined(__ARM_NEON) && !defined(XH02_FORCE_SCALAR)
        const auto product = [&](int j) {
            auto x = vld1q_s16(a + j), y = vld1q_s16(a + j + 256);
            if constexpr (Threats) {
                x = vqaddq_s16(x, vld1q_s16(b + j));
                y = vqaddq_s16(y, vld1q_s16(b + j + 256));
            }
            const auto prod = vmull_u8(vqmovun_s16(x), vqmovun_s16(y));
            return vshrn_n_u16(prod, 8);
        };
        for (int j = 0; j < 256; j += 16)
            vst1q_u8(input + 256*t + j,
                     vshrq_n_u8(vcombine_u8(product(j), product(j + 8)), 1));
#else
        for (int j = 0; j < 256; ++j)
            input[256*t+j] = uint8_t(std::clamp(int(a[j]) + (Threats ? b[j] : 0), 0, 255)
                                    * std::clamp(int(a[j+256]) + (Threats ? b[j+256] : 0), 0, 255)
                                    / 512);
#endif
    }
}

int eval02(const Accumulator& acc, int me, int bucket) {
    const auto& h = g_net02.head[bucket];
    uint8_t input[512], cat[128];
    int fc0[32];
    if (threatEnabled())
        transform02<true>(acc, me, input);
    else
        transform02<false>(acc, me, input);
    first02(h,input,fc0);
#if defined(__AVX2__) && !defined(XH02_FORCE_SCALAR)
    int fc1[32];
    activates02<7>(fc0, cat);
    affine02<16, false>(h.bias.data() + 32, h.packedSecond.data(), cat, fc1);
    activates02<6>(fc1, cat + 64);
#else
    const auto pair = [&](int v, int shift, int off, int j) {
        const int64_t pos = std::max(0,v);
        cat[off+j] = uint8_t(std::min<int64_t>(127,(pos*pos) >> (2*shift+7)));
        cat[off+32+j] = uint8_t(std::min<int64_t>(127,pos >> shift));
    };
    for (int j = 0; j < 32; ++j) pair(fc0[j],7,0,j);
    for (int j = 0; j < 32; ++j)
        pair(h.bias[32+j] + dot02(cat,h.w.data()+16384+j*64,64),6,64,j);
#endif
    const int64_t out = int64_t(h.bias[64]) + dot02(cat,h.w.data()+18432,128) + fc0[30] - fc0[31];
    return int(std::clamp<int64_t>(out * 600 / 16384,-kScoreClamp,kScoreClamp));
}
