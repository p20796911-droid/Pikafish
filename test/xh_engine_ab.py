#!/usr/bin/env python3
"""Compare two single-threaded JuyanFish builds with the same production network."""
import argparse
import os
from pathlib import Path
from queue import Empty, Queue
import re
import statistics
import subprocess
import threading
import time


class Engine:
    def __init__(self, exe, path_to_net, hash_mb, timeout, verify=False, cwd=None):
        env = os.environ.copy()
        env.pop("XH_VERIFY_ACC", None)
        if verify:
            env["XH_VERIFY_ACC"] = "1"
        self.timeout = timeout
        self.log = []
        self.queue = Queue()
        self.proc = subprocess.Popen(
            [str(exe)], cwd=cwd or exe.parent, env=env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace", bufsize=1,
        )
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()
        try:
            setup = self.exchange(["uci"], r"^uciok$")
            if path_to_net and not any(line.startswith("option name EvalFile type ") for line in setup):
                raise RuntimeError("This build did not advertise an EvalFile option")
            commands = ["setoption name Threads value 1", f"setoption name Hash value {hash_mb}"]
            if path_to_net:
                commands.append(f"setoption name EvalFile value {path_to_net}")
            self.exchange(commands + ["isready"], r"^readyok$")
        except BaseException:
            self.close()
            raise

    def read(self):
        for line in self.proc.stdout:
            self.queue.put(line.strip())
        self.queue.put(None)

    def exchange(self, commands, end):
        for command in commands:
            self.log.append("> " + command)
            self.proc.stdin.write(command + "\n")
        self.proc.stdin.flush()
        lines = []
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            try:
                line = self.queue.get(timeout=max(0, deadline - time.monotonic()))
            except Empty:
                break
            if line is None:
                raise RuntimeError(f"Engine exited after {commands[-1]}: {lines[-12:]}")
            self.log.append(line)
            lines.append(line)
            if re.search(end, line):
                return lines
        raise TimeoutError(f"Timed out after {commands[-1]}: {lines[-12:]}")

    def idle(self, commands):
        lines = self.exchange([*commands, "isready"], r"^readyok$")
        for line in lines:
            if re.search(r"mismatch|unsupported position|failed to load|error:|\bFAIL(?:ED)?\b",
                         line, re.I):
                raise RuntimeError(line)
        return lines

    def close(self):
        if self.proc.poll() is None:
            try:
                self.proc.stdin.write("quit\n")
                self.proc.stdin.flush()
                self.proc.wait(timeout=5)
            except (OSError, subprocess.TimeoutExpired):
                self.proc.kill()
                self.proc.wait()
        self.reader.join(timeout=5)
        self.proc.stdin.close()
        self.proc.stdout.close()


def position(text):
    return "position startpos" if text == "startpos" else "position fen " + text


def fixed_search(engine, fen, limit):
    engine.idle(["ucinewgame", position(fen)])
    start = time.perf_counter()
    lines = engine.exchange([f"go nodes {limit}"], r"^bestmove\s")
    seconds = time.perf_counter() - start
    pv = []
    last_nodes = 0
    for line in lines:
        if line.startswith("info depth ") and " pv " in line and " score " in line:
            fields, variation = line.split(" pv ", 1)
            score = re.search(r"\bscore (cp|mate) (-?\d+)(?: (lowerbound|upperbound))?", fields)
            nodes = re.search(r"\bnodes (\d+)", fields)
            depth = re.search(r"^info depth (\d+)", fields)
            seldepth = re.search(r"\bseldepth (\d+)", fields)
            multipv = re.search(r"\bmultipv (\d+)", fields)
            if score is None or nodes is None:
                raise RuntimeError(f"Unrecognized full PV line: {line}")
            last_nodes = int(nodes[1])
            pv.append((int(depth[1]), int(seldepth[1]) if seldepth else None,
                       int(multipv[1]) if multipv else 1, score.groups(), last_nodes, variation))
    if not pv or last_nodes == 0:
        raise RuntimeError("No completed PV found for fixed-node search")
    return (tuple(pv), lines[-1]), seconds, last_nodes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--eval-file", type=Path, help="same external XHNNUE04 file for both builds")
    parser.add_argument("--cwd", type=Path, help="working directory for both engine processes")
    parser.add_argument("--fens", type=Path, help="additional full FENs, one per line")
    parser.add_argument("--depth", type=int, default=3, help="perft depth")
    parser.add_argument("--nodes", type=int, default=1000000)
    parser.add_argument("--repeats", type=int, default=6)
    parser.add_argument("--hash", type=int, default=64)
    parser.add_argument("--timeout", type=float, default=180)
    parser.add_argument("--out", type=Path, default=Path("xh_ab_logs"))
    args = parser.parse_args()
    if min(args.nodes, args.repeats, args.depth, args.hash, args.timeout) <= 0:
        parser.error("limits must be positive")
    executables = [args.baseline.resolve(strict=True), args.candidate.resolve(strict=True)]
    network = args.eval_file.resolve(strict=True) if args.eval_file else None
    cwd = args.cwd.resolve(strict=True) if args.cwd else None
    fens = ["startpos"]
    if args.fens:
        fens += [line.strip() for line in args.fens.read_text(encoding="utf-8").splitlines()
                 if line.strip() and not line.lstrip().startswith("#")]
    args.out.mkdir(parents=True, exist_ok=True)

    for verify, phase in [(True, "correctness"), (False, "timing")]:
        engines = []
        try:
            for path in executables:
                engines.append(Engine(path, network, args.hash, args.timeout, verify, cwd))
            for fen in fens:
                for engine in engines:
                    lines = engine.idle([position(fen), "eval"])
                    if not any("XHNNUE04 evaluation" in line for line in lines):
                        raise RuntimeError("An XHNNUE04 threat network did not load")
                if verify:
                    counts = []
                    for engine in engines:
                        engine.idle(["ftcheck"])
                        lines = engine.exchange([f"go perft {args.depth}"], r"^Nodes searched:\s*\d+")
                        counts.append(int(lines[-1].split()[-1]))
                    if counts[0] <= 0 or counts[0] != counts[1]:
                        raise RuntimeError(f"Perft mismatch on {fen}: {counts}")
                    print(f"perft {args.depth}, {fen}: {counts[0]}")
                    continue
                times = [[], []]
                signatures = []
                for engine in engines:
                    fixed_search(engine, fen, args.nodes)
                for repetition in range(args.repeats):
                    results = {}
                    for i in ([0, 1] if repetition % 2 == 0 else [1, 0]):
                        signature, seconds, shown_nodes = fixed_search(engines[i], fen, args.nodes)
                        results[i] = signature
                        times[i].append(seconds)
                    if results[0] != results[1] or (signatures and signatures[-1] != results[0]):
                        raise RuntimeError(f"Fixed-node UCI signature mismatch on {fen}; see timing logs")
                    signatures.append(results[0])
                pair_gain = statistics.median(a / b - 1 for a, b in zip(*times))
                print(f"{fen}: fixed-node PV/score/nodes/bestmove identical ({args.repeats} pairs).")
                medians = [statistics.median(t) for t in times]
                rates = [round(shown_nodes / elapsed) for elapsed in medians]
                print(f"  Wall median {medians[0]:.4f} / {medians[1]:.4f} s; paired speed {pair_gain:+.2%}.")
                print(f"  Last reported node count / wall seconds: {rates[0]} / {rates[1]} (proxy).")
            if verify:
                for engine in engines:
                    engine.idle(["position startpos", "ftwalk 100 120"])
                    fixed_search(engine, "startpos", min(args.nodes, 50000))
                print("ftcheck, ftwalk 100 120 and search with XH_VERIFY_ACC completed.")
        finally:
            for i, engine in enumerate(engines):
                engine.close()
                (args.out / f"{phase}-{i}.txt").write_text("\n".join(engine.log) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
