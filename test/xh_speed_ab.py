#!/usr/bin/env python3
"""Check two XHNNUE04 engines and measure exact-node UCI throughput."""
import argparse
import hashlib
import json
import os
from pathlib import Path
from queue import Empty, Queue
import re
import statistics
import subprocess
import threading
import time


POSITIONS = {
    "start": "startpos",
    "promotion": "fen 9/3k4P/9/9/9/9/4s4/9/9/9/5K3/9 w - - 0 67",
    "promotion_capture": "fen 9/3k4r/8P/9/9/9/9/2S6/9/9/5K3/9 w - - 0 67",
    "opening": "fen g1s3s1g/rheak1ehr/4a4/1c6c/p1p1p1p1p/7C1/8P/P1P1P1P2/5C3/9/RHEAKAEHR/G1S3S1G b - - 5 3",
    "middle": "fen 2g3s1g/r1e2a1hr/4a4/5k2e/2h1C1p2/Psp1c3P/2P6/6PR1/5cH2/1R4S2/1HEAK1E2/GS4G2 b - - 2 40",
    "endgame": "fen g7g/5a1h1/r3a4/1P2ek2P/3P5/9/3C2p2/1rH3P2/9/4A1Hss/4K1E1S/G5GR1 b - - 2 99",
}
COUNTERS = re.compile(r"^info string xh_test_nodes (\d+) time (\d+)$")


def require(condition, context):
    if not condition:
        raise RuntimeError(context)


class Engine:
    def __init__(self, exe, weights, *, verify=False, hash_mb=16):
        self.exe = exe
        self.lines = Queue()
        self.log = []
        env = os.environ.copy()
        env.pop("XH_VERIFY_ACC", None)
        env["XH_TEST_NODE_COUNTS"] = "1"
        if verify:
            env["XH_VERIFY_ACC"] = "1"
        self.process = subprocess.Popen(
            [str(exe)], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace",
        )
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        try:
            self.ask(["uci"], r"^uciok$")
            self.ready(["setoption name Threads value 1", f"setoption name Hash value {hash_mb}"])
            self.embedded_eval = self.eval_start()
            reply = self.ready([f"setoption name EvalFile value {weights}"])
            require(any("XHNNUE04 network loaded: external file " in line and str(weights) in line
                        for line in reply), f"{exe}: external network not confirmed")
            self.external_eval = self.eval_start()
            require(self.embedded_eval == self.external_eval,
                    f"{exe}: embedded and external start scores differ")
        except BaseException:
            self.close()
            raise

    def _read(self):
        for line in self.process.stdout:
            self.lines.put(line.strip())
        self.lines.put(None)

    def ask(self, commands, end):
        for command in commands:
            self.log.append("> " + command)
            self.process.stdin.write(command + "\n")
        self.process.stdin.flush()
        lines = []
        deadline = time.monotonic() + 180
        while True:
            try:
                line = self.lines.get(timeout=max(0, deadline - time.monotonic()))
            except Empty as exc:
                raise TimeoutError(f"{self.exe}: {commands[-1]}: {lines[-12:]}") from exc
            require(line is not None, f"{self.exe}: exited after {commands[-1]}: {lines[-12:]}")
            self.log.append(line)
            lines.append(line)
            if re.search(end, line):
                return lines

    def ready(self, commands):
        return self.ask([*commands, "isready"], r"^readyok$")

    def eval_start(self):
        lines = self.ready(["position startpos", "eval"])
        for line in lines:
            match = re.match(r"^XHNNUE04 evaluation (-?\d+) cp", line)
            if match:
                return int(match[1])
        raise RuntimeError(f"{self.exe}: no XHNNUE04 evaluation")

    def search(self, position, limit):
        self.ready(["ucinewgame", "position " + position])
        lines = self.ask(["go " + limit], r"^bestmove\s")
        counters = [m.groups() for line in lines if (m := COUNTERS.match(line))]
        require(len(counters) == 1, f"{self.exe}: missing or duplicate exact counters")
        nodes, ms = map(int, counters[0])
        pv = []
        for line in lines:
            if not line.startswith("info depth ") or " pv " not in line:
                continue
            fields, variation = line.split(" pv ", 1)
            score = re.search(r"\bscore (cp|mate) (-?\d+)(?: (lowerbound|upperbound))?", fields)
            require(score is not None, line)
            keys = ("depth", "seldepth", "multipv", "nodes")
            counters = tuple(int(re.search(rf"\b{k} (\d+)", fields)[1]) for k in keys)
            pv.append([*counters, *score.groups(), variation])
        require(bool(pv), f"{self.exe}: no PV for {position}")
        return {"nodes": nodes, "ms": ms, "bestmove": lines[-1], "pv": pv}

    def close(self):
        if self.process.poll() is None:
            try:
                self.process.stdin.write("quit\n")
                self.process.stdin.flush()
                self.process.wait(timeout=5)
            except (OSError, subprocess.TimeoutExpired):
                self.process.kill()
                self.process.wait()
        self.reader.join(timeout=5)
        self.process.stdin.close()
        self.process.stdout.close()


def signature(result):
    return {key: result[key] for key in ("nodes", "bestmove", "pv")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("weights", type=Path)
    parser.add_argument("--pairs", type=int, default=8)
    parser.add_argument("--movetime", type=int, default=3000)
    parser.add_argument("--hash", type=int, default=16)
    parser.add_argument("--out", type=Path, default=Path("xh_speed_run"))
    args = parser.parse_args()
    require(min(args.pairs, args.movetime, args.hash) > 0, "test limits must be positive")
    paths = [p.resolve(strict=True) for p in (args.baseline, args.candidate)]
    weights = args.weights.resolve(strict=True)
    args.out.mkdir(parents=True, exist_ok=True)
    with weights.open("rb") as handle:
        digest = hashlib.file_digest(handle, "sha256").hexdigest()
    result = {"sha256": digest, "threads": 1, "hash_mb": args.hash,
              "affinity": sorted(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else None,
              "perft": {}, "ftwalk": {}, "fixed_nodes": {}, "timed_start": []}

    for verify in (True, False):
        engines = []
        try:
            for exe in paths:
                engines.append(Engine(exe, weights, verify=verify, hash_mb=args.hash))
            result["eval_start"] = [engine.external_eval for engine in engines]
            require(result["eval_start"][0] == result["eval_start"][1], "start eval mismatch")
            if verify:
                for name, engine in zip(("baseline", "candidate"), engines):
                    engine.ready(["position startpos"])
                    counts = []
                    for depth in (1, 2, 3):
                        reply = engine.ask([f"go perft {depth}"], r"^Nodes searched: \d+$")
                        counts.append(int(reply[-1].split()[-1]))
                    require(counts == [50, 2484, 120082], f"{name}: perft failed: {counts}")
                    result["perft"][name] = counts
                    reply = engine.ready(["ftcheck", "ftwalk 200 120"])
                    walk = next((line for line in reply if line.startswith("ftwalk PASS ")), None)
                    require(walk is not None, f"{name}: ftwalk did not pass")
                    result["ftwalk"][name] = walk
                    print(name, counts, walk, flush=True)
                continue

            for name, position in POSITIONS.items():
                for limit in (50000, 500000):
                    searches = [engine.search(position, f"nodes {limit}") for engine in engines]
                    a, b = map(signature, searches)
                    require(a == b, f"fixed-node mismatch: {name}, {limit}")
                    result["fixed_nodes"][f"{name}_{limit}"] = a
                    print(name, limit, a["nodes"], a["bestmove"], flush=True)
            for engine in engines:
                engine.search(POSITIONS["start"], f"movetime {args.movetime}")
            for pair in range(args.pairs):
                values = [None, None]
                for i in ((0, 1) if pair % 2 == 0 else (1, 0)):
                    sample = engines[i].search(POSITIONS["start"], f"movetime {args.movetime}")
                    values[i] = {"nodes": sample["nodes"], "ms": sample["ms"],
                                 "nps": sample["nodes"] * 1000 / sample["ms"]}
                result["timed_start"].append(values)
                print("pair", pair + 1, *(round(item["nps"]) for item in values), flush=True)
            pairs = result["timed_start"]
            result["median_nps"] = [statistics.median(p[i]["nps"] for p in pairs) for i in (0, 1)]
            result["median_paired_gain"] = statistics.median(p[1]["nps"] / p[0]["nps"] - 1 for p in pairs)
            print("median nps", result["median_nps"], "paired gain", result["median_paired_gain"])
        finally:
            for i, engine in enumerate(engines):
                engine.close()
                phase = "verify" if verify else "speed"
                (args.out / f"{phase}-{i}.log").write_text("\n".join(engine.log) + "\n", encoding="utf-8")
            (args.out / "results.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
