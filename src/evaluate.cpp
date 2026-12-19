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

#include "evaluate.h"

#include <algorithm>
#include <cassert>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>

#include "misc.h"
#include "nnue_stub.h"
#include "position.h"
#include "types.h"
#include "uci.h"


namespace Stockfish {

// Raw XHNNUE01 evaluation, clamped away from the mate range. No material
// or rule60 scaling: the network output is already in centipawns.
Value Eval::evaluate(const Eval::NNUE::Network&     network,
                     const Position&                pos,
                     Eval::NNUE::AccumulatorStack&  accumulators,
                     Eval::NNUE::AccumulatorCaches& caches) {

    Value v = network.evaluate(pos, accumulators, caches);
    return std::clamp(v, VALUE_MATED_IN_MAX_PLY + 1, VALUE_MATE_IN_MAX_PLY - 1);
}

std::string Eval::trace(Position& pos, const Eval::NNUE::Network& network) {

    auto accumulators = std::make_unique<Eval::NNUE::AccumulatorStack>();
    auto caches       = std::make_unique<Eval::NNUE::AccumulatorCaches>(network);

    Value v = network.evaluate(pos, *accumulators, *caches);
    std::stringstream ss;
    ss << (XH::threatEnabled() ? "XHNNUE04" : XH::blockCount() ? "XHNNUE02" : "XHNNUE01") << " evaluation " << v << " cp (side to move)\n";
    ss << "Final evaluation    " << (pos.side_to_move() == WHITE ? v : -v)
       << " cp (white side)";
    return ss.str();
}

}  // namespace Stockfish
