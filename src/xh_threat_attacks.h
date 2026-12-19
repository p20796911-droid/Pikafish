#pragma once
#include "attacks.h"
namespace Stockfish::XHThreat {
using namespace Attacks;
inline int signed_type(Piece pc) {
    constexpr int map[]={0,5,2,6,7,4,3,1,8,9,10};
    return (color_of(pc)==WHITE?1:-1)*map[type_of(pc)];
}
inline Piece from_signed(int p) {
    constexpr PieceType map[]={NO_PIECE_TYPE,KING,ADVISOR,BISHOP,KNIGHT,ROOK,CANNON,PAWN,STONE,GUARD,BLADE};
    return p?make_piece(p>0?WHITE:BLACK,map[p>0?p:-p]):NO_PIECE;
}
inline int xsq(Square s) {return (11-rank_of(s))*9+file_of(s);}
inline Square esq(int s) {return make_square(File(s%9),Rank(11-s/9));}
inline Bitboard targets(Piece pc,Square s,Bitboard occ) {
    switch(type_of(pc)) {
    case PAWN:return attacks_bb(PAWN,s,color_of(pc))&occ;
    case STONE: {
        Bitboard candidates = Tables::StoneNeighbors<false>[s] & occ;
        Bitboard result = 0;
        while (candidates) {
            Square to = pop_lsb(candidates);
            if (!(stone_capture_blockers(s, to) & occ))
                result |= to;
        }
        return result;
    }
    case GUARD:return guard_attacks(s,occ)&occ;
    case BLADE:return blade_attacks(s,occ,color_of(pc))&occ;
    default:return attacks_bb(type_of(pc),s,occ)&occ;
    }
}
inline Bitboard potential(Piece pc,Square s) {
    switch(type_of(pc)) {
    case PAWN:return attacks_bb(PAWN,s,color_of(pc));
    case CANNON:return attacks_bb(CANNON,s,unconstrained_attacks_bb(KING,s));
    case STONE:return Tables::StoneNeighbors<false>[s];
    case GUARD:return guard_attacks(s,0);
    case BLADE:return blade_attacks(s,0,color_of(pc));
    default:return attacks_bb(type_of(pc),s);
    }
}
// Reverse dependency masks: endpoint, screen, ray, leg/eye, stone blockers,
// blade diagonal corner squares. A changed square can affect only these sources.
struct Dependencies {
    std::array<std::array<Bitboard,SQUARE_NB>,PIECE_NB> byPiece{};
    std::array<Bitboard,SQUARE_NB> any{};
};

inline const Dependencies& dependencies() {
    static const auto table=[]{
        Dependencies d;
        for(Color c:{WHITE,BLACK}) for(int t=ROOK;t<=BLADE;++t)
            for(int i=0;i<SQUARE_NB;++i) {
                auto pt=PieceType(t); auto pc=make_piece(c,pt); auto s=Square(i);
                Bitboard mask=potential(pc,s)|s;
                if(pt==ROOK||pt==CANNON) mask|=attacks_bb(ROOK,s);
                if(pt==GUARD) mask|=attacks_bb(ROOK,s)&rank_bb(s);
                if(pt==KNIGHT) mask|=unconstrained_attacks_bb(KING,s);
                if(pt==BISHOP) mask|=unconstrained_attacks_bb(ADVISOR,s);
                if(pt==STONE) mask|=Tables::StoneNeighbors<false>[s];
                if(pt==BLADE) {
                    Bitboard p=potential(pc,s);
                    while(p) {
                        auto q=pop_lsb(p);
                        int dr=rank_of(q)>rank_of(s)?1:-1,df=file_of(q)>file_of(s)?1:-1;
                        mask|=make_square(file_of(q),Rank(rank_of(q)-dr));
                        mask|=make_square(File(file_of(q)-df),rank_of(q));
                    }
                }
                while (mask) {
                    Square changed = pop_lsb(mask);
                    d.byPiece[pc][changed] |= s;
                    d.any[changed] |= s;
                }
            }
        return d;
    }();
    return table;
}
}
