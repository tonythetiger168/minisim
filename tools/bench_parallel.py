#!/usr/bin/env python3
"""Measure actual msim event simulation end-to-end; fail on divergent traces."""
import argparse
import hashlib
import json
import os
import re
import statistics
import subprocess
import time
from pathlib import Path

def measure(executable, sources, top, threads, repeat, timeout, prefix, no_steal=False):
    env = os.environ.copy()
    env.pop("MSIM_NOSTEAL", None)
    if no_steal:
        env["MSIM_NOSTEAL"] = "1"
    times = []
    trace = None
    for i in range(repeat + 1):
        started = time.perf_counter()
        p = subprocess.run([executable, *sources, "-top", top, "-threads", str(threads)],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env,
                           text=True, timeout=timeout, check=False)
        duration = time.perf_counter() - started
        if p.returncode:
            raise RuntimeError(f"msim exited {p.returncode}: {p.stderr[-2000:]}")
        records = [s.strip() for s in p.stdout.splitlines() if re.search(prefix, s)]
        if not records:
            raise RuntimeError("no trace records matched; cannot verify simulation")
        digest = hashlib.sha256(json.dumps(records).encode()).hexdigest()
        if trace is not None and digest != trace:
            raise RuntimeError("nondeterministic trace within configuration")
        trace = digest
        if i:
            times.append(duration)
    return {"threads":threads,"work_stealing":not no_steal,"median_seconds":statistics.median(times),
            "trace_sha256":trace,"samples_seconds":times}

def run(executable, sources, top, counts, repeat, timeout, prefix):
    if not counts or counts[0] != 1 or any(x < 1 for x in counts) or len(set(counts)) != len(counts) or repeat < 3 or timeout <= 0:
        raise ValueError("unique positive thread counts starting with 1, repeat >= 3, timeout > 0 required")
    rows=[]
    for n in counts:
        for no_steal in ([False] if n == 1 else [False,True]):
            row=measure(executable,sources,top,n,repeat,timeout,prefix,no_steal)
            if rows and row["trace_sha256"] != rows[0]["trace_sha256"]:
                raise RuntimeError("parallel trace differs from single-thread reference")
            row["speedup_vs_one"]=rows[0]["median_seconds"]/row["median_seconds"] if rows else 1.0
            rows.append(row)
    return rows

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--msim",required=True)
    ap.add_argument("--top",default="snapnba")
    ap.add_argument("--threads",type=int,nargs="+",default=[1,2,4,8])
    ap.add_argument("--repeat",type=int,default=5)
    ap.add_argument("--timeout",type=float,default=120)
    ap.add_argument("--trace-regex",default=r"^round [0-9]+:")
    ap.add_argument("sources",nargs="+")
    a=ap.parse_args()
    rows=run(str(Path(a.msim).resolve()),[str(Path(s).resolve()) for s in a.sources],a.top,a.threads,a.repeat,a.timeout,a.trace_regex)
    print(json.dumps({"scope":"process wall time including startup and elaboration; observable trace only","rows":rows},indent=2))
if __name__=="__main__":
    main()
