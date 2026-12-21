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

#include "movegen.h"

#include <cassert>

#include "attacks.h"
#include "bitboard.h"
#include "position.h"

namespace Stockfish {

using namespace Attacks;

namespace {

// Pseudo-legal targets for one piece (legality filtered by caller).
template<GenType Type>
Bitboard pseudo_targets(const Position& pos, Square from, Color us) {
    PieceType pt = type_of(pos.piece_on(from));
    switch (pt)
    {
    case PAWN :
        return attacks_bb(PAWN, from, us);
    case CANNON :
        // generate() applies the target mask for this generation stage.
        if constexpr (Type == CAPTURES)
            return attacks_bb(CANNON, from, pos.pieces());
        if constexpr (Type == QUIETS)
            return attacks_bb(ROOK, from, pos.pieces());
        return (attacks_bb(ROOK, from, pos.pieces()) & ~pos.pieces())
             | (attacks_bb(CANNON, from, pos.pieces()) & pos.pieces(~us));
    case GUARD :
        return guard_attacks(from, pos.pieces());
    case BLADE :
        return blade_attacks(from, pos.pieces(), us);
    case STONE :
        return stone_targets(from, pos.pieces(), pos.pieces(~us));
    default :
        return attacks_bb(pt, from, pos.pieces());
    }
}

}  // namespace


// <CAPTURES> Generates all legal captures
// <QUIETS>   Generates all legal non-captures
// <EVASIONS> Generates all legal check evasions
//
// Returns a pointer to the end of the move list.
template<GenType Type>
Move* generate(const Position& pos, Move* moveList) {

    static_assert(Type != ALL, "Unsupported type in generate()");
    assert((Type == EVASIONS) == bool(pos.checkers()));

    const Color us     = pos.side_to_move();
    Bitboard    target = Type == EVASIONS ? ~pos.pieces(us)
                        : Type == CAPTURES ? pos.pieces(~us)
                                           : ~pos.pieces();  // QUIETS
    target &= ~pos.pieces(~us, KING);

    Bitboard bb = pos.pieces(us);
    while (bb)
    {
        Square   from = pop_lsb(bb);
        Bitboard b    = pseudo_targets<Type>(pos, from, us) & target;
        while (b)
        {
            const Square to = pop_lsb(b);
            if (pos.legal_generated(from, to))
                *moveList++ = Move(from, to);
        }
    }
    return moveList;
}

// Count only until the caller's threshold (terminal and forced-move probes).
int count_legal_moves(const Position& pos, int limit) {
    assert(limit > 0);
    const Color us = pos.side_to_move();
    const Bitboard target = ~(pos.pieces(us) | pos.pieces(~us, KING));
    Bitboard sources = pos.pieces(us);
    int count = 0;
    while (sources) {
        const Square from = pop_lsb(sources);
        Bitboard moves = pseudo_targets<ALL>(pos, from, us) & target;
        while (moves)
            if (pos.legal_generated(from, pop_lsb(moves)) && ++count == limit)
                return count;
    }
    return count;
}

// Explicit template instantiations
template Move* generate<CAPTURES>(const Position&, Move*);
template Move* generate<QUIETS>(const Position&, Move*);
template Move* generate<EVASIONS>(const Position&, Move*);

// generate<ALL> generates all the legal moves in the given position
template<>
Move* generate<ALL>(const Position& pos, Move* moveList) {
    return pos.checkers() ? generate<EVASIONS>(pos, moveList)
                          : generate<QUIETS>(pos, generate<CAPTURES>(pos, moveList));
}

}  // namespace Stockfish
