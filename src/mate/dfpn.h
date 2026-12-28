#pragma once
// 詰み探索（df-pn）。Dainagon の dfpn.h と同じ使い方（DfpnSearcher・DfpnNode・DFPN_TT_SIZE・DFPN_INF）のまま、中身を作り直したもの。
//
// 作りの要点
//   1. 表の項目は小さな固定の大きさ（手の配列を持たない）。8 項目を 1 か所に束ね、同じ盤面（持ち駒を除く）の項目を並べる。
//   2. 持ち駒の優越：攻め方の持ち駒 H で詰むなら、H 以上の持ち駒でも詰む。H で詰まないなら、H 以下でも詰まない。
//      詰んだ局面には「詰みに要る最小の持ち駒（証明駒）」を書き、別の手順で来た局面（持ち駒が多い）でも詰みとして使う。
//   3. 閾値に余裕（1 + ε）を持たせて、兄弟の間の行き来を減らす。
//   4. 深さの上限を大きくする（長手数の詰将棋のため）。読み筋の上の同じ局面（連続王手の千日手）は不詰として扱う。
//   5. 詰みの読み筋は、表の「詰みまでの手数」をたどって作る（攻め方は短い方、玉方は長い方）。
//
// 正しさ：詰みと判定するのは、表が「詰み」を示す局面だけで、その元は、玉方に合法な手が無い局面（王手されている）から、
// 攻め方の王手・玉方の全ての応手をたどった結果。不詰の判定（千日手・深さの上限）は詰みを増やす向きには働かないので、
// 「詰みでない局面を詰みと言う」ことは、持ち駒の優越の例外（玉方の持ち駒が減ったために、打ち歩詰めで王手が反則になる場合）
// を除いて起きない。
#include <vector>
#include <string>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <memory>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include "shogi_utils.h"
#include "zobrist.h"

const int DFPN_INF = 999999;
// 表の大きさ（項目の数、2 のべき乗）。定義は使う側に置く（Dainagon は chunagon の .cpp、Nuenagon は src/mate/dfpn_tt_size.cpp）。
// Dainagon の dfpn.h と同じ宣言にして、このファイルをそのまま入れ替えられるようにする
extern int DFPN_TT_SIZE;

// 表の 1 項目（24 バイト）。key が 0 なら空
struct DfpnNode {
    uint64_t key = 0;     // 持ち駒を除いた盤面と手番の鍵（0 は使わない）
    uint32_t hand = 0;    // 攻め方の持ち駒（詰みなら証明駒、不詰なら反証駒、それ以外はその局面の持ち駒）
    uint32_t pn = 1;      // 証明数（0 = 詰み）
    uint32_t dn = 1;      // 反証数（0 = 不詰）
    uint16_t len = 0;     // 詰みまでの手数（詰みのときだけ）
    uint16_t amount = 0;  // この局面に使った手間（置き換えの目安）
};

namespace dfpn_detail {

constexpr uint32_t kInf = 0x3fffffff;
constexpr int kMaxDepth = 4000;   // 読み筋の長さの上限（ミクロコスモスの 1525 手より十分長く）
constexpr int kCluster = 8;       // 1 か所に束ねる項目の数

// 持ち駒の詰め方（歩 5 ビット、香・桂・銀・金 3 ビット、角・飛 2 ビット）。添え字は駒の種類（PAWN=1 … ROOK=7）
constexpr int kHandShift[8] = {0, 0, 5, 8, 11, 14, 17, 19};
constexpr uint32_t kHandMask[8] = {0, 31, 7, 7, 7, 7, 3, 3};

inline int hand_count(uint32_t h, int t) { return (int)((h >> kHandShift[t]) & kHandMask[t]); }
inline uint32_t hand_set(uint32_t h, int t, int n) {
    return (h & ~(kHandMask[t] << kHandShift[t])) | ((uint32_t)n << kHandShift[t]);
}
inline uint32_t hand_pack(const int* hc) {  // hc[1..7]
    uint32_t h = 0;
    for (int t = 1; t <= 7; t++) h = hand_set(h, t, std::min<int>(hc[t], (int)kHandMask[t]));
    return h;
}
// a が b 以上（どの駒も a の方が多いか同じ）
inline bool hand_ge(uint32_t a, uint32_t b) {
    for (int t = 1; t <= 7; t++) if (hand_count(a, t) < hand_count(b, t)) return false;
    return true;
}
inline uint32_t hand_max(uint32_t a, uint32_t b) {
    uint32_t h = 0;
    for (int t = 1; t <= 7; t++) h = hand_set(h, t, std::max(hand_count(a, t), hand_count(b, t)));
    return h;
}
inline uint32_t hand_min(uint32_t a, uint32_t b) {
    uint32_t h = 0;
    for (int t = 1; t <= 7; t++) h = hand_set(h, t, std::min(hand_count(a, t), hand_count(b, t)));
    return h;
}

// 詰み探索の局面：ビットボードの局面に、駒の配置（Board と同じ表し方：種類 + 後手なら 16）と盤面の鍵を足したもの
struct MPos {
    Position p;
    uint8_t pc[81];
    uint64_t bkey = 0;

    void from_board(const Board& b) {
        p = b.bit_pos;
        bkey = 0;
        // 玉の位置は盤から数え直す（玉の無い攻め方に、前の局面の玉の位置が残っていることがあるため）
        p.king_sq[BLACK] = p.king_sq[WHITE] = -1;
        for (int sq = 0; sq < 81; sq++) {
            const int v = b.pieces[sq];
            pc[sq] = (uint8_t)v;
            if (v && (v & 15) == KING) p.king_sq[v > 16 ? WHITE : BLACK] = sq;
            if (v) bkey ^= ZOBRIST_BOARD[v > 16 ? WHITE : BLACK][v & 15][sq];
        }
        if (p.turn == WHITE) bkey ^= ZOBRIST_TURN;
        if (bkey == 0) bkey = 1;
    }
    void do_move(const Move& m) {
        bkey = key_after(m);
        const int us = p.turn;
        if (m.is_drop) {
            pc[m.to] = (uint8_t)(m.type + (us == WHITE ? 16 : 0));
        } else {
            const int t = pc[m.from] & 15;
            pc[m.from] = 0;
            pc[m.to] = (uint8_t)(t + (m.is_promote ? 8 : 0) + (us == WHITE ? 16 : 0));
        }
        p.do_move(m);
    }
    // 手を指した後の盤面の鍵（局面は動かさない）
    uint64_t key_after(const Move& m) const {
        const int us = p.turn, them = 1 - us;
        uint64_t k = bkey;
        if (m.is_drop) k ^= ZOBRIST_BOARD[us][m.type][m.to];
        else {
            const int t = pc[m.from] & 15;
            k ^= ZOBRIST_BOARD[us][t][m.from];
            const int cap = pc[m.to];
            if (cap) k ^= ZOBRIST_BOARD[them][cap & 15][m.to];
            k ^= ZOBRIST_BOARD[us][t + (m.is_promote ? 8 : 0)][m.to];
        }
        k ^= ZOBRIST_TURN;
        return k ? k : 1;
    }
    uint32_t hand_of(int color) const { return hand_pack(p.hand[color]); }
};

struct Child {
    Move m;
    uint64_t key;
    uint32_t hand;   // 子の局面の攻め方の持ち駒
};

struct Probe {
    uint32_t pn = 1, dn = 1;
    uint16_t len = 0;
    uint32_t hand = 0;  // 詰み・不詰の項目の持ち駒（証明駒・反証駒）
    int dep = 1 << 30;  // 不詰が読み筋の上の局面（千日手）に頼るとき、その局面の深さ。頼らなければ大きな値
    bool found = false; // 表に項目があった
    uint16_t long_len = 0;  // 手数の上限つきで引いたとき、上限より長くて使えなかった詰みの手数（一番短いもの。無ければ 0）
};
constexpr uint16_t kLoopLen = 0xffff;  // 千日手に頼る不詰の印。頼った局面の鍵の下位 48 ビットを pn と amount に書く
// 千日手に頼る不詰の項目は、根からその局面までの読み筋がまったく同じときだけ使う（読み筋の鍵の 36 ビットと、
// 頼った局面の深さ 12 ビットを、pn と amount に書く）。別の手順で来たときは使わない（千日手の局面が読み筋に無いかもしれないため）
constexpr uint64_t kPathMask = (1ull << 36) - 1;
constexpr uint64_t kNoPath = ~0ull;
inline uint64_t path_mix(uint64_t ph, uint64_t fk) { return (ph ^ fk) * 0x9FB21C651E98DF25ull + 0x632BE59BD9B4E019ull; }
constexpr int kNoDep = 1 << 30;
// 不詰の項目の len：手数の上限なしの不詰（本当に詰まない）は kNoLimit。手数の上限つきで読んだときの不詰は、
// その節点から残っていた手数（この手数以内では詰まない）
constexpr uint16_t kNoLimit = 0xfffe;

// 表（いくつかの探索スレッドで共有する）。並列のときは、束ごとの小さな鍵で守る
struct SharedTT {
    std::vector<DfpnNode> tt;
    uint64_t mask = 0;
    std::unique_ptr<std::atomic<uint8_t>[]> locks;
    bool mt = false;                       // 並列で使っている
    std::atomic<bool> stop{false};         // どれかのスレッドが根を解いた（または打ち切った）
    std::atomic<long long> nodes{0};       // 全スレッドのノード数（並列のとき）
    std::atomic<uint8_t> active[1 << 20];  // いまどれかのスレッドが読んでいる局面の数（仮の証明数に使う）
    void init(int size) {
        tt.assign(size, DfpnNode{});
        mask = (uint64_t)(size - 1) & ~(uint64_t)(kCluster - 1);
        const size_t n = (size_t)size / kCluster;
        locks.reset(new std::atomic<uint8_t>[n]);
        for (size_t i = 0; i < n; i++) locks[i].store(0, std::memory_order_relaxed);
    }
    DfpnNode* cluster(uint64_t key) { return &tt[key & mask]; }
    void lock(uint64_t key) {
        if (!mt) return;
        std::atomic<uint8_t>& l = locks[(key & mask) / kCluster];
        while (l.exchange(1, std::memory_order_acquire)) {
            while (l.load(std::memory_order_relaxed)) {}
        }
    }
    void unlock(uint64_t key) {
        if (!mt) return;
        locks[(key & mask) / kCluster].store(0, std::memory_order_release);
    }
};
struct TTLock {
    SharedTT& s; uint64_t k;
    TTLock(SharedTT& st, uint64_t key) : s(st), k(key) { s.lock(k); }
    ~TTLock() { s.unlock(k); }
};

}  // namespace dfpn_detail

class DfpnSearcher {
    using MPos = dfpn_detail::MPos;
    using Child = dfpn_detail::Child;
    using Probe = dfpn_detail::Probe;

private:
    std::shared_ptr<dfpn_detail::SharedTT> st_;  // 表（並列の探索スレッドと共有する）
    std::atomic<bool>* searching_flag;
    int threads_ = 1;
    int tid_ = 0;  // 並列のときのスレッドの番号（0 が呼んだスレッド）
    bool abort_search = false;
    std::string best_mate_move = "";
    int mate_length = 0;
    long long node_count = 0;
    int tt_size = DFPN_TT_SIZE;  // この探索の表の大きさ（インスタンスごと。共有の変数は書き換えない）
    long long deadline_ms = 0;   // 締め切り（std::chrono::steady_clock のミリ秒）。0 は無し
    int attacker = BLACK;        // 攻め方（根の手番）

    std::vector<MPos> stack_;                 // 深さごとの局面
    std::vector<std::vector<Child>> kids_;    // 深さごとの子（手と、指した後の鍵・持ち駒）
    std::unordered_map<uint64_t, int> path_;  // 読み筋の上の局面 → 深さ（千日手の検出）
    std::vector<uint64_t> ph_;
    std::unordered_map<uint64_t, std::vector<std::pair<uint32_t, int>>> pathb_;  // 読み筋の上の盤面 → (攻め方の持ち駒, 深さ)
public:
    bool inferior_loop_ = false; // 劣った繰り返しも千日手として扱う（ミクロコスモスで遅くなったので既定オフ）
    int eps8_ = 2;               // 閾値の余裕 ε（8 分の）
    int pv_bias_ = 0;            // 最短の読み直しで、前の詰み手順から外れる子の値を何倍にするか（0 なら使わない）
    std::vector<uint64_t> pv_fk_;
    bool pv_bias_or_only_ = false;
    const MPos* root_override_ = nullptr;  // 根を盤でなく、この局面にする（後ろ向きの確かめで使う）
    int vpn_ = 0;                // 仮の証明数の重み（0 なら使わない）
    bool back_pass_ = false;     // 最短の確かめを、詰み手順の終わりから根へ順に行う
    long long back_nodes_ = 4000000;  // その 1 局面あたりのノード数
    bool lb_disproof_ = false;   // 上限つきの不詰に、子から組み立てた手数の下限を書く  // 前の手順から外れる子を後回しにするのは攻め方の局面だけ（玉方の逃れ方はそのまま）
    bool long_pn_ = true;        // 上限より長い詰みしか知らない子の証明数を、はみ出した手数だけ大きくする
    int limit_ = 0;              // 手数の上限（0 なら上限なし）。最短の詰みを確かめるとき使う
    bool shortest_ = false;      // 最短の詰みを求める（既定オフ：実戦の詰み探索は今のまま）
    std::vector<std::string> last_pv_;  // 最後に見つけた詰み手順
private:  // 深さごとの、根からその局面までの読み筋の鍵
    std::vector<uint64_t> path_keys_;  // 深さごとの読み筋の局面
    std::vector<uint64_t> kids_fk_;    // kids_[d] を作った局面の鍵
    struct Scratch {
        std::vector<uint32_t> pn, dn, hand;
        std::vector<uint16_t> len;
        std::vector<int> dep;
        void resize(size_t n) {
            if (pn.size() < n) { pn.resize(n); dn.resize(n); hand.resize(n); len.resize(n); dep.resize(n); }
        }
    };
    std::vector<Scratch> scratch_;    // 深さごとの子の値（確保を繰り返さない）  // 同じものを鍵の下位 32 ビットで（千日手に頼る不詰の項目を確かめる）
    std::vector<Move> genbuf_, lookbuf_;
    MPos look_;
    Move movebuf_[MAX_LEGAL_MOVES];

public:
    long long max_nodes = 10000000;
    void set_searching_flag(std::atomic<bool>* flag) { searching_flag = flag; }
    void set_max_nodes(long long limit) { max_nodes = limit; }
    // 締め切り（steady_clock のミリ秒）。過ぎたら探索を打ち切る（詰みが見つからなかった扱い）
    void set_deadline_ms(long long ms) { deadline_ms = ms; }
    // 表を DFPN_TT_SIZE の大きさで作り直す（Dainagon は DFPN_TT_SIZE を変えてからこれを呼ぶ）
    void resize_hash() {
        tt_size = std::max(dfpn_detail::kCluster, DFPN_TT_SIZE);
        st_->init(tt_size);
    }
    // 探索スレッドの数（1 なら呼んだスレッドだけで読む）
    void set_threads(int n) { threads_ = std::max(1, n); }
    DfpnSearcher(std::atomic<bool>* flag) : DfpnSearcher(flag, DFPN_TT_SIZE) {}
    // table_size は 2 のべき乗。小さい表で足りる探索（N4.1 の根の詰み探索）に使う
    DfpnSearcher(std::atomic<bool>* flag, int table_size)
        : searching_flag(flag), tt_size(std::max(dfpn_detail::kCluster, table_size)) {
        st_ = std::make_shared<dfpn_detail::SharedTT>();
        st_->init(tt_size);
    }
    // 並列の助けのスレッド用：表を共有する
    DfpnSearcher(std::shared_ptr<dfpn_detail::SharedTT> st, std::atomic<bool>* flag, int tid)
        : st_(std::move(st)), searching_flag(flag), tid_(tid) {}

    std::string get_best_mate() const { return best_mate_move; }
    // 見つけた詰みの手数（手番側の初手から、手の数）。見つからなければ 0（N4 の根の詰み探索で使う）
    int get_mate_length() const { return mate_length; }
    long long get_node_count() const { return node_count; }
    long long trace_from_ = 1ll << 62;
    bool dump_all_ = false;
    int trace_maxd_ = 0;
    Move path_moves_[dfpn_detail::kMaxDepth + 2];
    long long trace_reuse_ = 0;
    // 根の証明数・反証数（調べるため）
    uint32_t root_pn = 0, root_dn = 0;

    // 詰みを探す。shortest_ なら、見つけた詰みより 2 手短い上限で読み直すのを、詰まなくなるまで繰り返す
    // （上限つきで詰まないと分かれば、その前に見つけた詰みが最短）。表はそのまま使い回す
    bool search_mate(const Board& root_board) {
        limit_ = 0;
        const bool found = search_once(root_board);
        if (!found || !shortest_) return found;
        if (std::getenv("DFPN_SHORT_LOG")) fprintf(stderr, "shortest: first mate len %d nodes %lld\n", mate_length, node_count);
        long long total = node_count;
        std::string best = best_mate_move;
        std::vector<std::string> best_pv = last_pv_;
        int best_len = mate_length;
        shortest_proved_ = false;
        while (best_len > 1) {
            if (back_pass_) {
                // 後ろ向き：今の詰み手順を終わりから根へたどり、攻め方の局面ごとに「その局面からの手数より 2 手短くは
                // 詰まない」を確かめて表に残す（下限つき）。根まで確かめられれば、それが最短の証明になる。
                // 途中でもっと短い詰みが見つかれば、そこでやめて根から読み直す
                std::vector<MPos> ors;
                MPos pos; pos.from_board(root_board);
                std::vector<Move> mv;
                for (size_t k = 0; k < best_pv.size(); k++) {
                    if ((k % 2) == 0) ors.push_back(pos);
                    gen(pos, (k % 2) == 0, mv);
                    bool hit = false;
                    for (const Move& m : mv) if (move_to_usi(m) == best_pv[k]) { pos.do_move(m); hit = true; break; }
                    if (!hit) { ors.clear(); break; }
                }
                const long long keep_max = max_nodes;
                bool shorter = false, root_proved = false;
                int done_pos = 0;
                for (int i = (int)ors.size() - 1; i >= 0 && total < keep_max; i--) {
                    // その局面から詰みまでの手数の上限。手順の長さでなく、見つけた詰みの手数から数える
                    // （手順は玉方の一番長い逃れ方をたどるとは限らず、短く出ることがある。根では必ず best_len − 2 で確かめる）
                    const int r = i == 0 ? best_len : (int)best_pv.size() - 2 * i;  // 根だけは必ず見つけた手数から
                    if (r - 2 < 1) continue;
                    root_override_ = &ors[i];
                    limit_ = r - 2;
                    max_nodes = std::min<long long>(back_nodes_, keep_max - total);
                    const bool f = search_once(root_board);
                    total += node_count;
                    done_pos++;
                    if (f) { shorter = true; break; }
                    if (i == 0 && root_dn == 0) root_proved = true;
                }
                root_override_ = nullptr;
                max_nodes = keep_max;
                if (std::getenv("DFPN_SHORT_LOG")) fprintf(stderr, "shortest: back pass %d positions, %s, total %lld\n", done_pos, root_proved ? "root proved" : (shorter ? "found shorter" : "incomplete"), total);
                if (root_proved) { shortest_proved_ = true; break; }
            }
            if (pv_bias_) {
                // 前の詰み手順の局面（鍵と持ち駒）を覚える。読み直しで、その手順の上の局面では手順から外れる子を後回しにする
                pv_fk_.clear();
                MPos pos; pos.from_board(root_board);
                std::vector<Move> mv;
                pv_fk_.push_back(full_key(pos.bkey, pos.hand_of(root_board.turn)));
                for (size_t k = 0; k < best_pv.size(); k++) {
                    gen(pos, (k % 2) == 0, mv);
                    bool hit = false;
                    for (const Move& m : mv) if (move_to_usi(m) == best_pv[k]) { pos.do_move(m); hit = true; break; }
                    if (!hit) break;
                    pv_fk_.push_back(full_key(pos.bkey, pos.hand_of(root_board.turn)));
                }
            }
            limit_ = best_len - 2;
            const long long left = max_nodes - total;
            if (left <= 0) break;
            const long long keep_max = max_nodes;
            max_nodes = left;
            const bool f = search_once(root_board);
            max_nodes = keep_max;
            total += node_count;
            if (std::getenv("DFPN_SHORT_LOG")) fprintf(stderr, "shortest: limit %d -> %s len %d nodes %lld total %lld\n", limit_, f ? "mate" : (root_dn == 0 ? "no mate" : "unknown"), f ? mate_length : 0, node_count, total);
            if (f) { best = best_mate_move; best_pv = last_pv_; best_len = mate_length; continue; }
            if (root_dn == 0) shortest_proved_ = true;  // 上限つきで詰まないと分かった：best_len が最短
            break;
        }
        if (best_len <= 1) shortest_proved_ = true;
        limit_ = 0;
        clear();  // 上限つきの不詰が表に残らないように
        node_count = total;
        best_mate_move = best; last_pv_ = best_pv; mate_length = best_len;
        return true;
    }
    bool shortest_proved_ = false;  // 最短であることを確かめ終えた

    bool search_once(const Board& root_board) {
        best_mate_move = "";
        mate_length = 0;
        node_count = 0;
        if (!root_override_ && root_board.bit_pos.king_sq[1 - root_board.turn] < 0) return false;
        if (threads_ > 1 && !root_override_) {
            // 並列：同じ表を使う助けのスレッドを立て、それぞれ根から読む。どれかが根を解いたら全部止める
            st_->mt = true;
            st_->stop = false;
            st_->nodes = 0;
            std::vector<std::unique_ptr<DfpnSearcher>> helpers;
            std::vector<std::thread> ths;
            for (int i = 1; i < threads_; i++) {
                helpers.emplace_back(new DfpnSearcher(st_, searching_flag, i));
                helpers.back()->max_nodes = max_nodes;
                helpers.back()->deadline_ms = deadline_ms;
                helpers.back()->eps8_ = eps8_;
                helpers.back()->inferior_loop_ = inferior_loop_;
                helpers.back()->limit_ = limit_;
                helpers.back()->long_pn_ = long_pn_;
                helpers.back()->pv_bias_ = pv_bias_;
                helpers.back()->pv_fk_ = pv_fk_;
                helpers.back()->vpn_ = vpn_;
                helpers.back()->pv_bias_or_only_ = pv_bias_or_only_;
                helpers.back()->lb_disproof_ = lb_disproof_;
                DfpnSearcher* hp = helpers.back().get();
                ths.emplace_back([hp, &root_board, this] { hp->run_root(root_board); st_->stop = true; });
            }
            run_root(root_board);
            st_->stop = true;
            for (auto& t : ths) t.join();
            for (auto& hp : helpers) node_count += hp->node_count;
            st_->mt = false;
        } else {
            run_root(root_board);
        }

        const Probe r = probe(stack_[0].bkey, stack_[0].hand_of(attacker), dfpn_detail::kNoPath, limit_ > 0 ? limit_ : -1);
        root_pn = r.pn; root_dn = r.dn;
        if (r.pn != 0) return false;
        const std::vector<std::string> pv = get_mate_pv(root_board);
        last_pv_ = pv;
        if (!pv.empty()) {
            best_mate_move = pv[0];
            mate_length = r.len > 0 ? (int)r.len : (int)pv.size();
        }
        // 詰み手が見つからなければ false（「最初の手」は返さない）
        return !best_mate_move.empty();
    }

    // 根から読む（1 つのスレッドの分）
    void run_root(const Board& root_board) {
        abort_search = false;
        attacker = root_override_ ? root_override_->p.turn : root_board.turn;
        if (stack_.size() < (size_t)dfpn_detail::kMaxDepth + 2) {
            stack_.resize(dfpn_detail::kMaxDepth + 2);
            kids_.resize(dfpn_detail::kMaxDepth + 2);
            path_keys_.resize(dfpn_detail::kMaxDepth + 2);
            ph_.resize(dfpn_detail::kMaxDepth + 2);
            kids_fk_.assign(dfpn_detail::kMaxDepth + 2, 0);
            scratch_.resize(dfpn_detail::kMaxDepth + 2);
        }
        path_.clear();
        pathb_.clear();
        std::fill(kids_fk_.begin(), kids_fk_.end(), 0);
        if (root_override_) stack_[0] = *root_override_;
        else stack_[0].from_board(root_board);

        // 根で詰むか不詰と分かるまで（閾値を無限にして）読む
        mid(0, dfpn_detail::kInf, dfpn_detail::kInf);
    }

    void clear() { std::fill(st_->tt.begin(), st_->tt.end(), DfpnNode{}); }

    // 調べるため：根から、攻め方は証明数が一番小さい子、玉方は反証数が一番小さい子をたどり、深さと値を返す
    std::string debug_frontier(const Board& root_board, int every = 100) {
        MPos pos;
        pos.from_board(root_board);
        const int att = root_board.turn;
        std::string outs;
        std::unordered_map<uint64_t, int> seen;
        std::vector<Move> moves;
        int ply = 0;
        for (; ply < dfpn_detail::kMaxDepth; ply++) {
            const uint32_t h = pos.hand_of(att);
            const Probe me = probe(pos.bkey, h);
            const bool is_or = pos.p.turn == att;
            if (ply % every == 0 || me.pn == 0 || me.dn == 0)
                outs += " [" + std::to_string(ply) + " pn=" + std::to_string(me.pn) + " dn=" + std::to_string(me.dn) + "]";
            if (me.pn == 0 || me.dn == 0) break;
            path_[full_key(pos.bkey, h)] = ply;
            gen(pos, is_or, moves);
            if (moves.empty()) break;
            int best = -1; uint32_t bv = 0xffffffff;
            for (size_t i = 0; i < moves.size(); i++) {
                const uint64_t ck = pos.key_after(moves[i]);
                const uint32_t chand = child_hand(pos, moves[i], is_or, h);
                if (seen.count(full_key(ck, chand))) continue;
                const Probe c = probe(ck, chand);
                const uint32_t v = is_or ? c.pn : c.dn;
                if (false) outs += "{" + move_to_usi(moves[i]) + ":" + std::to_string(c.pn) + "/" + std::to_string(c.dn) + (c.dep < (1 << 30) ? "L" + std::to_string(c.dep) : "") + "}";
                if (v < bv) { bv = v; best = (int)i; }
            }
            if (best < 0) { outs += " loop"; break; }
            if (ply < 12 || dump_all_) outs += " " + move_to_usi(moves[best]);
            pos.do_move(moves[best]);
            seen[full_key(pos.bkey, pos.hand_of(att))] = 1;
        }
        path_.clear();
        return "frontier ply=" + std::to_string(ply) + outs;
    }

    // 詰みの読み筋：攻め方は詰みまでの手数が短い子、玉方は長い子をたどる（表が詰みを示す間だけ）
    std::vector<std::string> get_mate_pv(Board root_board) {
        std::vector<std::string> pv;
        MPos pos;
        if (root_override_) pos = *root_override_;
        else pos.from_board(root_board);
        const int att = pos.p.turn;
        std::unordered_map<uint64_t, int> seen;
        std::vector<Move> moves;
        for (int ply = 0; ply < dfpn_detail::kMaxDepth; ply++) {
            const uint32_t h = pos.hand_of(att);
            const int rem = limit_ > 0 ? std::max(0, limit_ - ply) : -1;  // 上限つきで読んだ表なら、残りの手数で引く
            const Probe me = probe(pos.bkey, h, dfpn_detail::kNoPath, rem);
            if (me.pn != 0) break;
            const bool is_or = pos.p.turn == att;
            gen(pos, is_or, moves);
            if (moves.empty()) break;  // 玉方に手が無い：詰み
            int best = -1;
            int best_len = is_or ? (1 << 30) : -1;
            for (size_t i = 0; i < moves.size(); i++) {
                const uint64_t ck = pos.key_after(moves[i]);
                const uint32_t chand = child_hand(pos, moves[i], is_or, h);
                if (seen.count(full_key(ck, chand))) continue;
                const Probe c = probe(ck, chand, dfpn_detail::kNoPath, rem > 0 ? rem - 1 : rem);
                if (c.pn != 0) continue;
                if (is_or ? (int)c.len < best_len : (int)c.len > best_len) { best_len = c.len; best = (int)i; }
            }
            if (best < 0) break;
            pv.push_back(move_to_usi(moves[best]));
            pos.do_move(moves[best]);
            seen[full_key(pos.bkey, pos.hand_of(att))] = 1;
        }
        return pv;
    }

private:
    static uint64_t full_key(uint64_t key, uint32_t hand) { return key ^ ((uint64_t)hand * 0x9E3779B97F4A7C15ull); }

    static uint32_t child_hand(const MPos& pos, const Move& m, bool is_or, uint32_t h) {
        using namespace dfpn_detail;
        if (!is_or) return h;  // 玉方の手では、攻め方の持ち駒は変わらない
        if (m.is_drop) return hand_set(h, m.type, hand_count(h, m.type) - 1);
        const int cap = pos.pc[m.to];
        if (cap) {
            int t = cap & 15;
            if (t > 8) t -= 8;
            if (t >= 1 && t <= 7) return hand_set(h, t, std::min<int>(hand_count(h, t) + 1, (int)kHandMask[t]));
        }
        return h;
    }

    // 子の局面の手：攻め方は王手だけ、玉方は合法手すべて（王手されているので応手）
    void gen(const MPos& pos, bool is_or, std::vector<Move>& out) {
        out.clear();
        const int us = pos.p.turn, them = 1 - us;
        if (is_or) {
            const int ksq = pos.p.king_sq[them];
            if (ksq < 0) return;
            if (pos.p.king_sq[us] >= 0 && pos.p.is_attacked(pos.p.king_sq[us], them)) gen_slow(pos, true, out);  // 攻め方が王手されている（実戦の局面）
            else gen_checks(pos, out);
        } else {
            if (pos.p.king_sq[us] < 0 || !pos.p.is_attacked(pos.p.king_sq[us], them)) gen_slow(pos, false, out);
            else gen_evasions(pos, out);
        }
#ifdef DFPN_VERIFY_GEN
        std::vector<Move> slow;
        gen_slow(pos, is_or, slow);
        auto keyf = [](const Move& m) { return ((m.from + 2) * 128 + m.to) * 64 + m.type * 2 + (m.is_promote ? 1 : 0) + (m.is_drop ? 100000000 : 0); };
        std::vector<int> a, b;
        for (auto& m : out) a.push_back(keyf(m));
        for (auto& m : slow) b.push_back(keyf(m));
        std::sort(a.begin(), a.end()); std::sort(b.begin(), b.end());
        if (a != b) { fprintf(stderr, "DFPN gen mismatch is_or=%d fast=%zu slow=%zu\n", (int)is_or, a.size(), b.size()); abort(); }
#endif
        if (is_or) order_or(pos, out, pos.p.king_sq[them]);
        else order_and(pos, out);
    }

    // 合法手を全部作ってから選ぶ（遅いが確かな形）。攻め方は王手だけ残す
    void gen_slow(const MPos& pos, bool is_or, std::vector<Move>& out) {
        out.clear();
        Move* end = generate_moves(pos.p, movebuf_);
        if (!is_or) { out.assign(movebuf_, end); return; }
        const int ksq = pos.p.king_sq[1 - pos.p.turn];
        for (Move* m = movebuf_; m != end; ++m) if (gives_check(pos, *m, ksq)) out.push_back(*m);
    }

    // 駒 t（今の種類）を from から to へ動かす手を、成り・不成の決まりどおりに並べる
    static void push_variants(int from, int to, int t, int us, std::vector<Move>& out) {
        const int ty = to / 9, fy = from / 9;
        const bool zone = us == BLACK ? (ty <= 2 || fy <= 2) : (ty >= 6 || fy >= 6);
        switch (t) {
        case PAWN: case LANCE: {
            const bool must = us == BLACK ? ty == 0 : ty == 8;
            if (zone) out.push_back({from, to, t, true, false});
            if (!must) out.push_back({from, to, t, false, false});
            break;
        }
        case KNIGHT: {
            const bool must = us == BLACK ? ty <= 1 : ty >= 7;
            if (zone) out.push_back({from, to, t, true, false});
            if (!must) out.push_back({from, to, t, false, false});
            break;
        }
        case SILVER: case BISHOP: case ROOK:
            out.push_back({from, to, t, false, false});
            if (zone) out.push_back({from, to, t, true, false});
            break;
        default:
            out.push_back({from, to, t, false, false});
        }
    }

    // 打つ手が行き所・二歩の決まりに合うマス
    static Bitboard drop_squares(const Position& p, int t, int us, Bitboard tg) {
        if (t == PAWN || t == LANCE || t == KNIGHT) tg = tg & ~RANK_MASKS[us][us == BLACK ? 0 : 8];
        if (t == KNIGHT) tg = tg & ~RANK_MASKS[us][us == BLACK ? 1 : 7];
        if (t == PAWN) {
            const Bitboard mine = p.type_bb[PAWN] & p.color_bb[us];
            for (int x = 0; x < 9; x++) if ((mine & FILE_MASKS[x]).is_not_empty()) tg = tg & ~FILE_MASKS[x];
        }
        return tg;
    }

    // 打ち歩詰めか（歩を打って相手の玉に王手し、相手に合法手が無い）
    static bool pawn_drop_mate(const Position& p, int to) {
        const int us = p.turn;
        const int k = p.king_sq[1 - us];
        if (k < 0 || !PAWN_ATTACKS[us][to].test(k)) return false;
        Position q = p;
        q.do_move(Move{-1, to, PAWN, false, true});
        return !has_legal_moves(q);
    }

    // 攻め方の王手だけを作る（攻め方は王手されていない）
    void gen_checks(const MPos& pos, std::vector<Move>& out) {
        const Position& p = pos.p;
        const int us = p.turn, them = 1 - us;
        const int ksq = p.king_sq[them];
        const Bitboard occ = p.occupied();
        const Bitboard empty = ~occ;
        const Bitboard ours = p.color_bb[us];
        // 打つ手：その駒が玉に利くマス（玉から、相手の向きの同じ駒の利き）
        for (int t = PAWN; t <= ROOK; t++) {
            if (p.hand[us][t] <= 0) continue;
            Bitboard tg = drop_squares(p, t, us, attacks_of(t, them, ksq, occ) & empty);
            while (tg.is_not_empty()) {
                const int to = tg.pop_lsb();
                if (t == PAWN && pawn_drop_mate(p, to)) continue;
                out.push_back({-1, to, t, false, true});
            }
        }
        // 開き王手になりうる駒：自分の飛び駒と玉の間にある、ただ 1 つの自分の駒
        Bitboard disc;
        {
            const Bitboard none;
            Bitboard sl = (rook_attacks(ksq, none) & (p.type_bb[ROOK] | p.type_bb[PROM_ROOK]))
                        | (bishop_attacks(ksq, none) & (p.type_bb[BISHOP] | p.type_bb[PROM_BISHOP]))
                        | (lance_attacks(them, ksq, none) & p.type_bb[LANCE]);
            sl = sl & ours;
            while (sl.is_not_empty()) {
                const int s = sl.pop_lsb();
                Bitboard bet = BETWEEN_BB[ksq][s] & occ;
                if (!bet.is_not_empty()) continue;
                const int b = bet.pop_lsb();
                if (bet.is_not_empty()) continue;
                if (ours.test(b)) disc.set(b);
            }
        }
        const int kus = p.king_sq[us];
        const Bitboard pinned = kus >= 0 ? p.get_pinned(us) : Bitboard();
        Bitboard pieces = ours;
        while (pieces.is_not_empty()) {
            const int from = pieces.pop_lsb();
            const int t = pos.pc[from] & 15;
            Bitboard dst = attacks_of(t, us, from, occ) & ~ours;
            dst.clear(ksq);
            if (!dst.is_not_empty()) continue;
            const bool is_disc = disc.test(from);
            if (!is_disc) {
                // 直接の王手になりうるマスだけに絞る（動いた後の利き。動いた駒が抜けた後の盤で、玉から逆に引く）
                Bitboard occ2 = occ;
                occ2.clear(from);
                Bitboard chk = attacks_of(t, them, ksq, occ2);
                if (t == PAWN || t == LANCE || t == KNIGHT || t == SILVER || t == BISHOP || t == ROOK) chk = chk | attacks_of(t + 8, them, ksq, occ2);
                dst = dst & chk;
                if (!dst.is_not_empty()) continue;
            }
            while (dst.is_not_empty()) {
                const int to = dst.pop_lsb();
                if (t == KING) { if (!p.king_move_safe(from, to, us)) continue; }
                else if (kus >= 0 && pinned.test(from) && !LINE_BB[kus][from].test(to)) continue;
                const size_t s0 = out.size();
                push_variants(from, to, t, us, out);
                if (is_disc && !LINE_BB[ksq][from].test(to)) continue;  // 開き王手：どの成り方でも王手
                // 直接の王手か、成り・不成ごとに確かめる
                Bitboard occ2 = occ;
                occ2.clear(from);
                occ2.set(to);
                size_t w = s0;
                for (size_t i = s0; i < out.size(); i++) {
                    const Move& m = out[i];
                    const int nt = t + (m.is_promote ? 8 : 0);
                    if (attacks_of(nt, us, to, occ2).test(ksq) || (is_disc && false)) out[w++] = m;
                }
                out.resize(w);
            }
        }
    }

    // 玉方の王手の応手を作る（玉が逃げる、王手している駒を取る、合駒）
    void gen_evasions(const MPos& pos, std::vector<Move>& out) {
        const Position& p = pos.p;
        const int us = p.turn, them = 1 - us;
        const int k = p.king_sq[us];
        const Bitboard ours = p.color_bb[us];
        Bitboard kd = KING_ATTACKS[k] & ~ours;
        while (kd.is_not_empty()) {
            const int to = kd.pop_lsb();
            if (p.king_move_safe(k, to, us)) out.push_back({k, to, KING, false, false});
        }
        Bitboard checkers = p.get_attackers_to(k, them);
        const int c = checkers.pop_lsb();
        if (checkers.is_not_empty()) return;  // 両王手：玉が逃げるだけ
        const Bitboard pinned = p.get_pinned(us);
        const Bitboard between = BETWEEN_BB[k][c];
        Bitboard target = between;
        target.set(c);
        Bitboard kbb;
        kbb.set(k);
        while (target.is_not_empty()) {
            const int s = target.pop_lsb();
            Bitboard movers = p.get_attackers_to(s, us) & ~kbb;
            while (movers.is_not_empty()) {
                const int from = movers.pop_lsb();
                if (pinned.test(from) && !LINE_BB[k][from].test(s)) continue;
                push_variants(from, s, pos.pc[from] & 15, us, out);
            }
        }
        Bitboard bt = between;
        if (!bt.is_not_empty()) return;
        for (int t = PAWN; t <= ROOK; t++) {
            if (p.hand[us][t] <= 0) continue;
            Bitboard tg = drop_squares(p, t, us, bt);
            while (tg.is_not_empty()) {
                const int to = tg.pop_lsb();
                if (t == PAWN && pawn_drop_mate(p, to)) continue;
                out.push_back({-1, to, t, false, true});
            }
        }
    }

    // 駒の種類 t（成り駒を含む）・手番 c の駒が sq にあるときの利き
    static Bitboard attacks_of(int t, int c, int sq, const Bitboard& occ) {
        switch (t) {
        case PAWN: return PAWN_ATTACKS[c][sq];
        case LANCE: return lance_attacks(c, sq, occ);
        case KNIGHT: return KNIGHT_ATTACKS[c][sq];
        case SILVER: return SILVER_ATTACKS[c][sq];
        case GOLD: case PROM_PAWN: case PROM_LANCE: case PROM_KNIGHT: case PROM_SILVER: return GOLD_ATTACKS[c][sq];
        case BISHOP: return bishop_attacks(sq, occ);
        case ROOK: return rook_attacks(sq, occ);
        case KING: return KING_ATTACKS[sq];
        case PROM_BISHOP: return bishop_attacks(sq, occ) | KING_ATTACKS[sq];
        case PROM_ROOK: return rook_attacks(sq, occ) | KING_ATTACKS[sq];
        default: return Bitboard();
        }
    }
    // 手が王手になるか（局面を写さずに）：動かした駒の利き（直接の王手）と、動かした後に通る飛び駒の利き（開き王手）
    static bool gives_check(const MPos& pos, const Move& m, int ksq) {
        const int us = pos.p.turn;
        const int nt = m.is_drop ? m.type : (pos.pc[m.from] & 15) + (m.is_promote ? 8 : 0);
        Bitboard occ = pos.p.occupied();
        if (!m.is_drop) occ.clear(m.from);
        occ.set(m.to);
        if (attacks_of(nt, us, m.to, occ).test(ksq)) return true;
        if (m.is_drop) return false;
        Bitboard ours = pos.p.color_bb[us];
        ours.clear(m.from);
        const Position& p = pos.p;
        if ((rook_attacks(ksq, occ) & ours & (p.type_bb[ROOK] | p.type_bb[PROM_ROOK])).is_not_empty()) return true;
        if ((bishop_attacks(ksq, occ) & ours & (p.type_bb[BISHOP] | p.type_bb[PROM_BISHOP])).is_not_empty()) return true;
        if ((lance_attacks(1 - us, ksq, occ) & ours & p.type_bb[LANCE]).is_not_empty()) return true;
        return false;
    }

    static int piece_value(int t) {
        switch (t & 15) {
        case PAWN: return 1; case LANCE: return 3; case KNIGHT: return 4; case SILVER: return 5;
        case GOLD: case PROM_PAWN: case PROM_LANCE: case PROM_KNIGHT: case PROM_SILVER: return 6;
        case BISHOP: return 8; case ROOK: return 10; case PROM_BISHOP: return 10; case PROM_ROOK: return 12;
        default: return 0;
        }
    }
    // 攻め方の手の順：玉に近い手、取る手、成る手を先に（df-pn では、同じ証明数の子の間の順を決めるだけ）
    static void order_or(const MPos& pos, std::vector<Move>& mv, int ksq) {
        const int kx = ksq % 9, ky = ksq / 9;
        auto sc = [&](const Move& m) {
            const int d = std::max(std::abs(m.to % 9 - kx), std::abs(m.to / 9 - ky));
            int s = -d * 100;
            if (!m.is_drop && pos.pc[m.to]) s += piece_value(pos.pc[m.to]) * 20;
            if (m.is_promote) s += 50;
            return s;
        };
        std::stable_sort(mv.begin(), mv.end(), [&](const Move& a, const Move& b) { return sc(a) > sc(b); });
    }
    // 玉方の手の順：王手している駒を取る手、合駒、玉が逃げる手
    static void order_and(const MPos& pos, std::vector<Move>& mv) {
        auto sc = [&](const Move& m) {
            int s = 0;
            if (!m.is_drop && pos.pc[m.to]) s += 100 + piece_value(pos.pc[m.to]) * 10;
            if (!m.is_drop && (pos.pc[m.from] & 15) == KING) s -= 50;
            return s;
        };
        std::stable_sort(mv.begin(), mv.end(), [&](const Move& a, const Move& b) { return sc(a) > sc(b); });
    }

    // 表を引く。持ち駒の優越で、詰み・不詰を別の持ち駒の項目からも使う
    // rem >= 0（手数の上限つき）なら、rem 手以内の詰みと、rem 手以内では詰まないという不詰だけを使う
    Probe probe(uint64_t key, uint32_t hand, uint64_t path_hash = dfpn_detail::kNoPath, int rem = -1) const {
        using namespace dfpn_detail;
        Probe r;
        r.hand = hand;
        dfpn_detail::TTLock lk(*st_, key);
        const DfpnNode* c = st_->cluster(key);
        for (int i = 0; i < kCluster; i++) {
            const DfpnNode& e = c[i];
            if (e.key != key) continue;
            if (e.dn == 0 && e.len == kLoopLen) {
                // 千日手に頼る不詰：根から親までの読み筋がまったく同じときだけ使う
                if (e.hand != hand || path_hash == kNoPath) continue;
                const uint64_t packed = (uint64_t)e.pn | ((uint64_t)e.amount << 32);
                if ((packed & kPathMask) != (path_hash & kPathMask)) continue;
                r.pn = kInf; r.dn = 0; r.hand = e.hand; r.dep = (int)(packed >> 36); r.found = true; return r;
            }
            if (e.pn == 0) {
                if (rem >= 0 && (int)e.len > rem) {
                    if (hand_ge(hand, e.hand) && (r.long_len == 0 || e.len < r.long_len)) r.long_len = e.len;
                    continue;
                }
                if (hand_ge(hand, e.hand)) { r.pn = 0; r.dn = kInf; r.len = e.len; r.hand = e.hand; r.found = true; return r; }
            } else if (e.dn == 0) {
                if (rem >= 0 && (int)e.len < rem) continue;
                if (hand_ge(e.hand, hand)) { r.pn = kInf; r.dn = 0; r.len = e.len; r.hand = e.hand; r.found = true; return r; }
            } else if (e.hand == hand) {
                r.pn = e.pn; r.dn = e.dn; r.found = true;
            }
        }
        return r;
    }

    // 表に書く。同じ盤面・同じ持ち駒の項目があれば上書き。無ければ、空きか、手間の少ない未解決の項目を追い出す
    void store(uint64_t key, uint32_t hand, uint32_t pn, uint32_t dn, uint16_t len, uint32_t amount, uint16_t loop_hi = 0) {
        using namespace dfpn_detail;
        dfpn_detail::TTLock lk(*st_, key);
        DfpnNode* c = st_->cluster(key);
        const uint16_t am = (uint16_t)std::min<uint32_t>(amount, 0xffff);
        DfpnNode* slot = nullptr;
        // 同じ盤面・同じ持ち駒の項目。詰み（証明）・不詰（反証）・途中の値を、種類ごとに分けて持つ
        // （手数の上限つきで読むと、長い詰みと「短い手数では詰まない」が同じ局面に両方ありうるため）
        const int kind = pn == 0 ? 1 : (dn == 0 && len != kLoopLen ? 2 : 0);
        int avoid = -1;  // 追い出してはいけない項目（同じ局面の、別の種類の詰み・不詰）
        int avoid2 = -1;
        for (int i = 0; i < kCluster; i++) {
            DfpnNode& e = c[i];
            if (e.key != key || e.hand != hand) continue;
            const int ek = e.pn == 0 ? 1 : (e.dn == 0 && e.len != kLoopLen ? 2 : 0);
            if (ek == kind) {
                // 同じ種類：詰みは短い方、不詰は長い手数まで詰まない方を残す
                if (kind == 1 && len > e.len) return;
                if (kind == 2 && len < e.len) return;
                slot = &e;
                break;
            }
            if (ek == 0) { if (kind != 0) { slot = &e; break; } }      // 途中の値は、詰み・不詰で上書き
            else if (avoid < 0) avoid = i; else avoid2 = i;           // 別の種類の詰み・不詰は残す
        }
        if (!slot) {
            int best = 0;
            long long worst = 1ll << 62;
            for (int i = 0; i < kCluster; i++) {
                DfpnNode& e = c[i];
                if (i == avoid || i == avoid2) continue;
                if (e.key == 0) { best = i; break; }
                // 詰み・不詰が分かった項目は残す（手間を大きく数える）
                const bool loop = e.dn == 0 && e.len == kLoopLen;
                long long v = loop ? 0 : (long long)e.amount + ((e.pn == 0 || e.dn == 0) ? (1ll << 20) : 0);
                // 詰みが分かった局面と同じ盤面で、持ち駒が証明駒以上の未解決の項目は、もう要らない
                if (pn == 0 && e.key == key && e.pn != 0 && e.dn != 0 && hand_ge(e.hand, hand)) v = -1;
                if (v < worst) { worst = v; best = i; }
            }
            slot = &c[best];
            slot->amount = 0;
        }
        slot->key = key;
        slot->hand = hand;
        slot->pn = pn;
        slot->dn = dn;
        slot->len = len;
        slot->amount = (dn == 0 && len == kLoopLen) ? loop_hi : std::max<uint16_t>(slot->amount, am);
    }

    uint64_t tie_(uint64_t k) const { return (k ^ (0x9E3779B97F4A7C15ull * (uint64_t)tid_)) * 0xBF58476D1CE4E5B9ull; }

    DfpnNode* find_slot(uint64_t key, uint32_t hand) {
        DfpnNode* c = st_->cluster(key);
        for (int i = 0; i < dfpn_detail::kCluster; i++) if (c[i].key == key && c[i].hand == hand) return &c[i];
        return nullptr;
    }

    bool out_of_time() {
        if (abort_search) return true;
        if (!searching_flag->load(std::memory_order_relaxed)) { abort_search = true; return true; }
        if (st_->mt) {
            if (st_->stop.load(std::memory_order_relaxed)) { abort_search = true; return true; }
            if ((node_count & 255) == 0) {
                if (st_->nodes.fetch_add(256, std::memory_order_relaxed) + 256 > max_nodes) { abort_search = true; return true; }
            }
        } else if (node_count > max_nodes) { abort_search = true; return true; }
        if (deadline_ms > 0 && (node_count & 1023) == 0 &&
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count() >= deadline_ms) {
            abort_search = true;
            return true;
        }
        return false;
    }

    // 王手されている玉方の局面で、合駒ができる（王手が離れた飛び駒 1 枚による）か
    static bool interposable(const MPos& pos) {
        const int def = pos.p.turn;
        const int ksq = pos.p.king_sq[def];
        if (ksq < 0) return false;
        Bitboard checkers = pos.p.get_attackers_to(ksq, 1 - def);
        if (!checkers.is_not_empty()) return false;
        const int c1 = checkers.pop_lsb();
        if (checkers.is_not_empty()) return false;  // 両王手：合駒はできない
        return BETWEEN_BB[ksq][c1].is_not_empty();
    }

    // 玉方の局面の証明駒に、合駒の分を足す：玉方が持っていない駒の種類は、攻め方の持ち駒が少ないと玉方が持って
    // 合駒できるので、攻め方の今の枚数をすべて要るとする
    static uint32_t add_interpose(const MPos& pos, uint32_t ph, uint32_t h) {
        using namespace dfpn_detail;
        if (!interposable(pos)) return ph;
        const int def = pos.p.turn;
        for (int t = 1; t <= 7; t++) {
            if (pos.p.hand[def][t] == 0 && hand_count(h, t) > hand_count(ph, t)) ph = hand_set(ph, t, hand_count(h, t));
        }
        return ph;
    }

    // df-pn の 1 節点（MID）。stack_[d] の局面を、証明数が pn_th 以上か反証数が dn_th 以上になるまで読む
    void mid(int d, uint32_t pn_th, uint32_t dn_th) {
        using namespace dfpn_detail;
        if (out_of_time()) return;
        ++node_count;
        const long long nodes0 = node_count;
#ifdef DFPN_TRACE
        if (node_count % 2000000 == 0) {
            fprintf(stderr, "trace nodes=%lld depth=%d th=%u/%u reuse=%lld\n", node_count, d, pn_th, dn_th, trace_reuse_);
        }
        if (node_count >= trace_from_ && node_count < trace_from_ + 200) {
            fprintf(stderr, "  n=%lld d=%d th=%u/%u key=%llx\n", node_count, d, pn_th, dn_th, (unsigned long long)stack_[d].bkey);
        }
#endif

        MPos& pos = stack_[d];
        const int rem = limit_ > 0 ? limit_ - d : -1;            // この節点から残っている手数（上限なしは -1）
        const int crem = rem >= 0 ? rem - 1 : -1;                // 子の残り
        const uint16_t dlen = rem >= 0 ? (uint16_t)std::min(rem, (int)kNoLimit - 1) : kNoLimit;  // 不詰を書くときの len
        const bool is_or = pos.p.turn == attacker;
        const uint64_t key = pos.bkey;
        const uint32_t h = pos.hand_of(attacker);

        std::vector<Child>& kids = kids_[d];
        const uint64_t fk = full_key(key, h);
        // 同じ深さで同じ局面の子を前に作っていれば使い回す（深い読み筋を根から読み直すとき、手を作り直さない）
        const bool reuse = kids_fk_[d] == fk;
#ifdef DFPN_TRACE
        if (reuse) ++trace_reuse_;
#endif
        if (!reuse) {
            gen(pos, is_or, genbuf_);
            kids.clear();
            for (const Move& m : genbuf_) kids.push_back(Child{m, pos.key_after(m), child_hand(pos, m, is_or, h)});
            kids_fk_[d] = fk;
        }
        if (kids.empty()) {
            // 攻め方に王手が無い：不詰。玉方に手が無い（王手されている）：詰み
            if (is_or) store(key, h, kInf, 0, kNoLimit, 1);
            else store(key, add_interpose(pos, 0, h), 0, kInf, 0, 1);
            return;
        }
        if (d >= kMaxDepth) { store(key, h, kInf, 0, dlen, 1); return; }
        // 表に無い子は、その局面の手の数で初めの値を決める（攻め方の王手の後は玉方の応手の数を証明数に、
        // 玉方の応手の後は攻め方の王手の数を反証数に）。手が無ければ、その場で詰み・不詰が決まる（1 手詰め・王手なし）
        for (const Child& c : kids) {
            if (reuse) break;
            if (path_.count(full_key(c.key, c.hand))) continue;
            const Probe p = probe(c.key, c.hand, kNoPath, crem);
            if (p.found) continue;
            look_ = pos;
            look_.do_move(c.m);
            gen(look_, !is_or, lookbuf_);
            const uint32_t cnt = (uint32_t)lookbuf_.size();
            if (cnt == 0) {
                if (is_or) store(c.key, add_interpose(look_, 0, c.hand), 0, kInf, 0, 1);  // 子は玉方：応手が無いので詰み
                else store(c.key, c.hand, kInf, 0, kNoLimit, 1);                        // 子は攻め方：王手が無いので不詰
            } else {
                if (is_or) store(c.key, c.hand, cnt, 1, 0, 1);
                else store(c.key, c.hand, 1, cnt, 0, 1);
            }
        }

        path_[fk] = d;
        const size_t act_i = (size_t)((fk * 0x9E3779B97F4A7C15ull) >> 44);
        if (vpn_ > 0 && st_->mt) st_->active[act_i].fetch_add(1, std::memory_order_relaxed);
        pathb_[key].push_back({h, d});
        ph_[d] = path_mix(d > 0 ? ph_[d - 1] : 0x2545F4914F6CDD1Dull, fk);
        path_keys_[d] = fk;

        const size_t n = kids.size();
        const bool on_pv = pv_bias_ && limit_ > 0 && (size_t)d + 1 < pv_fk_.size() && pv_fk_[d] == fk;
        Scratch& sc = scratch_[d];
        sc.resize(n);
        uint32_t* cpn = sc.pn.data(); uint32_t* cdn = sc.dn.data(); uint32_t* chand = sc.hand.data();
        uint16_t* clen = sc.len.data(); int* cdep = sc.dep.data();
        while (true) {
            // 子の証明数・反証数
            uint64_t sum = 0;
            uint32_t best_v = kInf, second_v = kInf;
            int best = 0;
            for (size_t i = 0; i < n; i++) {
                const Child& c = kids[i];
                Probe p;
                auto it = path_.find(full_key(c.key, c.hand));
                int ldep = it != path_.end() ? it->second : -1;
                // 読み筋の上に同じ盤面があり、攻め方の持ち駒がそのとき以下なら、攻め方は何も得ていない（劣った繰り返し）：
                // 千日手と同じく不詰として扱う（その先祖が詰むなら、この回り道を通らない詰みがある）
                if (ldep < 0 && inferior_loop_) {
                    auto ib = pathb_.find(c.key);
                    if (ib != pathb_.end()) for (const auto& e : ib->second) if (hand_ge(e.first, c.hand)) { ldep = std::max(ldep, e.second); }
                }
                if (ldep >= 0) { p.pn = kInf; p.dn = 0; p.hand = c.hand; p.dep = ldep; p.len = (uint16_t)std::max(0, crem); }  // 読み筋の上の局面（千日手）：不詰
                else {
                    p = probe(c.key, c.hand, ph_[d], crem);
                    if (!p.found) { p.pn = 1; p.dn = 1; }
                    // 前の詰み手順の上の局面では、手順から外れる子の値を大きくする（攻め方は証明数、玉方は反証数）
                    if (on_pv && p.pn != 0 && p.dn != 0 && full_key(c.key, c.hand) != pv_fk_[d + 1]) {
                        if (is_or) p.pn = (uint32_t)std::min<uint64_t>(kInf - 1, (uint64_t)p.pn * pv_bias_);
                        else if (!pv_bias_or_only_) p.dn = (uint32_t)std::min<uint64_t>(kInf - 1, (uint64_t)p.dn * pv_bias_);
                    }
                    // 上限より長い詰みしか知らない子は、その分だけ後回しにする（同じ長い手順を何度も読み直さない）
                    if (long_pn_ && p.long_len > 0 && p.pn != 0 && p.dn != 0 && crem >= 0)
                        p.pn = std::max<uint32_t>(p.pn, 1 + (uint32_t)(p.long_len - crem));
                    // 手数の上限：子が攻め方なら 1 手以上、子が玉方なら（応手が無い詰みでなければ）2 手以上残っていないと詰ませられない
                    if (rem >= 0 && p.pn != 0 && p.dn != 0 && (is_or ? crem < 2 : crem < 1)) { p.pn = kInf; p.dn = 0; p.dep = kNoDep; p.len = (uint16_t)std::max(0, crem); }
                }
                cpn[i] = p.pn; cdn[i] = p.dn; clen[i] = p.len; chand[i] = p.hand; cdep[i] = p.dep;
                uint32_t v = is_or ? p.pn : p.dn;  // 一番小さい子を選ぶ値
                if (vpn_ > 0 && st_->mt && v != 0 && v < kInf) {
                    // 仮の証明数：ほかのスレッドが読んでいる子は、その分だけ値を大きく見て、別の子を選ぶ
                    const size_t ci = (size_t)((full_key(c.key, c.hand) * 0x9E3779B97F4A7C15ull) >> 44);
                    const uint32_t a = st_->active[ci].load(std::memory_order_relaxed);
                    if (a) v = (uint32_t)std::min<uint64_t>(kInf - 1, (uint64_t)v + (uint64_t)a * (uint64_t)vpn_);
                }
                const uint32_t s = is_or ? p.dn : p.pn;  // 足し合わせる値
                sum = std::min<uint64_t>(kInf - 1, sum + s);  // 足し合わせは kInf - 1 で止める（kInf は詰み・不詰だけ）
                if (v < best_v) { second_v = best_v; best_v = v; best = (int)i; }
                else if (v == best_v && tid_ != 0 && tie_(c.key) < tie_(kids[best].key)) { second_v = v; best = (int)i; }  // 並列の助け：同じ値なら別の子へ
                else if (v < second_v) second_v = v;
            }
            const uint32_t my_pn = is_or ? best_v : (uint32_t)sum;
            const uint32_t my_dn = is_or ? (uint32_t)sum : best_v;
            const uint32_t amount = (uint32_t)std::min<long long>(0xffff, node_count - nodes0 + 1);

            if (my_pn == 0) {
                // 詰み：手数と証明駒
                if (is_or) {
                    int bi = -1;  // 一番短い詰みの子
                    for (size_t i = 0; i < n; i++) if (cpn[i] == 0 && (bi < 0 || clen[i] < clen[bi])) bi = (int)i;
                    const Move& m = kids[bi].m;
                    uint32_t ph = chand[bi];
                    if (m.is_drop) ph = hand_set(ph, m.type, hand_count(ph, m.type) + 1);
                    else if (pos.pc[m.to]) {
                        int t = pos.pc[m.to] & 15;
                        if (t > 8) t -= 8;
                        if (t >= 1 && t <= 7 && hand_count(ph, t) > 0) ph = hand_set(ph, t, hand_count(ph, t) - 1);
                    }
                    ph = hand_min(ph, h);
                    store(key, ph, 0, kInf, (uint16_t)std::min(0xffff, clen[bi] + 1), amount);
                } else {
                    uint32_t ph = 0;
                    int mx = 0;
                    for (size_t i = 0; i < n; i++) { ph = hand_max(ph, chand[i]); mx = std::max<int>(mx, clen[i]); }
                    ph = add_interpose(pos, hand_min(ph, h), h);
                    store(key, ph, 0, kInf, (uint16_t)std::min(0xffff, mx + 1), amount);
                }
                break;
            }
            if (my_dn == 0) {
                // 不詰。千日手に頼るなら、頼った局面（この節点より浅いもの）を覚える。攻め方の局面はすべての子、
                // 玉方の局面は不詰の子のうち一番頼りの少ない（頼った局面が深い）子で決まる
                int dep = is_or ? kNoDep : -1;
                for (size_t i = 0; i < n; i++) {
                    if (cdn[i] != 0) continue;
                    dep = is_or ? std::min(dep, cdep[i]) : std::max(dep, cdep[i]);
                }
                if (dep >= d) {
                    uint16_t wlen = dlen;
                    if (lb_disproof_ && rem >= 0) {
                        // 不詰の手数の下限を子から組み立てる：攻め方は子の下限の一番小さいもの + 1、玉方は逃れた子の一番大きいもの + 1。
                        // 残りの手数より大きくなることがあり、別の手順から深さ違いで来たときにも使える
                        int lb = is_or ? (int)kNoLimit : -1;
                        for (size_t i = 0; i < n; i++) {
                            if (cdn[i] != 0) continue;
                            const int cl = clen[i] >= kNoLimit ? (int)kNoLimit : (int)clen[i] + 1;
                            lb = is_or ? std::min(lb, cl) : std::max(lb, cl);
                        }
                        if (lb < 0) lb = rem;
                        lb = std::max(lb, rem);
                        wlen = lb >= (int)kNoLimit ? kNoLimit : (uint16_t)std::min(lb, (int)kNoLimit - 1);
                    }
                    store(key, h, kInf, 0, wlen, amount);  // 反証駒は今の持ち駒（これ以下なら不詰）。上限つきなら残りの手数も
                } else {
                    // 頼った局面の鍵（下位 32 ビット）を pn に書く
                    // 親までの読み筋の鍵（36 ビット）と、頼った局面の深さ（12 ビット）
                    const uint64_t packed = (ph_[d - 1] & kPathMask) | ((uint64_t)dep << 36);
                    store(key, h, (uint32_t)packed, 0, kLoopLen, 0, (uint16_t)(packed >> 32));
                }
                break;
            }
            store(key, h, my_pn, my_dn, 0, amount);
            if (my_pn >= pn_th || my_dn >= dn_th || abort_search) break;

            // 一番有望な子を、閾値に余裕を持たせて読む（1 + ε、ε = 1/4）
            const uint64_t eps_num = (uint64_t)eps8_ + (uint64_t)(tid_ & 3);  // ε = eps8_/8（呼んだスレッド）、助けのスレッドは少しずつ大きく
            const uint32_t second_th =
                second_v >= kInf ? kInf : (uint32_t)std::min<uint64_t>(kInf, (uint64_t)second_v + second_v * eps_num / 8 + 1);
            uint32_t c_pn_th, c_dn_th;
            if (is_or) {
                c_pn_th = std::min(pn_th, second_th);
                c_dn_th = (uint32_t)std::min<uint64_t>(kInf, (uint64_t)dn_th - my_dn + cdn[best]);
            } else {
                c_dn_th = std::min(dn_th, second_th);
                c_pn_th = (uint32_t)std::min<uint64_t>(kInf, (uint64_t)pn_th - my_pn + cpn[best]);
            }
            stack_[d + 1] = pos;
            stack_[d + 1].do_move(kids[best].m);
#ifdef DFPN_TRACE
            path_moves_[d] = kids[best].m;
            if (d + 1 > trace_maxd_ && (d + 1) % 100 == 0) {
                trace_maxd_ = d + 1;
                std::string mv;
                for (int k = 0; k <= d; k++) mv += " " + move_to_usi(path_moves_[k]);
                fprintf(stderr, "pathdump depth=%d moves%s\n", d + 1, mv.c_str());
            }
#endif
            mid(d + 1, c_pn_th, c_dn_th);
            if (abort_search) break;
        }
        path_.erase(fk);
        if (vpn_ > 0 && st_->mt) st_->active[act_i].fetch_sub(1, std::memory_order_relaxed);
        {
            auto ib = pathb_.find(key);
            if (ib != pathb_.end()) { ib->second.pop_back(); if (ib->second.empty()) pathb_.erase(ib); }
        }
    }
};
