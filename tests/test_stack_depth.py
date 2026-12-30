# 探索中のスタックあふれ（Windows で 0xC00000FD）の回帰テスト。
#
# 落ちた原因：主探索 negamax が 1 段あたり約 34KB（main）〜66KB（30 本の版）のスタックを使っていた（32KB の指し手の配列を関数の中に置いていた）。
# Windows の exe のスタック（MinGW の既定 2MB。探索のスレッドも同じ）では、30 本の版で 30 段目あたりで足りなくなって落ちた。
#
# 落ちた 2 つの局面を DJP で読ませ、Threads=1 と 4 で、それぞれ何回か落ちずに result を返すことを確かめる。
# POSIX では、エンジンのスタックを 512KB に絞って起動する（Linux の既定 8MB では直す前の版でも落ちない。main は読みが浅く、
# 直す前でも 1MB では落ちなかったが、512KB では A・B とも落ちた）。
# glibc は、新しいスレッドのスタックの大きさにもこの上限を使う。
#
# 評価関数：nn.bin（halfkahm2_512x2-16-32）を NUENAGON_NNBIN で指定する。無ければ <リポジトリ>/eval/nn.bin。
# どちらも無ければ飛ばす（落ちた局面の深さまで読むには、本物の評価関数が要るため）。
# 回数は NUENAGON_STACK_REPEAT（既定 20）。
import os
import sys
import time

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import conftest  # noqa: E402
from conftest import ROOT, Engine  # noqa: E402


def nnbin_path():
    p = os.environ.get("NUENAGON_NNBIN")
    if p:
        return p
    q = os.path.join(ROOT, "eval", "nn.bin")
    return q if os.path.exists(q) else None


NNBIN = nnbin_path()
REPEAT = int(os.environ.get("NUENAGON_STACK_REPEAT", "20"))
STACK_BYTES = 512 << 10

# A：詰みが見えている局面（直す前は深さ 31 の後に落ちた）。B：深さ 21 の後に落ちた。
CASES = {
    "A": (1000, "sfen 7+P1/+R1Sgg4/1+Pnk2+B2/p1ppp2pp/1p7/PsP1P3P/2NP+p1S2/1KGG5/L1L4+rL w NL3Pbsn 1"),
    "B": (10000, "sfen lnkg3nl/2s1gbr2/1pppp2pp/p4pp2/4B2P1/P1P2PP2/1P1PP1N1P/2K1G2R1/LNSG4L b Ss 1 moves S*4a"),
}

# 落ちたときの設定（Michi さんのログ）
OPTIONS = (("MultiPV", 3), ("SearchCheckExt", "false"), ("SearchQCheck", "false"), ("SearchQSEE", "false"),
           ("SearchSingular", "false"), ("SearchMate1Ply", "true"), ("SearchLazyLegal", "true"),
           ("SearchExactCheckGuard", "true"), ("SearchQTT", "true"))


class SmallStackEngine(Engine):
    """POSIX では、スタックの上限を 512KB にしてエンジンを起動する（Windows はそのまま）。"""

    def __init__(self):
        if os.name == "posix":
            import resource
            import subprocess
            import threading
            import queue

            def limit():
                resource.setrlimit(resource.RLIMIT_STACK, (STACK_BYTES, resource.getrlimit(resource.RLIMIT_STACK)[1]))

            self.p = subprocess.Popen([conftest.engine_path()], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      stderr=subprocess.DEVNULL, text=True, bufsize=1, cwd=ROOT, preexec_fn=limit)
            self.q = queue.Queue()
            threading.Thread(target=self._reader, daemon=True).start()
        else:
            super().__init__()


def run_job(case, threads):
    limit_ms, pos = CASES[case]
    e = SmallStackEngine()
    try:
        e.ask("usi", "usiok", timeout=30)
        e.send(f"setoption name EvalFile value {NNBIN}")
        e.send(f"setoption name Threads value {threads}")
        for k, v in OPTIONS:
            e.send(f"setoption name {k} value {v}")
        e.ask("isready", "readyok", timeout=180)
        e.send("dajo hello 0")
        e.expect("dajo hello", timeout=30)
        e.send(f"dajo job 1 search multipv=3 time={limit_ms} position {pos}")
        t0 = time.time()
        while True:
            try:
                line = e.q.get(timeout=max(1.0, limit_ms / 1000 * 3 + 10 - (time.time() - t0)))
            except Exception:
                pytest.fail(f"{case} Threads={threads}: {limit_ms * 3 // 1000 + 10} 秒たっても result が来ない")
            if line is None:
                rc = e.p.wait(timeout=10)
                pytest.fail(f"{case} Threads={threads}: エンジンが落ちた（終了コード {rc}）")
            if line.startswith("dajo result 1 "):
                assert "status=done" in line, line
                assert "bestmove=" in line, line
                return line
    finally:
        e.close()


@pytest.mark.skipif(NNBIN is None, reason="nn.bin が無い（NUENAGON_NNBIN で指定する）")
@pytest.mark.parametrize("threads", [1, 4])
@pytest.mark.parametrize("case", ["A", "B"])
def test_no_stack_overflow(case, threads):
    for _ in range(REPEAT):
        run_job(case, threads)
