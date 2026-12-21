#include <cstdio>
#include <cstdlib>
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

#include "position.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cctype>
#include <cstddef>
#include <initializer_list>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string_view>
#include <utility>

#include "attacks.h"
#include "xh_threat_attacks.h"
#include "bitboard.h"
#include "history.h"
#include "misc.h"
#include "movegen.h"
#include "uci.h"
#include "zobrist.h"

using std::string;

namespace Stockfish {

using namespace Attacks;

namespace Zobrist {

// The least significant bit of keys is used to store the side to move.
constexpr Key side = 1ULL;

static_assert(
  [] {
      bool any = false;
      for (auto& row : psq)
          for (Key e : row)
              any |= (e & 1ULL);
      return !any;
  }(),
  "Least significant bit of psq keys must be zero");
}

namespace {

constexpr std::string_view PieceToChar(" RACPHEKSGB      racpheksgb");

static constexpr Piece Pieces[] = {W_ROOK, W_ADVISOR, W_CANNON, W_PAWN, W_KNIGHT, W_BISHOP, W_KING,
                                   W_STONE, W_GUARD, W_BLADE,
                                   B_ROOK, B_ADVISOR, B_CANNON, B_PAWN, B_KNIGHT, B_BISHOP, B_KING,
                                   B_STONE, B_GUARD, B_BLADE};

inline std::array<Piece, SQUARE_NB> pack_pieces(const std::array<Piece, SQUARE_NB>& arr) {
    return arr;
}
}  // namespace

// Returns an ASCII representation of the position
std::ostream& operator<<(std::ostream& os, const Position& pos) {

    os << "\n +---+---+---+---+---+---+---+---+---+\n";

    for (Rank r = RANK_11;; --r)
    {
        for (File f = FILE_A; f <= FILE_I; ++f)
            os << " | " << PieceToChar[pos.piece_on(make_square(f, r))];

        os << " | " << int(r) << "\n +---+---+---+---+---+---+---+---+---+\n";

        if (r == RANK_0)
            break;
    }

    os << "   a   b   c   d   e   f   g   h   i\n"
       << "\nFen: " << pos.fen() << "\nKey: " << std::hex << std::uppercase << std::setfill('0')
       << std::setw(16) << pos.key() << std::setfill(' ') << std::dec << "\nCheckers: ";

    for (Bitboard b = pos.checkers(); b;)
        os << UCIEngine::square(pop_lsb(b)) << " ";

    return os;
}


// Initializes the position object with the given FEN string.
// The FEN string is strictly validated; if it is invalid or inconsistent,
// a PositionSetError describing the problem is returned, otherwise std::nullopt.
std::optional<PositionSetError> Position::set(const string& fenStr) {
    /*
   A FEN string defines a particular position using only the ASCII character set.

   A FEN string contains six fields separated by a space. The fields are:

   1) Piece placement (from white's perspective). Each rank is described, starting
      with rank 9 and ending with rank 0. Within each rank, the contents of each
      square are described from file A through file I. Following the Standard
      Algebraic Notation (SAN), each piece is identified by a single letter taken
      from the standard English names. White pieces are designated using upper-case
      letters ("RACPNBK") whilst Black uses lowercase ("racpnbk"). Blank squares are
      noted using digits 1 through 9 (the number of blank squares), and "/"
      separates ranks.

   2) Active color. "w" means white moves next, "b" means black.

   3) Halfmove clock. This is the number of halfmoves since the last pawn advance
      or capture. This is used to determine if a draw can be claimed under the
      fifty-move rule.

   4) Fullmove number. The number of the full move. It starts at 1, and is
      incremented after Black's move.
*/

    unsigned char      token;
    std::istringstream ss(fenStr);
    std::memset(reinterpret_cast<char*>(this), 0, sizeof(Position));

    st = &stateInfos[stateIdx];


    ss >> std::noskipws;

    int numPieces = 0;
    int file      = FILE_A;
    int rank      = RANK_11;

    // 1. Piece placement
    for (;;)
    {
        if (!(ss >> token))
            return PositionSetError("Invalid FEN. Unexpected end of stream.");

        if (isspace(token))
            break;

        if (isdigit(token))
        {
            const int diff = token - '0';
            if (diff < 1)
                return PositionSetError("Invalid FEN. Invalid number of squares to skip.");

            file += diff;
            if (file > FILE_NB)
                return PositionSetError("Invalid FEN. Invalid file reached.");
        }
        else if (token == '/')
        {
            if (file != FILE_NB)
                return PositionSetError(
                  "Invalid FEN. Trying to end rank when not at the end of it.");

            --rank;
            file = FILE_A;

            if (rank < RANK_0)
                return PositionSetError("Invalid FEN. Invalid rank reached.");
        }
        else
        {
            if (file >= FILE_NB)
                return PositionSetError("Invalid FEN. Invalid file reached.");

            const usize idx = PieceToChar.find(token);
            if (idx == string::npos)
                return PositionSetError(std::string("Invalid FEN. Invalid piece: ")
                                        + std::string(1, token));

            if (++numPieces > 40)
                return PositionSetError("Invalid FEN. More than 40 pieces on the board.");

            const Square sq = make_square(File(file), Rank(rank));
            put_piece(Piece(idx), sq);

            ++file;
        }
    }

    if (rank != RANK_0 || file != FILE_NB)
        return PositionSetError("Invalid FEN. Board state encoding ended but cursor not at end.");

    if (count<KING>(WHITE) != 1 || count<KING>(BLACK) != 1)
        return PositionSetError("Unsupported position. Incorrect number of kings.");

    const std::string PieceTypeToStr[PIECE_TYPE_NB] = {"",       "rook",  "advisor", "cannon",
                                                       "pawn",   "knight","bishop",  "king",
                                                       "stone",  "guard", "blade"};
    constexpr int     MaxPieces[PIECE_TYPE_NB] = {0, 2, 2, 2, 5, 2, 2, 1, 2, 2, 5};
    for (Color c : {WHITE, BLACK})
    {
        for (PieceType pt = ROOK; pt <= BLADE; ++pt)
            if (pt != KING && popcount(pieces(c, pt)) > MaxPieces[pt])
                return PositionSetError(std::string("Unsupported position. ")
                                        + (c == WHITE ? "WHITE " : "BLACK ") + "has more than "
                                        + std::to_string(MaxPieces[pt]) + " " + PieceTypeToStr[pt]
                                        + "s.");
        // Domain checks: king/advisor in palace, bishop in own half,
        // blade in promotion half, pawn not on far extra rank.
        if ((pieces(c, KING) | pieces(c, ADVISOR)) & ~(Palace & HalfBB[c]))
            return PositionSetError("Unsupported position. King/advisor outside palace.");
        if (pieces(c, BISHOP) & ~HalfBB[c])
            return PositionSetError("Unsupported position. Bishop outside own half.");
        if (pieces(c, BLADE) & ~HalfBB[~c])
            return PositionSetError("Unsupported position. Blade outside promotion half.");
        if (pieces(c, PAWN) & (c == WHITE ? Rank11BB : Rank0BB))
            return PositionSetError("Unsupported position. Pawn on last rank must promote.");
    }

    // 2. Active color
    if (!(ss >> token))
        return PositionSetError("Invalid FEN. Unexpected end of stream.");
    if (token != 'w' && token != 'b')
        return PositionSetError(std::string("Invalid FEN. Invalid side to move: ")
                                + std::string(1, token));
    sideToMove = token == 'w' ? WHITE : BLACK;
    if (!(ss >> token) || !isspace(token) || ss.eof())
        return PositionSetError("Invalid FEN. Expected whitespace after side to move.");

    while ((ss >> token) && !isspace(token))
        ;

    while ((ss >> token) && !isspace(token))
        ;

    // 3-4. Halfmove clock and fullmove number
    ss >> std::skipws >> st->rule60 >> gamePly;

    if (st->rule60 < 0 || st->rule60 > 119)
        return PositionSetError("Unsupported position. Rule60 counter out of range.");

    if (gamePly < 0 || gamePly > 100000)
        return PositionSetError("Unsupported position. Game ply out of range.");

    // Convert from fullmove starting from 1 to gamePly starting from 0,
    // handle also common incorrect FEN with fullmove = 0.
    gamePly = std::max(2 * (gamePly - 1), 0) + (sideToMove == BLACK);

    if (XH::blockCount()) {
        int8_t b[108]; xh_board(b);
        if (!XH::supportedBoard(b))
            return PositionSetError("Unsupported FEN domain for XHNNUE02 features.");
    }
    set_state();

    if (checkers_to(sideToMove, king_square(~sideToMove)))
        return PositionSetError("Unsupported position. King can be captured.");

    assert(pos_is_ok());

    return std::nullopt;
}



namespace {
// Squares of stones of color c that can capture on s (adjacent + isolated),
// given occupancy occ (s itself counted occupied).
Bitboard stone_attackers(const Position& pos, Square s, Bitboard occ, Color c) {
    // Restrict candidates to adjacent stones. Only neighbours of the
    // source which are orthogonally adjacent to the victim can block.
    static constexpr auto nearby = [] {
        std::array<Bitboard, SQUARE_NB> a{};
        for (int i = 0; i < SQUARE_NB; ++i)
            for (int j = 0; j < SQUARE_NB; ++j)
                if (i != j && (i%9 - j%9 + 1u) <= 2 && (i/9 - j/9 + 1u) <= 2)
                    a[i] |= Bitboard(1) << j;
        return a;
    }();
    Bitboard b = 0, stones = nearby[s] & pos.pieces(c, STONE);
    if (stones) {
        const Bitboard cross = nearby[s] & (FileABB << file_of(s) | Bitboard(511) << (9 * rank_of(s)));
        do {
            const Square from = pop_lsb(stones);
            if (!(nearby[from] & cross & occ))
                b |= from;
        } while (stones);
    }
    return b;
}
// Keep the material test identical when loading and when capturing.
constexpr bool contributes_major(PieceType pt) {
    return pt == ROOK || pt == KNIGHT || pt == CANNON || pt == STONE || pt == BLADE;
}
int xh_type(PieceType pt) {
    switch (pt) {
    case KING: return 1; case ADVISOR: return 2; case BISHOP: return 3;
    case KNIGHT: return 4; case ROOK: return 5; case CANNON: return 6;
    case PAWN: return 7; case STONE: return 8; case GUARD: return 9;
    case BLADE: return 10; default: return 0;
    }
}
int xh_sq(Square s) { return (11 - rank_of(s)) * 9 + file_of(s); }
}  // namespace

void Position::xh_board(int8_t* b) const {
    for (Square sq = SQ_A0; sq <= SQ_I11; ++sq) {
        const Piece pc = board[sq];
        b[xh_sq(sq)] = pc ? int8_t((color_of(pc) == WHITE ? 1 : -1) * xh_type(type_of(pc))) : 0;
    }
}

namespace {
using RawThreats=std::array<DirtyThreat,192>;
unsigned collect_threats(const Position& pos,Bitboard sources,RawThreats& out) {
    unsigned n=0;
    while(sources) {
        auto f=pop_lsb(sources);auto a=pos.piece_on(f);
        if(!a)continue;
        auto targets=XHThreat::targets(a,f,pos.pieces());
        while(targets) {
            auto t=pop_lsb(targets);
            if(n==out.size())std::abort();
            out[n++]=DirtyThreat(a,pos.piece_on(t),f,t,true);
        }
    }
    return n;
}
bool threat_mirror(const Position& pos,int v) {
    int k=xh_sq(pos.king_square(Color(v)));
    return (v?107-k:k)%9>4;
}
uint32_t threat_id(const DirtyThreat& d,int v,bool mirror) {
    return XH::threatIndex(v,mirror,XHThreat::signed_type(d.pc()),xh_sq(d.pc_sq()),
                           XHThreat::signed_type(d.threatened_pc()),xh_sq(d.threatened_sq()));
}
void apply_threats(int16_t* acc,int v,bool mirror,const DirtyThreat* begin,
                   const DirtyThreat* end,bool reverse=false,const int16_t* source=nullptr) {
    uint32_t rem[384],add[384];unsigned nr=0,na=0;
    for(auto p=begin;p!=end;++p) {
        auto i=threat_id(*p,v,mirror);
        if(i==UINT32_MAX)continue;
        if(p->add()!=reverse)add[na++]=i;else rem[nr++]=i;
    }
    XH::threatRows(acc,rem,nr,add,na,source);
}
void apply_threats_both(StateInfo& next,const StateInfo& prev) {
    uint32_t rem[2][384],add[2][384];unsigned nr[2]={},na[2]={};
    for(const auto& d:next.ftDirty.list) {
        int a=XHThreat::signed_type(d.pc()),b=XHThreat::signed_type(d.threatened_pc());
        int f=xh_sq(d.pc_sq()),t=xh_sq(d.threatened_sq());
        for(int v=0;v<2;++v) {
            auto id=XH::threatIndex(v,next.ftMirror[v],a,f,b,t);
            if(id==UINT32_MAX)continue;
            if(d.add())add[v][na[v]++]=id;else rem[v][nr[v]++]=id;
        }
    }
    for(int v=0;v<2;++v) {
        XH::threatRows(next.xhAcc.threat[v], rem[v], nr[v], add[v], na[v], prev.xhAcc.threat[v]);
        next.ftValid[v]=true;
    }
}
void refresh_threats(const Position& pos,int16_t* acc,int v,bool mirror) {
    RawThreats all;
    unsigned n=collect_threats(pos,pos.pieces(),all);
    std::fill_n(acc,512,0);
    apply_threats(acc,v,mirror,all.data(),all.data()+n);
}
// Compute a transition only when an evaluation needs it. Both board snapshots
// are already retained for repetition detection. A persistent edge can change
// identity even if its endpoint stays occupied (capture or promotion on to).
void ensure_threat_delta(StateInfo& next, const StateInfo& prev) {
    if (next.ftDirtyReady)
        return;
    const Square from = next.move.from_sq(), to = next.move.to_sq();
    const auto& dep = XHThreat::dependencies();
    const auto& before = prev.piecePlacement;
    const auto& after = next.piecePlacement;
    const Bitboard fromBit = square_bb(from);
    const Bitboard toBit = square_bb(to);
    const Bitboard moved = fromBit | toBit;
    const Bitboard replaced = before[to] ? toBit : Bitboard(0);
    Bitboard sources = (dep.any[from] | dep.any[to]) & (prev.ftOccupied | next.ftOccupied);
    auto& dirty = next.ftDirty.list;
    dirty.clear();
    while (sources) {
        const Square src = pop_lsb(sources);
        const Piece oldPiece = before[src], newPiece = after[src];
        Bitboard removed, added;

        if (!(moved & src)) {
            const auto& dependencies = dep.byPiece[oldPiece];
            const bool fromAffects = bool(dependencies[from] & src);
            const bool toAffects = bool(dependencies[to] & src);
            if (!fromAffects && !toAffects)
                continue;

            const auto type = type_of(oldPiece);
            if (type == PAWN || type == KING || type == ADVISOR) {
                // These attacks are independent of occupancy. Only the
                // moved endpoints can change their feature identities.
                const Bitboard endpoints = XHThreat::potential(oldPiece, src) & moved;
                removed = endpoints & prev.ftOccupied;
                added = endpoints & next.ftOccupied;
            } else {
                const Bitboard oldTargets = XHThreat::targets(oldPiece, src, prev.ftOccupied);
                // On a capture, to remains occupied. If from has no
                // effect, only the identity of the victim on to changes.
                if (replaced && !fromAffects)
                    removed = added = oldTargets & replaced;
                else {
                    const Bitboard newTargets = XHThreat::targets(newPiece, src, next.ftOccupied);
                    const Bitboard shared = oldTargets & newTargets & ~replaced;
                    removed = oldTargets ^ shared;
                    added = newTargets ^ shared;
                }
            }
        } else {
            removed = oldPiece ? XHThreat::targets(oldPiece, src, prev.ftOccupied) : Bitboard(0);
            added = newPiece ? XHThreat::targets(newPiece, src, next.ftOccupied) : Bitboard(0);
        }
        while (removed) {
            const Square target = pop_lsb(removed);
            dirty.push_back(DirtyThreat(oldPiece, before[target], src, target, false));
        }
        while (added) {
            const Square target = pop_lsb(added);
            dirty.push_back(DirtyThreat(newPiece, after[target], src, target, true));
        }
    }
    next.ftDirtyReady = true;
}
}

// Lazy per-view threat accumulator over the existing Position state ring.
// Find a computed ancestor; if the mirror boundary prevents reuse, refresh
// the current board then walk backwards within the compatible suffix.
void Position::xh_ensure_threats() const {
    // Common suffix fast path: decode each dirty edge once for both views.
    if(!st->ftValid[0]&&!st->ftValid[1]) {
        StateInfo* path[MAX_PLY];unsigned n=0,idx=stateIdx;
        StateInfo* cur=st;
        while(!cur->ftValid[0]&&!cur->ftValid[1]&&!cur->ftRoot&&n<MAX_PLY) {
            auto* parent=const_cast<StateInfo*>(&stateInfos[(idx-1)&(MAX_HIST-1)]);
            if(parent->ftMirror[0]!=cur->ftMirror[0]||parent->ftMirror[1]!=cur->ftMirror[1])break;
            path[n++]=cur;cur=parent;idx=(idx-1)&(MAX_HIST-1);
        }
        if(cur->ftValid[0]&&cur->ftValid[1]) {
            while (n) {
                auto* next = path[--n];
                ensure_threat_delta(*next, *cur);
                apply_threats_both(*next, *cur);
                cur = next;
            }
            return;
        }
    }
    for(int v=0;v<2;++v) {
        if(st->ftValid[v])continue;
        StateInfo* path[MAX_PLY];unsigned n=0;
        unsigned idx=stateIdx;
        StateInfo* cur=st;
        while(!cur->ftValid[v]&&!cur->ftRoot&&n<MAX_PLY) {
            auto* parent=const_cast<StateInfo*>(&stateInfos[(idx-1)&(MAX_HIST-1)]);
            if(parent->ftMirror[v]!=cur->ftMirror[v])break;
            path[n++]=cur;
            idx=(idx-1)&(MAX_HIST-1);cur=parent;
        }
        if(cur->ftValid[v]) {
            while(n) {
                auto* next=path[--n];
                ensure_threat_delta(*next, *cur);
                apply_threats(next->xhAcc.threat[v], v, next->ftMirror[v],
                              next->ftDirty.list.begin(), next->ftDirty.list.end(), false,
                              cur->xhAcc.threat[v]);
                next->ftValid[v]=true;cur=next;
            }
        } else {
            refresh_threats(*this,st->xhAcc.threat[v],v,st->ftMirror[v]);
            st->ftValid[v]=true;
            // Fill compatible uncomputed ancestors by inverse dirty updates.
            auto* child=st;unsigned j=stateIdx;
            for(unsigned k=0;k<n;++k) {
                auto* parent=const_cast<StateInfo*>(&stateInfos[(j-1)&(MAX_HIST-1)]);
                if(parent->ftValid[v])break;
                ensure_threat_delta(*child, *parent);
                apply_threats(parent->xhAcc.threat[v], v, child->ftMirror[v],
                              child->ftDirty.list.begin(), child->ftDirty.list.end(), true,
                              child->xhAcc.threat[v]);
                parent->ftValid[v]=true;child=parent;j=(j-1)&(MAX_HIST-1);
            }
        }
    }
}
void Position::xh_refresh() const {
    int8_t b[108]; xh_board(b);
    XH::refresh(st->xhAcc,b);
    st->ftRoot=true;
    st->ftDirty.list.clear();
    st->ftDirtyReady = true;
    st->ftOccupied = pieces();
    for(int v=0;v<2;++v) {
        st->ftMirror[v]=threat_mirror(*this,v);
        st->ftValid[v]=XH::threatEnabled();
        if(st->ftValid[v])refresh_threats(*this,st->xhAcc.threat[v],v,st->ftMirror[v]);
    }
    XH::attackCounts(b,&st->xhAtkW,nullptr);
    st->xhAtkC = popcount(pieces());
}
std::vector<uint32_t> Position::xh_threat_ids(int v) const {
    RawThreats all;unsigned n=collect_threats(*this,pieces(),all);
    std::vector<uint32_t> ids;
    for(unsigned i=0;i<n;++i) {
        auto id=threat_id(all[i],v,threat_mirror(*this,v));
        if(id!=UINT32_MAX)ids.push_back(id);
    }
    std::sort(ids.begin(),ids.end());
    return ids;
}
void Position::xh_verify(bool force) const {
    static const bool verify = std::getenv("XH_VERIFY_ACC") != nullptr;
    if ((!verify && !force) || !XH::blockCount()) return;
    int8_t b[108]; xh_board(b);
    XH::Accumulator expected{};
    XH::refresh(expected, b, false);
    if(XH::threatEnabled()) {
        xh_ensure_threats();
        for(int v=0;v<2;++v)refresh_threats(*this,expected.threat[v],v,threat_mirror(*this,v));
        if(std::memcmp(expected.threat,st->xhAcc.threat,sizeof expected.threat)) {
            std::fprintf(stderr,"XHNNUE04 threat mismatch: %s\n",fen().c_str());std::abort();
        }
    }
    int w = 0; XH::attackCounts(b,&w,nullptr);
    if (!XH::supportedBoard(b) || w != st->xhAtkW || popcount(pieces()) != st->xhAtkC
        || std::memcmp(expected.acc,st->xhAcc.acc,sizeof expected.acc)
        || std::memcmp(expected.psqt,st->xhAcc.psqt,sizeof expected.psqt)
        || std::memcmp(expected.plane,st->xhAcc.plane,sizeof expected.plane)) {
        std::fprintf(stderr,"XHNNUE02 incremental mismatch: %s\n",fen().c_str());
        std::abort();
    }
}


// Sets pinners and where stm can give check. Squares threatened by ~stm are
// computed lazily by compute_threats().
void Position::set_extra_bitboards() const {

    update_blockers<WHITE>();
    update_blockers<BLACK>();

    st->checkSquaresValid = false;
    st->threats[ALL_PIECES] = 0;
}

void Position::compute_check_squares() const {
    st->checkSquaresValid = true;
    Square ksq = king_square(~sideToMove);

    st->checkSquares[PAWN]   = attacks_bb(PAWN_TO, ksq, sideToMove);
    st->checkSquares[KNIGHT] = attacks_bb(KNIGHT_TO, ksq, pieces());
    st->checkSquares[CANNON] = attacks_bb(CANNON, ksq, pieces());
    st->checkSquares[ROOK]   = attacks_bb(ROOK, ksq, pieces());
    st->checkSquares[KING] = st->checkSquares[ADVISOR] = st->checkSquares[BISHOP] = 0;
    st->checkSquares[GUARD] = pieces(sideToMove, GUARD) ? guard_attacks(ksq, pieces()) : Bitboard(0);
    st->checkSquares[BLADE] =
      pieces(sideToMove, BLADE) ? blade_attacks(ksq, pieces(), sideToMove) : Bitboard(0);
    st->checkSquares[STONE] = Attacks::Tables::StoneNeighbors<false>[ksq];

    Bitboard hollowCannons = st->checkSquares[ROOK] & pieces(sideToMove, CANNON);
    if (hollowCannons)
    {
        Bitboard hollowCannonDiscover = Bitboard(0);
        while (hollowCannons)
            hollowCannonDiscover |= between_bb(pop_lsb(hollowCannons), ksq);
        for (PieceType pt = ROOK; pt <= BLADE; ++pt)
            st->checkSquares[pt] |= hollowCannonDiscover;
    }
}


void Position::compute_threats() const {

    Bitboard occ            = pieces() ^ king_square(sideToMove);
    st->threats[ALL_PIECES] = st->threats[PAWN]     = xattacks_by(PAWN, ~sideToMove, occ);
    st->threats[ALL_PIECES] |= st->threats[BISHOP]  = xattacks_by(BISHOP, ~sideToMove, occ);
    st->threats[ALL_PIECES] |= st->threats[ADVISOR] = xattacks_by(ADVISOR, ~sideToMove, occ);
    st->threats[ALL_PIECES] |= st->threats[KNIGHT]  = xattacks_by(KNIGHT, ~sideToMove, occ);
    st->threats[ALL_PIECES] |= st->threats[CANNON]  = xattacks_by(CANNON, ~sideToMove, occ);
    st->threats[ALL_PIECES] |= st->threats[ROOK]    = xattacks_by(ROOK, ~sideToMove, occ);
    st->threats[ALL_PIECES] |= st->threats[KING]    = xattacks_by(KING, ~sideToMove, occ);
    st->threats[ALL_PIECES] |= st->threats[STONE]   = xattacks_by(STONE, ~sideToMove, occ);
    st->threats[ALL_PIECES] |= st->threats[GUARD]   = xattacks_by(GUARD, ~sideToMove, occ);
    st->threats[ALL_PIECES] |= st->threats[BLADE]   = xattacks_by(BLADE, ~sideToMove, occ);
}


// Computes the hash keys of the position, and other
// data that once computed is updated incrementally as moves are made.
// The function is only used when a new position is set up
void Position::set_state() const {

    st->key               = sideToMove;
    st->minorPieceKey     = 0ULL;
    st->nonPawnKey[WHITE] = st->nonPawnKey[BLACK] = 0ULL;
    st->pawnKey                                   = 0ULL;
    st->majorMaterial[WHITE] = st->majorMaterial[BLACK] = VALUE_ZERO;
    st->checkersBB = checkers_to(~sideToMove, king_square(sideToMove));
    st->move       = Move::none();

    set_extra_bitboards();

    for (Bitboard b = pieces(); b;)
    {
        Square    s  = pop_lsb(b);
        Piece     pc = piece_on(s);
        PieceType pt = type_of(pc);
        st->key ^= Zobrist::psq[pc][s];

        if (pt == PAWN)
            st->pawnKey ^= Zobrist::psq[pc][s];

        else
        {
            st->nonPawnKey[color_of(pc)] ^= Zobrist::psq[pc][s];

            if (contributes_major(pt))
            {
                st->majorMaterial[color_of(pc)] += PieceValue[pc];
                if (pt == CANNON)
                    st->minorPieceKey ^= Zobrist::psq[pc][s];
            }
        }
    }

    st->piecePlacement = pack_pieces(board);
    xh_refresh();
}


// Returns a FEN representation of the position.
string Position::fen() const {

    int                emptyCnt;
    std::ostringstream ss;

    for (Rank r = RANK_11;; --r)
    {
        for (File f = FILE_A; f <= FILE_I; ++f)
        {
            for (emptyCnt = 0; f <= FILE_I && empty(make_square(f, r)); ++f)
                ++emptyCnt;

            if (emptyCnt)
                ss << emptyCnt;

            if (f <= FILE_I)
                ss << PieceToChar[piece_on(make_square(f, r))];
        }

        if (r == RANK_0)
            break;
        ss << '/';
    }

    ss << (sideToMove == WHITE ? " w " : " b ");

    ss << '-';

    ss << " - " << st->rule60 << " " << 1 + (gamePly - (sideToMove == BLACK)) / 2;

    return ss.str();
}


namespace {
// Reverse blade rays, including both corners of every step. Either corner
// can change the double-block test. The table covers both promotion halves.
constexpr auto BladeCheckDependencies = [] {
    std::array<Bitboard, SQUARE_NB> masks{};
    for (int s = 0; s < SQUARE_NB; ++s)
        for (int dr : {-1, 1})
            for (int df : {-1, 1})
                for (int r = s / 9 + dr, f = s % 9 + df;
                     r >= 0 && r < 12 && f >= 0 && f < 9; r += dr, f += df) {
                    masks[s] |= square_bb(make_square(File(f), Rank(r)));
                    masks[s] |= square_bb(make_square(File(f - df), Rank(r)));
                    masks[s] |= square_bb(make_square(File(f), Rank(r - dr)));
                }
    return masks;
}();
}

// Calculates st->blockersForKing[c] and st->pinners[~c],
// which store respectively the pieces preventing king of color c from being in check
// and the slider pieces of color ~c pinning pieces of color c to the king.
template<Color c>
void Position::update_blockers() const {

    Square ksq             = king_square(c);
    st->blockersForKing[c] = 0;
    st->pinners[~c]        = 0;

    // Snipers are pieces that attack 's' when a piece and other pieces are removed
    Bitboard snipers   = ((attacks_bb(ROOK, ksq) & (pieces(ROOK) | pieces(CANNON) | pieces(KING)))
                          | (attacks_bb(KNIGHT, ksq) & pieces(KNIGHT)))
                       & pieces(~c);
    Bitboard occupancy = pieces() ^ (snipers & ~pieces(CANNON));
    Bitboard dependencies = 0;
    const auto adjacent = Tables::StoneNeighbors<false>[ksq];
    if (pieces(~c, STONE) & adjacent)
        dependencies |= adjacent;
    if (pieces(~c, GUARD) & rank_bb(ksq))
        dependencies |= rank_bb(ksq);
    if (pieces(~c, BLADE))
        dependencies |= BladeCheckDependencies[ksq];

    while (snipers)
    {
        Square   sniperSq = pop_lsb(snipers);
        bool     isCannon = type_of(piece_on(sniperSq)) == CANNON;
        const Bitboard ray = between_bb(ksq, sniperSq);
        dependencies |= ray;
        Bitboard b = ray & (isCannon ? pieces() ^ sniperSq : occupancy);

        if (b && ((!isCannon && !more_than_one(b)) || (isCannon && popcount(b) == 2)))
        {
            st->blockersForKing[c] |= b;
            if (b & pieces(c))
                st->pinners[~c] |= sniperSq;
        }
    }
    st->kingAttackDependencies[c] = dependencies;
}


// Computes a bitboard of all pieces which attack a given square.
// Slider attacks use the occupied bitboard to indicate occupancy.
Bitboard Position::attackers_to(Square s, Bitboard occupied) const {

    Bitboard b = (attacks_bb(PAWN_TO, s, WHITE) & pieces(WHITE, PAWN))
               | (attacks_bb(PAWN_TO, s, BLACK) & pieces(BLACK, PAWN))
               | (attacks_bb(KNIGHT_TO, s, occupied) & pieces(KNIGHT))
               | (attacks_bb(ROOK, s, occupied) & pieces(ROOK))
               | (attacks_bb(CANNON, s, occupied) & pieces(CANNON))
               | (attacks_bb(BISHOP, s, occupied) & pieces(BISHOP))
               | (attacks_bb(ADVISOR, s) & pieces(ADVISOR)) | (attacks_bb(KING, s) & pieces(KING));
    if (pieces(GUARD))
        b |= guard_attacks(s, occupied) & pieces(GUARD);
    if (pieces(WHITE, BLADE))
        b |= blade_attacks(s, occupied, WHITE) & pieces(WHITE, BLADE);
    if (pieces(BLACK, BLADE))
        b |= blade_attacks(s, occupied, BLACK) & pieces(BLACK, BLADE);
    if (pieces(WHITE, STONE))
        b |= stone_attackers(*this, s, occupied, WHITE);
    if (pieces(BLACK, STONE))
        b |= stone_attackers(*this, s, occupied, BLACK);
    return b;
}


// Computes a bitboard of all pieces of a given color
// which gives check to a given square. Slider attacks use the occupied bitboard
// to indicate occupancy.
Bitboard Position::checkers_to(Color c, Square s, Bitboard occupied) const {

    const Bitboard enemy = pieces(c);
    Bitboard b = attacks_bb(PAWN_TO, s, c) & pieces(PAWN) & enemy;
    const Bitboard knights = pieces(KNIGHT) & enemy & Tables::KnightToAttacks[s][0];
    if (knights)
        b |= attacks_bb(KNIGHT_TO, s, occupied) & knights;
    const Bitboard rays = attacks_bb(ROOK, s) & enemy;
    const Bitboard sliders = rays & pieces(KING, ROOK);
    const Bitboard cannons = rays & pieces(CANNON);
    if (sliders)
        b |= attacks_bb(ROOK, s, occupied) & sliders;
    if (cannons)
        b |= attacks_bb(CANNON, s, occupied) & cannons;
    const Bitboard guards = rays & pieces(GUARD) & rank_bb(s);
    if (guards)
        b |= guard_attacks(s, occupied) & guards;
    const Bitboard blades = pieces(c, BLADE);
    if (blades)
        b |= blade_attacks(s, occupied, c) & blades;
    if (pieces(c, STONE) & Tables::StoneNeighbors<false>[s])
        b |= stone_attackers(*this, s, occupied, c);
    return b;
}


// Takes a random move and tests whether the move is legal. It is used to validate moves
// from TT that can be corrupted due to SMP concurrent access or hash position key aliasing.
bool Position::legal(Move m, bool pseudoKnown) const {

    if (!m.is_ok() || !is_ok(m.from_sq()) || !is_ok(m.to_sq()))
        return false;

    Color  us   = sideToMove;
    Square from = m.from_sq();
    Square to   = m.to_sq();
    Piece  pc   = moved_piece(m);

    if (pc == NO_PIECE || color_of(pc) != us)
        return false;
    if (pieces(us) & to)
        return false;
    if (type_of(piece_on(to)) == KING)
        return false;

    if (pseudoKnown)
        return legal_generated(from, to);

    // Pseudo-legal target test per piece type
    Bitboard targets;
    switch (type_of(pc))
    {
    case PAWN :
        targets = attacks_bb(PAWN, from, us);
        break;
    case CANNON :
        targets = capture(m) ? attacks_bb(CANNON, from, pieces())
                             : attacks_bb(ROOK, from, pieces()) & ~pieces();
        break;
    case GUARD :
        targets = guard_attacks(from, pieces());
        break;
    case BLADE :
        targets = blade_attacks(from, pieces(), us);
        break;
    case STONE :
        targets = stone_targets(from, pieces(), pieces(~us));
        break;
    default :
        targets = attacks_bb(type_of(pc), from, pieces());
        break;
    }
    if (!(targets & to))
        return false;

    return legal_generated(from, to);
}

// The generator already validates piece ownership, the target and geometry.
bool Position::legal_generated(Square from, Square to) const {
    const Color us = sideToMove;
    const bool kingMove = type_of(piece_on(from)) == KING;
    const Bitboard fromBB = square_bb(from), toBB = square_bb(to);
    if (!kingMove && !checkers() && !(st->kingAttackDependencies[us] & (fromBB | toBB))) {
        assert(!(checkers_to(~us, king_square(us), (pieces() ^ fromBB) | toBB) & ~toBB));
        return true;
    }
    const Bitboard occupied = (pieces() ^ fromBB) | toBB;
    const Square ksq = kingMove ? to : king_square(us);
    return !(checkers_to(~us, ksq, occupied) & ~toBB);
}


// Tests whether a legal move gives a check
bool Position::gives_check(Move m) const {

    Square   from     = m.from_sq();
    Square   to       = m.to_sq();
    Square   ksq      = king_square(~sideToMove);
    Bitboard occupied = (pieces() ^ from) | to;
    // Attackers of the enemy king after the move, excluding the captured
    // piece (on 'to') and the vacated 'from' square. The moved piece itself
    // is not yet on 'to' in the bitboards, so test it explicitly.
    const auto movedSquares = square_bb(from) | square_bb(to);
    if (st->kingAttackDependencies[~sideToMove] & movedSquares) {
        if (checkers_to(sideToMove, ksq, occupied) & ~movedSquares)
            return true;
    } else
        assert(!(checkers_to(sideToMove, ksq, occupied) & ~movedSquares));
    // Moved piece (possibly promoted pawn -> blade) attacking from 'to'
    PieceType pt = type_of(moved_piece(m));
    if (pt == PAWN && rank_of(to) == (sideToMove == WHITE ? RANK_11 : RANK_0))
        pt = BLADE;
    switch (pt)
    {
    case PAWN :
        return bool(attacks_bb(PAWN, to, sideToMove) & ksq);
    case ROOK :
    case CANNON : {
        if (!(attacks_bb(ROOK, to) & ksq))
            return false;
        const Bitboard blockers = between_bb(to, ksq) & (occupied ^ ksq);
        return pt == ROOK ? !blockers : (blockers && !more_than_one(blockers));
    }
    case GUARD :
        return bool(guard_attacks(to, occupied) & ksq);
    case BLADE :
        return bool(blade_attacks(to, occupied, sideToMove) & ksq);
    case STONE :
        return bool(stone_targets(to, occupied, square_bb(ksq)) & ksq);
    case KING :
        return file_of(to) == file_of(ksq)
            && !(between_bb(to, ksq) & occupied & ~square_bb(to) & ~square_bb(ksq));
    default :
        return bool(attacks_bb(pt, to, occupied) & ksq);
    }
}


// Makes a move, and saves all information necessary
// to a StateInfo object. The move is assumed to be legal. Pseudo-legal
// moves should be filtered out before this function is called.
// If a pointer to the shared histories is passed, their entries for the
// new position will be prefetched.
void Position::do_move(Move m, bool givesCheck, Dirties& dirties, const SharedHistories* history) {

    assert(m.is_ok());

    // Update the bloom filter
    ++filter[st->key];

    StateInfo* previousSt = st;
    stateIdx              = (stateIdx + 1) & (MAX_HIST - 1);
    st                    = &stateInfos[stateIdx];

    // Copy some fields of the old state to our new StateInfo object except the
    // ones which are going to be recalculated from scratch anyway
    std::memcpy(st, previousSt, offsetof(StateInfo, key));
    st->move = m;

    Key k = previousSt->key ^ Zobrist::side;

    // Increment ply counters. Clamp to 10 checks for each side in rule 60
    // In particular, rule60 will be reset to zero later on in case of a capture.
    ++gamePly;
    if (!givesCheck || ++st->check10[sideToMove] <= 10)
    {
        if (st->check10[~sideToMove] > 10 && previousSt->checkersBB)
            ++st->check10[~sideToMove];
        else
            ++st->rule60;
    }
    // States further back may have been overwritten by a deeper search
    st->repWindow = std::min(st->repWindow + 1, MAX_HIST - MAX_PLY - 10 - 1);

    // XHNNUE01 maintains xhAcc directly and consumes no legacy threat deltas.
    auto& dp  = dirties.dirtyPiece;

    Color  us       = sideToMove;
    Color  them     = ~us;
    Square from     = m.from_sq();
    Square to       = m.to_sq();
    Piece  pc       = piece_on(from);
    Piece  captured = piece_on(to);
    // Pawn reaching the far extra rank promotes to blade (forced).
    bool   promotes = type_of(pc) == PAWN
                   && rank_of(to) == (us == WHITE ? RANK_11 : RANK_0);
    Piece  pcTo     = promotes ? make_piece(us, BLADE) : pc;
    st->promoted    = promotes;

    dp.pc   = pc;
    dp.from = from;
    dp.to   = to;

    assert(color_of(pc) == us);
    assert(captured == NO_PIECE || color_of(captured) == them);
    assert(type_of(captured) != KING);

    if (captured)
    {
        Square capsq = to;

        // If the captured piece is a pawn, update pawn hash key, otherwise
        // update major material.
        if (type_of(captured) == PAWN)
            st->pawnKey ^= Zobrist::psq[captured][capsq];

        else
        {
            st->nonPawnKey[them] ^= Zobrist::psq[captured][capsq];

            if (contributes_major(type_of(captured)))
            {
                st->majorMaterial[them] -= PieceValue[captured];
                if (type_of(captured) == CANNON)
                    st->minorPieceKey ^= Zobrist::psq[captured][capsq];
            }
        }

        dp.remove_pc = captured;
        dp.remove_sq = capsq;

        // Update hash key
        k ^= Zobrist::psq[captured][capsq];

        // Reset rule 60 counter
        st->check10[WHITE] = st->check10[BLACK] = st->rule60 = st->repWindow = 0;
    }
    else
        dp.remove_sq = SQ_NONE;

    // Update hash key
    k ^= Zobrist::psq[pc][from] ^ Zobrist::psq[pcTo][to];
    // Update the key with the final value
    st->key = k;

    // If the moving piece is a pawn, update pawn hash key.
    if (type_of(pc) == PAWN && !promotes)
        st->pawnKey ^= Zobrist::psq[pc][from] ^ Zobrist::psq[pc][to];
    else if (promotes)
    {
        st->pawnKey ^= Zobrist::psq[pc][from];
        st->nonPawnKey[us] ^= Zobrist::psq[pcTo][to];
        st->majorMaterial[us] += PieceValue[pcTo];
    }
    else
    {
        st->nonPawnKey[us] ^= Zobrist::psq[pc][from] ^ Zobrist::psq[pc][to];

        if (type_of(pc) == KNIGHT || type_of(pc) == CANNON)
            st->minorPieceKey ^= Zobrist::psq[pc][from] ^ Zobrist::psq[pc][to];
    }

    // Switch side before prefetching to get correct history entries
    sideToMove = ~sideToMove;

    if (history)
    {
        prefetch(&history->pawn_entry(*this)[pc][to]);
        prefetch(&history->pawn_correction_entry(*this));
        prefetch(&history->minor_piece_correction_entry(*this));
        prefetch(&history->nonpawn_correction_entry<WHITE>(*this));
        prefetch(&history->nonpawn_correction_entry<BLACK>(*this));
    }

    if (captured)
    {
        remove_piece(from);
        swap_piece(to, pcTo);
    }
    else if (promotes)
    {
        remove_piece(from);
        put_piece(pcTo, to);
    }
    else
        move_piece(from, to);

    // Keep the legacy evaluation path; share only the corrected head count.
    const int blocks = XH::blockCount();
    if (!blocks && type_of(pc) == KING)
        xh_refresh();
    else {
        st->xhAtkW = previousSt->xhAtkW - XH::attackWeight(xh_type(type_of(captured)))
          - XH::attackWeight(xh_type(type_of(pc))) + XH::attackWeight(xh_type(type_of(pcTo)));
        st->xhAtkC = previousSt->xhAtkC - int(captured != NO_PIECE);
        const XH::FeatureChange removed[] = {
          {us, xh_type(type_of(pc)), xh_sq(from)},
          {them, xh_type(type_of(captured)), xh_sq(to)}};
        const XH::FeatureChange added = {us, xh_type(type_of(pcTo)), xh_sq(to)};
        int8_t b[108];
        bool haveBoard = false;
        for (Color v : {WHITE,BLACK}) {
            const int k = xh_sq(king_square(v));
            const int plane = blocks == 4 ? 2 * bool(pieces(v, ROOK))
                                          + bool(pieces(v) & pieces(KNIGHT, CANNON)) : 0;
            if (blocks && ((type_of(pc) == KING && v == us)
                            || previousSt->xhAcc.plane[v] != plane)) {
                if (!haveBoard) {
                    xh_board(b);
                    haveBoard = true;
                }
                XH::refreshView(st->xhAcc, b, v);
            } else
                XH::updateView(st->xhAcc, previousSt->xhAcc, v, k,
                               removed, 1 + unsigned(captured != NO_PIECE), added);
        }
    }

    if (XH::threatEnabled()) {
        st->ftRoot = false;
        st->ftDirtyReady = false;
        st->ftOccupied = pieces();
        st->ftMirror[WHITE] = previousSt->ftMirror[WHITE];
        st->ftMirror[BLACK] = previousSt->ftMirror[BLACK];
        if (type_of(pc) == KING)
            st->ftMirror[us] = threat_mirror(*this, us);
        st->ftValid[WHITE] = st->ftValid[BLACK] = false;
    }
    // Set capture piece
    st->capturedPiece = captured;

    // Calculate checkers bitboard (if move gives check)
    st->checkersBB = givesCheck ? checkers_to(us, king_square(them)) : Bitboard(0);
    assert(givesCheck == bool(checkers_to(us, king_square(them))));

    // Update king attacks used for fast check detection
    set_extra_bitboards();

    st->piecePlacement = pack_pieces(board);
    xh_verify();

    assert(pos_is_ok());

    assert(dp.pc != NO_PIECE);
    assert(!bool(captured) ^ (dp.remove_sq != SQ_NONE));
    assert(dp.from != SQ_NONE && dp.to != SQ_NONE);
}


// Unmakes a move. When it returns, the position should
// be restored to exactly the same state as before the move was made.
void Position::undo_move(Move m) {

    assert(m.is_ok());

    sideToMove = ~sideToMove;

    Square from = m.from_sq();
    Square to   = m.to_sq();

    assert(empty(from));
    assert(type_of(st->capturedPiece) != KING);

    if(st->promoted) {
        remove_piece(to);
        put_piece(make_piece(sideToMove,PAWN),from);
    } else move_piece(to, from);  // Put the piece back at the source square

    if (st->capturedPiece)
    {
        Square capsq = to;

        put_piece(st->capturedPiece, capsq);  // Restore the captured piece
    }

    // Finally point our state pointer back to the previous state
    stateIdx = (stateIdx - 1) & (MAX_HIST - 1);
    st       = &stateInfos[stateIdx];
    --gamePly;

    // Update the bloom filter
    --filter[st->key];

    assert(pos_is_ok());
    xh_verify();
}

inline void add_dirty_threat(DirtyThreats* const dts,
                             bool                PutPiece,
                             Piece               pc,
                             Piece               threatened,
                             Square              s,
                             Square              threatenedSq) {
    dts->list.push_back({pc, threatened, s, threatenedSq, PutPiece});
}


template<bool ComputeRay>
void Position::update_piece_threats(Piece pc, bool putPiece, Square s, DirtyThreats* const dts) {
    Bitboard occupied = pieces();

    const Bitboard rAttacks = attacks_bb(ROOK, s, occupied);
    const Bitboard cAttacks = attacks_bb(CANNON, s, occupied);

    // Outgoing threats
    Bitboard threatened;

    switch (type_of(pc))
    {
    case PAWN :
        threatened = attacks_bb(PAWN, s, color_of(pc));
        break;
    case ROOK :
        threatened = rAttacks;
        break;
    case CANNON :
        threatened = cAttacks;
        break;

    case GUARD :
        threatened = guard_attacks(s, occupied);
        break;
    case BLADE :
        threatened = blade_attacks(s, occupied, color_of(pc));
        break;
    case STONE :
        threatened = stone_targets(s, occupied, occupied);
        break;
    default :
        threatened = attacks_bb(type_of(pc), s, occupied);
    }

    threatened &= occupied;

    while (threatened)
    {
        Square threatenedSq = pop_lsb(threatened);
        Piece  threatenedPc = piece_on(threatenedSq);

        assert(threatenedSq != s);
        assert(threatenedPc);

        add_dirty_threat(dts, putPiece, pc, threatenedPc, s, threatenedSq);
    }

    // Incoming threats
    Bitboard incoming_threats = (attacks_bb(PAWN_TO, s, WHITE) & pieces(WHITE, PAWN))
                              | (attacks_bb(PAWN_TO, s, BLACK) & pieces(BLACK, PAWN))
                              | (attacks_bb(KNIGHT_TO, s, occupied) & pieces(KNIGHT))
                              | (attacks_bb(BISHOP, s, occupied) & pieces(BISHOP))
                              | (attacks_bb(ADVISOR, s) & pieces(ADVISOR))
                              | (attacks_bb(KING, s) & pieces(KING));

    // Discovered threats
    if constexpr (ComputeRay)
    {
        // Rooks threat pieces on the other side
        Bitboard sliders = rAttacks & pieces(ROOK);
        while (sliders)
        {
            Square sliderSq = pop_lsb(sliders);
            Piece  slider   = piece_on(sliderSq);

            const Bitboard discovered = ray_pass_bb(sliderSq, s) & rAttacks & occupied;

            assert(!more_than_one(discovered));
            if (discovered)
            {
                const Square threatenedSq = lsb(discovered);
                const Piece  threatenedPc = piece_on(threatenedSq);
                add_dirty_threat(dts, !putPiece, slider, threatenedPc, sliderSq, threatenedSq);
            }

            add_dirty_threat(dts, putPiece, slider, pc, sliderSq, s);
        }
        // Cannons threat pieces on the other side
        sliders = cAttacks & pieces(CANNON);
        while (sliders)
        {
            Square sliderSq = pop_lsb(sliders);
            Piece  slider   = piece_on(sliderSq);

            // Jumping over the first piece before 's'
            const Bitboard discovered = ray_pass_bb(sliderSq, s) & rAttacks & occupied;

            assert(!more_than_one(discovered));
            if (discovered)
            {
                const Square threatenedSq = lsb(discovered);
                const Piece  threatenedPc = piece_on(threatenedSq);
                add_dirty_threat(dts, !putPiece, slider, threatenedPc, sliderSq, threatenedSq);
            }

            add_dirty_threat(dts, putPiece, slider, pc, sliderSq, s);
        }
        sliders = rAttacks & pieces(CANNON);
        while (sliders)
        {
            Square sliderSq = pop_lsb(sliders);
            Piece  slider   = piece_on(sliderSq);

            // Jumping over 's'
            Bitboard discovered = ray_pass_bb(sliderSq, s) & rAttacks & occupied;

            assert(!more_than_one(discovered));
            if (discovered)
            {
                const Square threatenedSq = lsb(discovered);
                const Piece  threatenedPc = piece_on(threatenedSq);
                add_dirty_threat(dts, putPiece, slider, threatenedPc, sliderSq, threatenedSq);
            }

            // Jumping over the first piece after 's'
            discovered = ray_pass_bb(sliderSq, s) & cAttacks & occupied;

            assert(!more_than_one(discovered));
            if (discovered)
            {
                const Square threatenedSq = lsb(discovered);
                const Piece  threatenedPc = piece_on(threatenedSq);
                add_dirty_threat(dts, !putPiece, slider, threatenedPc, sliderSq, threatenedSq);
            }
        }

        // Knights with 's' in between threat pieces on the other side
        // Bishops with 's' in between threat pieces on the other side
        Bitboard leapers = (unconstrained_attacks_bb(KING, s) & pieces(KNIGHT))
                         | (unconstrained_attacks_bb(ADVISOR, s) & pieces(BISHOP));
        while (leapers)
        {
            Square leaperSq = pop_lsb(leapers);
            Piece  leaper   = piece_on(leaperSq);

            Bitboard discovered = leaper_pass_bb(leaperSq, s) & occupied;

            assert(type_of(leaper) == KNIGHT ? popcount(discovered) <= 2
                                             : !more_than_one(discovered));
            while (discovered)
            {
                const Square threatenedSq = pop_lsb(discovered);
                const Piece  threatenedPc = piece_on(threatenedSq);
                add_dirty_threat(dts, !putPiece, leaper, threatenedPc, leaperSq, threatenedSq);
            }
        }
    }
    else
        incoming_threats |= (rAttacks & pieces(ROOK)) | (cAttacks & pieces(CANNON));

    while (incoming_threats)
    {
        Square srcSq = pop_lsb(incoming_threats);
        Piece  srcPc = piece_on(srcSq);

        assert(srcSq != s);
        assert(srcPc != NO_PIECE);

        add_dirty_threat(dts, putPiece, srcPc, pc, srcSq, s);
    }
}

Key Position::prefetch_key(Move m) const {
    Square from     = m.from_sq();
    Square to       = m.to_sq();
    Piece  pc       = piece_on(from);
    Piece  captured = piece_on(to);
    bool   promotes = type_of(pc) == PAWN
                   && rank_of(to) == (sideToMove == WHITE ? RANK_11 : RANK_0);
    Piece  pcTo     = promotes ? make_piece(sideToMove, BLADE) : pc;
    Key    k        = st->key ^ Zobrist::side;

    k ^= Zobrist::psq[captured][to] ^ Zobrist::psq[pcTo][to] ^ Zobrist::psq[pc][from];

    if (captured)
        return k;

    return adjust_key60<true>(k);
}


// Used to do a "null move": it flips
// the side to move without executing any move on the board.
void Position::do_null_move() {

    assert(!checkers());

    // Update the bloom filter
    ++filter[st->key];

    StateInfo* previousSt = st;
    stateIdx              = (stateIdx + 1) & (MAX_HIST - 1);
    st                    = &stateInfos[stateIdx];

    // Remaining fields are recomputed, invalidated or overwritten below.
    std::memcpy(st, previousSt, offsetof(StateInfo, blockersForKing));
    st->piecePlacement = previousSt->piecePlacement;
    st->move           = previousSt->move;
    std::memcpy(&st->xhAcc, &previousSt->xhAcc, offsetof(XH::Accumulator, threat));
    if (XH::threatEnabled())
        for (int v = 0; v < 2; ++v)
            if (previousSt->ftValid[v])
                std::copy_n(previousSt->xhAcc.threat[v], XH::kAccDim, st->xhAcc.threat[v]);
    st->ftDirty.list.clear();
    st->ftDirtyReady = true;
    st->ftOccupied = pieces();
    st->ftRoot=false;
    for(int v=0;v<2;++v) {
        st->ftValid[v]=previousSt->ftValid[v];
        st->ftMirror[v]=previousSt->ftMirror[v];
    }
    st->xhAtkW         = previousSt->xhAtkW;
    st->xhAtkC         = previousSt->xhAtkC;
    st->promoted       = false;

    st->key ^= Zobrist::side;

    st->repWindow = 0;

    st->capturedPiece = NO_PIECE;

    sideToMove = ~sideToMove;

    set_extra_bitboards();

    assert(pos_is_ok());
}


// Must be used to undo a "null move"
void Position::undo_null_move() {

    assert(!checkers());

    stateIdx   = (stateIdx - 1) & (MAX_HIST - 1);
    st         = &stateInfos[stateIdx];
    sideToMove = ~sideToMove;

    // Update the bloom filter
    --filter[st->key];
}


// Tests if the SEE (Static Exchange Evaluation)
// value of the move is greater or equal to the given threshold. We'll use an
// algorithm similar to alpha-beta pruning with a null window.
bool Position::see_ge(Move m, int threshold) const {

    assert(m.is_ok());

    Square from = m.from_sq(), to = m.to_sq();

    assert(piece_on(from) != NO_PIECE);

    int swap = PieceValue[piece_on(to)] - threshold;
    if (swap < 0)
        return false;

    swap = PieceValue[piece_on(from)] - swap;
    if (swap <= 0)
        return true;

    assert(color_of(piece_on(from)) == sideToMove);
    Bitboard occupied  = pieces() ^ from ^ to;  // xoring to is important for pinned piece logic
    Color    stm       = sideToMove;
    Bitboard attackers = attackers_to(to, occupied);

    // Flying general
    bool kingAttacks = attackers & pieces(KING);
    if (kingAttacks)
        attackers |= attacks_bb(ROOK, to, occupied) & pieces(KING);

    Bitboard nonCannons = attackers & ~pieces(CANNON);
    Bitboard cannons    = attackers & pieces(CANNON);
    Bitboard stmAttackers, bb;
    int      res = 1;

    while (true)
    {
        stm = ~stm;
        attackers &= occupied;

        // If stm has no more attackers then give up: stm loses
        if (!(stmAttackers = attackers & pieces(stm)))
            break;

        // Don't allow pinned pieces to attack as long as there are
        // pinners on their original square.
        if (pinners(~stm) & occupied)
        {
            stmAttackers &= ~blockers_for_king(stm);

            if (!stmAttackers)
                break;
        }

        res ^= 1;

        // Locate and remove the next least valuable attacker, and add to the
        // bitboard 'attackers' any protential attackers when it is removed.
        if ((bb = stmAttackers & pieces(PAWN)))
        {
            if ((swap = PawnValue - swap) < res)
                break;
            occupied ^= least_significant_square_bb(bb);

            nonCannons |=
              attacks_bb(ROOK, to, occupied) & (kingAttacks ? pieces(KING, ROOK) : pieces(ROOK));
            cannons   = attacks_bb(CANNON, to, occupied) & pieces(CANNON);
            attackers = nonCannons | cannons;
        }

        else if ((bb = stmAttackers & pieces(BISHOP)))
        {
            if ((swap = BishopValue - swap) < res)
                break;
            occupied ^= least_significant_square_bb(bb);
        }

        else if ((bb = stmAttackers & pieces(ADVISOR)))
        {
            if ((swap = AdvisorValue - swap) < res)
                break;
            occupied ^= least_significant_square_bb(bb);

            nonCannons |= attacks_bb(KNIGHT_TO, to, occupied) & pieces(KNIGHT);
            attackers = nonCannons | cannons;
        }

        else if ((bb = stmAttackers & pieces(CANNON)))
        {
            if ((swap = CannonValue - swap) < res)
                break;
            occupied ^= least_significant_square_bb(bb);

            cannons   = attacks_bb(CANNON, to, occupied) & pieces(CANNON);
            attackers = nonCannons | cannons;
        }

        else if ((bb = stmAttackers & pieces(KNIGHT)))
        {
            if ((swap = KnightValue - swap) < res)
                break;
            occupied ^= least_significant_square_bb(bb);
        }

        else if ((bb = stmAttackers & pieces(ROOK)))
        {
            swap = RookValue - swap;
            occupied ^= least_significant_square_bb(bb);

            nonCannons |=
              attacks_bb(ROOK, to, occupied) & (kingAttacks ? pieces(KING, ROOK) : pieces(ROOK));
            cannons   = attacks_bb(CANNON, to, occupied) & pieces(CANNON);
            attackers = nonCannons | cannons;
        }

        else if ((bb = stmAttackers
                        & (pieces(STONE) | pieces(GUARD) | pieces(BLADE))))
        {
            Square   s  = lsb(bb);
            int      v  = PieceValue[piece_on(s)];
            if ((swap = v - swap) < res)
                break;
            occupied ^= least_significant_square_bb(bb);
            nonCannons |= attacks_bb(ROOK, to, occupied) & pieces(ROOK);
            cannons    = attacks_bb(CANNON, to, occupied) & pieces(CANNON);
            attackers  = nonCannons | cannons
                       | (guard_attacks(to, occupied) & pieces(GUARD))
                       | (blade_attacks(to, occupied, WHITE) & pieces(WHITE, BLADE))
                       | (blade_attacks(to, occupied, BLACK) & pieces(BLACK, BLADE))
                       | stone_attackers(*this, to, occupied, WHITE)
                       | stone_attackers(*this, to, occupied, BLACK);
        }

        else  // KING
              // If we "capture" with the king but the opponent still has attackers,
              // reverse the result.
            return (attackers & ~pieces(stm)) ? res ^ 1 : res;
    }

    return bool(res);
}


// A lighter version of do_move(), used in chasing detection
Piece Position::do_move(Move m, int& id) {

    assert(capture(m));

    Square from     = m.from_sq();
    Square to       = m.to_sq();
    Piece  captured = piece_on(to);

    // Update id board
    id            = idBoard[to];
    idBoard[to]   = idBoard[from];
    idBoard[from] = 0;

    // Update board and piece lists
    remove_piece(to);
    move_piece(from, to);

    sideToMove = ~sideToMove;

    return captured;
}


// A lighter version of undo_move(), used in chasing detection
void Position::undo_move(Move m, Piece captured, int id) {

    sideToMove = ~sideToMove;

    Square from = m.from_sq();
    Square to   = m.to_sq();

    // Put back id board
    idBoard[from] = idBoard[to];
    idBoard[to]   = id;

    move_piece(to, from);  // Put the piece back at the source square

    if (captured)
        put_piece(captured, to);  // Restore the captured piece
}


// Tests whether a move is legal for chase detection.
bool Position::chase_legal(Move m) const {

    assert(m.is_ok());

    Color    us       = sideToMove;
    Square   from     = m.from_sq();
    Square   to       = m.to_sq();
    Bitboard occupied = (pieces() ^ from) | to;

    assert(color_of(moved_piece(m)) == us);
    assert(piece_on(king_square(us)) == make_piece(us, KING));

    // If the moving piece is a king, check whether the destination
    // square is not under new attack after the move.
    if (type_of(piece_on(from)) == KING)
        return !(checkers_to(~us, to, occupied));

    // A non-king move is chase legal if the king is not under new attack after the move.
    return !(checkers_to(~us, king_square(us), occupied) & ~square_bb(to));
}


// Calculates the chase information for a given color.
u64 Position::chased(Color c) {

    u64 chase = 0;

    std::swap(c, sideToMove);

    // King and pawn can legally perpetual chase
    Bitboard attackers = pieces(sideToMove) ^ pieces(sideToMove, KING, PAWN);
    while (attackers)
    {
        Square    from         = pop_lsb(attackers);
        PieceType attackerType = type_of(piece_on(from));
        Bitboard  attacks      = attackerType == GUARD ? guard_attacks(from, pieces())
                               : attackerType == BLADE
                                   ? blade_attacks(from, pieces(), sideToMove)
                               : attackerType == STONE
                                   ? stone_targets(from, pieces(), pieces(~sideToMove))
                                   : attacks_bb(attackerType, from, pieces());

        // Restrict to pinners if pinned, otherwise exclude attacks on unpromoted pawns and checks
        if (blockers_for_king(sideToMove) & from)
            attacks &= pinners(~sideToMove) & ~pieces(KING);
        else
            attacks &= (pieces(~sideToMove) ^ pieces(~sideToMove, KING, PAWN))
                     | (pieces(~sideToMove, PAWN) & HalfBB[sideToMove]);

        while (attacks)
        {
            Square to = pop_lsb(attacks);
            Move   m  = Move(from, to);

            if (chase_legal(m))
            {
                // Attacks against stronger pieces
                if ((attackerType == KNIGHT || attackerType == CANNON)
                    && type_of(piece_on(to)) == ROOK)
                    chase |= (u64(1) << idBoard[to]);
                else if ((attackerType == ADVISOR || attackerType == BISHOP)
                         && type_of(piece_on(to)) & 1)
                    chase |= (u64(1) << idBoard[to]);
                // Attacks against potentially unprotected pieces
                else
                {
                    int      id;
                    bool     trueChase  = true;
                    Piece    captured   = do_move(m, id);
                    Bitboard recaptures = attackers_to(to) & pieces(sideToMove);
                    while (recaptures)
                    {
                        Square s = pop_lsb(recaptures);
                        if (chase_legal(Move(s, to)))
                        {
                            trueChase = false;
                            break;
                        }
                    }
                    undo_move(m, captured, id);

                    if (trueChase)
                    {
                        // Exclude mutual/symmetric attacks except pins
                        if (attackerType == type_of(piece_on(to)))
                        {
                            sideToMove = ~sideToMove;
                            if ((attackerType == KNIGHT && ((between_bb(from, to) ^ to) & pieces()))
                                || !chase_legal(Move(to, from)))
                                chase |= (u64(1) << idBoard[to]);
                            sideToMove = ~sideToMove;
                        }
                        else
                            chase |= (u64(1) << idBoard[to]);
                    }
                }
            }
        }
    }

    std::swap(c, sideToMove);

    return chase;
}


// Detects chases from state st - d to state st
Value Position::detect_chases(int d, int ply) {

    // Grant each piece on board a unique id for each side
    int whiteId = 0;
    int blackId = 0;
    for (Square s = SQ_A0; s <= SQ_I11; ++s)
        if (board[s] != NO_PIECE)
            idBoard[s] = color_of(board[s]) == WHITE ? whiteId++ : blackId++;

    Color us = sideToMove, them = ~us;

    // Rollback until we reached st - d
    u64 chase[COLOR_NB] = {~u64(0), ~u64(0)};
    for (int i = 0; i < d; ++i)
    {
        if (st->checkersBB)
            return VALUE_DRAW;
        else if (!chase[~sideToMove])
        {
            if (!chase[sideToMove])
                break;
            undo_move(st->move, st->capturedPiece);
            st = &stateInfos[(stateIdx - i - 1) & (MAX_HIST - 1)];
        }
        else
        {
            u64 after = chased(~sideToMove);
            undo_move(st->move, st->capturedPiece);
            st = &stateInfos[(stateIdx - i - 1) & (MAX_HIST - 1)];
            // Take the exact diff to detect the chase
            chase[sideToMove] &= after & ~chased(sideToMove);
        }
    }

    return bool(chase[us]) ^ bool(chase[them]) ? chase[us] ? mated_in(ply) : mate_in(ply)
                                               : VALUE_DRAW;
}


// Tests whether the position may end the game by rule 60, insufficient material, draw repetition,
// perpetual check repetition or perpetual chase repetition that allows a player to claim a game result.
bool Position::rule_judge(Value& result, int ply) {

    const auto previous = [this](int d) -> const StateInfo& {
        return stateInfos[(stateIdx - d) & (MAX_HIST - 1)];
    };

    if (st->repWindow >= 4 && filter[st->key] >= 1)
    {
        int  cnt       = 0;
        bool checkThem = st->checkersBB && previous(2).checkersBB;
        bool checkUs   = previous(1).checkersBB && previous(3).checkersBB;

        for (int i = 4; i <= st->repWindow; i += 2)
        {
            const StateInfo* stp = &previous(i);
            checkThem &= bool(stp->checkersBB);

            // Return a score if a position repeats once earlier but strictly
            // after the root, or repeats twice before or at the root.
            if (stp->key == st->key && stp->piecePlacement == st->piecePlacement
                && (++cnt == 2 || ply > i))
            {
                if (!checkThem && !checkUs)
                {
                    // Save the board which is going to be rolled back, so we don't need to do those moves again
                    std::byte saved[offsetof(Position, filter)];
                    std::memcpy(saved, (const void*) this, sizeof(saved));

                    // Chasing detection
                    result = detect_chases(i, ply);

                    std::memcpy((void*) this, saved, sizeof(saved));
                    st = &stateInfos[stateIdx];
                }
                else
                    // Checking detection
                    result = !checkUs ? mate_in(ply) : !checkThem ? mated_in(ply) : VALUE_DRAW;

                // 3 folds and 2 fold draws can be judged immediately
                if (result == VALUE_DRAW || cnt == 2)
                    return true;

                // 2 fold mates need further investigations
                if (filter[st->key] <= 1)
                {
                    // Not exceeding rule 60 and have the same previous step
                    if (st->rule60 < 120 && previous(1).key == previous(i + 1).key
                        && previous(1).piecePlacement == previous(i + 1).piecePlacement)
                    {
                        // Even if we entering this loop again, it will not lead to a 3 fold repetition
                        int j = 2;
                        while (j < i && filter[previous(j).key] <= 1)
                            ++j;
                        if (j == i)
                            return true;
                    }
                    // We know there can't be another fold
                    break;
                }
            }

            if (i + 1 <= st->repWindow)
                checkUs &= bool(previous(i + 1).checkersBB);
        }
    }

    // 60 move rule
    if (st->rule60 >= 120)
    {
        result = MoveList<ALL>(*this).size() ? VALUE_DRAW : mated_in(ply);
        return true;
    }

    // In XXH a guard can serve as a cannon screen. Search cannon
    // endings instead of adjudicating them by advisor and bishop counts.
    if (count<PAWN>() == 0 && !major_material())
    {
        result = VALUE_DRAW;
        return true;
    }

    return false;
}


// Flips position with the white and black sides reversed. This
// is only useful for debugging e.g. for finding evaluation symmetry bugs.
std::optional<PositionSetError> Position::flip() {

    string            f, token;
    std::stringstream ss(fen());

    for (Rank r = RANK_11;; --r)  // Piece placement
    {
        std::getline(ss, token, r > RANK_0 ? '/' : ' ');
        f.insert(0, token + (f.empty() ? " " : "/"));

        if (r == RANK_0)
            break;
    }

    ss >> token;                        // Active color
    f += (token == "w" ? "B " : "W ");  // Will be lowercased later

    ss >> token;
    f += token + " ";

    std::transform(f.begin(), f.end(), f.begin(),
                   [](unsigned char c) { return char(islower(c) ? toupper(c) : tolower(c)); });

    ss >> token;
    f += token;

    std::getline(ss, token);  // Half and full moves
    f += token;

    return set(f);
}

void Position::copy_state_infos(const Position& other) {
    std::memcpy(stateInfos, other.stateInfos, sizeof(stateInfos));
    stateIdx = other.stateIdx;
    st       = &stateInfos[stateIdx];
}


// Performs some consistency checks for the position object
// and raise an assert if something wrong is detected.
// This is meant to be helpful when debugging.
bool Position::pos_is_ok() const {

    if ((sideToMove != WHITE && sideToMove != BLACK) || piece_on(king_square(WHITE)) != W_KING
        || piece_on(king_square(BLACK)) != B_KING)
        assert(0 && "pos_is_ok: Default");

    if (count<KING>(WHITE) != 1 || count<KING>(BLACK) != 1
        || checkers_to(sideToMove, king_square(~sideToMove)))
        assert(0 && "pos_is_ok: Kings");

    if ((pieces(WHITE, PAWN) & ~PawnBB[WHITE]) || (pieces(BLACK, PAWN) & ~PawnBB[BLACK])
        || count<PAWN>(WHITE) > 5 || count<PAWN>(BLACK) > 5)
        assert(0 && "pos_is_ok: Pawns");

    if ((pieces(WHITE) & pieces(BLACK)) || (pieces(WHITE) | pieces(BLACK)) != pieces()
        || popcount(pieces(WHITE)) > 20 || popcount(pieces(BLACK)) > 20)
        assert(0 && "pos_is_ok: Bitboards");

    for (PieceType p1 = PAWN; p1 <= BLADE; ++p1)
        for (PieceType p2 = PieceType(p1 + 1); p2 <= BLADE; ++p2)
            if (pieces(p1) & pieces(p2))
                assert(0 && "pos_is_ok: Bitboards");

    for (Piece pc : Pieces)
        if (pieceCount[pc] != popcount(pieces(color_of(pc), type_of(pc)))
            || pieceCount[pc] != std::count(board.begin(), board.end(), pc))
            assert(0 && "pos_is_ok: Pieces");

    return true;
}

}  // namespace Stockfish

