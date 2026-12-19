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

#include "benchmark.h"
#include "engine.h"
#include "numa.h"
#include "misc.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <vector>

namespace {

// Legal xiaoxionghan positions spanning two game trajectories.
const std::vector<std::vector<std::string>> BenchmarkPositions = {
    {
      "g1s3s1g/rheak1ehr/4a4/1c6c/p1p1p1p1p/7C1/8P/P1P1P1P2/5C3/9/RHEAKAEHR/G1S3S1G b - - 5 3",
      "gs4s1g/rhea1aeh1/4k4/5cc1r/p1p1C1p2/8p/2P5P/P3P1P2/9/4A4/RHEAK1EHR/G1S4SG b - - 3 10",
      "g1s3s1g/r1ea1aeh1/5kc2/h3r4/1Rp1C1p2/p7p/2P5P/P3c1P2/6H2/8S/1HEAKAE1R/G1S5G b - - 9 21",
      "2g3s1g/r1e2a1hr/4a4/5k2e/2h1C1p2/Psp1c3P/2P6/6PR1/5cH2/1R4S2/1HEAK1E2/GS4G2 b - - 2 40",
      "2g2h1sg/1re2a3/3r5/3a1k2e/P1h1Ccp2/2P4P1/2S4R1/s5P2/1R2E4/8H/1H1AK1E2/GS2G4 b - - 12 55",
      "1r2g3g/5a1h1/4a4/P3ek2e/6p1P/h2PC4/1r4E2/6P2/6ss1/1S4HR1/1H1AK1E1S/G1G4c1 b - - 25 78",
      "g7g/5a1h1/r3a4/1P2ek2P/3P5/9/3C2p2/1rH3P2/9/4A1Hss/4K1E1S/G5GR1 b - - 2 99",
    },
    {
      "g4ss1g/rCeakaehr/9/1c1c5/p1p1p1p1p/9/4P4/P1P3P1P/7C1/9/RHEAKAEHR/G1S3S1G b - - 0 3",
      "g4ss1g/r2C1aehr/3k5/e8/p1p1p1p1p/1c7/4P2C1/P1P3P1P/1c2E3H/4K4/RH1A1AE1R/GS4S1G b - - 12 10",
      "gc2s2sg/r2C1a2r/4k4/e3e1h2/p1p1P1p2/P5cCp/6E2/2P3P1P/8H/4K3R/RH1A1AE2/GS5SG b - - 2 21",
      "2g3s1g/C4a3/2r1s4/e3k4/p1pPh1p2/2e4rp/9/2P3P1P/c1H1c4/4KS3/R2A1AE1R/G1S2H2G b - - 7 40",
      "2g3s1g/5a2C/4k4/e3e1r2/2p1P1p2/8p/2P5P/R5P2/4c4/H3K3c/3A1AE1R/G1S2H2G b - - 0 55",
      "c5gRg/5aC2/4k4/e3P1r2/2p6/2e5p/6p1P/5RP2/5c3/3K5/1S1H1AE2/GH6G b - - 4 78",
      "2g4Rg/9/9/e4k1c1/2p2S3/2e6/2c5p/7p1/6r1E/2HK5/3H1A3/G7G b - - 11 99",
    },
};

const std::vector<std::string> Defaults = [] {
    std::vector<std::string> positions = {
    "g1s3s1g/rheakaehr/9/1c5c1/p1p1p1p1p/9/9/P1P1P1P1P/1C5C1/9/RHEAKAEHR/G1S3S1G w - - 0 1",
    "9/3k4P/9/9/9/9/4s4/9/9/9/5K3/9 w - - 0 67",
    "9/3k4r/8P/9/9/9/9/2S6/9/9/5K3/9 w - - 0 67",
    "8g/3k5/9/7C1/9/3S5/9/9/9/9/4K4/8G w - - 0 71",
    };
    for (const auto& game : BenchmarkPositions)
        positions.insert(positions.end(), game.begin(), game.end());
    return positions;
}();

}  // namespace

namespace Stockfish::Benchmark {

// Builds a list of UCI commands to be run by bench. There
// are five parameters: TT size in MB, number of search threads that
// should be used, the limit value spent for each position, a file name
// where to look for positions in FEN format, and the type of the limit:
// depth, perft, nodes and movetime (in milliseconds). Examples:
//
// bench                            : search default positions up to depth 13
// bench 64 1 15                    : search default positions up to depth 15 (TT = 64MB)
// bench 64 1 100000 default nodes  : search default positions for 100K nodes each
// bench 64 4 5000 current movetime : search current position with 4 threads for 5 sec
// bench 16 1 5 blah perft          : run a perft 5 on positions in file "blah"
std::vector<std::string> setup_bench(const std::string& currentFen, std::istream& is) {

    std::vector<std::string> fens, list;
    std::string              go, token;

    // Assign default values to missing arguments
    std::string ttSize    = (is >> token) ? token : "16";
    std::string threads   = (is >> token) ? token : "1";
    std::string limit     = (is >> token) ? token : "13";
    std::string fenFile   = (is >> token) ? token : "default";
    std::string limitType = (is >> token) ? token : "depth";

    go = limitType == "eval" ? "eval" : "go " + limitType + " " + limit;

    if (fenFile == "default")
        fens = Defaults;

    else if (fenFile == "current")
        fens.push_back(currentFen);

    else
    {
        std::string   fen;
        std::ifstream file(fenFile);

        if (!file.is_open())
        {
            std::cerr << "Unable to open file " << fenFile << std::endl;
            exit(EXIT_FAILURE);
        }

        while (getline(file, fen))
            if (!fen.empty())
                fens.push_back(fen);
    }

    list.emplace_back("setoption name Threads value " + threads);
    list.emplace_back("setoption name Hash value " + ttSize);
    list.emplace_back("ucinewgame");

    for (const std::string& fen : fens)
        if (fen.find("setoption") != std::string::npos)
            list.emplace_back(fen);
        else
        {
            list.emplace_back("position fen " + fen);
            list.emplace_back(go);
        }

    return list;
}

BenchmarkSetup setup_benchmark(std::istream& is) {
    // TT_SIZE_PER_THREAD is chosen such that roughly half of the hash is used all positions
    // for the current sequence have been searched.
    static constexpr int TT_SIZE_PER_THREAD = 128;

    static constexpr int DEFAULT_DURATION_S = 150;

    static constexpr int MaxDurationS = std::numeric_limits<int>::max() / 1000;

    BenchmarkSetup setup{};

    auto clamped = [](const char* what, i64 value, i64 lo, i64 hi) {
        const i64 fixed = std::clamp(value, lo, hi);
        if (fixed != value)
            std::cerr << "info string speedtest: " << what << ' ' << value << " is outside [" << lo
                      << ", " << hi << "]; using " << fixed << std::endl;
        return int(fixed);
    };

    // Assign default values to missing arguments
    i64 desiredTimeS;
    i64 requested;

    if (!(is >> requested))
        setup.threads = int(get_hardware_concurrency());
    else
    {
        setup.threads = clamped("threads", requested, 1, MaxThreads);
        setup.originalInvocation += std::to_string(setup.threads);
    }

    if (!(is >> requested))
        setup.ttSize = clamped("hash", i64(TT_SIZE_PER_THREAD) * setup.threads, 1, MaxHashMB);
    else
    {
        setup.ttSize = clamped("hash", requested, 1, MaxHashMB);
        setup.originalInvocation += " " + std::to_string(setup.ttSize);
    }

    if (!(is >> desiredTimeS))
        desiredTimeS = DEFAULT_DURATION_S;
    else
    {
        desiredTimeS = clamped("seconds", desiredTimeS, 1, MaxDurationS);
        setup.originalInvocation += " " + std::to_string(desiredTimeS);
    }

    setup.filledInvocation += std::to_string(setup.threads) + " " + std::to_string(setup.ttSize)
                            + " " + std::to_string(desiredTimeS);

    auto getCorrectedTime = [&](int ply) {
        // time per move is fit roughly based on LTC games
        // seconds = 50/{ply+15}
        // ms = 50000/{ply+15}
        // with this fit 10th move gets 2000ms
        // adjust for desired 10th move time
        return 50000.0 / (static_cast<double>(ply) + 15.0);
    };

    float totalTime = 0;
    for (const auto& game : BenchmarkPositions)
        for (usize i = 0; i < game.size(); ++i)
            totalTime += float(getCorrectedTime(int(i + 1)));

    float timeScaleFactor = static_cast<float>(desiredTimeS * 1000) / totalTime;

    for (const auto& game : BenchmarkPositions)
    {
        setup.commands.emplace_back("ucinewgame");
        int ply = 1;
        for (const std::string& fen : game)
        {
            setup.commands.emplace_back("position fen " + fen);
            const int correctedTime = static_cast<int>(getCorrectedTime(ply++) * timeScaleFactor);
            setup.commands.emplace_back("go movetime " + std::to_string(correctedTime));
        }
    }

    return setup;
}

}  // namespace Stockfish::Benchmark
