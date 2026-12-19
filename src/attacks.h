/*
  Stockfish, a UCI chess playing engine derived from Glaurung 2.1
  Copyright (C) 2004-2026 The Stockfish developers (see AUTHORS file)

  Stockfish is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  Stockfish is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef ATTACKS_H_INCLUDED
#define ATTACKS_H_INCLUDED

#include <array>
#include <cstdlib>
#include <cassert>
#include <initializer_list>
#include <utility>

#include "bitboard.h"
#include "misc.h"
#include "types.h"

namespace Stockfish::Attacks {

#ifdef USE_PEXT
    #define IF_NOT_PEXT(...)
using MagicMask = u32;
#else
    #define IF_NOT_PEXT(...) __VA_ARGS__
using MagicMask = Bitboard;
#endif

// Magic holds all magic bitboards relevant data for a single square
struct Magic {
    Bitboard   mask;
    MagicMask* attacks;
    unsigned   shift;
#ifdef USE_PEXT
    Bitboard pseudoAttacks;
#else
    Bitboard magic;
#endif

    // Compute the attack's index using the 'magic bitboards' approach
    unsigned index(Bitboard occupied) const {

#ifdef USE_PEXT
        return unsigned(pext(occupied, mask, shift));
#else
        return unsigned(((occupied & mask) * magic) >> shift);
#endif
    }

    Bitboard attack_bb(Bitboard occupied) const {
#ifdef USE_PEXT
        return pdep(attacks[index(occupied)], pseudoAttacks);
#else
        return attacks[index(occupied)];
#endif
    }
};

const Magic& magic(Square s, PieceType pt);

using SquareBB     = std::array<Bitboard, SQUARE_NB>;
using SquarePairBB = std::array<SquareBB, SQUARE_NB>;

extern const SquarePairBB LineBB;
extern const SquarePairBB BetweenBB;
extern const SquarePairBB inverse_RayPassBB;
extern const SquarePairBB LeaperPassBB;

// horizontal/vertical line passing through s1 and s2
inline Bitboard line_bb(Square s1, Square s2) {
    assert(is_ok(s1) && is_ok(s2));
    return LineBB[s1][s2];
}

// horizontal/vertical line segment or knight blocking square
// between s1 and s2, excluding s1 but including s2
inline Bitboard between_bb(Square s1, Square s2) {
    assert(is_ok(s1) && is_ok(s2));
    return BetweenBB[s1][s2];
}

// horizontal/vertical ray beyond s2 in the direction from s1 to s2,
// excluding both s1 and s2
inline Bitboard ray_pass_bb(Square s1, Square s2) {
    assert(is_ok(s1) && is_ok(s2));
    return inverse_RayPassBB[s2][s1];
}

inline Bitboard leaper_pass_bb(Square s1, Square s2) {

    assert(is_ok(s1) && is_ok(s2));
    return LeaperPassBB[s1][s2];
}

// Returns true if the squares s1, s2 and s3 are aligned either on a
// straight or on a diagonal line.
inline bool aligned(Square s1, Square s2, Square s3) { return bool(line_bb(s1, s2) & s3); }

// Returns the squares attacked by pawns of the given color
// from the given square.
template<Color C>
constexpr Bitboard pawn_attacks_bb(Square s) {
    Bitboard b      = square_bb(s);
    Bitboard attack = shift(b, C == WHITE ? NORTH : SOUTH);
    if ((C == WHITE && rank_of(s) > RANK_5) || (C == BLACK && rank_of(s) < RANK_6))
        attack |= shift(b, WEST) | shift(b, EAST);
    return attack;
}

// Returns the squares that if there is a pawn
// of the given color in there, it can attack the square s.
template<Color C>
constexpr Bitboard pawn_attacks_to_bb(Square s) {
    Bitboard b      = square_bb(s);
    Bitboard attack = shift(b, C == WHITE ? SOUTH : NORTH);
    if ((C == WHITE && rank_of(s) > RANK_5) || (C == BLACK && rank_of(s) < RANK_6))
        attack |= shift(b, WEST) | shift(b, EAST);
    return attack;
}

// Returns the bitboard of target square for the given step
// from the given square. If the step is off the board, returns empty bitboard.
constexpr Bitboard safe_destination(Square s, int step) {
    Square to = Square(s + step);
    return is_ok(to) && distance(s, to) <= 2 ? square_bb(to) : Bitboard(0);
}

template<PieceType pt>
constexpr Bitboard sliding_attack(Square sq, Bitboard occupied) {
    assert(pt == ROOK || pt == CANNON);
    Bitboard attack = 0;

    for (auto const& d : {NORTH, SOUTH, EAST, WEST})
    {
        bool hurdle = false;
        for (Square s = sq + d; is_ok(s) && distance(s - d, s) == 1; s += d)
        {
            if (pt == ROOK || hurdle)
                attack |= s;

            if (occupied & s)
            {
                if (pt == CANNON && !hurdle)
                    hurdle = true;
                else
                    break;
            }
        }
    }

    return attack;
}

template<PieceType pt>
constexpr Bitboard lame_leaper_path(Direction d, Square s) {
    Bitboard b  = 0;
    Square   to = s + d;
    if (!is_ok(to) || distance(s, to) > 3)
        return b;

    // If piece type is by knight attacks, swap the source and destination square
    if (pt == KNIGHT_TO)
    {
        std::swap(s, to);
        d = -d;
    }

    Direction dr = d > 0 ? NORTH : SOUTH;
    Direction df = (abs(d % NORTH) < NORTH / 2 ? d % NORTH : -(d % NORTH)) < 0 ? WEST : EAST;

    int diff = abs(file_of(to) - file_of(s)) - abs(rank_of(to) - rank_of(s));
    if (diff > 0)
        s += df;
    else if (diff < 0)
        s += dr;
    else
        s += df + dr;

    b |= s;
    return b;
}

template<PieceType pt>
constexpr auto get_directions() {
    std::array<Direction, 4> BishopDirections{2 * NORTH_EAST, 2 * SOUTH_EAST, 2 * SOUTH_WEST,
                                              2 * NORTH_WEST};
    std::array<Direction, 8> KnightDirections{2 * SOUTH + WEST, 2 * SOUTH + EAST, SOUTH + 2 * WEST,
                                              SOUTH + 2 * EAST, NORTH + 2 * WEST, NORTH + 2 * EAST,
                                              2 * NORTH + WEST, 2 * NORTH + EAST};
    if constexpr (pt == BISHOP)
        return BishopDirections;
    else
        return KnightDirections;
}

template<PieceType pt>
constexpr Bitboard lame_leaper_path(Square s) {
    Bitboard b = 0;
    for (const auto& d : get_directions<pt>())
        b |= lame_leaper_path<pt>(d, s);

    if constexpr (pt == BISHOP)
        b &= HalfBB[rank_of(s) > RANK_5];
    return b;
}

template<PieceType pt>
constexpr Bitboard lame_leaper_attack(Square s, Bitboard occupied) {
    Bitboard b = 0;
    for (const auto& d : get_directions<pt>())
    {
        Square to = s + d;
        if (is_ok(to) && distance(s, to) < 3 && !(lame_leaper_path<pt>(d, s) & occupied))
            b |= to;
    }
    if (pt == BISHOP)
        b &= HalfBB[rank_of(s) > RANK_5];
    return b;
}

inline constexpr auto PseudoAttacks = [] {
    std::array<std::array<Bitboard, SQUARE_NB>, 16> PseudoAttacks{};

    for (Square s1 = SQ_A0; s1 <= SQ_I11; ++s1)
    {
        PseudoAttacks[NO_PIECE_TYPE][s1] = pawn_attacks_bb<WHITE>(s1);
        PseudoAttacks[PAWN][s1]          = pawn_attacks_bb<BLACK>(s1);

        PseudoAttacks[15][s1] = pawn_attacks_to_bb<WHITE>(s1);
        PseudoAttacks[PAWN_TO][s1]     = pawn_attacks_to_bb<BLACK>(s1);

        PseudoAttacks[ROOK][s1]   = sliding_attack<ROOK>(s1, 0);
        PseudoAttacks[BISHOP][s1] = lame_leaper_attack<BISHOP>(s1, 0);
        PseudoAttacks[KNIGHT][s1] = lame_leaper_attack<KNIGHT>(s1, 0);

        // Only generate pseudo attacks in the palace squares for king and advisor
        for (int step : {NORTH, SOUTH, WEST, EAST})
        {
            if (Palace & s1)
                PseudoAttacks[KING][s1] |= safe_destination(s1, step) & Palace;
            // Unconstrained king
            PseudoAttacks[13][s1] |= safe_destination(s1, step);
        }

        for (int step : {NORTH_WEST, NORTH_EAST, SOUTH_WEST, SOUTH_EAST})
        {
            if (Palace & s1)
                PseudoAttacks[ADVISOR][s1] |= safe_destination(s1, step) & Palace;
            // Unconstrained advisor
            PseudoAttacks[14][s1] |= safe_destination(s1, step);
        }
    }

    return PseudoAttacks;
}();

// Returns the pseudo attacks of the given piece type
// assuming an empty board.
sf_always_inline constexpr Bitboard attacks_bb(PieceType pt, Square s, Color c = COLOR_NB) {

    assert(pt != KNIGHT_TO && ((pt != PAWN && pt != PAWN_TO) || c < COLOR_NB) && is_ok(s));
    if (pt != PAWN && pt != PAWN_TO)
        return PseudoAttacks[pt][s];
    else if (pt == PAWN)
        return PseudoAttacks[c == WHITE ? NO_PIECE_TYPE : PAWN][s];
    else  // if (pt == PAWN_TO)
        return PseudoAttacks[c == WHITE ? 15 : PAWN_TO][s];
}


// ---- Table-based attacks (exact replacements for the loop versions) ----
// Knight: leg squares are the 4 orthogonal neighbours (mask bits N,S,E,W).
// KnightTo/Bishop: relevant squares are the 4 diagonal neighbours
// (mask bits NE,NW,SE,SW). Rook/Cannon/Guard: rank (9-bit) and file
// (12-bit) occupancy tables.
namespace Tables {
inline constexpr auto KnightAttacks = [] {
    std::array<std::array<Bitboard, 16>, SQUARE_NB> t{};
    const int dirs[8][2] = {{1,2},{-1,2},{1,-2},{-1,-2},{2,1},{2,-1},{-2,1},{-2,-1}};
    for (int sq = 0; sq < SQUARE_NB; sq++) {
        int f = sq % 9, r = sq / 9;
        for (int mask = 0; mask < 16; mask++) {
            Bitboard b = 0;
            for (auto& d : dirs) {
                int nf = f + d[0], nr = r + d[1];
                if (nf < 0 || nf > 8 || nr < 0 || nr > 11) continue;
                int legBit = (d[1] == 2 || d[1] == -2) ? (d[1] > 0 ? 0 : 1)
                                                   : (d[0] > 0 ? 2 : 3);
                if (!(mask & (1 << legBit))) b |= Bitboard(1) << (nr * 9 + nf);
            }
            t[sq][mask] = b;
        }
    }
    return t;
}();
inline constexpr auto KnightToAttacks = [] {
    std::array<std::array<Bitboard, 16>, SQUARE_NB> t{};
    // attacker offset (df,dr), leg offset from sq: diagonal neighbour
    const int dirs[8][4] = {{1,2,1,1},{-1,2,-1,1},{1,-2,1,-1},{-1,-2,-1,-1},
                            {2,1,1,1},{2,-1,1,-1},{-2,1,-1,1},{-2,-1,-1,-1}};
    for (int sq = 0; sq < SQUARE_NB; sq++) {
        int f = sq % 9, r = sq / 9;
        for (int mask = 0; mask < 16; mask++) {
            Bitboard b = 0;
            for (auto& d : dirs) {
                int nf = f + d[0], nr = r + d[1];
                if (nf < 0 || nf > 8 || nr < 0 || nr > 11) continue;
                int legBit = (d[3] > 0 ? 0 : 2) + (d[2] > 0 ? 0 : 1);  // NE0 NW1 SE2 SW3
                if (!(mask & (1 << legBit))) b |= Bitboard(1) << (nr * 9 + nf);
            }
            t[sq][mask] = b;
        }
    }
    return t;
}();
inline constexpr auto BishopAttacks = [] {
    std::array<std::array<Bitboard, 16>, SQUARE_NB> t{};
    const int dirs[4][2] = {{2,2},{-2,2},{2,-2},{-2,-2}};
    for (int sq = 0; sq < SQUARE_NB; sq++) {
        int f = sq % 9, r = sq / 9;
        for (int mask = 0; mask < 16; mask++) {
            Bitboard b = 0;
            for (int i = 0; i < 4; i++) {
                int nf = f + dirs[i][0], nr = r + dirs[i][1];
                if (nf < 0 || nf > 8 || nr < 0 || nr > 11) continue;
                int legBit = (dirs[i][1] > 0 ? 0 : 2) + (dirs[i][0] > 0 ? 0 : 1);
                if (!(mask & (1 << legBit))) b |= Bitboard(1) << (nr * 9 + nf);
            }
            t[sq][mask] = b & HalfBB[r > 5];
        }
    }
    return t;
}();
// 1D sliding: kind 0=rook, 1=cannon (squares beyond first hurdle), 2=guard
constexpr unsigned short slide1d(int kind, int occ, int pos, int n) {
    unsigned short b = 0;
    for (int dir : {-1, 1}) {
        bool hurdle = false;
        for (int i = pos + dir, d = 1; i >= 0 && i < n; i += dir, d++) {
            if (kind == 0 || (kind == 1 && hurdle) || (kind == 2 && d % 2 == 0))
                b |= (unsigned short) (1u << i);
            if (occ & (1 << i)) {
                if (kind == 1 && !hurdle) hurdle = true;
                else break;
            }
        }
    }
    return b;
}
template<int kind>
inline constexpr auto RankSlide = [] {
    std::array<std::array<unsigned short, 9>, 512> t{};
    for (int occ = 0; occ < 512; occ++)
        for (int f = 0; f < 9; f++) t[occ][f] = slide1d(kind, occ, f, 9);
    return t;
}();
template<int kind>
inline constexpr auto FileSlide = [] {
    std::array<std::array<unsigned short, 12>, 4096> t{};
    for (int occ = 0; occ < 4096; occ++)
        for (int r = 0; r < 12; r++) t[occ][r] = slide1d(kind, occ, r, 12);
    return t;
}();
}  // namespace Tables

inline int orth_mask(Square s, Bitboard occ) {
    int f = file_of(s), r = rank_of(s), mask = 0;
    if (r < 11 && (occ & Square(s + NORTH))) mask |= 1;
    if (r > 0 && (occ & Square(s + SOUTH))) mask |= 2;
    if (f < 8 && (occ & Square(s + EAST))) mask |= 4;
    if (f > 0 && (occ & Square(s + WEST))) mask |= 8;
    return mask;
}
inline int diag_mask(Square s, Bitboard occ) {
    int f = file_of(s), r = rank_of(s), mask = 0;
    if (r < 11 && f < 8 && (occ & Square(s + NORTH_EAST))) mask |= 1;
    if (r < 11 && f > 0 && (occ & Square(s + NORTH_WEST))) mask |= 2;
    if (r > 0 && f < 8 && (occ & Square(s + SOUTH_EAST))) mask |= 4;
    if (r > 0 && f > 0 && (occ & Square(s + SOUTH_WEST))) mask |= 8;
    return mask;
}
template<int kind>
inline Bitboard slide_attacks(Square s, Bitboard occ) {
    int f = file_of(s), r = rank_of(s);
    unsigned rankOcc = unsigned((occ >> (r * 9)) & 0x1FF);
    Bitboard b = Bitboard(Tables::RankSlide<kind>[rankOcc][f]) << (r * 9);
#if defined(USE_PEXT) && !defined(XXH_DISABLE_FILE_BMI2)
    // The A file has eight bits below bit 64; the other files have seven.
    // PEXT and PDEP each preserve ascending square order within each half.
    const Bitboard fileMask = FileABB << f;
    const unsigned split = 7u + unsigned(f == 0);
    const unsigned fileOcc = unsigned(pext(occ, fileMask, split));
    const unsigned fileBits = Tables::FileSlide<kind>[fileOcc][r];
    b |= Bitboard(_pdep_u64(fileBits, u64(fileMask)));
    b |= Bitboard(_pdep_u64(fileBits >> split, u64(fileMask >> 64))) << 64;
#else
    // File bits are nine squares apart. Within a six-rank half the
    // products at offsets 40, 32, ..., 0 align them at bits 40..45.
    static constexpr auto spread = [] {
        std::array<u64, 64> table{};
        for (int n = 0; n < 64; ++n)
            for (int i = 0; i < 6; ++i)
                table[n] |= u64((n >> i) & 1) << (9 * i);
        return table;
    }();
    const auto gather = [](u64 x) {
        return unsigned(((x & 0x201008040201ULL) * 0x010101010101ULL >> 40) & 63);
    };
    const Bitboard column = occ >> f;
    const unsigned fileOcc = gather(u64(column)) | (gather(u64(column >> 54)) << 6);
    const unsigned hits = Tables::FileSlide<kind>[fileOcc][r];
    b |= (Bitboard(spread[hits & 63]) | (Bitboard(spread[hits >> 6]) << 54)) << f;
#endif
    return b;
}

// Returns the attacks by the given piece
// assuming the board is occupied according to the passed Bitboard.
// Sliding piece attacks do not continue passed an occupied square.
sf_always_inline Bitboard attacks_bb(PieceType pt, Square s, Bitboard occupied) {

    assert(pt != PAWN && pt != PAWN_TO && is_ok(s));

    switch (pt)
    {
    case ROOK :
        return slide_attacks<0>(s, occupied);
    case CANNON :
        return slide_attacks<1>(s, occupied);
    case BISHOP :
        return Tables::BishopAttacks[s][diag_mask(s, occupied)];
    case KNIGHT :
        return Tables::KnightAttacks[s][orth_mask(s, occupied)];
    case KNIGHT_TO :
        return Tables::KnightToAttacks[s][diag_mask(s, occupied)];
    default :
        return PseudoAttacks[pt][s];
    }
}

sf_always_inline constexpr Bitboard unconstrained_attacks_bb(PieceType pt, Square s) {

    assert((pt == KING || pt == ADVISOR) && is_ok(s));

    switch (pt)
    {
    case KING :
        return PseudoAttacks[13][s];
    case ADVISOR :
        return PseudoAttacks[14][s];
    default :
        return PseudoAttacks[pt][s];
    }
}

// ---- xiaoxionghan variant pieces ----
// Guard: horizontal slide of even distance, path must be clear.
inline Bitboard guard_attacks(Square s, Bitboard occupied) {
    int r = rank_of(s), f = file_of(s);
    unsigned rankOcc = unsigned((occupied >> (r * 9)) & 0x1FF);
    return Bitboard(Tables::RankSlide<2>[rankOcc][f]) << (r * 9);
}
// Blade: diagonal slide inside promotion half; a step is blocked only
// when both corner squares are occupied.
inline Bitboard blade_attacks(Square s, Bitboard occupied, Color c) {
    Bitboard b = 0;
    int r = rank_of(s), f = file_of(s);
    for (int dr : {-1, 1}) for (int df : {-1, 1}) {
        int nr = r, nf = f;
        while (true) {
            int cr = nr, cf = nf;
            nr += dr; nf += df;
            if (nr < 0 || nr > 11 || nf < 0 || nf > 8) break;
            if (c == WHITE ? nr < 6 : nr > 5) break;
            bool c1 = occupied & make_square(File(cf), Rank(cr + dr));
            bool c2 = occupied & make_square(File(cf + df), Rank(cr));
            if (c1 && c2) break;
            Square to = make_square(File(nf), Rank(nr));
            b |= to;
            if (occupied & to) break;
        }
    }
    return b;
}
namespace Tables {
template<bool orthogonal>
inline constexpr auto StoneNeighbors = [] {
    std::array<Bitboard, SQUARE_NB> table{};
    for (int s = 0; s < SQUARE_NB; ++s)
        for (int dr = -1; dr <= 1; ++dr)
            for (int df = -1; df <= 1; ++df) {
                if ((!dr && !df) || (orthogonal && dr && df)) continue;
                const int r = s / 9 + dr, f = s % 9 + df;
                if (r >= 0 && r < 12 && f >= 0 && f < 9)
                    table[s] |= Bitboard(1) << (r * 9 + f);
            }
    return table;
}();
}  // namespace Tables

inline constexpr Bitboard stone_capture_blockers(Square from, Square to) {
    return Tables::StoneNeighbors<false>[from] & Tables::StoneNeighbors<true>[to];
}

// Stone targets: slide (8 dirs) stopping only on backed squares (next
// square occupied or off-board) or one adjacent step; capture only an
// adjacent enemy that is isolated (all squares around target empty
// except the stone itself). enemy = enemy pieces bitboard.
inline Bitboard stone_targets(Square s, Bitboard occupied, Bitboard enemy) {
    Bitboard b = 0;
    int r = rank_of(s), f = file_of(s);
    for (int dr = -1; dr <= 1; dr++) for (int df = -1; df <= 1; df++) {
        if (!dr && !df) continue;
        int nr = r + dr, nf = f + df, dist = 1;
        while (nr >= 0 && nr <= 11 && nf >= 0 && nf <= 8) {
            Square to = make_square(File(nf), Rank(nr));
            if (occupied & to) {
                if (dist == 1 && (enemy & to)) {
                    // Capture allowed only if the target's orthogonal
                    // neighbours that lie in the stone's 3x3 neighbourhood
                    // (corner cells for a diagonal capture, side cells for
                    // an orthogonal one) are all empty.
                    if (!(occupied & stone_capture_blockers(s, to))) b |= to;
                }
                break;
            }
            int br = nr + dr, bf = nf + df;
            bool backed = br < 0 || br > 11 || bf < 0 || bf > 8
                          || (occupied & make_square(File(bf), Rank(br)));
            if (dist == 1 || backed) b |= to;
            nr += dr; nf += df; dist++;
        }
    }
    return b;
}

}  // namespace Stockfish::Attacks

#endif  // #ifndef ATTACKS_H_INCLUDED
