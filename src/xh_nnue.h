// xh_nnue.h -- standalone loader/inference for XHNNUE01-format NNUE weights.
//
// Clean-room module: implements the documented XHNNUE01 file format and the
// HalfKP-style architecture (6750 features = 6 king buckets x 1125 slots,
// 512-wide dual-view accumulator, SCReLU, 8 attack buckets, PSQT) so a
// modified JuyanFish can call it. No other engine files are touched.
//
// Board / piece conventions (shared by every function below):
//   square 0..107, sq = rank*9 + file; rank 0 = black extra row (line 12),
//   rank 11 = red extra row (line 1), file 0..8 left-to-right as seen by red.
//   color: 0 = red, 1 = black.  view: 0 = red view, 1 = black view.
//   type: 1 king, 2 advisor, 3 elephant, 4 horse, 5 rook, 6 cannon,
//         7 pawn, 8 stone, 9 guard, 10 blade.
//   board[108] encoding for refresh()/attackCounts():
//         sign = color (+red, -black), abs = type, 0 = empty.
//
// Threading: call load() once before searching; afterwards the weights are
// read-only and feature()/refresh()/addFeature()/evaluate() may be called
// concurrently on distinct Accumulators. load() itself is not thread-safe.

#ifndef XH_NNUE_H
#define XH_NNUE_H

#include <cstdint>
#include <string>
#include <vector>

namespace XH {

inline constexpr int kNumFeatures = 6750;   // 6 king buckets * 1125 slots
inline constexpr int kAccDim      = 512;
inline constexpr int kNumBuckets  = 8;
inline constexpr int kBoardSize   = 108;    // 12 ranks * 9 files
inline constexpr int kScoreClamp  = 28524;

// Dual-view accumulator. acc[view] already includes the FT bias;
// psqt[view][bucket] is the raw PSQT sum for that view/bucket.
struct Accumulator {
    int16_t acc[2][kAccDim];
    int     psqt[2][kNumBuckets];
    uint8_t plane[2];
    int16_t threat[2][kAccDim]; // independent, zero-biased FullThreats sum
};

// Load and validate an XHNNUE01 weight file: exact length, magic "XHNNUE01",
// version 1..2, architecture fields (6750/512/8, QA=255, QB=64, scale=400,
// PSQT buckets=8), zero reserved header bytes, FNV-1a32 checksum over the
// payload. On failure returns false, sets err, and leaves any previously
// loaded network untouched.
bool load(const std::string& path, std::string& err);
// Load the network (zstd-compressed) embedded in the binary, if this build has one.
bool loadEmbedded(std::string& err);
bool decodeBuffer(std::vector<uint8_t>& d, std::string& err);

// True after a successful load().
bool loaded();
bool threatEnabled();
uint32_t threatDimension();
uint32_t threatIndex(int view, bool mirror, int a, int from, int b, int to);
void threatRows(int16_t* acc, const uint32_t* removed, unsigned nr,
                const uint32_t* added, unsigned na, const int16_t* source = nullptr);

int blockCount(); // 0 legacy/unloaded; 1 or 4 for XHNNUE02
int blockFor(bool rook, bool knightOrCannon);
bool supportedBoard(const int8_t board[kBoardSize]);
void addFeatureView(Accumulator&, int view, int pieceColor, int type, int square,
                    int kingSquare, int sign);

// Feature index (0..6749) of one piece in one view, or -1 if the piece has
// no slot in that view (own king, or a square outside the type's domain) or
// any argument is out of range.
//   view       0 = red view, 1 = black view
//   pieceColor 0 = red, 1 = black
//   type       1..10 (see header comment)
//   square     0..107, absolute board square
//   kingSquare absolute square of the *view side's* king
// Normalization: black view rotates squares (107-sq); if the view king is on
// the right half of the palace (view file > 4) files are mirrored.
// kingBucket = 2*(kingViewRank-8) + (kingViewFile==4), kingViewRank in 8..10.
int feature(int view, int pieceColor, int type, int square, int kingSquare);

// Attack-bucket weight of a piece type: horse 2, rook 4, cannon 2, pawn 1,
// stone 2, blade 3, everything else 0.
int attackWeight(int type);

// Sum attack weights (atkW) and count attacking pieces (atkC, weight > 0)
// over both colors. Either output pointer may be nullptr.
void attackCounts(const int8_t board[kBoardSize], int* atkW, int* atkC);
void attackCounts(const int8_t board[kBoardSize], int& atkW, int& atkC);

// Output bucket from attack totals:
//   atkW <= 5 -> 0; atkW <= 11 -> 1; atkC <= 11 -> 2;
//   otherwise min(7, (atkC-2)/5).
int bucketFor(int atkW, int atkC);

// Full recompute of both views from board[] (kings are located on the board;
// a view whose king is missing gets bias-only acc and zero PSQT).
// If no network is loaded, acc/psqt are zeroed.
void refresh(Accumulator& acc, const int8_t board[kBoardSize], bool useCache = true);

// Full recompute of a single view (0 red, 1 black); the other view is
// left untouched. Useful after a king move changes that view's bucket/mirror.
void refreshView(Accumulator& acc, const int8_t board[kBoardSize], int view,
                 bool useCache = true);

struct FeatureChange {
    int color, type, square;
};
void updateView(Accumulator& dst, const Accumulator& src, int view, int kingSquare,
                const FeatureChange* removed, unsigned count, const FeatureChange& added);

// Incremental update: add (sign=+1) or remove (sign=-1) one piece's FT row
// and PSQT row in BOTH views. kingSq[0]/kingSq[1] are the current absolute
// red/black king squares (both are needed: each view buckets by its own
// king). Pieces with no slot in a view are skipped in that view.
//
// Caveat: when a king itself moves, the moving side's view bucket/mirror can
// change for every piece, so addFeature() alone is not enough -- call
// refresh() (or refreshView() for the moving side plus addFeature() for the
// captured/moved pieces in the other view) in that case.
void addFeature(Accumulator& acc, int pieceColor, int type, int square,
                int kingSqRed, int kingSqBlack, int sign);
void addFeature(Accumulator& acc, int pieceColor, int type, int square,
                const int kingSq[2], int sign);

// Evaluate from the side-to-move perspective, in centipawns, clamped to
// +/-28524. stmColor: 0 = red to move, 1 = black to move.
//   x     = clip(concat(acc[stm], acc[opp]), 0, 255)
//   s     = sum_i x[i]^2 * outW[bucket][i]           (int64)
//   nnue  = ((s/255) + outBias[bucket]) * 400 / 16320 (truncating division)
//   psqt  = (psqt[stm][bucket] - psqt[opp][bucket]) / 2
//   score = clamp(nnue + psqt, -28524, 28524)
// Returns 0 if no network is loaded.
int evaluate(const Accumulator& acc, int stmColor, int atkW, int atkC);

}  // namespace XH

#endif  // XH_NNUE_H
