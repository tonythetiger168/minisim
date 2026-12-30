#!/usr/bin/env python3
"""mregress: run a regression on msim, VCS, Xcelium, Questa, or Icarus.

    mregress tests.list [-sim msim] [-j 8] [-seeds 3] [-o regress.d]
    mregress -spec tests/spec -sim iverilog

A test list has one test per line, ``name: <simulator arguments>``, plus
optional ``@key=value`` settings on the same line:

    # comment
    %sim msim                   default simulator (the -sim option wins)
    %common +define+FAST        arguments added to every test
    %fork                       tests share their start (see "Shared start")
    -f more.list                include another list (relative to this one)
    adder: rtl/adder.sv tb/adder_tb.sv -top adder_tb @seeds=4 @timeout=60
    smoke: tb.sv @expect=inline @pass=TEST PASSED

Settings: ``@seeds=N`` (run N seeds), ``@seed=S`` (one fixed seed),
``@timeout=SEC``, ``@expect=inline`` (stdout must equal the ``//> `` lines
of the first .sv file, as in tests/spec) or ``@expect=<file>``,
``@skip=sim[,sim]`` (not run on those simulators; a spec test's
``//! icarus-skip`` line skips iverilog), ``@exit=N`` (expected exit status),
``@xfail=<reason>`` (a known gap: failing is expected, passing is an error;
a spec test's ``//! xfail:`` and ``//! exit:`` lines apply to msim), ``@pass=<regex>`` (a line must match), ``@fail=<regex>`` (no line may match;
added to the built-in error patterns). Text after ``@pass=`` / ``@fail=``
runs to the end of the line.

A run passes when the simulator exits 0, no line matches an error pattern
(UVM_ERROR / UVM_FATAL counts above zero, a UVM_ERROR or UVM_FATAL report,
``Error-``, ``*E,``, ``** Error``, ``ERROR:`` / ``Error:`` / ``FATAL:`` in any
case, ``TEST FAILED``, ``$fatal``, and msim's "stopped by -maxtime ... events
still pending"), and the @pass / @expect checks hold. Each run gets its own
directory with ``cmd.sh`` and ``sim.log``. Results go to ``results.json``,
``junit.xml`` and ``report.html`` in the output directory, and failures are
grouped by their first error line. Exit status: 0 all passed, 1 some failed,
2 bad usage.

Speed: ``-j`` defaults to every logical CPU (hyper-threads included) and each
msim run gets ``-threads`` = physical cores / runs, so parallel runs do not
oversubscribe the machine. Runs start longest first, by the times in the
last results.json. ``-compile`` runs every test with msim -compile, one build
directory per design under <o>/build: the seeds of a test, and tests that
differ only in run-time plusargs (+UVM_TESTNAME=..., +N=...), share one C++
build. Different sources, defines or options get their own.

Ranked runs. ``-runs FILE`` runs only the runs in FILE, one a line: a test
name (its usual seeds), ``NAME SEED``, or a run path such as
regress.d/runs/NAME_s7/cov.json. ``mcov rank -o keep.txt`` writes the runs
that add coverage that way and ``mplan rank -keep`` writes test names, so a
nightly can run everything with -cov and the next regressions only what
added coverage.
A line that names no test, or a file that selects no run, is an error
(status 2) before anything runs. results.json then records the selection
(``"selection"``: file, expected, executed, skipped, runs) and says it is not
a full regression; a full regression's record in the same directory is kept
as results.full.json and cov.full.json. -cov merges only this regression's
runs, never run directories left from an earlier one, and records in
results.json (``"coverage"``) whether every run that ran wrote its
database: coverage that is not complete exits 1, and a failed merge leaves
no cov.json behind.

Shared start. ``%fork`` in a list says its testbenches end the start every
test shares (reset, boot, link training) with a ``$save`` and read their
test plusargs only after it. The runs of one design (same arguments but for
run-time plusargs, every test and seed) then go as one ``msim -fork-runs``:
the start runs once and each run forks from it in memory, in its own run
directory, with its seed and plusargs. Each run's log is the shared start's
output followed by its own, and its verdict, coverage and result are its
own. ``@fork=0`` keeps a test out. A group's testbench that never reaches a
``$save`` fails its runs. Not with ``-farm``. 8 tests with a 30M-cycle
reset on 4 cores: 13.3 s, 5.8 s with %fork.

Farm. ``-farm`` sends every run to a compute farm instead of this machine:

    -farm lsf                 bsub -K            (IBM Spectrum LSF, OpenLava)
    -farm slurm               srun               (Slurm)
    -farm sge                 qsub -sync y       (Grid Engine and its forks)
    -farm ssh:hostA,hostB*8   ssh, at most one run (or N with *N) per host
    -farm 'cmd:mysub --name {name} --cpus {cpus} {job}'      any other launcher

``-farm-opts=...`` goes to the submit command as it is (queue, project,
memory: ``'-farm-opts=-q regress -M 8G'``, with the ``=``). ``-farm-cpus N`` asks for N
cores per run and gives msim -threads N (default 1). ``-j`` is then the
number of jobs in flight (default 64), not a number of local CPUs. The
output directory and the sources must be on a filesystem the farm hosts
share at the same path: each run is a script ``job.sh`` in its run
directory that writes ``job.out``, ``job.err`` and ``job.rc`` there, and
mregress reads them when the launcher returns. A job that never ran (the
launcher failed, the host died: no ``job.rc``) is submitted again, up to
``-farm-retries`` times (default 2), and then fails with a reason that
starts with ``farm:``. ``@timeout`` is enforced on the farm host and does
not count queue time; ``-farm-wait SEC`` bounds queue plus run time
(default a day), after which the job is cancelled (bkill / scancel / qdel).
``-farm-dry`` prints the submit command of every run and runs nothing.

``-plan FILE`` scores a verification plan against the regression when it is
done (mplan report: features, history, failure triage) into ``<o>/plan``.
"""

import argparse
import concurrent.futures as cf
import glob
import html
import json
import os
import queue
import random
import re
import shlex
import shutil
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
from functools import lru_cache

VERSION = "0.1.1"

# Lines that mean a failure even when the simulator exits 0.
ERROR_PATTERNS = [
    r"^[ \t]*UVM_(ERROR|FATAL)\s*:\s*0*[1-9]",  # nonzero UVM totals
    r"^[ \t]*UVM_FATAL\b(?![ \t]*:)",           # fatal report, not a zero total
    r"^[ \t]*UVM_ERROR[ \t]+(?:.*[ \t]+)?@[ \t]*[^:\r\n]+:[^\r\n]*\[[^\]\r\n]+\]",  # UVM error report
    r"^Error-\[",                        # VCS
    r"^\*E,",                            # Xcelium
    r"^\*\* (Error|Fatal)",              # Questa
    r"^(?i:error|fatal)\s*:",            # Questa / generic, and a testbench's own ERROR: lines
    r"\b(?i:test\s+failed)\b",          # a self-checking testbench's verdict line
    r"\$fatal\b",
    r"^msim: .*(error|cannot)",
]
ERROR_RX = re.compile("|".join(f"(?:{p})" for p in ERROR_PATTERNS))


def cpu_topology():
    """(logical, physical) CPUs this process may use: the affinity mask
    (taskset, cgroup cpusets, a container's CPU limit) and, on Linux, the
    sibling map, so two hyper-threads of one core count as one physical core."""
    try:
        cpus = sorted(os.sched_getaffinity(0))
    except (AttributeError, OSError):
        n = os.cpu_count() or 1
        return n, n
    cores = set()
    for c in cpus:
        sib = None
        for name in ("core_cpus_list", "thread_siblings_list"):
            try:
                with open(f"/sys/devices/system/cpu/cpu{c}/topology/{name}") as f:
                    sib = f.read().strip()
                break
            except OSError:
                continue
        cores.add(sib if sib is not None else str(c))
    return len(cpus), max(1, len(cores))


class Test:
    def __init__(self, name, args, opts, base):
        self.name, self.args, self.opts, self.base = name, args, opts, base


def parse_list(path, tests, settings, seen=None):
    seen = seen if seen is not None else set()
    path = os.path.abspath(path)
    if path in seen:
        raise SystemExit(f"mregress: {path} includes itself")
    seen.add(path)
    base = os.path.dirname(path)
    with open(path, encoding="utf-8") as f:
        for no, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#") or line.startswith("//"):
                continue
            if line.startswith("%sim "):
                settings.setdefault("sim", line.split(None, 1)[1].strip())
                continue
            if line.startswith("%common "):
                settings.setdefault("common", []).extend(shlex.split(line.split(None, 1)[1]))
                continue
            if line == "%fork":
                settings["fork"] = True
                continue
            if line.startswith("-f "):
                parse_list(os.path.join(base, line[3:].strip()), tests, settings, seen)
                continue
            m = re.match(r"^([A-Za-z0-9_.\-/]+)\s*:\s*(.*)$", line)
            if not m:
                raise SystemExit(f"mregress: {path}:{no}: expected 'name: arguments'")
            name, rest = m.group(1), m.group(2)
            opts = {}
            # @pass= / @fail= / @xfail= take the text up to the next of them
            # (or the end of the line), so they can hold spaces.
            while True:
                found = list(re.finditer(r"(?:^|\s)@(pass|fail|xfail)=", rest))
                if not found:
                    break
                mm = found[-1]
                opts[mm.group(1)] = rest[mm.end():].strip()
                rest = rest[: mm.start()]
            args = []
            for tok in shlex.split(rest):
                if tok.startswith("@") and "=" in tok:
                    k, v = tok[1:].split("=", 1)
                    opts[k] = v
                else:
                    args.append(tok)
            tests.append(Test(name, args, opts, base))


def spec_tests(directory):
    tests = []
    for sv in sorted(glob.glob(os.path.join(directory, "*.sv"))):
        name = os.path.splitext(os.path.basename(sv))[0]
        opts = {"expect": "inline"}
        extra = []
        # Markers shared with tests/spec/run_spec.cmake and the spec suite:
        # icarus-skip, and (msim only) xfail: <known gap> and exit: <status>.
        with open(sv, encoding="utf-8", errors="replace") as f:
            for l in f:
                m = re.match(r"//! ([a-z-]+): ?(.*)", l.rstrip("\n"))
                if not m:
                    continue
                if m.group(1) in ("icarus-skip", "icarus-vpi"):
                    # icarus-vpi tests need a VPI module built with
                    # iverilog-vpi; run_spec.cmake does that, mregress doesn't.
                    opts["skip"] = "iverilog"
                elif m.group(1) == "xfail":
                    opts["xfail"], opts["xfail-sims"] = m.group(2) or "known gap", "msim"
                elif m.group(1) == "exit":
                    opts["exit"], opts["exit-sims"] = m.group(2), "msim"
                elif m.group(1) == "args":   # more arguments, e.g. a DPI C file
                    extra = shlex.split(m.group(2))
        tests.append(Test(name, [os.path.abspath(sv)] + resolve(extra, os.path.dirname(os.path.abspath(sv))), opts, os.path.dirname(sv)))
    return tests


def resolve(args, base):
    """Make source paths in a test's arguments absolute (runs use their own dir)."""
    out, take_path = [], False
    for a in args:
        if take_path:
            out.append(a if os.path.isabs(a) else os.path.normpath(os.path.join(base, a)))
            take_path = False
        elif a in ("-f", "-F", "-v", "-y", "-I"):
            out.append(a)
            take_path = True
        elif a.startswith("+incdir+"):
            dirs = a[len("+incdir+"):].split("+")
            out.append("+incdir+" + "+".join(d if os.path.isabs(d) else os.path.join(base, d) for d in dirs if d))
        elif not a.startswith(("-", "+")) and os.path.exists(os.path.join(base, a)):
            out.append(os.path.normpath(os.path.join(base, a)))
        else:
            out.append(a)
    return out


def command(sim, exe, args, seed, rundir, threads=0):
    """Shell command for one run, per simulator. `threads` (msim): the run's
    share of the cores, unless the test sets -threads itself."""
    q = " ".join(shlex.quote(a) for a in args)
    if sim == "msim":
        th = f" -threads {threads}" if threads and "-threads" not in args else ""
        return f"{shlex.quote(exe or 'msim')} {q}{th} -seed {seed}"
    if sim == "vcs":
        return f"{shlex.quote(exe or 'vcs')} -sverilog -R -l /dev/null {q} +ntb_random_seed={seed}"
    if sim == "xrun":
        return f"{shlex.quote(exe or 'xrun')} -sv -q {q} -svseed {seed}"
    if sim == "questa":
        return f"{shlex.quote(exe or 'qrun')} -sv {q} -sv_seed {seed}"
    if sim == "iverilog":
        comp, run, it = [], [], iter(args)
        for a in it:
            if a == "-top":
                comp += ["-s", next(it)]
            elif a.startswith("+define+"):
                comp += ["-D" + d for d in a[len("+define+"):].split("+") if d]
            elif a.startswith("+incdir+"):
                comp += ["-I" + d for d in a[len("+incdir+"):].split("+") if d]
            elif a.startswith("+"):
                run.append(a)
            elif a in ("-sv", "-sverilog"):
                continue
            else:
                comp.append(a)
        out = os.path.join(rundir, "sim.vvp")
        iv = exe or "iverilog"
        vvp = os.path.join(os.path.dirname(iv), "vvp") if os.path.dirname(iv) else "vvp"
        return (f"{shlex.quote(iv)} -g2012 -o {shlex.quote(out)} "
                + " ".join(shlex.quote(a) for a in comp)
                + f" && {shlex.quote(vvp)} -n {shlex.quote(out)} "
                + " ".join(shlex.quote(a) for a in run) + f" +ntb_random_seed={seed}")
    raise SystemExit(f"mregress: unknown simulator {sim}")


# Simulator chatter that is not the design's output (for @expect).
NOISE = [r"\$finish called", r"^VCD info:", r"^WARNING: ", r"^msim: "]
NOISE_RX = re.compile("|".join(f"(?:{p})" for p in NOISE))


@lru_cache(maxsize=None)
def _inline_expect(src):
    lines = []
    with open(src, encoding="utf-8", errors="replace") as f:
        for l in f:
            l = l.rstrip("\n")
            if l.startswith("//> "):
                lines.append(l[4:])
            elif l == "//>":
                lines.append("")
    return tuple(lines)


@lru_cache(maxsize=None)
def _file_expect(path):
    with open(path, encoding="utf-8") as f:
        return tuple(f.read().splitlines())


def expected_lines(test, args):
    """The expected stdout, read once per file however many seeds run it."""
    exp = test.opts.get("expect")
    if not exp:
        return None
    if exp == "inline":
        svs = [a for a in args if a.endswith((".sv", ".v"))]
        if not svs:
            return None
        return list(_inline_expect(svs[0]))
    path = exp if os.path.isabs(exp) else os.path.join(test.base, exp)
    return list(_file_expect(path))


def applies(test, key, sim):
    sims = test.opts.get(key + "-sims")
    return key in test.opts and (not sims or sim in sims.split(","))


MSIM_CUTOFF_RX = re.compile(r"^msim: stopped by -maxtime\b.*\bevents still pending\b")


def check(test, args, rc, out_lines, err_lines, timed_out, sim="msim"):
    """Return (status, reason) for one run, before @xfail is applied."""
    if timed_out:
        return "fail", "timeout"
    want = int(test.opts["exit"]) if applies(test, "exit", sim) else 0
    # This diagnostic is control-plane stderr, not part of a golden stdout oracle.
    # A test can still deliberately exercise the simulator's strict cutoff status.
    if sim == "msim" and not (want == 4 and rc == 4):
        for line in err_lines:
            if MSIM_CUTOFF_RX.search(line):
                return "fail", line.strip()
    # With @expect the expected output is the oracle, so the built-in error
    # patterns (which would flag an expected "Error:" line) are not used.
    # One compiled alternation instead of a search per pattern per line: a
    # long UVM log was most of mregress's own time.
    fail_pats = [] if "expect" in test.opts else [ERROR_RX.pattern]
    if "fail" in test.opts:
        fail_pats.append(test.opts["fail"])
    if fail_pats:
        rx = fail_pats[0] if len(fail_pats) == 1 else "|".join(f"(?:{p})" for p in fail_pats)
        search = re.compile(rx).search
        for l in out_lines + err_lines:
            if search(l):
                return "fail", l.strip()
    if rc != want:
        last = next((l.strip() for l in reversed(err_lines) if l.strip()), "")
        return "fail", f"exit status {rc}" + (f" (expected {want})" if want else "") + (f": {last}" if last else "")
    if "pass" in test.opts and not any(map(re.compile(test.opts["pass"]).search, out_lines)):
        return "fail", f"no line matches @pass={test.opts['pass']}"
    exp = expected_lines(test, args)
    if exp is not None:
        got = [l for l in out_lines if not NOISE_RX.search(l)]
        if got != exp:
            for i, (e, g) in enumerate(zip(exp + [None] * len(got), got + [None] * len(exp))):
                if e != g:
                    return "fail", f"output differs at line {i + 1}: expected {e!r}, got {g!r}"
    return "pass", ""


def signature(reason):
    """Group failures: numbers, paths and hex become placeholders."""
    s = re.sub(r"0x[0-9a-fA-F]+", "<hex>", reason)
    s = re.sub(r"(/[^\s:'\"]+)+", "<path>", s)
    s = re.sub(r"\d+", "<n>", s)
    return s[:160]


class Farm:
    """A compute farm: wraps a run's job script in the site's submit command.

    The submit command has to block until the job is done (bsub -K, srun,
    qsub -sync y, ssh); the job's output and exit status come back through
    files in the run directory, on the shared filesystem."""

    KINDS = ("lsf", "slurm", "sge", "ssh", "cmd")

    def __init__(self, spec, opts="", cpus=1, retries=2, wait=86400.0):
        kind, _, rest = spec.partition(":")
        if kind not in self.KINDS or (kind in ("ssh", "cmd")) != bool(rest):
            raise ValueError("-farm is lsf, slurm, sge, ssh:HOST[*N],... or cmd:TEMPLATE")
        self.kind, self.opts, self.cpus, self.retries, self.wait = kind, opts.strip(), max(1, cpus), max(0, retries), wait
        self.template = rest if kind == "cmd" else ""
        self.dry = False
        self.hosts = None
        self.slots = 0
        if kind == "ssh":
            self.hosts = queue.Queue()
            for h in rest.split(","):
                host, _, n = h.strip().partition("*")
                if not host or (n and not n.isdigit()):
                    raise ValueError(f"-farm ssh: bad host {h!r} (expected HOST or HOST*N)")
                for _ in range(int(n) if n else 1):
                    self.hosts.put(host)
                    self.slots += 1

    def submit(self, name, job, host=None):
        """The shell command that runs the job script and returns when it is done."""
        q, o = shlex.quote, (" " + self.opts if self.opts else "")
        if self.kind == "lsf":
            span = ' -R "span[hosts=1]"' if self.cpus > 1 else ""
            return f"bsub -K -J {q(name)} -n {self.cpus}{span} -o /dev/null -e /dev/null{o} sh {q(job)}"
        if self.kind == "slurm":
            return f"srun --quiet -J {q(name)} -n 1 -c {self.cpus}{o} sh {q(job)}"
        if self.kind == "sge":
            pe = f" -pe smp {self.cpus}" if self.cpus > 1 else ""
            return f"qsub -sync y -b y -N {q(name)}{pe} -o /dev/null -e /dev/null{o} sh {q(job)}"
        if self.kind == "ssh":
            return f"ssh -o BatchMode=yes{o} {q(host or 'HOST')} sh {q(job)}"
        fields = {"name": q(name), "cpus": str(self.cpus), "job": f"sh {q(job)}", "dir": q(os.path.dirname(job))}
        try:
            text = self.template.format(**fields)
        except (KeyError, IndexError, ValueError) as e:
            raise ValueError(f"-farm cmd: bad template ({e}); the fields are {{job}} {{name}} {{cpus}} {{dir}}")
        return text if "{job}" in self.template else f"{text} {fields['job']}"

    def cancel(self, name):
        cmd = {"lsf": f"bkill -J {shlex.quote(name)}", "slurm": f"scancel -n {shlex.quote(name)}",
               "sge": f"qdel {shlex.quote(name)}"}.get(self.kind)
        if cmd:
            subprocess.run(cmd, shell=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

    def run(self, name, rundir, base, cmd, timeout):
        """Run cmd on the farm. Returns (exit status, stdout, stderr, timed out, seconds, farm error or '')."""
        job = os.path.join(rundir, "job.sh")
        rc_file = os.path.join(rundir, "job.rc")
        limit = max(1, int(timeout + 0.999))
        q = shlex.quote
        with open(job, "w") as f:
            # The time limit runs on the farm host, so time in the queue does not count.
            f.write(f"#!/bin/sh\ncd {q(base)} || exit 126\nt0=$(date +%s.%N)\n"
                    f"if command -v timeout >/dev/null 2>&1; then lim='timeout -s KILL {limit}'; else lim=; fi\n"
                    f"$lim sh -c {q(cmd)} > {q(os.path.join(rundir, 'job.out'))} 2> {q(os.path.join(rundir, 'job.err'))}\nrc=$?\n"
                    f"echo \"$rc $t0 $(date +%s.%N)\" > {q(rc_file)}.tmp && mv {q(rc_file)}.tmp {q(rc_file)}\n")
        why = ""
        for attempt in range(self.retries + 1):
            for stale in ("job.rc", "job.out", "job.err"):
                try:
                    os.remove(os.path.join(rundir, stale))
                except OSError:
                    pass
            host = self.hosts.get() if self.hosts is not None else None
            start = time.time()
            try:
                p = subprocess.Popen(self.submit(name, job, host), shell=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     stdin=subprocess.DEVNULL, start_new_session=True)
                try:
                    said, _ = p.communicate(timeout=self.wait)
                except subprocess.TimeoutExpired:
                    self.cancel(name)
                    try:
                        os.killpg(p.pid, 9)
                    except OSError:
                        pass
                    p.communicate()
                    return 1, "", "", False, time.time() - start, f"farm: no result after {self.wait:g}s (queued or running); cancelled"
            finally:
                if host is not None:
                    self.hosts.put(host)
            # The status file can lag behind the launcher on a network filesystem.
            for _ in range(50):
                if os.path.exists(rc_file):
                    break
                time.sleep(0.1)
            try:
                with open(rc_file) as f:
                    words = f.read().split()
                rc = int(words[0])
                try:        # GNU date gives nanoseconds; elsewhere %N stays as text
                    secs = float(words[2]) - float(words[1])
                except (ValueError, IndexError):
                    secs = float(int(words[2].split(".")[0]) - int(words[1].split(".")[0])) if len(words) > 2 else time.time() - start
            except (OSError, ValueError, IndexError):
                last = said.decode("utf-8", errors="replace").strip().splitlines()[-1:] or [""]
                why = f"farm: the job did not run (submit exit {p.returncode}{', ' + last[0][:200] if last[0] else ''})"
                continue
            out = err = ""
            try:
                with open(os.path.join(rundir, "job.out"), encoding="utf-8", errors="replace") as f:
                    out = f.read()
                with open(os.path.join(rundir, "job.err"), encoding="utf-8", errors="replace") as f:
                    err = f.read()
            except OSError:
                pass
            return rc, out, err, rc == 137 and secs >= limit - 1, max(secs, 0.0), ""
        return 1, "", "", False, time.time() - start, why + (f", {self.retries + 1} attempts" if self.retries else "")


# msim options that start with "+" but change the design, not the run. Every
# other "+arg" is a run-time plusarg (msim passes it to simv at run time).
MSIM_PLUS_BUILD = ("+define+", "+incdir+", "+libext+", "+pulse_r/", "+pulse_e/")
MSIM_PLUS_BUILD_EXACT = {"+fst", "+vcd", "+maxdelays", "+mindelays", "+typdelays", "+neg_tchk", "+notimingcheck",
                         "+notimingchecks", "+pulse_on_detect", "+pulse_on_event", "+show_cancelled", "+showcancelled",
                         "+noshow_cancelled", "+noshowcancelled", "+upf_verbose", "+vcs+lic+wait"}


def build_key(test, common):
    """What decides a test's msim -compile build: its directory and its
    arguments without the run-time plusargs. Tests with equal keys differ
    only in plusargs (and seeds), so they can run one simv."""
    args = [a for a in resolve(common + test.args, test.base)
            if not (a.startswith("+") and not a.startswith(MSIM_PLUS_BUILD) and a not in MSIM_PLUS_BUILD_EXACT)]
    return (test.base, tuple(args))


def build_dirs(tests, common):
    """Test name -> build directory name for -compile: the first test (in list
    order) with the same build key names the shared directory."""
    first, out = {}, {}
    for t in tests:
        out[t.name] = first.setdefault(build_key(t, common), t.name.replace("/", "_"))
    return out


def run_one(job, sim, exe, outdir, timeout_default, common, cov=False, threads=0, compiled=False, farm=None, build=None):
    test, seed = job
    if sim in test.opts.get("skip", "").split(","):
        return {"test": test.name, "seed": seed, "status": "skip", "reason": f"@skip={test.opts['skip']}",
                "seconds": 0.0, "log": "", "cmd": ""}
    args = resolve(common + test.args, test.base)
    rundir = os.path.join(outdir, "runs", f"{test.name.replace('/', '_')}_s{seed}")
    os.makedirs(rundir, exist_ok=True)
    if cov:
        # A database left by an earlier regression in this directory must not
        # count for this run if this run writes none.
        db = os.path.join(rundir, "cov.json")
        for old in (db, db + ".cnt"):   # the counts file msim writes beside it, too
            if os.path.exists(old):
                os.remove(old)
        args = args + ["-cov", db]
    if sim == "msim" and compiled and "-compile" not in args:
        args = args + ["-compile"]
    if sim == "msim" and "-compile" in args and "-o" not in args:
        # One build directory per design: the seeds of a test, and tests that
        # differ only in plusargs (build_dirs), reuse one simv. msim locks the
        # directory, builds once and reuses the simv while the design is unchanged.
        args = args + ["-o", os.path.join(outdir, "build", build or test.name.replace("/", "_"))]
    cmd = command(sim, exe, args, seed, rundir, threads)
    with open(os.path.join(rundir, "cmd.sh"), "w") as f:
        f.write(f"#!/bin/sh\ncd {shlex.quote(test.base)}\n{cmd}\n")
    timeout = float(test.opts.get("timeout", timeout_default))
    if farm is not None:
        name = f"mregress_{os.getpid()}_{os.path.basename(rundir)}"
        if farm.dry:
            return {"test": test.name, "seed": seed, "status": "skip", "reason": "-farm-dry", "seconds": 0.0, "log": "",
                    "cmd": farm.submit(name, os.path.join(rundir, "job.sh"))}
        rc, text, etext, timed_out, secs, why = farm.run(name, rundir, test.base, cmd, timeout)
        with open(os.path.join(rundir, "sim.log"), "w", encoding="utf-8") as f:
            f.write(text)
            if etext:
                f.write("\n---- stderr ----\n" + etext)
        if why:
            status, reason = "fail", why
        else:
            status, reason = check(test, args, rc, text.splitlines(), etext.splitlines(), timed_out, sim)
        if applies(test, "xfail", sim) and not why:
            status, reason = ("xfail", test.opts["xfail"]) if status == "fail" else ("xpass", "passes: remove @xfail / //! xfail")
        return {"test": test.name, "seed": seed, "status": status, "reason": reason,
                "seconds": round(secs, 3), "log": os.path.relpath(os.path.join(rundir, "sim.log"), outdir),
                "cmd": cmd}
    start = time.time()
    timed_out = False
    # Run in the test list's directory, like the spec suite, so relative
    # data files ($readmemh) resolve.
    # stdout and stderr are kept apart: @expect compares stdout only (the
    # design's output), while error patterns are searched in both.
    # A single command replaces the shell (exec) instead of forking under it.
    p = subprocess.Popen(cmd if "&&" in cmd else "exec " + cmd, shell=True, cwd=test.base, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, start_new_session=True)
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
        try:
            os.killpg(p.pid, 9)
        except OSError:
            pass
        out, err = p.communicate()
    secs = time.time() - start
    text = out.decode("utf-8", errors="replace")
    etext = err.decode("utf-8", errors="replace")
    with open(os.path.join(rundir, "sim.log"), "w", encoding="utf-8") as f:
        f.write(text)
        if etext:
            f.write("\n---- stderr ----\n" + etext)
    status, reason = check(test, args, p.returncode, text.splitlines(), etext.splitlines(), timed_out, sim)
    # @xfail: a known gap. Failing is expected; passing is reported (xpass)
    # and fails the regression, so the marker gets removed.
    if applies(test, "xfail", sim):
        status, reason = ("xfail", test.opts["xfail"]) if status == "fail" else ("xpass", "passes: remove @xfail / //! xfail")
    return {"test": test.name, "seed": seed, "status": status, "reason": reason,
            "seconds": round(secs, 3), "log": os.path.relpath(os.path.join(rundir, "sim.log"), outdir),
            "cmd": cmd}


RUN_DIR_RX = re.compile(r"(?:^|/)runs/([^/]+)_s(\d+)(?:/|$)")


def runs_jobs(path, tests, seed=None, seeds=None):
    """The runs a ranked list asks for. A line is a test name (its usual
    seeds, as without -runs), "NAME SEED", or a path into a run directory
    (<o>/runs/NAME_sSEED/...), as mcov rank -o writes; mplan rank -keep
    writes names. A line that names no test, or a file that selects no run,
    is an error (ValueError): a stale ranking must not pass as a green
    regression with nothing run."""
    byname = {t.name: t for t in tests}
    bydir = {t.name.replace("/", "_"): t for t in tests}
    first = seed if seed is not None else random.randrange(1, 2**31)
    jobs, seen, unknown = [], set(), []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            m = RUN_DIR_RX.search(line.replace(os.sep, "/"))
            words = line.split()
            if m and m.group(1) in bydir:
                want = [(bydir[m.group(1)], int(m.group(2)))]
            elif len(words) == 2 and words[0] in byname and words[1].isdigit():
                want = [(byname[words[0]], int(words[1]))]
            elif len(words) == 1 and words[0] in byname:
                t = byname[words[0]]
                if "seed" in t.opts and seeds is None:
                    want = [(t, int(t.opts["seed"]))]
                else:
                    want = [(t, first + i) for i in range(seeds if seeds is not None else int(t.opts.get("seeds", 1)))]
            else:
                unknown.append(line)
                continue
            for j in want:
                if (j[0].name, j[1]) not in seen:
                    seen.add((j[0].name, j[1]))
                    jobs.append(j)
    if unknown:
        raise ValueError(f"-runs {path}: {len(unknown)} line(s) name no test in the list: "
                         + ", ".join(unknown[:5]) + (" ..." if len(unknown) > 5 else ""))
    if not jobs:
        raise ValueError(f"-runs {path}: selects no run")
    return jobs


FORK_RUN_RX = re.compile(r"^msim: run (.+): (?:passed|failed) \(exit status (-?\d+)\)$")


def fork_groups(jobs, common, sim, compiled, farm):
    """%fork: the jobs that can share one start, as lists of jobs, and the
    rest. A group is the jobs (tests and seeds) of one build key: same
    directory and arguments but for run-time plusargs, which go on each
    forked run's line (so none may hold white space)."""
    if sim != "msim" or farm is not None:
        return [], list(jobs)
    keyed, rest = {}, []
    for j in jobs:
        t = j[0]
        plus = [x for x in resolve(common + t.args, t.base) if x.startswith("+")]
        if (t.opts.get("fork", "1") == "0" or sim in t.opts.get("skip", "").split(",")
                or any(c.isspace() for x in plus for c in x)):
            rest.append(j)
            continue
        keyed.setdefault(build_key(t, common), []).append(j)
    groups = []
    for g in keyed.values():
        (groups if len(g) > 1 else rest).append(g if len(g) > 1 else g[0])
    return groups, rest


def run_fork_group(group, sim, exe, outdir, timeout_default, common, cov=False, fork_jobs=1, compiled=False, build=None):
    """One msim -fork-runs for a group: the shared start (to the testbench's
    first $save) runs once, then one forked run per job, each in its own run
    directory. A run's verdict is checked on the shared start's output
    followed by its own, which is what a whole run prints."""
    test0, seed0 = group[0]
    key_args = list(build_key(test0, common)[1])
    name = f"{build or test0.name.replace('/', '_')}_s{seed0}"
    gdir = os.path.join(outdir, "fork", name)
    os.makedirs(gdir, exist_ok=True)
    lines, rundirs = [], []
    for t, sd in group:
        rundir = os.path.join(outdir, "runs", f"{t.name.replace('/', '_')}_s{sd}")
        os.makedirs(rundir, exist_ok=True)
        for old in ("cov.json", "cov.json.cnt", "msim.log"):
            if os.path.exists(os.path.join(rundir, old)):
                os.remove(os.path.join(rundir, old))
        plus = [x for x in resolve(common + t.args, t.base)
                if x.startswith("+") and not x.startswith(MSIM_PLUS_BUILD) and x not in MSIM_PLUS_BUILD_EXACT]
        lines.append(" ".join([rundir, "-seed", str(sd)] + plus))
        rundirs.append(rundir)
    runs_file = os.path.join(gdir, "runs.txt")
    with open(runs_file, "w", encoding="utf-8") as f:
        f.write("".join(l + "\n" for l in lines))
    args = key_args + ["-fork-runs", runs_file, "-fork-jobs", str(fork_jobs)]
    if cov:
        args += ["-cov", "cov.json"]   # a relative name: each forked run writes its own, in its directory
    if compiled and "-compile" not in args:
        args += ["-compile"]
    if "-compile" in args and "-o" not in args:
        args += ["-o", os.path.join(outdir, "build", build or test0.name.replace("/", "_"))]
    cmd = command(sim, exe, args, seed0, gdir, 1)
    for rundir in rundirs + [gdir]:
        with open(os.path.join(rundir, "cmd.sh"), "w") as f:
            f.write(f"#!/bin/sh\n# forked from the shared start of {os.path.relpath(gdir, outdir)}\n"
                    f"cd {shlex.quote(test0.base)}\n{cmd}\n")
    # The children share one wall clock: each run's own limit, once per wave of -fork-jobs runs.
    waves = -(-len(group) // max(1, fork_jobs))
    timeout = max(float(t.opts.get("timeout", timeout_default)) for t, _ in group) * (waves + 1)
    start, timed_out = time.time(), False
    stray = os.path.join(test0.base, "cov.json")
    stray_before = os.path.exists(stray) and os.stat(stray).st_mtime
    p = subprocess.Popen("exec " + cmd, shell=True, cwd=test0.base, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         start_new_session=True)
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
        try:
            os.killpg(p.pid, 9)
        except OSError:
            pass
        out, err = p.communicate()
    secs = time.time() - start
    text = out.decode("utf-8", errors="replace")
    etext = err.decode("utf-8", errors="replace")
    with open(os.path.join(gdir, "sim.log"), "w", encoding="utf-8") as f:
        f.write(text + ("\n---- stderr ----\n" + etext if etext else ""))
    if cov and os.path.exists(stray) and os.stat(stray).st_mtime != stray_before:
        os.remove(stray)   # the shared start ended without forking and wrote the -cov file where it ran
    status_of = {}
    shared = []
    for ln in text.splitlines():
        m = FORK_RUN_RX.match(ln)
        if m:
            status_of[m.group(1)] = int(m.group(2))
        elif not re.match(r"^msim: \d+ runs forked at time ", ln):
            shared.append(ln)
    results = []
    for (t, sd), rundir in zip(group, rundirs):
        try:
            with open(os.path.join(rundir, "msim.log"), encoding="utf-8", errors="replace") as f:
                own = f.read()
        except OSError:
            own = ""
        with open(os.path.join(rundir, "sim.log"), "w", encoding="utf-8") as f:
            f.write("\n".join(shared) + ("\n" if shared else "") + own
                    + ("\n---- stderr of the shared start ----\n" + etext if etext else ""))
        targs = resolve(common + t.args, t.base)
        if rundir not in status_of:
            why = ("timeout" if timed_out else
                   "fork: the shared start ended before a $save or $incsave, no run was forked" if "no runs were forked" in etext
                   else f"fork: no status for this run (msim exit status {p.returncode})")
            status, reason = "fail", why
        else:
            status, reason = check(t, targs, status_of[rundir], shared + own.splitlines(), etext.splitlines(), False, sim)
        if applies(t, "xfail", sim):
            status, reason = ("xfail", t.opts["xfail"]) if status == "fail" else ("xpass", "passes: remove @xfail / //! xfail")
        results.append({"test": t.name, "seed": sd, "status": status, "reason": reason,
                        "seconds": round(secs / len(group), 3), "log": os.path.relpath(os.path.join(rundir, "sim.log"), outdir),
                        "cmd": cmd, "fork": os.path.relpath(gdir, outdir)})
    return results


def write_junit(results, path, sim):
    suite = ET.Element("testsuite", name=f"mregress.{sim}", tests=str(len(results)),
                       failures=str(sum(r["status"] in ("fail", "xpass") for r in results)),
                       skipped=str(sum(r["status"] in ("skip", "xfail") for r in results)),
                       time=f"{sum(r['seconds'] for r in results):.3f}")
    for r in results:
        tc = ET.SubElement(suite, "testcase", classname=r["test"], name=f"seed{r['seed']}",
                           time=f"{r['seconds']:.3f}")
        if r["status"] in ("skip", "xfail"):
            ET.SubElement(tc, "skipped", message=r["reason"])
        elif r["status"] != "pass":
            ET.SubElement(tc, "failure", message=r["reason"]).text = f"log: {r['log']}\ncmd: {r['cmd']}"
    ET.ElementTree(suite).write(path, encoding="utf-8", xml_declaration=True)


def write_html(results, groups, path, sim):
    npass = sum(r["status"] == "pass" for r in results)
    rows = "\n".join(
        f"<tr class='{r['status']}'><td>{html.escape(r['test'])}</td><td>{r['seed']}</td>"
        f"<td>{r['status'].upper()}</td><td>{r['seconds']:.2f}</td>"
        f"<td><a href='{html.escape(r['log'])}'>log</a></td><td>{html.escape(r['reason'])}</td></tr>"
        for r in sorted(results, key=lambda r: (r["status"] == "pass", r["test"], r["seed"])))
    grows = "\n".join(
        f"<tr><td>{len(v)}</td><td>{html.escape(k)}</td>"
        f"<td>{html.escape(', '.join(sorted({r['test'] for r in v})))}</td></tr>"
        for k, v in sorted(groups.items(), key=lambda kv: -len(kv[1])))
    doc = f"""<!DOCTYPE html><html><head><meta charset="utf-8"><title>mregress {sim}</title>
<style>body{{font:14px system-ui,sans-serif;margin:24px}}table{{border-collapse:collapse}}
td,th{{border:1px solid #ccc;padding:4px 8px;text-align:left}}tr.fail td{{background:#fbebeb}}
tr.pass td{{background:#e5f4e4}}tr.skip td{{background:#f0efec}}tr.xfail td{{background:#f9eeda}}tr.xpass td{{background:#fbebeb}}</style></head><body>
<h1>mregress: {npass} / {len(results)} passed ({sim})</h1>
<h2>Failure groups</h2><table><tr><th>Runs</th><th>Signature</th><th>Tests</th></tr>{grows}</table>
<h2>Runs</h2><table><tr><th>Test</th><th>Seed</th><th>Status</th><th>Seconds</th><th>Log</th><th>Reason</th></tr>
{rows}</table></body></html>"""
    with open(path, "w", encoding="utf-8") as f:
        f.write(doc)


def print_chapters(runs, md=None):
    """Per IEEE chapter (the test name's leading number): pass, known gaps, unexpected."""
    by = {}
    for r in runs:
        m = re.match(r"(\d+)", r["test"])
        ch = int(m.group(1)) if m else -1
        c = by.setdefault(ch, {"pass": 0, "xfail": 0, "skip": 0, "bad": []})
        if r["status"] == "pass":
            c["pass"] += 1
        elif r["status"] in ("xfail", "skip"):
            c[r["status"]] += 1
        else:
            c["bad"].append(r["test"] + (" (xfail passes)" if r["status"] == "xpass" else ""))
    rows = ["| Chapter | Pass | Known gaps | Skipped | Unexpected | Pass rate |", "|---|---|---|---|---|---|"]
    for ch in sorted(by):
        c = by[ch]
        xp = sum(1 for b in c["bad"] if b.endswith("(xfail passes)"))
        n = c["pass"] + c["xfail"] + len(c["bad"])
        rate = 100.0 * (c["pass"] + xp) / n if n else 100.0
        rows.append(f"| {ch if ch >= 0 else '-'} | {c['pass'] + xp} | {c['xfail']} | {c['skip']} | {', '.join(c['bad'])} | {rate:.0f}% |")
    text = "\n".join(rows)
    print("\n" + text)
    if md:
        with open(md, "w", encoding="utf-8") as f:
            f.write(text + "\n")


def main(argv=None):
    ap = argparse.ArgumentParser(prog="mregress", description="Run a regression (see the module docstring).")
    ap.add_argument("lists", nargs="*", help="test list files")
    ap.add_argument("-spec", metavar="DIR", help="run every DIR/*.sv as a test with @expect=inline")
    ap.add_argument("-sim", help="msim (default), vcs, xrun, questa, or iverilog")
    ap.add_argument("-exe", help="simulator executable (default: found on PATH)")
    ap.add_argument("-j", type=int, default=0,
                    help="parallel runs (default: every logical CPU this process may use, hyper-threads included)")
    ap.add_argument("-threads", type=int, default=0,
                    help="msim -threads per run (default: physical cores / -j, at least 1, so parallel "
                         "runs do not oversubscribe the machine)")
    ap.add_argument("-seeds", type=int, help="seeds per test (overrides @seeds)")
    ap.add_argument("-seed", type=int, help="first seed (default: random); seeds are seed, seed+1, ...")
    ap.add_argument("-o", default="regress.d", help="output directory (default regress.d)")
    ap.add_argument("-timeout", type=float, default=300, help="seconds per run (default 300)")
    ap.add_argument("-filter", help="only tests whose name matches this regex")
    ap.add_argument("-rerun", action="store_true", help="rerun the failures recorded in <o>/results.json")
    ap.add_argument("-runs", metavar="FILE",
                    help="run only the tests (and seeds) listed in FILE: 'NAME', 'NAME SEED', or a run "
                         "path such as regress.d/runs/NAME_sSEED/cov.json (mplan rank -keep, mcov rank -o)")
    ap.add_argument("-q", action="store_true", help="print only the summary")
    ap.add_argument("-chapters", action="store_true",
                    help="print a pass table per chapter (leading number of the test name; on by default with -spec)")
    ap.add_argument("-md", metavar="FILE", help="also write the chapter table as Markdown")
    ap.add_argument("-compile", action="store_true",
                    help="msim only: run every test with msim -compile (one C++ build per design, shared by seeds and by tests that differ only in plusargs)")
    ap.add_argument("-cov", action="store_true",
                    help="msim only: collect coverage per run and merge it into <o>/cov.json (see mcov)")
    ap.add_argument("-farm", metavar="KIND",
                    help="run on a farm: lsf, slurm, sge, ssh:HOST[*N],... or cmd:TEMPLATE ({job} {name} {cpus} {dir})")
    ap.add_argument("-farm-opts", default="", metavar="OPTS", help="extra options for the submit command (queue, memory, ...); write -farm-opts='-q regress'")
    ap.add_argument("-farm-cpus", type=int, default=1, metavar="N", help="cores per farm job, and msim -threads (default 1)")
    ap.add_argument("-farm-retries", type=int, default=2, metavar="N", help="submit a job that never ran again, up to N times (default 2)")
    ap.add_argument("-farm-wait", type=float, default=86400, metavar="SEC", help="cancel a job with no result after SEC seconds (default 86400)")
    ap.add_argument("-farm-dry", action="store_true", help="print each run's submit command and run nothing")
    ap.add_argument("-plan", metavar="FILE",
                    help="score this verification plan against the results (mplan report) into <o>/plan")
    ap.add_argument("-version", action="version", version=f"mregress {VERSION}")
    a = ap.parse_args(argv)

    tests, settings = [], {}
    for l in a.lists:
        parse_list(l, tests, settings)
    if a.spec:
        tests += spec_tests(a.spec)
    if a.filter:
        tests = [t for t in tests if re.search(a.filter, t.name)]
    if not tests:
        ap.error("no tests (give a test list or -spec DIR)")
    # Run and build directories use the name with / as _: two tests that
    # map to one directory would overwrite each other's logs and coverage.
    dirs = {}
    for t in tests:
        other = dirs.setdefault(t.name.replace("/", "_"), t.name)
        if other != t.name:
            ap.error(f"tests {other} and {t.name} would share the run directory {t.name.replace('/', '_')}")
    sim = a.sim or settings.get("sim", "msim")
    if sim not in ("msim", "vcs", "xrun", "questa", "iverilog"):
        ap.error(f"unknown simulator {sim}")
    exe = os.path.abspath(a.exe) if a.exe and os.sep in a.exe else a.exe
    tool = exe or {"msim": "msim", "vcs": "vcs", "xrun": "xrun", "questa": "qrun", "iverilog": "iverilog"}[sim]
    if not shutil.which(tool):
        ap.error(f"{tool} not found (put it on PATH or pass -exe)")

    farm = None
    if a.farm:
        try:
            farm = Farm(a.farm, a.farm_opts, a.farm_cpus, a.farm_retries, a.farm_wait)
            farm.submit("check", "job.sh")
        except ValueError as e:
            ap.error(str(e))
        farm.dry = a.farm_dry
    elif a.farm_dry or a.farm_opts:
        ap.error("-farm-dry and -farm-opts need -farm")
    logical, physical = cpu_topology()
    if a.j <= 0:
        # On a farm -j is the number of jobs in flight: the scheduler owns the cores.
        a.j = (farm.slots or 64) if farm else logical
    # Each msim run may start its own worker threads. Give each run its share
    # of the physical cores: two busy threads on the hyper-threads of one
    # core slow each other down, and more threads than cores only wait.
    outdir = os.path.abspath(a.o)
    jobs, previous = [], []
    if a.rerun:
        with open(os.path.join(outdir, "results.json"), encoding="utf-8") as f:
            previous = json.load(f)["runs"]
        failed = {(r["test"], r["seed"]) for r in previous if r["status"] in ("fail", "xpass")}
        byname = {t.name: t for t in tests}
        jobs = [(byname[n], s) for n, s in sorted(failed) if n in byname]
    elif a.runs:
        try:
            jobs = runs_jobs(a.runs, tests, a.seed, a.seeds)
        except ValueError as e:
            ap.error(str(e))
        except OSError as e:
            ap.error(f"-runs {a.runs}: {e.strerror}")
    else:
        first = a.seed if a.seed is not None else random.randrange(1, 2**31)
        for t in tests:
            if "seed" in t.opts and a.seeds is None:
                jobs.append((t, int(t.opts["seed"])))
                continue
            n = a.seeds if a.seeds is not None else int(t.opts.get("seeds", 1))
            jobs += [(t, first + i) for i in range(n)]
    # Longest runs first (times from the last results.json in this directory),
    # so a slow test does not start last and hold up the end of the regression.
    # New tests count as long and go first, in list order.
    try:
        with open(os.path.join(outdir, "results.json"), encoding="utf-8") as f:
            last = {r["test"]: r["seconds"] for r in json.load(f)["runs"]}
    except (OSError, ValueError, KeyError):
        last = {}
    if last:
        jobs.sort(key=lambda j: -last.get(j[0].name, float("inf")))
    threads = a.threads or (farm.cpus if farm else max(1, physical // max(1, min(a.j, len(jobs)))))
    os.makedirs(outdir, exist_ok=True)

    results, start = [], time.time()
    with cf.ThreadPoolExecutor(max_workers=max(1, a.j)) as pool:
        if a.cov and sim != "msim":
            ap.error("-cov needs -sim msim")
        builds = build_dirs(tests, settings.get("common", [])) if sim == "msim" else {}
        common = settings.get("common", [])
        # %fork: the jobs of one design share their start (one msim
        # -fork-runs each); each group gets its share of the physical cores.
        groups, single = fork_groups(jobs, common, sim, a.compile, farm) if settings.get("fork") else ([], jobs)
        futs = [pool.submit(run_fork_group, g, sim, exe, outdir, a.timeout, common, a.cov,
                            min(len(g), max(1, round(physical * len(g) / len(jobs)))), a.compile, builds.get(g[0][0].name))
                for g in groups]
        futs += [pool.submit(run_one, j, sim, exe, outdir, a.timeout, common, a.cov,
                             threads if sim == "msim" else 0, a.compile, farm, builds.get(j[0].name)) for j in single]
        for fut in cf.as_completed(futs):
            got = fut.result()
            for r in got if isinstance(got, list) else [got]:
                results.append(r)
                if farm is not None and farm.dry:
                    continue
                if not a.q:
                    tag = r["status"].upper()
                    extra = f"  {r['reason']}" if r["status"] in ("fail", "xpass", "xfail") else ""
                    print(f"{tag}  {r['test']}  seed={r['seed']}  {r['seconds']:.2f}s{extra}", flush=True)

    if farm is not None and farm.dry:
        for r in sorted(results, key=lambda r: (r["test"], r["seed"])):
            print(r["cmd"] or f"# {r['test']}: {r['reason']}")
        return 0
    # A rerun replaces only the runs it repeated; the rest of the record stays.
    redone = {(r["test"], r["seed"]) for r in results}
    results += [r for r in previous if (r["test"], r["seed"]) not in redone]
    groups = {}
    for r in results:
        if r["status"] in ("fail", "xpass"):
            # Stored with the run so mbug files one issue per group.
            r["signature"] = signature(r["reason"])
            groups.setdefault(r["signature"], []).append(r)
    npass = sum(r["status"] == "pass" for r in results)
    nskip = sum(r["status"] == "skip" for r in results)
    nxfail = sum(r["status"] == "xfail" for r in results)
    nfail = len(results) - npass - nskip - nxfail
    summary = {"simulator": sim, "lists": [os.path.abspath(l) for l in a.lists],
               "spec": os.path.abspath(a.spec) if a.spec else None, "passed": npass, "failed": nfail, "skipped": nskip, "xfail": nxfail,
               "seconds": round(time.time() - start, 3), "runs": sorted(results, key=lambda r: (r["test"], r["seed"]))}
    if a.runs:
        # A subset, recorded as one: the file, every run it asked for, and
        # that it is not a full regression. A full regression's record in
        # this directory is kept as results.full.json (cov.full.json).
        summary["selection"] = {"file": os.path.abspath(a.runs), "expected": len(jobs), "executed": len(results) - nskip,
                                "skipped": nskip, "runs": sorted([j[0].name, j[1]] for j in jobs), "full_regression": False}
        try:
            with open(os.path.join(outdir, "results.json"), encoding="utf-8") as f:
                full = "selection" not in json.load(f)
        except (OSError, ValueError):
            full = False
        if full:
            for name in ("results", "cov"):
                if os.path.exists(os.path.join(outdir, f"{name}.json")):
                    shutil.copyfile(os.path.join(outdir, f"{name}.json"), os.path.join(outdir, f"{name}.full.json"))
    if a.cov:
        # Coverage of this record only, and said to be complete only when it
        # is: the merged database and report of an earlier regression are
        # removed first (a full one was kept above as cov.full.json), every
        # run of this record that ran must have written its database, and a
        # merge or report that fails leaves no merged database behind.
        merged, cov_html = os.path.join(outdir, "cov.json"), os.path.join(outdir, "cov_html")
        for old in (merged, merged + ".cnt"):
            if os.path.exists(old):
                os.remove(old)
        shutil.rmtree(cov_html, ignore_errors=True)
        want = [(r, os.path.join(outdir, "runs", f"{r['test'].replace('/', '_')}_s{r['seed']}", "cov.json"))
                for r in summary["runs"] if r["status"] != "skip"]
        dbs = [db for _, db in want if os.path.exists(db)]
        missing = [f"{r['test']} seed {r['seed']}" for r, db in want if not os.path.exists(db)]
        here = os.path.dirname(os.path.abspath(__file__))
        mcov = next((c for c in (os.path.join(here, "mcov"), os.path.join(here, "mcov.py")) if os.path.exists(c)), None)
        error = None
        if not mcov:
            error = "mcov not found next to mregress"
        elif not dbs:
            error = "no run wrote a coverage database"
        else:
            # One load of the run databases (in parallel), then save and report
            # from memory, instead of a merge pass and a second load to report.
            try:
                import importlib.machinery, importlib.util
                sys.path.insert(0, here)
                spec = importlib.util.spec_from_loader("mcov", importlib.machinery.SourceFileLoader("mcov", mcov))
                mc = importlib.util.module_from_spec(spec)
                spec.loader.exec_module(mc)
                sys.modules.setdefault("mcov", mc)   # worker processes unpickle mcov functions
                use_module = hasattr(mc, "load_all") and hasattr(mc, "save")
            except (ImportError, SyntaxError):   # an older mcov
                use_module = False
            try:
                if use_module:
                    mc.save(mc.load_all(dbs, a.j), merged)
                    rc = mc.main(["report", merged, "-html", cov_html]) or 0
                else:
                    rc = subprocess.run([sys.executable, mcov, "merge", *dbs, "-o", merged], stdout=subprocess.DEVNULL).returncode
                    rc = rc or subprocess.run([sys.executable, mcov, "report", merged, "-html", cov_html]).returncode
                if rc:
                    error = f"mcov exited with status {rc}"
            except (Exception, SystemExit) as e:   # a database mcov cannot read, a full disk
                error = f"mcov: {e}"
        if error:
            for old in (merged, merged + ".cnt"):
                if os.path.exists(old):
                    os.remove(old)
            shutil.rmtree(cov_html, ignore_errors=True)
        summary["coverage"] = {"status": "failed" if error else "incomplete" if missing else "complete",
                               "expected": len(want), "emitted": len(dbs), "missing": missing, "error": error}
    with open(os.path.join(outdir, "results.json"), "w", encoding="utf-8") as f:
        json.dump(summary, f, indent=1)
    write_junit(summary["runs"], os.path.join(outdir, "junit.xml"), sim)
    write_html(summary["runs"], groups, os.path.join(outdir, "report.html"), sim)

    if a.plan:
        here = os.path.dirname(os.path.abspath(__file__))
        mplan = next((c for c in (os.path.join(here, "mplan"), os.path.join(here, "mplan.py")) if os.path.exists(c)), None)
        if not mplan:
            print("mregress: -plan: mplan not found next to mregress", file=sys.stderr)
        else:
            # The plan's own gates are mplan's to run; here it only reports.
            subprocess.run([sys.executable, mplan, "report", a.plan, "-results", outdir, "-o", os.path.join(outdir, "plan"),
                            "-threads", str(a.j)], check=False)
    if a.spec or a.chapters:
        print_chapters(summary["runs"], a.md)
    print(f"\nmregress: {npass} passed, {nfail} failed, {nskip} skipped" + (f", {nxfail} known gaps (xfail)" if nxfail else "")
          + f" on {sim} in {summary['seconds']:.1f}s"
          f"  ({os.path.relpath(outdir)}/report.html)")
    if a.runs:
        print(f"mregress: a selection of {len(jobs)} run(s) from {a.runs}, not a full regression")
    cov_ok = True
    if a.cov:
        c = summary["coverage"]
        cov_ok = c["status"] == "complete"
        if not cov_ok:
            print(f"mregress: coverage {c['status']}: {c['emitted']} of {c['expected']} run(s) wrote a database"
                  + (f"; missing: {', '.join(c['missing'][:5])}{' ...' if len(c['missing']) > 5 else ''}" if c["missing"] else "")
                  + (f"; {c['error']}" if c["error"] else "")
                  + ("" if c["status"] == "incomplete" else "; no merged coverage"), file=sys.stderr)
    for sig, rs in sorted(groups.items(), key=lambda kv: -len(kv[1])):
        names = sorted({r["test"] for r in rs})
        print(f"  {len(rs):4d}  {sig}\n        {', '.join(names[:8])}{' ...' if len(names) > 8 else ''}")
    return 0 if nfail == 0 and cov_ok else 1


if __name__ == "__main__":
    sys.exit(main())
