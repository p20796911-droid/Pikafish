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

#include "attacks.h"

#include <array>

#include "misc.h"

namespace Stockfish::Attacks {

alignas(64) extern const SquarePairBB LineBB = []() {
    SquarePairBB t{};
    for (Square s1 = SQ_A0; s1 <= SQ_I11; ++s1)
        for (Square s2 = SQ_A0; s2 <= SQ_I11; ++s2)
            if (attacks_bb(ROOK, s1) & s2)
                t[s1][s2] = (attacks_bb(ROOK, s1) & attacks_bb(ROOK, s2)) | s1 | s2;
    return t;
}();

alignas(64) extern const SquarePairBB BetweenBB = []() {
    SquarePairBB t{};
    for (Square s1 = SQ_A0; s1 <= SQ_I11; ++s1)
        for (Square s2 = SQ_A0; s2 <= SQ_I11; ++s2)
        {
            if (attacks_bb(ROOK, s1) & s2)
                t[s1][s2] =
                  (attacks_bb(ROOK, s1, square_bb(s2)) & attacks_bb(ROOK, s2, square_bb(s1)));

            if (attacks_bb(KNIGHT, s1) & s2)
                t[s1][s2] |= lame_leaper_path<KNIGHT_TO>(Direction(s2 - s1), s1);

            t[s1][s2] |= s2;
        }
    return t;
}();

alignas(64) extern const SquarePairBB inverse_RayPassBB = []() {
    SquarePairBB t{};
    for (Square s1 = SQ_A0; s1 <= SQ_I11; ++s1)
        for (Square s2 = SQ_A0; s2 <= SQ_I11; ++s2)
            if (attacks_bb(ROOK, s1) & s2)
                t[s2][s1] = attacks_bb(CANNON, s1, square_bb(s2));
    return t;
}();

alignas(64) extern const SquarePairBB LeaperPassBB = []() {
    SquarePairBB t{};
    for (Square s1 = SQ_A0; s1 <= SQ_I11; ++s1)
        for (Square s2 = SQ_A0; s2 <= SQ_I11; ++s2)
        {
            if (unconstrained_attacks_bb(KING, s1) & s2)
                t[s1][s2] |= attacks_bb(KNIGHT, s1) & unconstrained_attacks_bb(ADVISOR, s2);
            if (unconstrained_attacks_bb(ADVISOR, s1) & s2)
                t[s1][s2] |= attacks_bb(BISHOP, s1) & unconstrained_attacks_bb(ADVISOR, s2);
        }
    return t;
}();

}  // namespace Stockfish::Attacks
