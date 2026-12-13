# Dainagon との共通ファイル

`src/board/bitboard.h`、`src/board/shogi_utils.h`、`src/board/zobrist.h`、`src/mate/dfpn.h` は、
Dainagon の `engine/C++` の同じ名前のファイルと、そのまま入れ替えられるように書いている。
Dainagon 側のファイル（`dainagon_source/` を含む）は変えない。

## 決まり

- `#include` は同じフォルダに置く前提で書く（`"shogi_utils.h"` など）。Nuenagon は CMake で `src/board` と `src/mate` を探す場所に加える。
- Dainagon の NN 入力（`BoardFeatures`、`make_features`）と ONNX Runtime の読み込みは `shogi_utils.h` に残し、
  Nuenagon は `SHOGI_NO_NN_FEATURES` を定義して外す。
- `DFPN_TT_SIZE` は `dfpn.h` で `extern` 宣言だけをする。定義は使う側に置く（Dainagon は chunagon の .cpp、Nuenagon は `src/mate/dfpn_tt_size.cpp`）。
  `resize_hash()` は Dainagon と同じく、そのときの `DFPN_TT_SIZE` で表を作り直す。
- Dainagon の関数は名前・引数を変えない。速くするための別の呼び方（`DirList` など）は、足すだけにする。
- ファイルは UTF-8（BOM 付き）。BOM が無いと、`/utf-8` を付けない MSVC が日本語のコメントを読み違える。

## 確かめ方

Dainagon の元のファイルと、ここのファイルのそれぞれで同じ試験を作り、出力を突き合わせる
（手の生成とその順番、perft、利き、王手、局面の鍵、`get_legal_moves`、`get_tsume_moves(_fast)`、宣言勝ち、
NN 入力、手の番号、df-pn の結果と読み筋）。
