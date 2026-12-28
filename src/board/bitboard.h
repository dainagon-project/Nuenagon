#pragma once
#include <cstdint>
#include <vector>
#include <string>
#include <cmath>
#include <cstdlib>

#ifdef _MSC_VER
#include <intrin.h>
#endif




// --- 定数定義 ---
constexpr int BLACK = 0;
constexpr int WHITE = 1;

constexpr int PAWN = 1, LANCE = 2, KNIGHT = 3, SILVER = 4,
GOLD = 5, BISHOP = 6, ROOK = 7, KING = 8;
constexpr int PROM_PAWN = 9, PROM_LANCE = 10, PROM_KNIGHT = 11,
PROM_SILVER = 12, PROM_BISHOP = 14, PROM_ROOK = 15;

constexpr int MAX_LEGAL_MOVES = 2048;

// --- 1. ビットボード構造体 ---
struct Bitboard {
    uint64_t p0 = 0; // 0〜63マス
    uint32_t p1 = 0; // 64〜80マス

    Bitboard() = default;
    Bitboard(uint64_t _p0, uint32_t _p1) : p0(_p0), p1(_p1) {}

    inline void set(int sq) {
        if (sq < 64) p0 |= (1ULL << sq);
        else p1 |= (1U << (sq - 64));
    }
    inline bool is_not_empty() const {
        return p0 != 0 || p1 != 0;
    }
    inline void clear(int sq) {
        if (sq < 64) p0 &= ~(1ULL << sq);
        else p1 &= ~(1U << (sq - 64));
    }
    inline bool test(int sq) const {
        if (sq < 64) return (p0 >> sq) & 1ULL;
        return (p1 >> (sq - 64)) & 1U;
    }

    inline Bitboard operator&(const Bitboard& b) const { return { p0 & b.p0, p1 & b.p1 }; }
    inline Bitboard operator|(const Bitboard& b) const { return { p0 | b.p0, p1 | b.p1 }; }
    inline Bitboard operator^(const Bitboard& b) const { return { p0 ^ b.p0, p1 ^ b.p1 }; }
    inline Bitboard operator~() const { return { ~p0, ~p1 & 0x1FFFFU }; }

    inline int pop_lsb() {
        if (p0) {
#ifdef _MSC_VER
            unsigned long sq;
            _BitScanForward64(&sq, p0); // Windows用の爆速命令
            p0 &= p0 - 1;
            return (int)sq;
#else
            int sq = __builtin_ctzll(p0); // Mac/Linux用の爆速命令
            p0 &= p0 - 1;
            return sq;
#endif
        }
        if (p1) {
#ifdef _MSC_VER
            unsigned long sq;
            _BitScanForward(&sq, p1);
            p1 &= p1 - 1;
            return (int)sq + 64;
#else
            int sq = __builtin_ctz(p1) + 64;
            p1 &= p1 - 1;
            return sq;
#endif
        }
        return -1;
    }
    explicit operator bool() const { return p0 || p1; }
};

// 一番小さいマス番号・一番大きいマス番号（空でないこと）。ビットボードは変えない
inline int bb_lsb(const Bitboard& b) {
#ifdef _MSC_VER
    unsigned long i;
    if (b.p0) { _BitScanForward64(&i, b.p0); return (int)i; }
    _BitScanForward(&i, b.p1);
    return (int)i + 64;
#else
    return b.p0 ? __builtin_ctzll(b.p0) : __builtin_ctz(b.p1) + 64;
#endif
}
inline int bb_msb(const Bitboard& b) {
#ifdef _MSC_VER
    unsigned long i;
    if (b.p1) { _BitScanReverse(&i, b.p1); return (int)i + 64; }
    _BitScanReverse64(&i, b.p0);
    return (int)i;
#else
    return b.p1 ? 31 - __builtin_clz(b.p1) + 64 : 63 - __builtin_clzll(b.p0);
#endif
}

// --- 2. 事前計算テーブル (C++17 inline変数) ---
inline Bitboard PAWN_ATTACKS[2][81];
inline Bitboard KNIGHT_ATTACKS[2][81];
inline Bitboard SILVER_ATTACKS[2][81];
inline Bitboard GOLD_ATTACKS[2][81];
inline Bitboard KING_ATTACKS[81];
inline Bitboard FILE_MASKS[9];
inline Bitboard RANK_MASKS[2][9]; // [color][rank] (行き所のない駒判定用)
inline Bitboard LINE_BB[81][81];    // ★追加：2つのマスを通る無限の直線
inline Bitboard BETWEEN_BB[81][81];

// 飛び駒の利きの表（光線）。RAY_BB[d][sq] は sq から方向 d へ盤の端までのマス（sq を含まない）。
// 方向 0〜3 はマス番号が増える向き（下・右・左下・右下）、4〜7 は減る向き（上・左・右上・左上）。
// 増える向きは最初にぶつかる駒が一番小さいマス、減る向きは一番大きいマスになる
enum RayDir { RAY_S = 0, RAY_E, RAY_SW, RAY_SE, RAY_N, RAY_W, RAY_NE, RAY_NW, RAY_NUM };
inline constexpr int kRayDx[RAY_NUM] = { 0, 1, -1, 1, 0, -1, 1, -1 };
inline constexpr int kRayDy[RAY_NUM] = { 1, 0, 1, 1, -1, 0, -1, -1 };
inline Bitboard RAY_BB[RAY_NUM][81];

// 方向 d への飛び駒の利き（最初にぶつかった駒のマスまで。その駒の色は問わない）
template <int D>
inline Bitboard ray_attacks(int sq, const Bitboard& occ) {
    Bitboard a = RAY_BB[D][sq];
    const Bitboard blk = a & occ;
    if (blk) a = a ^ RAY_BB[D][D < RAY_N ? bb_lsb(blk) : bb_msb(blk)];
    return a;
}
inline Bitboard rook_attacks(int sq, const Bitboard& occ) {
    return ray_attacks<RAY_N>(sq, occ) | ray_attacks<RAY_S>(sq, occ) | ray_attacks<RAY_W>(sq, occ) | ray_attacks<RAY_E>(sq, occ);
}
inline Bitboard bishop_attacks(int sq, const Bitboard& occ) {
    return ray_attacks<RAY_NW>(sq, occ) | ray_attacks<RAY_NE>(sq, occ) | ray_attacks<RAY_SW>(sq, occ) | ray_attacks<RAY_SE>(sq, occ);
}
// color の香の利き（先手は上へ、後手は下へ）
inline Bitboard lance_attacks(int color, int sq, const Bitboard& occ) {
    return color == BLACK ? ray_attacks<RAY_N>(sq, occ) : ray_attacks<RAY_S>(sq, occ);
}

// 起動時に1回だけ呼ぶ初期化関数
inline void init_bitboards() {
    for (int d = 0; d < RAY_NUM; ++d) {
        for (int sq = 0; sq < 81; ++sq) {
            RAY_BB[d][sq] = Bitboard();
            int x = sq % 9 + kRayDx[d], y = sq / 9 + kRayDy[d];
            while (x >= 0 && x < 9 && y >= 0 && y < 9) {
                RAY_BB[d][sq].set(y * 9 + x);
                x += kRayDx[d]; y += kRayDy[d];
            }
        }
    }
    for (int sq1 = 0; sq1 < 81; ++sq1) {
        for (int sq2 = 0; sq2 < 81; ++sq2) {
            LINE_BB[sq1][sq2] = Bitboard();
            BETWEEN_BB[sq1][sq2] = Bitboard();
            if (sq1 == sq2) continue;

            int x1 = sq1 % 9, y1 = sq1 / 9;
            int x2 = sq2 % 9, y2 = sq2 / 9;
            int dx = x2 - x1, dy = y2 - y1;

            if (dx == 0 || dy == 0 || std::abs(dx) == std::abs(dy)) {
                int step_x = (dx == 0) ? 0 : (dx > 0 ? 1 : -1);
                int step_y = (dy == 0) ? 0 : (dy > 0 ? 1 : -1);

                int cx = x1, cy = y1;
                while (cx >= 0 && cx < 9 && cy >= 0 && cy < 9) {
                    LINE_BB[sq1][sq2].set(cy * 9 + cx);
                    cx += step_x; cy += step_y;
                }
                cx = x1; cy = y1;
                while (cx >= 0 && cx < 9 && cy >= 0 && cy < 9) {
                    LINE_BB[sq1][sq2].set(cy * 9 + cx);
                    cx -= step_x; cy -= step_y;
                }

                cx = x1 + step_x; cy = y1 + step_y;
                while (cx != x2 || cy != y2) {
                    BETWEEN_BB[sq1][sq2].set(cy * 9 + cx);
                    cx += step_x; cy += step_y;
                }
            }
        }
    }
    for (int sq = 0; sq < 81; ++sq) {
        int x = sq % 9;
        int y = sq / 9;

        // 筋マスクの設定
        FILE_MASKS[x].set(sq);

        // 歩の利き
        if (y > 0) PAWN_ATTACKS[BLACK][sq].set(sq - 9);
        if (y < 8) PAWN_ATTACKS[WHITE][sq].set(sq + 9);

        // 桂馬の利き (ワープバグもここで完全に防げる)
        if (y > 1) {
            if (x > 0) KNIGHT_ATTACKS[BLACK][sq].set(sq - 18 - 1); // 左上
            if (x < 8) KNIGHT_ATTACKS[BLACK][sq].set(sq - 18 + 1); // 右上
        }
        if (y < 7) {
            if (x > 0) KNIGHT_ATTACKS[WHITE][sq].set(sq + 18 - 1); // 左下
            if (x < 8) KNIGHT_ATTACKS[WHITE][sq].set(sq + 18 + 1); // 右下
        }

        auto add_attack = [&](Bitboard& bb, int dx, int dy) {
            int nx = x + dx;
            int ny = y + dy;
            if (nx >= 0 && nx < 9 && ny >= 0 && ny < 9) {
                bb.set(ny * 9 + nx);
            }
            };

        // 【銀の利き】(前3方向、斜め後ろ2方向)
        add_attack(SILVER_ATTACKS[BLACK][sq], -1, -1); add_attack(SILVER_ATTACKS[BLACK][sq], 0, -1); add_attack(SILVER_ATTACKS[BLACK][sq], 1, -1);
        add_attack(SILVER_ATTACKS[BLACK][sq], -1, 1); add_attack(SILVER_ATTACKS[BLACK][sq], 1, 1);

        add_attack(SILVER_ATTACKS[WHITE][sq], -1, 1); add_attack(SILVER_ATTACKS[WHITE][sq], 0, 1); add_attack(SILVER_ATTACKS[WHITE][sq], 1, 1);
        add_attack(SILVER_ATTACKS[WHITE][sq], -1, -1); add_attack(SILVER_ATTACKS[WHITE][sq], 1, -1);

        // 【金の利き】(前3方向、横2方向、真後ろ1方向)
        add_attack(GOLD_ATTACKS[BLACK][sq], -1, -1); add_attack(GOLD_ATTACKS[BLACK][sq], 0, -1); add_attack(GOLD_ATTACKS[BLACK][sq], 1, -1);
        add_attack(GOLD_ATTACKS[BLACK][sq], -1, 0); add_attack(GOLD_ATTACKS[BLACK][sq], 1, 0);
        add_attack(GOLD_ATTACKS[BLACK][sq], 0, 1);

        add_attack(GOLD_ATTACKS[WHITE][sq], -1, 1); add_attack(GOLD_ATTACKS[WHITE][sq], 0, 1); add_attack(GOLD_ATTACKS[WHITE][sq], 1, 1);
        add_attack(GOLD_ATTACKS[WHITE][sq], -1, 0); add_attack(GOLD_ATTACKS[WHITE][sq], 1, 0);
        add_attack(GOLD_ATTACKS[WHITE][sq], 0, -1);

        // 【玉の利き】(全8方向)
        int king_dx[] = { -1, 0, 1, -1, 1, -1, 0, 1 };
        int king_dy[] = { -1, -1, -1, 0, 0, 1, 1, 1 };
        for (int i = 0; i < 8; ++i) {
            add_attack(KING_ATTACKS[sq], king_dx[i], king_dy[i]);
        }
    }

    // 行き所のないマス（1段目や2段目）のマスク作成
    for (int x = 0; x < 9; ++x) {
        RANK_MASKS[BLACK][0].set(x);         // 先手の1段目
        RANK_MASKS[BLACK][1].set(x + 9);     // 先手の2段目
        RANK_MASKS[WHITE][8].set(x + 72);    // 後手の9段目
        RANK_MASKS[WHITE][7].set(x + 63);    // 後手の8段目
    }
}

// --- 3. 手の構造体 ---
struct Move {
    int from, to, type;
    bool is_promote, is_drop;
};

// --- 4. 盤面クラス (変換処理つき) ---
class Position {
public:
    Bitboard color_bb[2];
    Bitboard type_bb[16];
    int hand[2][8] = { 0 };
    int turn = BLACK;
    int king_sq[2] = { -1, -1 };

    Position() { turn = BLACK; }

    // 【重要】既存の配列からビットボードへ変換する関数！
    void set_from_array(const int pieces[81], const int current_turn, const int hand_pieces[2][16]) {
        for (int i = 0; i < 2; ++i) color_bb[i] = Bitboard();
        for (int i = 0; i < 16; ++i) type_bb[i] = Bitboard();

        turn = current_turn;
        king_sq[BLACK] = king_sq[WHITE] = -1;  // 玉の無い側は -1（前の局面の玉の位置を残さない）
        for (int c = 0; c < 2; ++c) {
            for (int p = 1; p <= 7; ++p) hand[c][p] = hand_pieces[c][p];
        }

        for (int sq = 0; sq < 81; ++sq) {
            int val = pieces[sq];
            if (val == 0) continue;

            int color = (val > 16) ? WHITE : BLACK;
            int type = val & 15;

            color_bb[color].set(sq);
            type_bb[type].set(sq);
            if (type == KING) king_sq[color] = sq;
        }
    }

    Bitboard occupied() const { return color_bb[BLACK] | color_bb[WHITE]; }
    Bitboard targets(int color) const { return ~color_bb[color]; }

    struct Dir { int dx, dy; };
    // 方向の並び（確保しない参照。std::vector を毎回作ると、利きの計算のたびに確保が起きる）
    struct DirList {
        const Dir* d;
        int n;
        const Dir* begin() const { return d; }
        const Dir* end() const { return d + n; }
    };
    static constexpr Dir kDirsDiag[4] = { {-1, -1}, {1, -1}, {-1, 1}, {1, 1} };
    static constexpr Dir kDirsOrtho[4] = { {0, -1}, {0, 1}, {-1, 0}, {1, 0} };
    static constexpr Dir kDirDown[1] = { {0, 1} };
    static constexpr Dir kDirUp[1] = { {0, -1} };
    // dirs の各方向の飛び駒の利き（光線の表を引く。結果は1マスずつ進めて調べるのと同じ）
    Bitboard get_slider_attacks(int sq, DirList dirs) const {
        Bitboard attacks;
        const Bitboard occ = occupied();
        for (const auto& d : dirs) {
            if (d.dx == 0) attacks = attacks | (d.dy > 0 ? ray_attacks<RAY_S>(sq, occ) : ray_attacks<RAY_N>(sq, occ));
            else if (d.dy == 0) attacks = attacks | (d.dx > 0 ? ray_attacks<RAY_E>(sq, occ) : ray_attacks<RAY_W>(sq, occ));
            else if (d.dy > 0) attacks = attacks | (d.dx > 0 ? ray_attacks<RAY_SE>(sq, occ) : ray_attacks<RAY_SW>(sq, occ));
            else attacks = attacks | (d.dx > 0 ? ray_attacks<RAY_NE>(sq, occ) : ray_attacks<RAY_NW>(sq, occ));
        }
        return attacks;
    }
    // Dainagon と同じ呼び方（方向を std::vector で渡す）。結果は上と同じ
    Bitboard get_slider_attacks(int sq, const std::vector<Dir>& dirs) const {
        return get_slider_attacks(sq, DirList{ dirs.data(), (int)dirs.size() });
    }

    void do_move(const Move& m) {
        int us = turn;
        int them = 1 - us;

        if (m.is_drop) {
            // 持ち駒を打つ
            color_bb[us].set(m.to);
            type_bb[m.type].set(m.to);
            hand[us][m.type]--;
        }
        else {
            // 盤上の駒を動かす
            color_bb[us].clear(m.from);
            type_bb[m.type].clear(m.from);

            // 相手の駒を取る処理
            if (color_bb[them].test(m.to)) {
                int cap_type = 0;
                for (int t = 1; t <= 15; ++t) {
                    if (type_bb[t].test(m.to)) { cap_type = t; break; }
                }
                color_bb[them].clear(m.to);
                type_bb[cap_type].clear(m.to);
                int base_type = (cap_type > 8) ? cap_type - 8 : cap_type; // 成駒は元に戻す
                hand[us][base_type]++;
            }

            // 移動先に駒を置く
            int new_type = m.is_promote ? m.type + 8 : m.type;
            color_bb[us].set(m.to);
            type_bb[new_type].set(m.to);

            // 玉が動いた場合は王様の位置を更新
            if (m.type == KING) king_sq[us] = m.to;
        }
        turn = them; // 手番を交代
    }

    bool is_attacked(int sq, int by_color) const {
        if (sq < 0 || sq >= 81) return false;  // 玉の無い側（king_sq が -1）は、王手されていないとする
        return is_attacked_occ(sq, by_color, occupied(), color_bb[by_color]);
    }
    // 盤の駒の配置を occ、by_color の駒を attackers（取られる駒を除いたものなど）とみなして、sq に利きがあるか
    bool is_attacked_occ(int sq, int by_color, const Bitboard& occ, const Bitboard& attackers) const {
        // 1. 歩・桂・銀・金の利きチェック（相手の色の利きテーブルを逆向きに使う）
        if (PAWN_ATTACKS[1 - by_color][sq] & type_bb[PAWN] & attackers) return true;
        if (KNIGHT_ATTACKS[1 - by_color][sq] & type_bb[KNIGHT] & attackers) return true;
        if (SILVER_ATTACKS[1 - by_color][sq] & type_bb[SILVER] & attackers) return true;

        Bitboard golds = type_bb[GOLD] | type_bb[PROM_PAWN] | type_bb[PROM_LANCE] | type_bb[PROM_KNIGHT] | type_bb[PROM_SILVER];
        if (GOLD_ATTACKS[1 - by_color][sq] & golds & attackers) return true;

        // 2. 玉・馬・龍の1マスの利き
        if (KING_ATTACKS[sq] & (type_bb[KING] | type_bb[PROM_BISHOP] | type_bb[PROM_ROOK]) & attackers) return true;

        // 3. 飛び駒（香・角・馬・飛・龍）。相手にその駒が無ければ利きは計算しない（結果は同じ）
        const Bitboard lances = type_bb[LANCE] & attackers;
        if (lances.is_not_empty() && (lance_attacks(1 - by_color, sq, occ) & lances)) return true;
        const Bitboard bishops = (type_bb[BISHOP] | type_bb[PROM_BISHOP]) & attackers;
        if (bishops.is_not_empty() && (bishop_attacks(sq, occ) & bishops)) return true;
        const Bitboard rooks = (type_bb[ROOK] | type_bb[PROM_ROOK]) & attackers;
        if (rooks.is_not_empty() && (rook_attacks(sq, occ) & rooks)) return true;

        return false;
    }
    // us の玉が from から to へ動いた後に、玉が取られないか（局面を写さずに判定する。do_move して is_attacked と同じ結果）
    bool king_move_safe(int from, int to, int us) const {
        Bitboard occ = occupied();
        occ.clear(from);
        occ.set(to);
        Bitboard attackers = color_bb[1 - us];
        attackers.clear(to);  // 取った駒は利かない
        return !is_attacked_occ(to, 1 - us, occ, attackers);
    }
    // sq に利いている attacker_color の駒のマス（表を引く。駒ごとの利きの向きは、守る側 us の向きの表を逆に使う）
    inline Bitboard get_attackers_to(int sq, int attacker_color) const {
        // 玉の無い側（詰将棋の攻め方など）は king_sq が -1。盤の外のマスには、何も利いていないとする
        if (sq < 0 || sq >= 81) return Bitboard();
        const int us = 1 - attacker_color;
        const Bitboard occ = occupied();
        const Bitboard golds = type_bb[GOLD] | type_bb[PROM_PAWN] | type_bb[PROM_LANCE] | type_bb[PROM_KNIGHT] | type_bb[PROM_SILVER];
        Bitboard a = (PAWN_ATTACKS[us][sq] & type_bb[PAWN])
                   | (KNIGHT_ATTACKS[us][sq] & type_bb[KNIGHT])
                   | (SILVER_ATTACKS[us][sq] & type_bb[SILVER])
                   | (GOLD_ATTACKS[us][sq] & golds)
                   | (KING_ATTACKS[sq] & (type_bb[KING] | type_bb[PROM_BISHOP] | type_bb[PROM_ROOK]))
                   | (lance_attacks(us, sq, occ) & type_bb[LANCE])
                   | (rook_attacks(sq, occ) & (type_bb[ROOK] | type_bb[PROM_ROOK]))
                   | (bishop_attacks(sq, occ) & (type_bb[BISHOP] | type_bb[PROM_BISHOP]));
        return a & color_bb[attacker_color];
    }
    Bitboard get_pinned(int us) const {
        Bitboard pinned;
        int ksq = king_sq[us];
        if (ksq == -1) return pinned;

        int them = 1 - us;
        Bitboard occ = occupied();

        // 相手の飛び駒（飛・角・香・龍・馬）
        Bitboard sliders = (type_bb[ROOK] | type_bb[PROM_ROOK] | type_bb[BISHOP] | type_bb[PROM_BISHOP] | type_bb[LANCE]) & color_bb[them];

        Bitboard temp_sliders = sliders;
        while (temp_sliders) {
            int s = temp_sliders.pop_lsb();

            // 玉との間に直線関係がなければ無視
            if (!LINE_BB[ksq][s]) continue;

            // ==========================================
            // ★究極のバグ修正：飛車が斜めにピンしたり、角が縦横にピンする「幻のピン」を防ぐ
            // ==========================================
            int kx = ksq % 9, ky = ksq / 9;
            int sx = s % 9, sy = s / 9;
            int dx = std::abs(kx - sx);
            int dy = std::abs(ky - sy);

            if (dx == dy) {
                // 斜めの線なら、角か馬でなければピンできない
                if (!type_bb[BISHOP].test(s) && !type_bb[PROM_BISHOP].test(s)) continue;
            }
            else {
                // 縦横の線なら、飛・龍・香でなければピンできない
                if (!type_bb[ROOK].test(s) && !type_bb[PROM_ROOK].test(s) && !type_bb[LANCE].test(s)) continue;

                // 香車の場合、前方にしか飛ばないので向きをチェック
                if (type_bb[LANCE].test(s)) {
                    if (them == BLACK && ky >= sy) continue; // 先手(0)の香は上(yが減る方向)にしか利かない
                    if (them == WHITE && ky <= sy) continue; // 後手(1)の香は下(yが増える方向)にしか利かない
                }
            }

            // 玉と飛び駒の「間」にある駒を取得
            Bitboard bet = BETWEEN_BB[ksq][s] & occ;

            // 間に駒が「ちょうど1つ」ある場合のみピンが発生
            if (bet) {
                int blocker = bet.pop_lsb();
                if (!bet) { // pop_lsb後にもう駒が残っていなければ（＝1つだけなら）
                    if (color_bb[us].test(blocker)) {
                        pinned.set(blocker); // それが自分の駒ならピン認定！
                    }
                }
            }
        }
        return pinned;
    }
};




// CapturesOnly なら、相手の駒を取る手だけを作る（打つ手は作らない）。並びは、全部を作ったときの取る手の並びと同じ
template <bool CapturesOnly>
inline Move* generate_moves_impl(const Position& pos, Move* move_list) {
    int us = pos.turn;
    int opp = 1 - us;
    Bitboard target_sq = CapturesOnly ? pos.color_bb[opp] : pos.targets(us);
    const Bitboard occ = pos.occupied();
    Bitboard empty_sq = ~occ;

    // 【歩の移動】
    Bitboard pawns = pos.type_bb[PAWN] & pos.color_bb[us];
    while (pawns) {
        int from = pawns.pop_lsb();
        Bitboard attacks = PAWN_ATTACKS[us][from] & target_sq;
        while (attacks) {
            int to = attacks.pop_lsb();
            int to_y = to / 9; int from_y = from / 9;
            bool promote_zone = (us == BLACK) ? (to_y <= 2 || from_y <= 2) : (to_y >= 6 || from_y >= 6);
            bool must_promote = (us == BLACK) ? (to_y == 0) : (to_y == 8);

            if (promote_zone) *move_list++ = { from, to, PAWN, true, false };
            if (!must_promote) *move_list++ = { from, to, PAWN, false, false };
        }
    }

    // 【桂馬の移動】
    Bitboard knights = pos.type_bb[KNIGHT] & pos.color_bb[us];
    while (knights) {
        int from = knights.pop_lsb();
        Bitboard attacks = KNIGHT_ATTACKS[us][from] & target_sq;
        while (attacks) {
            int to = attacks.pop_lsb();

            int to_y = to / 9; int from_y = from / 9;
            bool promote_zone = (us == BLACK) ? (to_y <= 2 || from_y <= 2) : (to_y >= 6 || from_y >= 6);
            // 桂馬は1段目・2段目(後手なら8段目・9段目)に行った時は強制成り！
            bool must_promote = (us == BLACK) ? (to_y <= 1) : (to_y >= 7);

            if (promote_zone) *move_list++ = { from, to, KNIGHT, true, false };
            if (!must_promote) *move_list++ = { from, to, KNIGHT, false, false };
        }
    }

    // 【歩の打牌 (Drop)】
    if (!CapturesOnly && pos.hand[us][PAWN] > 0) {
        Bitboard valid_drops = empty_sq;
        // 行き所のない1段目を消す
        valid_drops = valid_drops & ~RANK_MASKS[us][(us == BLACK) ? 0 : 8];

        // 二歩の排除
        Bitboard my_pawns = pos.type_bb[PAWN] & pos.color_bb[us];
        for (int x = 0; x < 9; ++x) {
            if (my_pawns & FILE_MASKS[x]) {
                valid_drops = valid_drops & ~FILE_MASKS[x];
            }
        }

        while (valid_drops) {
            int to = valid_drops.pop_lsb();
            *move_list++ = { -1, to, PAWN, false, true };
        }
    }

    // 【香・桂・銀・金・角・飛の打牌 (Drop)】
    for (int type = LANCE; type <= ROOK; ++type) {
        if (!CapturesOnly && pos.hand[us][type] > 0) {
            Bitboard valid_drops = empty_sq;

            // 香車は行き所のない1段目(後手は9段目)には打てない
            if (type == LANCE) {
                valid_drops = valid_drops & ~RANK_MASKS[us][(us == BLACK) ? 0 : 8];
            }
            // 桂馬は行き所のない1・2段目(後手は8・9段目)には打てない
            else if (type == KNIGHT) {
                valid_drops = valid_drops & ~RANK_MASKS[us][(us == BLACK) ? 0 : 8];
                valid_drops = valid_drops & ~RANK_MASKS[us][(us == BLACK) ? 1 : 7];
            }
            // 銀・金・角・飛はどこに打ってもOK（そのまま）

            while (valid_drops) {
                int to = valid_drops.pop_lsb();
                *move_list++ = { -1, to, type, false, true };
            }
        }
    }

    // 【銀の移動】
    Bitboard silvers = pos.type_bb[SILVER] & pos.color_bb[us];
    while (silvers) {
        int from = silvers.pop_lsb();
        Bitboard attacks = SILVER_ATTACKS[us][from] & target_sq;
        while (attacks) {
            int to = attacks.pop_lsb();
            int to_y = to / 9; int from_y = from / 9;
            bool promote_zone = (us == BLACK) ? (to_y <= 2 || from_y <= 2) : (to_y >= 6 || from_y >= 6);

            *move_list++ = { from, to, SILVER, false, false };
            if (promote_zone) *move_list++ = { from, to, SILVER, true, false };
        }
    }

    // 【金、および金と同じ動きをする成駒（と金・成香・成桂・成銀）の移動】
    // ビット演算 OR (|) で該当する駒を全てかき集める！
    Bitboard golds = (pos.type_bb[GOLD] | pos.type_bb[PROM_PAWN] |
        pos.type_bb[PROM_LANCE] | pos.type_bb[PROM_KNIGHT] |
        pos.type_bb[PROM_SILVER]) & pos.color_bb[us];
    while (golds) {
        int from = golds.pop_lsb();
        Bitboard attacks = GOLD_ATTACKS[us][from] & target_sq;
        // from のマスにある駒の「本当の種類」（金・と金・成香・成桂・成銀のどれか）。マスごとに1回だけ調べる
        const int real_type = pos.type_bb[PROM_PAWN].test(from) ? PROM_PAWN
                            : pos.type_bb[PROM_LANCE].test(from) ? PROM_LANCE
                            : pos.type_bb[PROM_KNIGHT].test(from) ? PROM_KNIGHT
                            : pos.type_bb[PROM_SILVER].test(from) ? PROM_SILVER : GOLD;
        while (attacks) {
            int to = attacks.pop_lsb();
            *move_list++ = { from, to, real_type, false, false }; // 金や成駒はそれ以上成れない
        }
    }

    // 【玉の移動】
    Bitboard kings = pos.type_bb[KING] & pos.color_bb[us];
    while (kings) {
        int from = kings.pop_lsb();
        Bitboard attacks = KING_ATTACKS[from] & target_sq;
        while (attacks) {
            int to = attacks.pop_lsb();
            *move_list++ = { from, to, KING, false, false };
        }
    }
    Bitboard lances = pos.type_bb[LANCE] & pos.color_bb[us];
    while (lances) {
        int from = lances.pop_lsb();
        Bitboard attacks = lance_attacks(us, from, occ) & target_sq;
        while (attacks) {
            int to = attacks.pop_lsb();
            int to_y = to / 9; int from_y = from / 9;
            bool promote_zone = (us == BLACK) ? (to_y <= 2 || from_y <= 2) : (to_y >= 6 || from_y >= 6);
            bool must_promote = (us == BLACK) ? (to_y == 0) : (to_y == 8); // 1段目(9段目)は強制成り

            if (promote_zone) *move_list++ = { from, to, LANCE, true, false };
            if (!must_promote) *move_list++ = { from, to, LANCE, false, false };
        }
    }

    // 【角と馬の移動】
    Bitboard bishops = (pos.type_bb[BISHOP] | pos.type_bb[PROM_BISHOP]) & pos.color_bb[us];
    while (bishops) {
        int from = bishops.pop_lsb();
        Bitboard attacks = bishop_attacks(from, occ); // 斜め4方向

        bool is_promoted = pos.type_bb[PROM_BISHOP].test(from);
        if (is_promoted) attacks = attacks | KING_ATTACKS[from]; // 馬なら玉の動きを追加！

        attacks = attacks & target_sq;

        while (attacks) {
            int to = attacks.pop_lsb();
            int to_y = to / 9; int from_y = from / 9;
            bool promote_zone = (us == BLACK) ? (to_y <= 2 || from_y <= 2) : (to_y >= 6 || from_y >= 6);

            *move_list++ = { from, to, is_promoted ? PROM_BISHOP : BISHOP, false, false };
            if (!is_promoted && promote_zone) {
                *move_list++ = { from, to, BISHOP, true, false };
            }
        }
    }

    // 【飛車と龍の移動】
    Bitboard rooks = (pos.type_bb[ROOK] | pos.type_bb[PROM_ROOK]) & pos.color_bb[us];
    while (rooks) {
        int from = rooks.pop_lsb();
        Bitboard attacks = rook_attacks(from, occ); // 上下左右

        bool is_promoted = pos.type_bb[PROM_ROOK].test(from);
        if (is_promoted) attacks = attacks | KING_ATTACKS[from]; // 龍なら玉の動きを追加！

        attacks = attacks & target_sq;

        while (attacks) {
            int to = attacks.pop_lsb();
            int to_y = to / 9; int from_y = from / 9;
            bool promote_zone = (us == BLACK) ? (to_y <= 2 || from_y <= 2) : (to_y >= 6 || from_y >= 6);

            *move_list++ = { from, to, is_promoted ? PROM_ROOK : ROOK, false, false };
            if (!is_promoted && promote_zone) {
                *move_list++ = { from, to, ROOK, true, false };
            }
        }
    }


    return move_list;
}

// 疑似合法手（打つ手も含めて全部）
inline Move* generate_moves_simple(const Position& pos, Move* move_list) {
    return generate_moves_impl<false>(pos, move_list);
}
// 相手の駒を取る疑似合法手だけ（generate_moves_simple の結果から取る手だけを、同じ順に残したものと同じ）
inline Move* generate_captures(const Position& pos, Move* move_list) {
    return generate_moves_impl<true>(pos, move_list);
}


inline bool has_legal_moves(const Position& pos) {
    Move temp_moves[MAX_LEGAL_MOVES];
    Move* temp_end = generate_moves_simple(pos, temp_moves);
    int us = pos.turn; int opp = 1 - us;

    Bitboard checkers = pos.get_attackers_to(pos.king_sq[us], opp);
    Bitboard pinned = pos.get_pinned(us);

    // ★ if (checkers) ではなく is_not_empty() を使う
    if (checkers.is_not_empty()) {
        Bitboard target_sq;
        int checker_sq = checkers.pop_lsb();
        if (checkers.is_not_empty()) target_sq = Bitboard(0, 0); // 両王手
        else { target_sq = BETWEEN_BB[pos.king_sq[us]][checker_sq]; target_sq.set(checker_sq); }

        for (Move* m = temp_moves; m != temp_end; ++m) {
            if (m->type == KING) {
                if (pos.king_move_safe(m->from, m->to, us)) return true;
            }
            else if (target_sq.test(m->to)) {
                // 打つ手は動かす駒が無いので、ピンを見ない（from = -1 で表を引かない）
                if (m->is_drop || !pinned.test(m->from) || LINE_BB[pos.king_sq[us]][m->from].test(m->to)) return true;
            }
        }
        return false;
    }

    // 王手されていない場合
    for (Move* m = temp_moves; m != temp_end; ++m) {
        if (m->type == KING) {
            if (pos.king_move_safe(m->from, m->to, us)) return true;
        }
        else {
            if (m->is_drop) return true;
            if (!pinned.test(m->from) || LINE_BB[pos.king_sq[us]][m->from].test(m->to)) return true;
        }
    }
    return false;
}

// ★ 修正版：本番の手生成（王手回避フィルター付き）
inline Move* generate_moves(const Position& pos, Move* move_list) {
    int us = pos.turn; int opp = 1 - us;
    Bitboard checkers = pos.get_attackers_to(pos.king_sq[us], opp);

    Move temp_moves[MAX_LEGAL_MOVES];
    Move* temp_end = generate_moves_simple(pos, temp_moves);
    Bitboard pinned = pos.get_pinned(us);

    // 1. 王手されている場合（爆速フィルター）
    if (checkers.is_not_empty()) {
        Bitboard target_sq;
        int checker_sq = checkers.pop_lsb();
        if (checkers.is_not_empty()) target_sq = Bitboard(0, 0);
        else { target_sq = BETWEEN_BB[pos.king_sq[us]][checker_sq]; target_sq.set(checker_sq); }

        for (Move* m = temp_moves; m != temp_end; ++m) {
            if (m->type == KING) {
                if (pos.king_move_safe(m->from, m->to, us)) *move_list++ = *m;
            }
            else if (target_sq.test(m->to)) { // ターゲットマスのみを通す！
                // 打つ手は動かす駒が無いので、ピンを見ない（from = -1 で表を引かない）
                if (m->is_drop || !pinned.test(m->from) || LINE_BB[pos.king_sq[us]][m->from].test(m->to)) {
                    if (m->is_drop && m->type == PAWN) { // 打ち歩詰めチェック
                        Position next_pos = pos; next_pos.do_move(*m);
                        if (next_pos.is_attacked(next_pos.king_sq[opp], us)) {
                            if (!has_legal_moves(next_pos)) continue;
                        }
                    }
                    *move_list++ = *m;
                }
            }
        }
        return move_list;
    }

    // 2. 王手されていない場合（通常のフィルター）
    for (Move* m = temp_moves; m != temp_end; ++m) {
        if (m->type == KING) {
            if (!pos.king_move_safe(m->from, m->to, us)) continue;
        }
        else {
            if (!m->is_drop && pinned.test(m->from)) {
                if (!LINE_BB[pos.king_sq[us]][m->from].test(m->to)) continue;
            }
        }
        if (m->is_drop && m->type == PAWN) {
            Position next_pos = pos; next_pos.do_move(*m);
            if (next_pos.is_attacked(next_pos.king_sq[opp], us)) {
                if (!has_legal_moves(next_pos)) continue;
            }
        }
        *move_list++ = *m;
    }
    return move_list;
}