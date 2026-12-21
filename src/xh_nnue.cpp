#if defined(__AVX2__)
#include <immintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif
// xh_nnue.cpp -- see xh_nnue.h for the interface and conventions.
//
// Weight-file layout (XHNNUE01): 64-byte header, then payload segments
//   FT weights  int16 [6750][512]   feature-major
//   FT bias     int16 [512]
//   PSQT        int16 [6750][8]     feature-major, 8 buckets per feature
//   out weights int16 [8][1024]     bucket-major, [stm 512 | opp 512]
//   out bias    int32 [8]
// All multi-byte fields are little-endian; they are decoded explicitly so
// the loader does not depend on host endianness or alignment.

#include "xh_nnue.h"
#if defined(XH_AVX2_THREAT_ROWS)
#include "xh_threat_rows_avx2.h"
#endif
#include "external/zstd.h"
#include "xh_threat_schema.h"

#include <algorithm>
#include <cassert>
#include <array>
#include <cstring>
#include <fstream>
#include <utility>
#include <vector>
#include <limits>
#include <memory>

namespace XH {
namespace {

// ---- network weights (read-only after a successful load) ----
struct Net {
    bool loaded = false;
    std::vector<int16_t> ft;                    // [6750][512]
    std::array<int16_t, kAccDim> ftBias{};
    std::vector<int16_t> psqt;                  // [6750][8]
    std::vector<int16_t> outW;                  // [8][1024]
    std::array<int32_t, kNumBuckets> outB{};
};
Net g_net;

constexpr int kSlotsPerBucket = 1125;
constexpr int kAttackWeight[11] = {0, 0, 0, 0, 2, 4, 2, 1, 2, 0, 3};
//                              type:    1  2  3  4  5  6  7  8  9 10

// ---- feature slot table ----
// slotTab[enemy][type][viewSquare] -> 0..1124 or -1, in view coordinates
// (own palace at ranks 8..10, enemy palace at ranks 1..3, own extra row
// rank 11, enemy extra row rank 0). Slots are assigned enemy=0 first, then
// type 1..10, then square 0..107; own pieces take 558 slots, enemy 567.
// Domains: own king not encoded, enemy king 9 palace squares; advisor 5
// palace points; elephant 7 points; horse/rook/cannon/stone all 108;
// pawn 55 (own: ranks 1..5 all files + ranks 6..7 even files; enemy is the
// rotation); guard 5 (extra-row even files, own row 11 / enemy row 0);
// blade 54 (own: ranks 0..5; enemy: ranks 6..11).
struct SlotTable { int16_t v[2][11][kBoardSize]; };

bool inDomain(int enemy, int type, int sq) {
    const int r = sq / 9, f = sq % 9;
    switch (type) {
    case 1:  // king: only the enemy king, palace 3x3
        return enemy && r >= 1 && r <= 3 && f >= 3 && f <= 5;
    case 2: {  // advisor: palace five points
        const int pr = enemy ? 1 : 8;
        return ((r == pr || r == pr + 2) && (f == 3 || f == 5)) ||
               (r == pr + 1 && f == 4);
    }
    case 3:  // elephant: seven points
        if (!enemy)
            return (r == 6 && (f == 2 || f == 6)) ||
                   (r == 8 && (f == 0 || f == 4 || f == 8)) ||
                   (r == 10 && (f == 2 || f == 6));
        return (r == 1 && (f == 2 || f == 6)) ||
               (r == 3 && (f == 0 || f == 4 || f == 8)) ||
               (r == 5 && (f == 2 || f == 6));
    case 4: case 5: case 6: case 8:  // horse / rook / cannon / stone
        return true;
    case 7:  // pawn
        if (!enemy) return (r >= 1 && r <= 5) || ((r == 6 || r == 7) && f % 2 == 0);
        return ((r == 4 || r == 5) && f % 2 == 0) || (r >= 6 && r <= 10);
    case 9:  // guard: extra row, even files
        return enemy ? (r == 0 && f % 2 == 0) : (r == 11 && f % 2 == 0);
    case 10:  // blade: promotion half
        return enemy ? (r >= 6) : (r <= 5);
    default:
        return false;
    }
}

const SlotTable& slotTable() {
    static const SlotTable* table = [] {
        auto* t = new SlotTable();
        for (auto& a : t->v) for (auto& b : a) for (auto& v : b) v = -1;
        int next = 0;
        for (int enemy = 0; enemy < 2; enemy++)
            for (int type = 1; type <= 10; type++)
                for (int sq = 0; sq < kBoardSize; sq++)
                    if (inDomain(enemy, type, sq))
                        t->v[enemy][type][sq] = int16_t(next++);
        // next == 1125 by construction (558 own + 567 enemy).
        return t;
    }();
    return *table;
}

// Add sign * (FT row + PSQT row) of feature `feat` into one view.
void addRow(Accumulator& acc, int view, int feat, int sign) {
    const int16_t* row = &g_net.ft[size_t(feat) * kAccDim];
    int16_t* a = acc.acc[view];
    for (int i = 0; i < kAccDim; i++)
        a[i] = int16_t(a[i] + sign * row[i]);
    const int16_t* pq = &g_net.psqt[size_t(feat) * kNumBuckets];
    for (int k = 0; k < kNumBuckets; k++)
        acc.psqt[view][k] += sign * pq[k];
}

uint32_t readU32LE(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
int16_t readI16LE(const uint8_t* p) {
    return int16_t(uint16_t(p[0]) | (uint16_t(p[1]) << 8));
}
int32_t readI32LE(const uint8_t* p) { return int32_t(readU32LE(p)); }

#include "xh_nnue02.inc"

}  // namespace

// No network is embedded in the public source tree. Release builds may
// embed a weight by defining XH_EMBED_NNUE_ZST to a zstd-compressed
// .nnue file placed next to this source file at build time.
#ifdef XH_EMBED_NNUE_ZST
namespace {
extern "C" const unsigned char xh_embedded_nnue_start[];
extern "C" const unsigned char xh_embedded_nnue_end[];
__asm__(
#if defined(_WIN32)
    ".section .rdata,\"dr\"\n"
#else
    ".section .rodata,\"a\",@progbits\n"
#endif
    ".globl xh_embedded_nnue_start\n"
    ".balign 64\n"
    "xh_embedded_nnue_start:\n"
    ".incbin \"" XH_EMBED_NNUE_ZST "\"\n"
    ".globl xh_embedded_nnue_end\n"
    "xh_embedded_nnue_end:\n"
    ".text\n"
);
}  // namespace

bool loadEmbedded(std::string& err) {
    const size_t compSize = size_t(xh_embedded_nnue_end - xh_embedded_nnue_start);
    const unsigned long long rawSize =
        ZSTD_getFrameContentSize(xh_embedded_nnue_start, compSize);
    if (rawSize == ZSTD_CONTENTSIZE_ERROR || rawSize == ZSTD_CONTENTSIZE_UNKNOWN) {
        err = "embedded network: bad zstd frame";
        return false;
    }
    std::vector<uint8_t> d;
    d.resize(size_t(rawSize));
    const size_t got = ZSTD_decompress(d.data(), d.size(), xh_embedded_nnue_start, compSize);
    if (ZSTD_isError(got) || got != d.size()) {
        err = std::string("embedded network: zstd decompress failed: ")
            + (ZSTD_isError(got) ? ZSTD_getErrorName(got) : "size mismatch");
        return false;
    }
    return decodeBuffer(d, err);
}
#else
bool loadEmbedded(std::string& err) {
    err = "no embedded network in this build; set EvalFile to an XXH weight file";
    return false;
}
#endif

bool load(const std::string& path, std::string& err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) { err = "cannot open " + path; return false; }
    std::vector<uint8_t> d((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    return decodeBuffer(d, err);
}

bool decodeBuffer(std::vector<uint8_t>& d, std::string& err) {

    if (d.size() >= 8 && (std::memcmp(d.data(), "XHNNUE02", 8) == 0 || std::memcmp(d.data(), "XHNNUE04", 8) == 0))
        return decode02(d,err);

    const size_t expect = 64 + size_t(kNumFeatures) * kAccDim * 2 +
                          kAccDim * 2 + size_t(kNumFeatures) * kNumBuckets * 2 +
                          kNumBuckets * 2 * kAccDim * 2 + kNumBuckets * 4;
    if (d.size() != expect) { err = "incorrect network length"; return false; }
    if (std::memcmp(d.data(), "XHNNUE01", 8) != 0) {
        err = "invalid network magic"; return false;
    }
    const uint32_t version = readU32LE(d.data() + 8);
    if (version < 1 || version > 2) {
        err = "unsupported network version"; return false;
    }
    if (readU32LE(d.data() + 12) != uint32_t(kNumFeatures) ||
        readU32LE(d.data() + 16) != uint32_t(kAccDim) ||
        readU32LE(d.data() + 20) != uint32_t(kNumBuckets) ||
        readU32LE(d.data() + 24) != 255 ||   // QA
        readU32LE(d.data() + 28) != 64 ||    // QB
        readU32LE(d.data() + 32) != 400 ||   // output scale
        readU32LE(d.data() + 36) != uint32_t(kNumBuckets)) {  // PSQT buckets
        err = "unsupported network architecture"; return false;
    }
    for (int i = 44; i < 64; i++) {
        if (d[i] != 0) { err = "nonzero reserved header bytes"; return false; }
    }
    uint32_t h = 0x811c9dc5u;  // FNV-1a 32 over payload (offset 64..end)
    for (size_t i = 64; i < d.size(); i++) { h ^= d[i]; h *= 0x01000193u; }
    if (h != readU32LE(d.data() + 40)) {
        err = "network checksum mismatch"; return false;
    }

    // Decode into a temporary net; commit only on full success.
    Net net;
    const uint8_t* p = d.data() + 64;
    auto readI16s = [&p](std::vector<int16_t>& v, size_t n) {
        v.resize(n);
        for (size_t i = 0; i < n; i++) v[i] = readI16LE(p + 2 * i);
        p += 2 * n;
    };
    readI16s(net.ft, size_t(kNumFeatures) * kAccDim);
    for (int i = 0; i < kAccDim; i++) net.ftBias[i] = readI16LE(p + 2 * i);
    p += 2 * kAccDim;
    readI16s(net.psqt, size_t(kNumFeatures) * kNumBuckets);
    readI16s(net.outW, size_t(kNumBuckets) * 2 * kAccDim);
    for (int k = 0; k < kNumBuckets; k++) net.outB[k] = readI32LE(p + 4 * k);
    net.loaded = true;

    g_net = std::move(net);
    g_net02 = Net02{};
    err.clear();
    return true;
}

bool threatEnabled() { return !g_net02.threat.empty(); }
uint32_t threatDimension() { return FTSchema::dimension; }
uint32_t threatIndex(int view,bool mirror,int a,int from,int b,int to) {
    // One ID block per allowed (attacker, origin, target) triple. Block zero
    // represents impossible triples and shares 20 invalid victim entries.
    static const auto table = [] {
        struct Lookup {
            std::array<uint16_t, 20 * 108 * 108> group{};
            std::vector<uint32_t> victim = std::vector<uint32_t>(20, UINT32_MAX);
        };
        auto t = std::make_unique<Lookup>();
        for (uint32_t i = 0; i < FTSchema::dimension; ++i) {
            const auto key = FTSchema::keys[i];
            auto& block = t->group[key / 20];
            if (!block) {
                const auto index = t->victim.size() / 20;
                assert(index <= UINT16_MAX);
                block = static_cast<uint16_t>(index);
                t->victim.resize(t->victim.size() + 20, UINT32_MAX);
            }
            t->victim[20 * block + key % 20] = i;
        }
        return t;
    }();
    static constexpr auto squares = [] {
        std::array<std::array<int, 108>, 4> map{};
        for (int v = 0; v < 2; ++v)
            for (int m = 0; m < 2; ++m)
                for (int s = 0; s < 108; ++s) {
                    const int k = v ? 107 - s : s;
                    map[v * 2 + m][s] = m ? k / 9 * 9 + 8 - k % 9 : k;
                }
        return map;
    }();
    const auto& orient = squares[2 * view + mirror];
    const auto code = [view](int p) { return (std::abs(p) - 1) + 10 * ((p < 0) != view); };
    const auto group = table->group[(code(a) * 108 + orient[from]) * 108 + orient[to]];
    return table->victim[20 * group + code(b)];
}

void threatRows(int16_t* acc, const uint32_t* removed, unsigned nr,
                const uint32_t* added, unsigned na, const int16_t* source) {
    if (!threatEnabled())
        return;
    const auto* w = g_net02.threat.data();
#if defined(__GNUC__) || defined(__clang__)
    if (nr + na > 3) {
        for (unsigned j = 0; j < nr; ++j)
            __builtin_prefetch(w + size_t(removed[j]) * kAccDim, 0, 1);
        for (unsigned j = 0; j < na; ++j)
            __builtin_prefetch(w + size_t(added[j]) * kAccDim, 0, 1);
    }
#endif
    const auto* src = source ? source : acc;
#if defined(XH_AVX2_THREAT_ROWS)
    static_assert(kAccDim == ThreatRowsAVX2::Width);
    // Keep one- and two-row deltas on the existing small-batch path.
    if ((nr + na == 0 || nr + na >= 3)
        && ThreatRowsAVX2::tryApply(acc, src, w, removed, nr, added, na))
        return;
#endif
    applyRows02(acc, src, w, removed, nr, added, na);
}
bool loaded() { return g_net.loaded || g_net02.blocks != 0; }
int blockCount() { return g_net02.blocks; }
int blockFor(bool r, bool nc) { return g_net02.blocks == 4 ? 2*int(r)+int(nc) : 0; }
bool supportedBoard(const int8_t board[kBoardSize]) {
    int king[2] = {-1,-1};
    for (int sq = 0; sq < kBoardSize; ++sq)
        if (std::abs(int(board[sq])) == 1) king[board[sq] > 0 ? 0 : 1] = sq;
    for (int v = 0; v < 2; ++v) {
        const int k = v == 0 ? king[v] : 107-king[v];
        if (king[v] < 0 || k/9 < 8 || k/9 > 10 || k%9 < 3 || k%9 > 5) return false;
        for (int sq = 0; sq < kBoardSize; ++sq) {
            const int p = board[sq], c = p < 0 ? 1 : 0, t = std::abs(p);
            if (p && !(c == v && t == 1) && feature(v,c,t,sq,king[v]) < 0) return false;
        }
    }
    return true;
}
void addFeatureView(Accumulator& a, int v, int c, int t, int sq, int k, int sign) {
    const int i = feature(v,c,t,sq,k);
    if (i < 0 || sign == 0) return;
    if (g_net02.blocks)
        addRow02(a.acc[v],g_net02.psq.data()+(size_t(a.plane[v])*6750+i)*512,sign);
    else if (g_net.loaded) addRow(a,v,i,sign);
}

void updateView(Accumulator& dst, const Accumulator& src, int view, int kingSquare,
                const FeatureChange* removed, unsigned count, const FeatureChange& added) {
    dst.plane[view] = src.plane[view];
    std::copy_n(src.psqt[view], kNumBuckets, dst.psqt[view]);
    if (!g_net02.blocks) {
        std::copy_n(src.acc[view], kAccDim, dst.acc[view]);
        for (unsigned i = 0; i < count; ++i)
            addFeatureView(dst, view, removed[i].color, removed[i].type, removed[i].square,
                           kingSquare, -1);
        addFeatureView(dst, view, added.color, added.type, added.square, kingSquare, 1);
        return;
    }

    uint32_t sub[2];
    unsigned nr = 0;
    for (unsigned i = 0; i < count; ++i) {
        const auto& p = removed[i];
        const int idx = feature(view, p.color, p.type, p.square, kingSquare);
        if (idx >= 0)
            sub[nr++] = idx;
    }
    const int idx = feature(view, added.color, added.type, added.square, kingSquare);
    const uint32_t add = idx;
    const auto* weights = g_net02.psq.data() + size_t(dst.plane[view]) * 6750 * kAccDim;
    if (idx >= 0 && nr == 1)
        applyRows02<1, 1>(dst.acc[view], src.acc[view], weights, sub, nr, &add, 1);
    else if (idx >= 0 && nr == 2)
        applyRows02<2, 1>(dst.acc[view], src.acc[view], weights, sub, nr, &add, 1);
    else
        applyRows02(dst.acc[view], src.acc[view], weights, sub, nr, &add, idx >= 0);
}

int feature(int view, int pieceColor, int type, int square, int kingSquare) {
    if ((view != 0 && view != 1) || (pieceColor != 0 && pieceColor != 1) ||
        type < 1 || type > 10 || square < 0 || square >= kBoardSize ||
        kingSquare < 0 || kingSquare >= kBoardSize)
        return -1;

    int vsq  = view == 0 ? square : (kBoardSize - 1 - square);
    int vksq = view == 0 ? kingSquare : (kBoardSize - 1 - kingSquare);
    int kf = vksq % 9;
    const int kr = vksq / 9;
    if (kr < 8 || kr > 10 || kf < 3 || kf > 5) return -1;  // king outside palace
    if (kf > 4) {  // king on right half of palace: mirror files
        vsq = (vsq / 9) * 9 + (8 - vsq % 9);
        kf = 8 - kf;
    }
    const int kingBucket = 2 * (kr - 8) + (kf == 4 ? 1 : 0);
    const int enemy = (pieceColor != view) ? 1 : 0;
    const int slot = slotTable().v[enemy][type][vsq];
    if (slot < 0) return -1;
    return kingBucket * kSlotsPerBucket + slot;
}

int attackWeight(int type) {
    return (type >= 1 && type <= 10) ? kAttackWeight[type] : 0;
}

void attackCounts(const int8_t board[kBoardSize], int* atkW, int* atkC) {
    int w = 0, c = 0;
    for (int sq = 0; sq < kBoardSize; sq++) {
        const int p = board[sq];
        if (!p) continue;
        const int aw = attackWeight(p < 0 ? -p : p);
        w += aw;
        if (aw > 0) c++;
    }
    if (atkW) *atkW = w;
    if (atkC) *atkC = c;
}

void attackCounts(const int8_t board[kBoardSize], int& atkW, int& atkC) {
    attackCounts(board, &atkW, &atkC);
}

int bucketFor(int /*atkW*/, int totalPieces) {
    // Pure total-piece-count buckets (2026-12-19): bucket=clamp((C-3)/5,0,7),
    // C = popcount(pieces()) incl. both kings. Matches teacher8 training.
    int b = (totalPieces - 3) / 5;
    return b < 0 ? 0 : (b > 7 ? 7 : b);
}

void refreshView(Accumulator& acc, const int8_t board[kBoardSize], int view, bool useCache) {
    if (view != 0 && view != 1) return;
    for (int i = 0; i < kAccDim; i++)
        acc.acc[view][i] = g_net.loaded ? g_net.ftBias[i] : int16_t(0);
    for (int k = 0; k < kNumBuckets; k++) acc.psqt[view][k] = 0;
    acc.plane[view] = 0;
    if (!loaded()) return;
    if (g_net02.blocks) {
        bool r = false, nc = false;
        for (int sq = 0; sq < kBoardSize; ++sq) {
            int t = board[sq] * (view == 0 ? 1 : -1);
            r |= t == 5;
            nc |= t == 4 || t == 6;
        }
        acc.plane[view] = uint8_t(blockFor(r,nc));
        std::copy(g_net02.bias.begin(),g_net02.bias.end(),acc.acc[view]);
    }
    int kingSq = -1;
    for (int sq = 0; sq < kBoardSize; sq++) {
        const int p = board[sq];
        if ((view == 0 && p == 1) || (view == 1 && p == -1)) kingSq = sq;
    }
    if (kingSq < 0) return;  // no king: bias-only view
    if (g_net02.blocks && useCache) {
        struct Entry {
            uint64_t generation=0;
            int8_t board[108]{};
            int16_t acc[512]{};
        };
        static thread_local Entry cache[2][4][9];
        const int k=view?107-kingSq:kingSq;
        if(k/9>=8 && k/9<=10 && k%9>=3 && k%9<=5) {
            auto& e=cache[view][acc.plane[view]][(k/9-8)*3+k%9-3];
            if(e.generation!=netGeneration) {
                e.generation=netGeneration;
                std::fill_n(e.board,108,0);
                std::copy(g_net02.bias.begin(),g_net02.bias.end(),e.acc);
            }
            uint32_t removed[108], added[108];
            unsigned nr = 0, na = 0;
            for (int sq = 0; sq < 108; ++sq)
                if (e.board[sq] != board[sq]) {
                    const int old = e.board[sq], now = board[sq];
                    const int sub = feature(view, old < 0, std::abs(old), sq, kingSq);
                    const int add = feature(view, now < 0, std::abs(now), sq, kingSq);
                    if (sub >= 0)
                        removed[nr++] = sub;
                    if (add >= 0)
                        added[na++] = add;
                    e.board[sq] = int8_t(now);
                }
            const auto* weights =
              g_net02.psq.data() + size_t(acc.plane[view]) * 6750 * kAccDim;
            applyRows02(acc.acc[view], e.acc, weights, removed, nr, added, na);
            std::copy_n(acc.acc[view], kAccDim, e.acc);
            return;
        }
    }

    for (int sq = 0; sq < kBoardSize; sq++) {
        const int p = board[sq];
        if (!p) continue;
        addFeatureView(acc,view,p < 0 ? 1 : 0,std::abs(p),sq,kingSq,1);
    }
}

void refresh(Accumulator& acc, const int8_t board[kBoardSize], bool useCache) {
    std::memset(acc.threat,0,sizeof acc.threat);
    refreshView(acc, board, 0, useCache);
    refreshView(acc, board, 1, useCache);
}

void addFeature(Accumulator& acc, int pieceColor, int type, int square,
                const int kingSq[2], int sign) {
    if (!loaded() || sign == 0) return;
    for (int view = 0; view < 2; view++)
        addFeatureView(acc,view,pieceColor,type,square,kingSq[view],sign);
}

void addFeature(Accumulator& acc, int pieceColor, int type, int square,
                int kingSqRed, int kingSqBlack, int sign) {
    const int kingSq[2] = {kingSqRed, kingSqBlack};
    addFeature(acc, pieceColor, type, square, kingSq, sign);
}

int evaluate(const Accumulator& acc, int stmColor, int atkW, int atkC) {
    if (!loaded()) return 0;
    if (g_net02.blocks) return eval02(acc,stmColor != 0,bucketFor(atkW,atkC));
    const int me = (stmColor == 0) ? 0 : 1;
    const int op = 1 - me;
    const int bucket = bucketFor(atkW, atkC);
    const int16_t* w = &g_net.outW[size_t(bucket) * 2 * kAccDim];

    int64_t sum = 0;
    for (int i = 0; i < kAccDim; i++) {
        const int x = std::clamp<int>(acc.acc[me][i], 0, 255);
        sum += int64_t(x) * x * w[i];
    }
    for (int i = 0; i < kAccDim; i++) {
        const int x = std::clamp<int>(acc.acc[op][i], 0, 255);
        sum += int64_t(x) * x * w[kAccDim + i];
    }
    const int64_t nnue = ((sum / 255) + g_net.outB[bucket]) * 400 / 16320;
    const int64_t psqt = (int64_t(acc.psqt[me][bucket]) - acc.psqt[op][bucket]) / 2;
    return int(std::clamp<int64_t>(nnue + psqt, -kScoreClamp, kScoreClamp));
}

}  // namespace XH

#ifdef XH_NNUE_TEST
// Small standalone test: load the local test blob, build the start position,
// print evaluate(red to move) / bucket / atkW / atkC, and sanity-check that
// incremental addFeature() matches a full refresh().
//   g++ -O2 -std=c++17 -DXH_NNUE_TEST xh_nnue.cpp -o xh_nnue_test
//   ./xh_nnue_test [path-to-embedded.nnue]   (default: test/embedded.nnue)
#include <cctype>
#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
    const char* candidates[] = {"test/embedded.nnue", "../../test/embedded.nnue",
                                "../test/embedded.nnue", "embedded.nnue"};
    std::string path, err;
    bool ok = false;
    if (argc > 1) {
        path = argv[1];
        ok = XH::load(path, err);
    } else {
        for (const char* c : candidates) {
            if (XH::load(c, err)) { path = c; ok = true; break; }
        }
    }
    if (!ok) {
        std::printf("load failed: %s\n", err.c_str());
        return 1;
    }
    std::printf("loaded %s\n", path.c_str());

    // Start position. Letters: k a e h r c p s g b -> types 1..10,
    // uppercase = red (+), lowercase = black (-).
    const char* fen =
        "g1s3s1g/rheakaehr/9/1c5c1/p1p1p1p1p/9/9/"
        "P1P1P1P1P/1C5C1/9/RHEAKAEHR/G1S3S1G";
    const char* letters = " kaehrcpsgb";
    int8_t board[108] = {};
    int rank = 0, file = 0;
    for (const char* s = fen; *s; s++) {
        if (*s == '/') { rank++; file = 0; continue; }
        if (*s >= '1' && *s <= '9') { file += *s - '0'; continue; }
        const char* hit = std::strchr(letters, std::tolower((unsigned char)*s));
        if (!hit || hit == letters || rank > 11 || file > 8) {
            std::printf("bad FEN at '%c'\n", *s);
            return 1;
        }
        const int type = int(hit - letters);
        board[rank * 9 + file] = int8_t(std::isupper((unsigned char)*s) ? type : -type);
        file++;
    }

    XH::Accumulator acc;
    XH::refresh(acc, board);
    int atkW = 0, atkC = 0;
    XH::attackCounts(board, atkW, atkC);
    std::printf("atkW=%d atkC=%d bucket=%d\n", atkW, atkC, XH::bucketFor(atkW, atkC));
    std::printf("evaluate(red to move)=%d cp\n", XH::evaluate(acc, 0, atkW, atkC));
    std::printf("evaluate(black to move)=%d cp\n", XH::evaluate(acc, 1, atkW, atkC));

    // Incremental check: remove the red rook at rank10/file0 (sq 90) and add
    // it at rank9/file0 (sq 81) via addFeature, compare against refresh().
    int kingSq[2] = {-1, -1};
    for (int sq = 0; sq < 108; sq++) {
        if (board[sq] == 1) kingSq[0] = sq;
        if (board[sq] == -1) kingSq[1] = sq;
    }
    XH::Accumulator inc = acc;
    XH::addFeature(inc, 0, 5, 90, kingSq, -1);
    XH::addFeature(inc, 0, 5, 81, kingSq, +1);
    int8_t board2[108];
    std::memcpy(board2, board, sizeof board);
    board2[90] = 0;
    board2[81] = 5;
    XH::Accumulator ref;
    XH::refresh(ref, board2);
    const bool same = std::memcmp(&inc, &ref, sizeof inc) == 0;
    std::printf("incremental vs refresh: %s (eval after rook move, red=%d cp)\n",
                same ? "MATCH" : "MISMATCH", XH::evaluate(ref, 0, atkW, atkC));
    return same ? 0 : 1;
}
#endif  // XH_NNUE_TEST
