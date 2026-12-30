#!/usr/bin/env python3
"""magent: verification agents on the minisim engines, judged by the engines.

A model proposes; msim, mlint, mcov, mdebug and mregress decide. Every agent
keeps a result only when an engine measures it as better, and reports the
measurement, so a run can be scored without reading what the model wrote.

    magent ask "why does tb.sv fail?" [-write] [-show]          # the general agent, one request
    magent chat [-write]                                         # the general agent, a conversation
    magent triage   -results regress.d [-root .]                 # explain every failure group
    magent lintfix  rtl/*.sv -top core [-only LAT001,W001] [-regress tests.list] [-apply]
    magent covclose rtl/*.sv -top core -tb tb/tb.sv [-goal line=95,branch=90] [-rounds 5]
    magent fix rtl/*.sv -top core -regress tests.list [-cov-goal line=95] [-apply]   # the closed loop
    magent improve [-agent fix,lintfix] [-bench tasks.json] [-rounds 3] [-apply]      # self-improvement

Models. -model picks one: claude-opus-5-5 (the default; Anthropic SDK,
ANTHROPIC_API_KEY or `ant auth login`), or any OpenAI-compatible endpoint
with -api openai -base-url URL (DeepSeek, Qwen, vLLM, Ollama; the key from
$MAGENT_API_KEY). The tools the model calls are mmcp's (docs/MCP.md), so an
agent sees exactly what an outside MCP client would.

What each agent measures (all in the JSON report, -o):
  triage    groups explained, cited locations that exist, tests that pass
            again after a suggested fix when -verify is given
  lintfix   findings removed, findings added (must be 0), compiles, regression
            and equivalence (mequiv, when installed) on every accepted patch
  covclose  coverage before / after per metric, tests kept (each must pass and
            add coverage), rounds used
  fix       every gate (regression, lint, coverage, and the add-ons' gates)
            before / after; a change is kept only if no passing gate fails
            and the first gate whose score changed went up

ask / chat have every mmcp tool plus find_files, search_docs (the manuals)
and run_agent (the three agents above as sub-jobs); they are read-only
unless -write, and report every change as a patch.

Self-improvement (RSI). Every agent reads its playbook, lessons learned on
earlier runs, from the playbook directory (-playbooks, $MAGENT_PLAYBOOKS,
default ~/.minisim/magent/playbooks/<agent>.md) and appends a line for each
run to history.jsonl there. `magent improve` runs a set of benchmark tasks
per agent, has the model rewrite that agent's playbook from what went wrong,
runs the tasks again, and keeps the new playbook only when the score goes up
on the tasks it learned from and not down on the held-out ones. The
improver has its own playbook (improve.md), rewritten the same way from
which of its proposals were kept.

Files are only read and written under the root. lintfix edits a copy and
writes a patch; -apply copies accepted files back. covclose writes new tests
to -o.
"""
import argparse
import difflib
import importlib.machinery
import importlib.util
import json
import os
import re
import shlex
import shutil
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

VERSION = "0.1.1"
HERE = os.path.dirname(os.path.realpath(__file__))
DEFAULT_MODEL = "claude-opus-5-5"


def load_mmcp():
    for name in ("mmcp.py", "mmcp"):
        p = os.path.join(HERE, name)
        if os.path.isfile(p):
            loader = importlib.machinery.SourceFileLoader("mmcp", p)
            spec = importlib.util.spec_from_loader("mmcp", loader)
            mod = importlib.util.module_from_spec(spec)
            loader.exec_module(mod)
            return mod
    raise SystemExit("magent: mmcp is not installed next to magent")


mmcp = load_mmcp()


# -- models -------------------------------------------------------------------
class Backend:
    """One conversation with a model that can call tools.

    start(system, text, tools); then turn() -> (text, [(id, name, input)]);
    answer([(id, result_text, is_error)]) after running the calls; turn() again.
    An empty call list means the model is done."""

    calls = 0          # model requests made, for the report

    def follow(self, text):
        """The user's next message in the same conversation (magent ask / chat)."""
        self.messages.append({"role": "user", "content": text})


class AnthropicBackend(Backend):
    def __init__(self, model, effort="high", max_tokens=16000):
        try:
            import anthropic
        except ImportError:
            raise SystemExit("magent: the Claude backend needs the Anthropic SDK: pip install anthropic")
        self.anthropic = anthropic
        self.client = anthropic.Anthropic()
        self.model, self.effort, self.max_tokens = model, effort, max_tokens

    def start(self, system, text, tools):
        self.system = system
        self.tools = [{"name": t["name"], "description": t["description"], "input_schema": t["inputSchema"]} for t in tools]
        self.messages = [{"role": "user", "content": text}]

    def turn(self):
        while True:
            self.calls += 1
            r = self.client.beta.messages.create(
                model=self.model, max_tokens=self.max_tokens, system=self.system, tools=self.tools,
                messages=self.messages, output_config={"effort": self.effort},
                betas=["server-side-fallback-2026-07-01"], fallbacks="default")
            self.messages.append({"role": "assistant", "content": r.content})
            if r.stop_reason == "pause_turn":
                continue
            if r.stop_reason == "refusal":
                raise RuntimeError("the model declined the request")
            text = "".join(b.text for b in r.content if b.type == "text")
            calls = [(b.id, b.name, b.input) for b in r.content if b.type == "tool_use"]
            return text, calls

    def answer(self, results):
        self.messages.append({"role": "user", "content": [
            {"type": "tool_result", "tool_use_id": i, "content": out, "is_error": bool(err)} for i, out, err in results]})


class OpenAIBackend(Backend):
    """Chat Completions with function tools: DeepSeek, Qwen, vLLM, Ollama, ..."""

    def __init__(self, model, base_url, key=None, timeout=600):
        self.model, self.url, self.timeout = model, base_url.rstrip("/") + "/chat/completions", timeout
        self.key = key or os.environ.get("MAGENT_API_KEY", "")

    def start(self, system, text, tools):
        self.tools = [{"type": "function", "function": {"name": t["name"], "description": t["description"],
                                                         "parameters": t["inputSchema"]}} for t in tools]
        self.messages = [{"role": "system", "content": system}, {"role": "user", "content": text}]

    def turn(self):
        self.calls += 1
        body = json.dumps({"model": self.model, "messages": self.messages, "tools": self.tools}).encode()
        req = urllib.request.Request(self.url, body, {"Content-Type": "application/json",
                                                      **({"Authorization": "Bearer " + self.key} if self.key else {})})
        with urllib.request.urlopen(req, timeout=self.timeout) as f:
            msg = json.load(f)["choices"][0]["message"]
        self.messages.append({k: v for k, v in msg.items() if k in ("role", "content", "tool_calls")})
        calls = []
        for c in msg.get("tool_calls") or []:
            try:
                args = json.loads(c["function"].get("arguments") or "{}")
            except ValueError:
                args = {"_bad_json": c["function"].get("arguments")}
            calls.append((c["id"], c["function"]["name"], args))
        return msg.get("content") or "", calls

    def answer(self, results):
        for i, out, _err in results:
            self.messages.append({"role": "tool", "tool_call_id": i, "content": out})


def backend_from(a):
    if a.api == "openai":
        if not a.base_url:
            raise SystemExit("magent: -api openai needs -base-url")
        return OpenAIBackend(a.model, a.base_url)
    return AnthropicBackend(a.model, a.effort)


# -- the loop -----------------------------------------------------------------
MAX_RESULT = 60_000


class Session:
    """Runs a model against a set of mmcp tools plus the agent's own tools."""

    def __init__(self, srv, backend, tool_names, local=None, max_steps=40, log=None):
        self.srv, self.backend, self.max_steps, self.log = srv, backend, max_steps, log
        self.local = local or {}
        listed = {t["name"]: t for t in srv.listed()}
        self.tools = [listed[n] for n in tool_names if n in listed] + [
            {"name": n, "description": d, "inputSchema": s} for n, (d, s, _) in self.local.items()]
        self.tool_calls = 0

    def run(self, system, text):
        pb = getattr(self.backend, "playbook", "")      # the agent's lessons (magent improve), set by main
        if pb:
            system = system + PLAYBOOK_HEAD + pb
        self.backend.start(system, text, self.tools)
        return self._loop()

    def resume(self, text):
        """Go on with the same conversation: the user's next message."""
        self.backend.follow(text)
        return self._loop()

    def _loop(self):
        final = ""
        for _ in range(self.max_steps):
            said, calls = self.backend.turn()
            final = said or final
            if self.log:
                self.log({"model": said[:2000], "calls": [(n, i) for _, n, i in calls]})
            if not calls:
                return final
            results = []
            for cid, name, args in calls:
                self.tool_calls += 1
                out, err = self.call(name, args)
                text_out = json.dumps(out)
                if len(text_out) > MAX_RESULT:
                    text_out = text_out[:MAX_RESULT] + ' ... (cut; use read_file for the rest)'
                results.append((cid, text_out, err))
            self.backend.answer(results)
            if any(n == "finish" for _, n, _ in calls):
                return final
        return final

    def call(self, name, args):
        if name in self.local:
            try:
                return self.local[name][2](args), False
            except (ValueError, KeyError, mmcp.ToolError) as e:
                return {"error": str(e)}, True
        if name not in [t["name"] for t in self.tools]:
            return {"error": f"no tool {name}"}, True
        r = mmcp.result_of(self.srv, name, args)
        return r["structuredContent"], r["isError"]


def obj(props, required=()):
    return {"type": "object", "properties": props, "required": list(required)}


S = {"type": "string"}


# -- triage --------------------------------------------------------------------
TRIAGE_SYSTEM = """You triage failing verification runs for a hardware design team. For each failure group
you are given, find the root cause using the tools: read the failing run's log (read_file), look at the
design and testbench source, and when a waveform or design is available ask mdebug_query (drivers,
loads, value, changes, active). Decide whether it is a design bug, a testbench bug, a tool problem, an
environment / setup problem, or a flaky (seed-dependent) failure. Cite the source file and line where
the cause is, quoting the line. Then call submit_triage once per group. Be concrete: name signals,
times and values you saw. If the evidence does not settle it, say so and give your best hypothesis
with confidence "low"."""

CATEGORIES = ["design_bug", "testbench_bug", "tool_bug", "environment", "flaky", "unknown"]


def triage(srv, backend, a, log):
    res_dir = srv.path(a.results)
    with open(os.path.join(res_dir, "results.json"), encoding="utf-8") as f:
        res = json.load(f)
    groups = {}
    for r in res["runs"]:
        if r["status"] in ("fail", "xpass"):
            groups.setdefault(r.get("signature") or r["reason"], []).append(r)
    order = sorted(groups.items(), key=lambda kv: -len(kv[1]))[: a.max_groups]
    answers = {}

    def submit(x):
        sig = x["group"]
        if sig not in groups:
            raise ValueError(f"group must be one of the given signatures, not {sig!r}")
        if x.get("category") not in CATEGORIES:
            raise ValueError(f"category must be one of {CATEGORIES}")
        answers[sig] = x
        return {"recorded": sig, "remaining": [s for s, _ in order if s not in answers]}

    local = {"submit_triage": (
        "Record the diagnosis of one failure group.",
        obj({"group": {"type": "string", "description": "the group's signature, exactly as given"},
             "category": {"type": "string", "enum": CATEGORIES},
             "root_cause": S, "file": S, "line": {"type": "integer"},
             "quote": {"type": "string", "description": "the source line at file:line"},
             "evidence": S, "suggested_fix": S,
             "confidence": {"type": "string", "enum": ["high", "medium", "low"]}},
            ["group", "category", "root_cause", "confidence"]), submit)}
    sess = Session(srv, backend, ["read_file", "mdebug_query", "msim_run", "mregress_run"], local, a.max_steps, log)
    brief = [{"group": sig, "runs": len(runs), "reason": runs[0]["reason"],
              "tests": sorted({r["test"] for r in runs})[:20],
              "seeds": sorted({r["seed"] for r in runs})[:10],
              "log": srv.rel(os.path.join(res_dir, runs[0]["log"])) if runs[0].get("log") else None,
              "command": runs[0].get("cmd")} for sig, runs in order]
    passing = sorted({r["test"] for r in res["runs"] if r["status"] == "pass"})[:50]
    text = ("Failure groups (most runs first):\n" + json.dumps(brief, indent=1) +
            f"\n\nTests that pass in the same regression: {passing}\nDiagnose every group and submit each.")
    t0 = time.time()
    sess.run(TRIAGE_SYSTEM, text)
    rows = []
    for sig, runs in order:
        x = answers.get(sig)
        row = {"group": sig, "runs": len(runs), "diagnosed": x is not None}
        if x:
            row.update(x)
            row["location_valid"] = _location_ok(srv, x)
        rows.append(row)
    n = len(rows)
    metrics = {"groups": n, "diagnosed": sum(r["diagnosed"] for r in rows),
               "locations_cited": sum(1 for r in rows if r.get("file")),
               "locations_valid": sum(1 for r in rows if r.get("location_valid")),
               "seconds": round(time.time() - t0, 1), "model_calls": backend.calls, "tool_calls": sess.tool_calls}
    if a.labels:
        metrics.update(_score_labels(srv, rows, a.labels))
    return {"agent": "triage", "metrics": metrics, "groups": rows}


def _location_ok(srv, x):
    """The cited file exists under the root and the line is in it; the quote matches when given."""
    if not x.get("file"):
        return False
    try:
        p = srv.path(x["file"])
        with open(p, encoding="utf-8", errors="replace") as f:
            lines = f.read().splitlines()
    except (mmcp.ToolError, OSError):
        return False
    ln = x.get("line")
    if not isinstance(ln, int) or not 1 <= ln <= len(lines):
        return False
    q = (x.get("quote") or "").strip()
    if q:
        near = " ".join(lines[max(0, ln - 3): ln + 2])
        return _norm(q) in _norm(near)
    return True


def _norm(s):
    return re.sub(r"\s+", " ", s).strip()


def _score_labels(srv, rows, path):
    """Labels: {signature or test name: {"category": ..., "file": ..., "line": N}}; a hit is the
    right category and a cited line within 3 of the labelled one."""
    with open(srv.path(path), encoding="utf-8") as f:
        labels = json.load(f)
    cat = loc = n = 0
    for r in rows:
        lab = labels.get(r["group"])
        if lab is None:
            continue
        n += 1
        cat += r.get("category") == lab.get("category")
        if lab.get("file") and r.get("file") and os.path.basename(r["file"]) == os.path.basename(lab["file"]) \
                and isinstance(r.get("line"), int) and abs(r["line"] - lab.get("line", -99)) <= 3:
            loc += 1
    return {"labelled": n, "category_correct": cat, "location_correct": loc}


# -- lint fix ------------------------------------------------------------------
LINTFIX_SYSTEM = """You fix lint findings in SystemVerilog / Verilog RTL without changing what the design does,
unless a finding is a real bug (a latch, a width truncation, a multiply-driven net) where the
intent is clear from the code. Read the source with read_file, then call edit_file with exact
old / new text (old must occur once in the file). Change only what the findings need: no renaming,
reformatting or unrelated clean-up. Each edit is checked by re-running mlint, compiling with msim
and, when available, a regression and an equivalence check; you get the result back and may try
again. Call finish when you are done or when a finding should be waived instead (say why)."""


def _key(f):
    return (f.get("rule"), f.get("signal") or f.get("text"), os.path.basename(f.get("file") or ""))


def lintfix(srv, backend, a, log):
    files = [srv.rel(srv.path(f)) for f in a.files]
    work = srv.workdir("lintfix", a.out)
    copy = os.path.join(work, "tree")
    _copy_tree(srv.root, copy)
    csrv = mmcp.Server(copy, srv.bins, (), srv.timeout)
    lint_args = {"files": files, "top": a.top, "max_findings": 500}
    if a.only:
        lint_args["only"] = a.only
    if a.lint_args:
        lint_args["args"] = a.lint_args
    before = mmcp.result_of(csrv, "mlint_check", lint_args)["structuredContent"]
    if not before.get("ok"):
        return {"agent": "lintfix", "error": "mlint did not run", "detail": before}
    base_findings = [f for f in before["findings"] if f.get("severity") in ("error", "warning")]
    base_keys = {_key(f) for f in base_findings}
    base_reg = None
    if a.regress:
        base_reg = mmcp.result_of(csrv, "mregress_run", {"lists": [a.regress], "out": os.path.join(work, "reg0")})["structuredContent"]
    originals = {f: _read(os.path.join(copy, f)) for f in files}
    state = {"accepted": [], "rejected": [], "done": False, "waived": []}

    def check():
        """Every engine's verdict on the copy as it is now."""
        lint = mmcp.result_of(csrv, "mlint_check", lint_args)["structuredContent"]
        now = [f for f in lint.get("findings", []) if f.get("severity") in ("error", "warning")]
        keys = {_key(f) for f in now}
        v = {"removed": len(base_keys - keys), "added": sorted(map(list, keys - base_keys)),
             "remaining": len(keys & base_keys)}
        sim = mmcp.result_of(csrv, "msim_run", {"files": files, "top": a.top, "args": ["-elab"]})["structuredContent"]
        v["compiles"] = sim.get("status") != "compile_error"
        if not v["compiles"]:
            v["compile_errors"] = sim.get("errors")
        if a.regress:
            reg = mmcp.result_of(csrv, "mregress_run", {"lists": [a.regress], "out": os.path.join(work, "reg")})["structuredContent"]
            v["regression"] = {"passed": reg.get("passed"), "failed": reg.get("failed")}
            v["regression_ok"] = reg.get("ok") and reg.get("failed", 1) <= (base_reg or {}).get("failed", 0)
        if srv.find("mequiv") and not a.no_equiv:
            ref = [os.path.join(work, "orig", f) for f in files]
            for f in files:
                os.makedirs(os.path.dirname(os.path.join(work, "orig", f)), exist_ok=True)
                with open(os.path.join(work, "orig", f), "w", encoding="utf-8") as fh:
                    fh.write(originals[f])
            rc, out, err, _, _ = csrv.run([srv.find("mequiv"), "-ref"] + ref + ["-impl"] + [os.path.join(copy, f) for f in files]
                                          + ["-top", a.top], a.timeout)
            v["equivalent"] = {0: True, 1: False}.get(rc)       # None: could not decide
            if rc == 1:
                v["equiv_fails"] = [l.strip() for l in (out + err).splitlines() if l.strip().startswith("FAIL")][:10]
        v["ok"] = (v["compiles"] and not v["added"] and v["removed"] > 0 and v.get("regression_ok", True) is not False)
        return v

    def edit(x):
        rel = x["file"]
        if rel not in files:
            raise ValueError(f"file must be one of {files}")
        p = os.path.join(copy, rel)
        with open(p, encoding="utf-8") as fh:
            text = fh.read()
        if text.count(x["old"]) != 1:
            raise ValueError(f"old text occurs {text.count(x['old'])} times in {rel}; give a unique, exact piece")
        new = text.replace(x["old"], x["new"], 1)
        with open(p, "w", encoding="utf-8") as fh:
            fh.write(new)
        v = check()
        functional = bool(x.get("functional_change"))
        if v["ok"] and v.get("equivalent") is False and not functional:
            v["ok"] = False
            v["why"] = "the edit changes behaviour (mequiv) but was not marked functional_change"
        if not v["ok"]:
            with open(p, "w", encoding="utf-8") as fh:      # undo
                fh.write(text)
            state["rejected"].append({"file": rel, "reason": x.get("reason"), "verdict": v})
            return {"accepted": False, "verdict": v}
        state["accepted"].append({"file": rel, "reason": x.get("reason"), "functional_change": functional, "verdict": v})
        return {"accepted": True, "verdict": v}

    def finish(x):
        state["done"] = True
        state["waived"] = x.get("waive") or []
        return {"ok": True}

    local = {
        "edit_file": ("Replace one exact piece of text in one of the design files; the edit is checked and undone if "
                      "it adds a finding, breaks compilation, fails the regression, or (unless functional_change) "
                      "changes behaviour.",
                      obj({"file": S, "old": S, "new": S, "reason": S,
                           "functional_change": {"type": "boolean", "description": "true when the finding is a real bug and the fix changes behaviour on purpose"}},
                          ["file", "old", "new", "reason"]), edit),
        "finish": ("Stop. List findings that should be waived instead of fixed, with why.",
                   obj({"waive": {"type": "array", "items": obj({"rule": S, "signal": S, "why": S})}}), finish)}
    sess = Session(csrv, backend, ["read_file", "mlint_check", "mdebug_query"], local, a.max_steps, log)
    findings_txt = json.dumps([{k: f.get(k) for k in ("file", "line", "rule", "severity", "text", "signal")} for f in base_findings[:150]], indent=1)
    t0 = time.time()
    sess.run(LINTFIX_SYSTEM, f"Design files: {files}, top {a.top}.\nFindings to fix:\n{findings_txt}")
    final = check()
    patch = []
    for f in files:
        new = _read(os.path.join(copy, f))
        if new != originals[f]:
            patch += difflib.unified_diff(originals[f].splitlines(True), new.splitlines(True), "a/" + f, "b/" + f)
    patch_path = os.path.join(work, "lintfix.patch")
    with open(patch_path, "w", encoding="utf-8") as fh:
        fh.writelines(patch)
    applied = []
    if a.apply and patch:
        for f in files:
            src = os.path.join(copy, f)
            if _read(src) != originals[f]:
                shutil.copyfile(src, srv.path(f))
                applied.append(f)
    metrics = {"findings_before": len(base_keys), "removed": final["removed"], "added": len(final["added"]),
               "remaining": final["remaining"], "compiles": final["compiles"],
               "regression_ok": final.get("regression_ok"), "equivalent": final.get("equivalent"),
               "edits_accepted": len(state["accepted"]), "edits_rejected": len(state["rejected"]),
               "functional_changes": sum(1 for e in state["accepted"] if e["functional_change"]),
               "seconds": round(time.time() - t0, 1), "model_calls": backend.calls, "tool_calls": sess.tool_calls}
    return {"agent": "lintfix", "metrics": metrics, "patch": srv.rel(patch_path), "applied": applied,
            "accepted": state["accepted"], "rejected": state["rejected"], "waive": state["waived"]}


def _read(p):
    with open(p, encoding="utf-8") as f:
        return f.read()


def _copy_tree(src, dst):
    skip = {".git", ".mmcp", "build", "node_modules", "__pycache__"}
    shutil.copytree(src, dst, ignore=lambda d, names: [n for n in names if n in skip or n.startswith("build")
                                                       or n.endswith((".vcd", ".fst", ".fsdb"))],
                    dirs_exist_ok=True)


# -- coverage closure -----------------------------------------------------------
COVCLOSE_SYSTEM = """You close code coverage on a hardware design by writing new directed tests. You get the
design, an existing testbench, and what is not covered yet (mcov_report with uncovered=true). Write a
new, complete, self-checking SystemVerilog testbench module with add_test: it must instantiate the
design the same way the existing testbench does, drive the inputs that reach the uncovered lines,
branches, conditions and FSM transitions, check what it can, print TEST PASSED, and call $finish.
Each test is simulated with coverage; it is kept only when it passes and adds coverage, and you get
the new totals back. Aim for the uncovered items, not for repeating what is covered. Call finish when
the goal is met or nothing more can be reached (say what is unreachable and why)."""


def covclose(srv, backend, a, log):
    files = [srv.rel(srv.path(f)) for f in a.files]
    tb = srv.rel(srv.path(a.tb))
    work = srv.workdir("covclose", a.out)
    goal = {}
    for g in (a.goal or "line=100,branch=100").split(","):
        k, _, v = g.partition("=")
        goal[k.strip()] = float(v)
    base = mmcp.result_of(srv, "msim_run", {"files": files + [tb], "top": a.tb_top, "coverage": True,
                                            "args": a.sim_args, "out": os.path.relpath(os.path.join(work, "base"), srv.root)})["structuredContent"]
    if not base.get("passed") or not base.get("coverage_db"):
        return {"agent": "covclose", "error": "the existing testbench does not pass with coverage", "detail": base}
    dbs = [base["coverage_db"]]
    excl = a.exclude or _tb_exclude(tb)

    def cov():
        return mmcp.result_of(srv, "mcov_report", {"dbs": dbs, "exclude": excl})["structuredContent"]["totals"]

    start = cov()
    state = {"kept": [], "dropped": [], "done": False, "unreachable": None, "n": 0, "totals": start}

    def met(t):
        return all(t.get(k, {}).get("pct", 0) >= v for k, v in goal.items())

    def add_test(x):
        state["n"] += 1
        if state["n"] > a.rounds:
            return {"error": f"the limit of {a.rounds} tests is reached; call finish"}
        name = re.sub(r"\W", "_", x.get("name") or f"cov_test_{state['n']}")
        path = os.path.join(work, "tests", name + ".sv")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(x["source"])
        top = x.get("top") or _first_module(x["source"])
        r = mmcp.result_of(srv, "msim_run", {"files": files + [srv.rel(path)], "top": top, "coverage": True,
                                             "args": a.sim_args, "seed": x.get("seed"),
                                             "out": os.path.relpath(os.path.join(work, "runs", name), srv.root)})["structuredContent"]
        if not r.get("passed"):
            os.remove(path)
            state["dropped"].append({"name": name, "why": r.get("status"), "errors": r.get("errors")})
            return {"kept": False, "status": r.get("status"), "errors": r.get("errors"), "log_tail": r.get("log_tail")}
        before = state["totals"]
        dbs.append(r["coverage_db"])
        after = cov()
        gain = {k: round(after[k]["pct"] - before[k]["pct"], 2) for k in SCORED if k in after}
        if not any(after[k].get("hit", 0) > before[k].get("hit", 0) for k in SCORED if k in after):
            dbs.pop()
            os.remove(path)
            state["dropped"].append({"name": name, "why": "no new coverage"})
            return {"kept": False, "why": "passed but covered nothing new", "totals": _pcts(before)}
        state["totals"] = after
        state["kept"].append({"name": name, "file": srv.rel(path), "top": top, "gain": gain})
        return {"kept": True, "gain": gain, "totals": _pcts(after), "goal_met": met(after)}

    def finish(x):
        state["done"] = True
        state["unreachable"] = x.get("unreachable")
        return {"ok": True}

    def uncovered(_x):
        return mmcp.result_of(srv, "mcov_report", {"dbs": dbs, "exclude": excl, "uncovered": True, "max_lines": 300})["structuredContent"]

    local = {
        "add_test": ("Write a new testbench (a whole module) and simulate it with coverage; kept only if it passes and "
                     "adds coverage.", obj({"name": S, "source": S, "top": {"type": "string", "description": "its module name"},
                                            "seed": {"type": "integer"}}, ["source"]), add_test),
        "uncovered_now": ("What is still not covered, with everything kept so far merged in.", obj({}), uncovered),
        "finish": ("Stop. Say which uncovered items cannot be reached and why.",
                   obj({"unreachable": {"type": "array", "items": obj({"item": S, "why": S})}}), finish)}
    sess = Session(srv, backend, ["read_file", "msim_run"], local, a.max_steps, log)
    t0 = time.time()
    if not met(start):
        text = (f"Design files: {files}. Existing testbench: {tb} (top {a.tb_top}).\nGoal: {goal}.\n"
                f"Coverage now: {json.dumps(_pcts(start))}\nNot covered:\n" + json.dumps(uncovered({}), indent=1)[:40000])
        sess.run(COVCLOSE_SYSTEM, text)
    end = state["totals"]
    merged = os.path.join(work, "merged_cov.json")
    mc = mmcp._mcov_module(srv)
    mc.save(mc.load_all([srv.path(d) for d in dbs]), merged)
    metrics = {"before": _pcts(start), "after": _pcts(end), "goal": goal, "goal_met": met(end),
               "tests_kept": len(state["kept"]), "tests_dropped": len(state["dropped"]),
               "seconds": round(time.time() - t0, 1), "model_calls": backend.calls, "tool_calls": sess.tool_calls}
    return {"agent": "covclose", "metrics": metrics, "kept": state["kept"], "dropped": state["dropped"],
            "unreachable": state["unreachable"], "coverage_db": srv.rel(merged)}


# Metrics counted by source file, so a new testbench top does not count as new
# coverage. Toggles are named by hierarchy (tb_new.u.q differs from tb.u.q) and
# are left out of covclose's scoring.
SCORED = ("line", "branch", "condition", "fsm_state", "fsm_transition", "functional", "assertion")


def _pcts(t):
    return {k: v["pct"] for k, v in t.items() if k in SCORED and isinstance(v, dict) and "pct" in v and v.get("total", 1)}


def _first_module(src):
    m = re.search(r"^\s*module\s+(\w+)", src, re.M)
    if not m:
        raise ValueError("no module in the test source")
    return m.group(1)


def _tb_exclude(tb):
    return re.escape(os.path.basename(tb)) + "$|/tests/[^/]+\\.sv$"


# -- ask / chat: the general minisim agent ---------------------------------------
ASK_SYSTEM = """You are the minisim agent: an engineer's assistant that does hardware verification and design
work by driving the minisim EDA engines through tools. minisim is an open-source SystemVerilog / Verilog / VHDL
tool line (msim simulator, mlint lint + CDC, mdft DFT checks, mcov coverage, mdebug source / waveform debug,
mregress regressions, mplan verification plans, mvplat virtual platform, mbug bug-report plans; the paid
implementation and signoff tools, such as synthesis, timing, power, place and route, extraction, DRC / LVS,
ATPG, SPICE, HLS, FPGA, emulation and ECO, appear as tools only when they are installed and licensed).

How to work:
- Act, do not just advise: when the user asks to run, check, debug or measure something, call the tools and
  report what the engines said. Call minisim_info first when you do not know what is installed.
- Base every claim on a tool result. Name files and lines (file:line), signals, times and values you saw.
  Never invent a result, a log line or a coverage number; if a tool failed, say so and why.
- Look things up before guessing: find_files and read_file for the user's sources, search_docs for how a
  minisim program or option works (search_docs takes English keywords).
- Prefer the engines' verdicts: msim_run's verdict, mlint findings, mcov percentages, mregress counts.
- For a whole job that has its own agent, use run_agent: "triage" explains every failure group of an
  mregress run, "lintfix" fixes lint findings with each edit checked by the engines, "covclose" writes
  tests until coverage reaches a goal.
- {write_rule}
- Paths are relative to the project root; you cannot touch anything outside it and you cannot run a shell.
- Answer in the language the user wrote in (for Chinese, use the same script the user used, e.g. Traditional
  Chinese). Keep the answer short: the result first, then the evidence, then what you changed, if anything."""

WRITE_ON = ("You may create and change files with write_file and edit_file. Change only what the request needs, "
            "then check the change with the engines (compile it with msim_run, lint it with mlint_check). Every "
            "change is recorded and shown to the user as a patch.")
WRITE_OFF = ("You are read-only in this session: write_file and edit_file are not available. When a change is "
             "needed, show it as a unified diff in your answer and say that magent -write would apply it.")

DOC_DIRS = ("docs", os.path.join("share", "minisim", "manuals"))
SKIP_DIRS = {".git", ".mmcp", ".magent", "build", "node_modules", "__pycache__"}


def _load_sibling(name):
    """A tool's module from beside magent (source tree) or share/minisim/agent (installed)."""
    for cand in (name + ".py", name, os.path.join("..", "share", "minisim", "agent", name + ".py")):
        p = os.path.join(HERE, cand)
        if os.path.isfile(p):
            loader = importlib.machinery.SourceFileLoader("magent_" + name, p)
            spec = importlib.util.spec_from_loader("magent_" + name, loader)
            mod = importlib.util.module_from_spec(spec)
            loader.exec_module(mod)
            return mod
    return None


class Docs:
    """BM25 search over the minisim manuals (msupport's index), found beside
    this program: <src>/docs in a source tree, <prefix>/share/minisim/manuals
    when installed, plus $MINISIM_DOCS and -docs."""

    def __init__(self, extra=()):
        self.indexes, self.dirs = [], []
        cands = [os.path.join(HERE, "..", d) for d in DOC_DIRS]
        cands += [d for d in os.environ.get("MINISIM_DOCS", "").split(os.pathsep) if d] + list(extra)
        for d in cands:
            d = os.path.realpath(d)
            if os.path.isdir(d) and d not in self.dirs and glob_md(d):
                self.dirs.append(d)
        ms = _load_sibling("msupport") if self.dirs else None
        self.indexes = []
        if not ms:
            return
        for d in self.dirs:
            prod = type("Manuals", (), {})()
            prod.name, prod.docs_root = "minisim", Path(d)
            prod.docs = [os.path.relpath(f, d) for f in glob_md(d)]
            try:
                self.indexes.append(ms.DocIndex(prod))
            except (ValueError, OSError):
                continue

    def search(self, query, k=5):
        if not self.indexes:
            raise ValueError("the minisim manuals are not installed here (set MINISIM_DOCS or -docs DIR)")
        hits = [h for idx in self.indexes for h in idx.search(query, k)][:k]
        return {"hits": [{"section": sid, "title": title, "text": body[:3500]} for sid, title, body in hits]}


def glob_md(d):
    out = []
    for dp, dn, fn in os.walk(d):
        dn[:] = sorted(x for x in dn if x not in SKIP_DIRS)
        out += [os.path.join(dp, f) for f in sorted(fn) if f.endswith(".md")]
    return out[:400]


class Assistant:
    """The general agent: every mmcp tool, file search, the manuals, the three
    engine-judged agents as sub-jobs, and (with write=True) file edits that
    are recorded as a patch. One instance is one conversation."""

    def __init__(self, srv, backend, a, log=None, make_backend=None):
        self.srv, self.backend, self.a, self.log = srv, backend, a, log
        self.write = bool(getattr(a, "write", False))
        self.make_backend = make_backend or (lambda: backend_from(a))
        self.docs = Docs(getattr(a, "docs", None) or [])
        self.originals = {}            # rel path -> text before the first change (None: new file)
        self.jobs = []
        self.started = False
        local = {
            "find_files": ("Find files under the root by glob (e.g. '**/*.sv', 'rtl/*_tb.sv') and optional regex on "
                           "their text. Returns paths with sizes; use read_file to read one.",
                           obj({"glob": S, "contains": {"type": "string", "description": "regex the file must contain"},
                                "max": {"type": "integer", "description": "default 200"}}, ["glob"]), self.find_files),
            "search_docs": ("Search the minisim manuals (every program, option, report format, limit). English keywords.",
                            obj({"query": S, "k": {"type": "integer", "description": "sections returned, default 5"}},
                                ["query"]), lambda x: self.docs.search(x["query"], int(x.get("k") or 5))),
            "run_agent": ("Run one of minisim's engine-judged agents as a sub-job and get its JSON report. "
                          "kind triage: args ['-results', 'REGRESS_DIR']. kind lintfix: args ['a.sv', 'b.sv', '-top', "
                          "'TOP', '-only', 'RULES', '-regress', 'LIST']. kind covclose: args ['dut.sv', '-tb', 'tb.sv', "
                          "'-tb-top', 'tb', '-goal', 'line=100,branch=95'].",
                          obj({"kind": {"type": "string", "enum": ["triage", "lintfix", "covclose"]},
                               "args": {"type": "array", "items": S}}, ["kind", "args"]), self.run_agent),
        }
        if self.write:
            local["write_file"] = ("Create or overwrite a text file under the root.",
                                   obj({"path": S, "content": S, "reason": S}, ["path", "content"]), self.write_file)
            local["edit_file"] = ("Replace one exact, unique piece of text in a file under the root.",
                                  obj({"path": S, "old": S, "new": S, "reason": S}, ["path", "old", "new"]), self.edit_file)
        names = [t["name"] for t in srv.listed()]
        self.sess = Session(srv, backend, names, local, a.max_steps, log)
        self.system = ASK_SYSTEM.replace("{write_rule}", WRITE_ON if self.write else WRITE_OFF)

    # -- the conversation --------------------------------------------------
    def ask(self, text):
        if not self.started:
            self.started = True
            return self.sess.run(self.system, text)
        return self.sess.resume(text)

    # -- local tools ---------------------------------------------------------
    def find_files(self, x):
        import fnmatch
        pat, cap = x["glob"], int(x.get("max") or 200)
        rx = re.compile(x["contains"]) if x.get("contains") else None
        out, root = [], self.srv.root
        for dp, dn, fn in os.walk(root):
            dn[:] = sorted(d for d in dn if d not in SKIP_DIRS)
            for f in sorted(fn):
                rel = os.path.relpath(os.path.join(dp, f), root)
                if not (fnmatch.fnmatch(rel, pat) or fnmatch.fnmatch(f, pat)):
                    continue
                full = os.path.join(dp, f)
                if rx:
                    try:
                        with open(full, encoding="utf-8", errors="replace") as fh:
                            if not rx.search(fh.read(2_000_000)):
                                continue
                    except OSError:
                        continue
                out.append({"path": rel, "bytes": os.path.getsize(full)})
                if len(out) >= cap:
                    return {"files": out, "truncated": True}
        return {"files": out}

    def _remember(self, rel, full):
        if rel not in self.originals:
            self.originals[rel] = _read(full) if os.path.exists(full) else None

    def write_file(self, x):
        full = self.srv.path(x["path"], must_exist=False)
        rel = self.srv.rel(full)
        if os.path.isdir(full):
            raise ValueError(f"{rel} is a directory")
        self._remember(rel, full)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w", encoding="utf-8") as f:
            f.write(x["content"])
        return {"written": rel, "lines": x["content"].count("\n") + 1}

    def edit_file(self, x):
        full = self.srv.path(x["path"])
        rel = self.srv.rel(full)
        text = _read(full)
        n = text.count(x["old"])
        if n != 1:
            raise ValueError(f"old text occurs {n} times in {rel}; give a unique, exact piece")
        self._remember(rel, full)
        with open(full, "w", encoding="utf-8") as f:
            f.write(text.replace(x["old"], x["new"], 1))
        return {"edited": rel}

    def run_agent(self, x):
        kind = x["kind"]
        argv = [kind] + [str(s) for s in x.get("args") or []]
        if kind == "lintfix" and self.write and "-apply" not in argv:
            argv.append("-apply")
        if kind == "lintfix" and not self.write:
            argv = [s for s in argv if s != "-apply"]
        try:
            sa = build_parser().parse_args(argv + ["-root", self.srv.root])
        except SystemExit:
            raise ValueError(f"bad arguments for {kind}: {x.get('args')}")
        sa.root, sa.timeout, sa.max_steps = self.srv.root, self.a.timeout, self.a.max_steps
        if kind == "lintfix" and self.write:
            for f in sa.files:                     # lintfix -apply writes these
                full = self.srv.path(f)
                self._remember(self.srv.rel(full), full)
        sub = self.make_backend()
        if not getattr(self.a, "no_playbook", False):
            sub.playbook = read_playbook(os.path.join(playbook_dir(self.a), kind + ".md"))
        r = AGENTS[kind](self.srv, sub, sa, self.log)
        self.jobs.append({"kind": kind, "args": x.get("args"), "metrics": r.get("metrics")})
        return r

    # -- what changed --------------------------------------------------------
    def patch(self):
        out = []
        for rel, old in sorted(self.originals.items()):
            full = os.path.join(self.srv.root, rel)
            new = _read(full) if os.path.exists(full) else ""
            if new != (old or ""):
                out += difflib.unified_diff((old or "").splitlines(True), new.splitlines(True),
                                            "/dev/null" if old is None else "a/" + rel, "b/" + rel)
        return "".join(out)

    def report(self, answer, t0):
        patch = self.patch()
        changed = [l[6:] for l in patch.splitlines() if l.startswith("+++ b/")]
        r = {"agent": "ask", "answer": answer, "write": self.write, "changed": changed,
             "patch": patch, "jobs": self.jobs,
             "metrics": {"seconds": round(time.time() - t0, 1), "model_calls": self.backend.calls,
                         "tool_calls": self.sess.tool_calls,
                         "files_changed": sum(1 for l in patch.splitlines() if l.startswith("+++ "))}}
        return r


def ask_main(srv, backend, a, log, make_backend=None):
    text = " ".join(a.request).strip()
    if text == "-":
        text = sys.stdin.read().strip()
    if not text:
        raise SystemExit("magent ask: give the request, or - to read it from stdin")
    ag = Assistant(srv, backend, a, log, make_backend)
    t0 = time.time()
    answer = ag.ask(text)
    return ag.report(answer, t0)


CHAT_HELP = """commands: /patch  show the changes made so far    /tools  list the tools
          /exit   leave (also Ctrl-D)                 anything else is sent to the agent"""


def chat_main(srv, backend, a, log, make_backend=None, inp=None, out=None):
    inp, out = inp or sys.stdin, out or sys.stdout
    ag = Assistant(srv, backend, a, log, make_backend)
    t0 = time.time()
    tools = [t["name"] for t in ag.sess.tools]
    mode = "read-write" if ag.write else "read-only (-write to allow edits)"
    print(f"magent {VERSION} chat, root {srv.root}, model {getattr(backend, 'model', '?')}, {mode}", file=out)
    print(CHAT_HELP, file=out)
    last = ""
    while True:
        if inp is sys.stdin and sys.stdin.isatty():
            try:
                line = input("you> ")
            except EOFError:
                break
        else:
            line = inp.readline()
            if not line:
                break
        line = line.strip()
        if not line:
            continue
        if line in ("/exit", "/quit"):
            break
        if line == "/patch":
            print(ag.patch() or "(no changes)", file=out)
            continue
        if line == "/tools":
            print(" ".join(tools), file=out)
            continue
        try:
            last = ag.ask(line)
        except Exception as e:          # keep the conversation alive
            print(f"magent: {type(e).__name__}: {e}", file=out)
            continue
        print("agent> " + (last or "(no answer)"), file=out, flush=True)
    return ag.report(last, t0)


def _show(log):
    """-show: each tool call on stderr, so a person can follow the agent."""
    def rec(x):
        for name, args in x.get("calls") or []:
            brief = json.dumps(args, ensure_ascii=False, default=str)
            print(f"  -> {name} {brief[:160]}{'...' if len(brief) > 160 else ''}", file=sys.stderr, flush=True)
        if log:
            log(x)
    return rec


# -- the closed loop: fix until every gate passes -----------------------------------
FIX_SYSTEM = """You close a hardware design: change it until every gate passes. A gate is one engine's
verdict on the whole design: the regression, lint and CDC, coverage, and, where those tools are
installed, synthesis, equivalence, gate-level simulation, timing and power in every corner, FPGA
synthesis and simulation, analog measurements, DFT and test coverage, place and route, and the
physical checks. You get the state of every gate and the failures of the first one that fails.

Find the cause with the tools (read_file on the logs and sources, msim_run, mdebug_query on a
waveform, and each gate's own tools), then change the design with edit_files. Every change is
measured by every gate, in order. It is kept only when no gate that passed before fails now and
the gates, taken in order, got better: the first gate whose score changed must have gone up.
Otherwise it is undone and you get the verdict. Fix the cause, not the check: never weaken a
test, an assertion or a constraint. When every gate passes, or when what is left cannot be fixed
in the design (a testbench bug, a wrong constraint, a tool problem), call finish and say what is
left and why."""


class Gate:
    """One check of `magent fix`. measure(ctx) returns a dict:

        pass      bool: the gate is met
        score     a number, higher is better (compared only between runs of this gate)
        summary   a small dict for the report and the model (counts, worst slack ...)
        failures  what the model needs to fix it (failure groups, findings, paths, logs)
        skipped   a reason, when the gate cannot run here (counts as met; reported)

    tools are the mmcp tools the model may call to study this gate's failures;
    local_tools(ctx) may add tools of the gate's own: name -> (description,
    schema, fn(args)), where fn changes something through ctx.attempt so that the
    change is judged like an edit. Plug-ins add gates with magent_gates(ctx, a)."""
    name = "gate"
    tools = ()
    strict = False      # True: its score may never go down (a functional check: simulation, equivalence)

    def measure(self, ctx):
        raise NotImplementedError

    def local_tools(self, ctx):
        return {}


def _clip_list(xs, n):
    return list(xs or [])[:n]


class RegressGate(Gate):
    """Every test of the regression lists passes on the RTL."""
    name = "regress"
    strict = True
    tools = ("mregress_run", "msim_run", "mdebug_query")

    def measure(self, ctx):
        r = ctx.regress(ctx.lists, "regress", coverage=ctx.coverage_on)
        if not r.get("ok"):
            return {"pass": False, "score": -1e9, "summary": {"error": "mregress did not run"},
                    "failures": {"log_tail": r.get("log_tail")}}
        ctx.cache["regress"] = r
        failed = r.get("failed", 0)
        runs = r.get("passed", 0) + failed + r.get("skipped", 0) + r.get("xfail", 0)
        if ctx.expected_runs is None:
            ctx.expected_runs = runs       # every run of the first regression must run every time
        missing = max(0, ctx.expected_runs - runs)
        groups = []
        for g in _clip_list(r.get("failure_groups"), 8):
            row = {"reason": g["reason"], "runs": _clip_list(g["runs"], 3), "count": len(g["runs"])}
            log = g["runs"][0].get("log") if g["runs"] else None
            if log:
                try:
                    row["log_tail"] = mmcp.tail(_read(ctx.srv.path(log)), 15)
                except (OSError, mmcp.ToolError):
                    pass
            groups.append(row)
        summ = {"passed": r.get("passed"), "failed": failed, "runs": runs, "results": r.get("results")}
        if missing:
            summ["missing_runs"] = missing
        return {"pass": failed == 0 and not missing and r.get("passed", 0) > 0, "score": -(failed + missing),
                "summary": summ, "failures": {"failure_groups": groups}}


class LintGate(Gate):
    """No mlint error or warning (lint, CDC / RDC, and UPF rules with -upf) on the design files."""
    name = "lint"
    tools = ("mlint_check",)

    def measure(self, ctx):
        args = {"files": ctx.files, "top": ctx.top, "severity": "warning", "max_findings": 60}
        extra = list(ctx.a.lint_args or [])
        if ctx.a.upf:
            extra += ["-upf", ctx.srv.path(ctx.a.upf)]
        if extra:
            args["args"] = extra
        for w in ctx.a.waivers or []:
            args.setdefault("waivers", []).append(w)
        r = mmcp.result_of(ctx.srv, "mlint_check", args)["structuredContent"]
        if not r.get("ok"):
            return {"pass": False, "score": -1e9, "summary": {"error": "mlint did not run"},
                    "failures": {"errors": r.get("errors"), "log_tail": r.get("log_tail")}}
        errs = sum(1 for f in r["findings"] if f.get("severity") == "error")
        n = r.get("count", 0)
        keep = ("file", "line", "rule", "severity", "text", "signal")
        return {"pass": n == 0, "score": -(1000 * errs + n),
                "summary": {"errors": errs, "warnings": n - errs, "by_rule": r.get("by_rule")},
                "failures": {"findings": [{k: f.get(k) for k in keep} for f in r["findings"][:40]]}}


class CoverageGate(Gate):
    """Merged coverage of the regression meets -cov-goal; the model may add tests."""
    name = "coverage"
    tools = ("mcov_report",)

    def __init__(self, goal, exclude):
        self.goal, self.exclude = goal, exclude

    def measure(self, ctx):
        r = ctx.cache.get("regress")
        db = os.path.join(ctx.srv.root, r["out"], "cov.json") if r and r.get("out") else None
        if not db or not os.path.exists(db):
            return {"pass": False, "score": -1e9, "summary": {"error": "no merged coverage (the regression did not run with -cov)"},
                    "failures": {}}
        args = {"dbs": [ctx.srv.rel(db)], "min": self.goal, "uncovered": True, "max_lines": 60}
        if self.exclude:
            args["exclude"] = self.exclude
        c = mmcp.result_of(ctx.srv, "mcov_report", args)["structuredContent"]
        if c.get("error"):
            return {"pass": False, "score": -1e9, "summary": {"error": c["error"]}, "failures": {}}
        tot = c.get("totals", {})
        pct = {k: tot[k]["pct"] for k in self.goal if k in tot}
        short = sum(max(0.0, float(v) - pct.get(k, 0.0)) for k, v in self.goal.items())
        return {"pass": short <= 0, "score": -round(short, 3), "summary": {"pct": pct, "goal": self.goal, "db": ctx.srv.rel(db)},
                "failures": {"uncovered": c.get("uncovered") or c.get("uncovered_lines"), "files": _clip_list(c.get("files"), 20)}}

    def local_tools(self, ctx):
        def add_test(x):
            name = re.sub(r"[^A-Za-z0-9_]", "_", x["name"])[:40] or "t"
            rel = os.path.join(ctx.test_dir, name + ".sv")
            path = ctx.srv.path(rel, must_exist=False)
            if os.path.exists(path):
                raise ValueError(f"{rel} exists; pick another name")
            line = f"magent_{name}: " + " ".join(ctx.list_rel(f) for f in ctx.files) + f" {ctx.list_rel(rel)} -top {x.get('top', 'tb')}\n"
            lst = ctx.srv.path(ctx.lists[0])

            def apply():
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "w", encoding="utf-8") as f:
                    f.write(x["source"])
                with open(lst, "a", encoding="utf-8") as f:
                    f.write(line)
                ctx.new_files.add(rel)

            def undo():
                os.remove(path)
                with open(lst, encoding="utf-8") as f:
                    text = f.read()
                with open(lst, "w", encoding="utf-8") as f:
                    f.write(text[: len(text) - len(line)] if text.endswith(line) else text)
                ctx.new_files.discard(rel)
            return ctx.attempt(apply, undo, x.get("reason") or f"add test {name}", {"add_test": rel})
        return {"add_test": ("Add a new self-checking testbench to the regression (a whole module that prints TEST PASSED "
                             "and calls $finish), to cover what is uncovered; kept only if it passes and coverage goes up.",
                             obj({"name": S, "source": S, "top": {"type": "string", "description": "its top module (default tb)"},
                                  "reason": S}, ["name", "source"]), add_test)}


class FixContext:
    """What a gate sees: the copy of the tree (srv), the design files, the
    regression lists, a per-measurement cache, and helpers."""

    def __init__(self, srv, csrv, a, files, lists, work, log):
        self.root_srv, self.srv, self.a, self.files, self.lists, self.work, self.log = srv, csrv, a, files, lists, work, log
        self.top = a.top
        self.cache = {}
        self.coverage_on = False
        self.new_files = set()
        self.test_dir = os.path.join(os.path.dirname(lists[0]) if lists else ".", "magent_tests")
        self.attempt = None          # set by fix()
        self.expected_runs = None    # runs of the first regression
        self.editable = set(files)   # files the model may change; gates may add theirs (e.g. SPICE decks)
        self.n = 0

    def call(self, tool, args):
        """An mmcp tool on the copy: its result (a dict)."""
        return mmcp.result_of(self.srv, tool, args)["structuredContent"]

    def dir(self, tag):
        self.n += 1
        d = os.path.join(self.srv.root, ".mmcp", f"{tag}-{self.n}")
        os.makedirs(d, exist_ok=True)
        return d

    def list_rel(self, rel):
        """A root-relative path as the first list names it (lists name files relative to themselves)."""
        base = os.path.dirname(self.srv.path(self.lists[0]))
        return os.path.relpath(self.srv.path(rel, must_exist=False), base)

    def regress(self, lists, tag, coverage=False, sim_args=None):
        args = {"lists": list(lists), "out": self.srv.rel(self.dir(tag)), "max_groups": 20}
        if coverage:
            args["coverage"] = True
        if sim_args:
            args["args"] = list(sim_args)
        return mmcp.result_of(self.srv, "mregress_run", args)["structuredContent"]

    def derive_list(self, replace, extra_args=(), tag="derived"):
        """The regression lists rewritten for another view of the design: every
        argument naming one of the design files is dropped, the files of
        replace (absolute paths, e.g. a netlist and its cell models) go where
        the first one was, and extra_args are added to each test (a function of
        the test's arguments gives them per test). Paths become
        absolute so the list works from anywhere. Returns its root-relative path."""
        design = {os.path.realpath(self.srv.path(f)) for f in self.files}
        out = []

        def walk(path):
            base = os.path.dirname(path)
            with open(path, encoding="utf-8") as f:
                for raw in f:
                    line = raw.rstrip("\n")
                    s = line.strip()
                    if not s or s.startswith(("#", "//", "%")):
                        out.append(line)
                        continue
                    if s.startswith("-f "):
                        walk(os.path.join(base, s[3:].strip()))
                        continue
                    m = re.match(r"^([A-Za-z0-9_.\-/]+)\s*:\s*(.*)$", s)
                    if not m:
                        out.append(line)
                        continue
                    toks, placed = [], False
                    rest = m.group(2)
                    tail_opts = ""
                    k = re.search(r"(?:^|\s)@(pass|fail|xfail)=", rest)
                    if k:
                        rest, tail_opts = rest[:k.start()], rest[k.start():]
                    for t in shlex.split(rest):
                        p = os.path.realpath(os.path.join(base, t)) if not t.startswith(("-", "+", "@")) else None
                        if p and p in design:
                            if not placed:
                                toks += list(replace)
                                placed = True
                            continue
                        toks.append(p if p and os.path.exists(p) else t)
                    toks += list(extra_args(toks) if callable(extra_args) else extra_args)
                    out.append(f"{m.group(1)}: " + " ".join(shlex.quote(t) for t in toks) + tail_opts)
        for l in self.lists:
            walk(self.srv.path(l))
        d = self.dir(tag)
        p = os.path.join(d, tag + ".list")
        with open(p, "w", encoding="utf-8") as f:
            f.write("\n".join(out) + "\n")
        return self.srv.rel(p)


def _parse_goal(text):
    goal = {}
    for part in (text or "").split(","):
        if part.strip():
            k, _, v = part.partition("=")
            goal[k.strip()] = float(v or 100)
    return goal


def fix_gates(ctx, a, modules):
    """The gates in priority order: the free ones, then each plug-in's."""
    gates = [RegressGate()]
    if ctx.srv.find("mlint") and not a.no_lint:
        gates.append(LintGate())
    if a.cov_goal:
        ctx.coverage_on = True
        gates.append(CoverageGate(_parse_goal(a.cov_goal), a.cov_exclude or _tb_exclude_rx(ctx)))
    for m in modules:
        gates += list(m.magent_gates(ctx, a) or [])
    if a.stages:
        want = [s.strip() for s in a.stages.split(",") if s.strip()]
        unknown = set(want) - {g.name for g in gates}
        if unknown:
            raise SystemExit(f"magent fix: unknown stage(s) {', '.join(sorted(unknown))}; "
                             f"here: {', '.join(g.name for g in gates)}")
        gates = [g for g in gates if g.name in want]
    return gates


def _tb_exclude_rx(ctx):
    """Coverage counts the design files only."""
    names = [re.escape(os.path.basename(f)) for f in ctx.files]
    return "^(?!.*(?:" + "|".join(names) + ")$).*" if names else None


def _compare(gates, before, after):
    """(accepted, why). Gates that passed must still pass, and a strict gate's
    score may not go down; then the first gate, in order, whose score changed
    decides."""
    decided = None
    for g in gates:
        b, n = before.get(g.name), after.get(g.name)
        if n is None:                       # not measured: stopped early
            break
        if b["pass"] and not n["pass"]:
            return False, f"{g.name} passed before and {'is skipped' if n.get('status') == 'skipped' else 'fails'} now"
        if n.get("status") == "skipped" and b.get("status") != "skipped":
            return False, f"{g.name} ran before and cannot run now ({n['summary'].get('skipped')})"
        if getattr(g, "strict", False) and not n["pass"] and n["score"] < b["score"]:
            return False, f"{g.name} got worse ({b['score']} -> {n['score']})"
        if decided is None and not b["pass"]:
            if n["pass"] or n["score"] > b["score"]:
                decided = True
            elif n["score"] < b["score"]:
                return False, f"{g.name} got worse ({b['score']} -> {n['score']})"
    if decided:
        return True, "better"
    return False, "no gate improved"


def fix_main(srv, backend, a, log, modules=()):
    files = [srv.rel(srv.path(f)) for f in a.files]
    lists = [srv.rel(srv.path(l)) for l in a.regress]
    work = srv.workdir("fix", a.out)
    copy = os.path.join(work, "tree")
    _copy_tree(srv.root, copy)
    csrv = mmcp.Server(copy, srv.bins, a.plugin, srv.timeout)
    ctx = FixContext(srv, csrv, a, files, lists, work, log)
    gates = fix_gates(ctx, a, modules)
    originals = {f: _read(os.path.join(copy, f)) for f in sorted(ctx.editable)}
    protected0 = _protected(copy, ctx, lists)
    lists_orig = {l: _read(os.path.join(copy, l)) for l in lists}
    state = {"accepted": [], "rejected": [], "done": None, "left": None}

    def measure(baseline=None):
        """Every gate in order; with a baseline, stop as soon as the change is lost."""
        ctx.cache = {}
        res = {}
        for g in gates:
            t0 = time.time()
            try:
                r = g.measure(ctx)
            except (ValueError, OSError, KeyError, mmcp.ToolError) as e:
                r = {"pass": False, "score": -1e9, "summary": {"error": f"{type(e).__name__}: {e}"}, "failures": {}}
            if r.get("skipped"):           # not run here: never counts as passed
                r = {"pass": False, "status": "skipped", "score": 0, "summary": {"skipped": r["skipped"]}, "failures": {}}
            r.setdefault("status", "pass" if r["pass"] else "fail")
            r.setdefault("summary", {})
            r["seconds"] = round(time.time() - t0, 1)
            res[g.name] = r
            if baseline is not None:
                b = baseline[g.name]
                if b["pass"] and not r["pass"] or r["status"] == "skipped" and b["status"] != "skipped":
                    break               # lost: the later gates need not run
                if getattr(g, "strict", False) and not r["pass"] and r["score"] < b["score"]:
                    break
                if (not b["pass"] and not r["pass"] and r["score"] < b["score"]
                        and _first_changed(gates, baseline, res) == g.name):
                    break
        return res

    base = measure()
    first = dict(base)
    cur = {"m": base}

    def status(m, full=False):
        rows = {g.name: dict({"pass": m[g.name]["pass"], "status": m[g.name]["status"]}, **m[g.name]["summary"])
                if g.name in m else {"pass": False, "status": "not_run"} for g in gates}
        fail = next((g.name for g in gates if g.name in m and m[g.name]["status"] == "fail"), None)
        skipped = [g.name for g in gates if g.name in m and m[g.name]["status"] == "skipped"]
        out = {"gates": rows, "all_pass": all(rows[g.name]["status"] == "pass" for g in gates),
               "nothing_to_fix": fail is None and all(g.name in m for g in gates)}
        if skipped:
            out["skipped"] = skipped
        if fail:
            out["first_failing"] = fail
            out["failures"] = m[fail].get("failures")
        return out

    def attempt(apply, undo, reason, what):
        apply()
        now = measure(cur["m"])
        ok, why = _compare(gates, cur["m"], now)
        rec = {"change": what, "reason": reason, "why": why,
               "gates": {k: dict({"pass": v["pass"]}, **v["summary"]) for k, v in now.items()}}
        if not ok:
            undo()
            state["rejected"].append(rec)
            return {"accepted": False, "why": why, "measured": status(now)}
        cur["m"] = now
        state["accepted"].append(rec)
        st = status(now)
        if st["all_pass"]:
            st["note"] = "every gate passes: call finish"
        elif st["nothing_to_fix"]:
            st["note"] = "no gate fails; the skipped ones cannot run here: call finish and name them"
        return dict({"accepted": True}, **st)
    ctx.attempt = attempt

    editable = ctx.editable

    def edit_files(x):
        edits = x.get("edits") or []
        if not edits:
            raise ValueError("edits: give at least one {file, old, new}")
        saved = {}
        plan = []
        for e in edits:
            rel = csrv.rel(csrv.path(e["file"], must_exist=False))
            if rel not in editable and rel not in ctx.new_files:
                raise ValueError(f"{e['file']}: only the design files may be edited ({', '.join(sorted(editable))})")
            p = csrv.path(rel)
            text = saved.get(rel)
            if text is None:
                text = saved[rel] = _read(p)
            plan.append((rel, p, e["old"], e["new"]))
        new = dict(saved)
        for rel, p, old, nw in plan:
            if new[rel].count(old) != 1:
                raise ValueError(f"old text occurs {new[rel].count(old)} times in {rel}; give a unique, exact piece")
            new[rel] = new[rel].replace(old, nw, 1)

        def write(texts):
            for rel, t in texts.items():
                with open(csrv.path(rel), "w", encoding="utf-8") as f:
                    f.write(t)
        return attempt(lambda: write(new), lambda: write(saved), x.get("reason"), {"files": sorted(saved)})

    def check(_x):
        return status(cur["m"])

    def finish(x):
        state["done"] = x.get("summary")
        state["left"] = x.get("left")
        return {"ok": True}

    local = {
        "edit_files": ("Change the design: replace exact pieces of text in the design files, all at once. Measured by "
                       "every gate; kept only if it is better (see the rules), else undone.",
                       obj({"edits": {"type": "array", "items": obj({"file": S, "old": S, "new": S}, ["file", "old", "new"])},
                            "reason": S}, ["edits", "reason"]), edit_files),
        "gate_status": ("The state of every gate now and the failures of the first failing one.", obj({}), check),
        "finish": ("Stop. summary: what was fixed; left: what still fails and why it cannot be fixed in the design.",
                   obj({"summary": S, "left": {"type": "array", "items": S}}), finish)}
    for g in gates:
        local.update(g.local_tools(ctx))
    names = ["read_file", "msim_run", "mdebug_query", "mlint_check"]
    for g in gates:
        names += [t for t in g.tools if t not in names]
    t0 = time.time()
    sess = None
    if not status(base)["nothing_to_fix"]:
        sess = Session(csrv, backend, names, local, a.max_steps, log)
        intro = {"design_files": files, "top": a.top, "regression": lists, "gates_in_order": [g.name for g in gates]}
        intro.update(status(base))
        try:
            sess.run(FIX_SYSTEM, json.dumps(intro, indent=1, default=str))
        except OSError as e:            # the model's server went away: report what was reached
            state["model_error"] = f"{type(e).__name__}: {e}"
    final = cur["m"]
    patch = []
    changed = sorted(set(ctx.editable) | set(ctx.new_files) | set(lists))
    for f in changed:
        old = originals.get(f, lists_orig.get(f, ""))
        new = _read(os.path.join(copy, f))
        if new != old:
            patch += difflib.unified_diff(old.splitlines(True), new.splitlines(True),
                                          "/dev/null" if f in ctx.new_files else "a/" + f, "b/" + f)
    patch_path = os.path.join(work, "fix.patch")
    with open(patch_path, "w", encoding="utf-8") as fh:
        fh.writelines(patch)
    applied = []
    if a.apply and patch:
        for f in changed:
            src = os.path.join(copy, f)
            if _read(src) != originals.get(f, lists_orig.get(f)):
                dst = srv.path(f, must_exist=False)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copyfile(src, dst)
                applied.append(f)
    protected1 = _protected(copy, ctx, lists)
    touched = sorted(k for k in set(protected0) | set(protected1) if protected0.get(k) != protected1.get(k))
    for l in lists:                         # a list may only grow (tests the agent added)
        if not _read(os.path.join(copy, l)).startswith(lists_orig[l]):
            touched.append(l)
    st_final = status(final)
    closed = st_final["all_pass"] and not touched
    known = ["regress", "lint", "coverage"]
    for mod in modules:
        known += [n for n in getattr(mod, "magent_gate_names", lambda: [])() if n not in known]
    not_included = [n for n in known if n not in {g.name for g in gates}]
    scope = {"stages": a.stages.split(",") if a.stages else "all installed",
             "skipped": st_final.get("skipped", []), "not_included": not_included,
             "protected_files_changed": touched,
             "full_flow": closed and not a.stages and not st_final.get("skipped") and not not_included}
    gate_rows = [{"gate": g.name, "before": dict({"pass": first[g.name]["pass"], "status": first[g.name]["status"]},
                                                 **first[g.name]["summary"]),
                  "after": dict({"pass": final[g.name]["pass"], "status": final[g.name]["status"]}, **final[g.name]["summary"])
                  if g.name in final else {"pass": False, "status": "not_run"}}
                 for g in gates]
    metrics = {"closed": closed, "gates": len(gates), "passing_before": sum(1 for g in gates if first[g.name]["pass"]),
               "passing_after": sum(1 for g in gates if g.name in final and final[g.name]["pass"]),
               "edits_accepted": len(state["accepted"]), "edits_rejected": len(state["rejected"]),
               "seconds": round(time.time() - t0, 1), "model_calls": backend.calls,
               "tool_calls": sess.tool_calls if sess else 0}
    return {"agent": "fix", "closed": closed, "scope": scope, "metrics": metrics, "gates": gate_rows,
            "manifest": {"gates": [g.name for g in gates], "design_files": files, "lists": lists,
                         "runs": ctx.expected_runs, "protected_files": len(protected0)},
            "patch": srv.rel(patch_path),
            "applied": applied, "accepted": state["accepted"], "rejected": state["rejected"],
            "summary": state["done"], "left": state["left"], "work": srv.rel(work),
            **({"model_error": state["model_error"]} if state.get("model_error") else {})}


def _protected(tree, ctx, lists):
    """sha256 of every file the agent may not change (tests, lists, constraints,
    libraries ...): all but the editable files, the tests it added and work dirs."""
    import hashlib
    skip = set(ctx.editable) | set(ctx.new_files) | set(lists)
    out = {}
    for dp, dn, fn in os.walk(tree):
        dn[:] = [d for d in dn if d not in SKIP_DIRS]
        for f in fn:
            p = os.path.join(dp, f)
            rel = os.path.relpath(p, tree)
            if rel in skip or rel.startswith("magent_tests" + os.sep) or os.sep + "magent_tests" + os.sep in os.sep + rel:
                continue
            try:
                with open(p, "rb") as fh:
                    out[rel] = hashlib.sha256(fh.read()).hexdigest()
            except OSError:
                continue
    return out


def _first_changed(gates, before, after):
    for g in gates:
        if g.name not in after:
            return None
        if after[g.name]["pass"] != before[g.name]["pass"] or after[g.name]["score"] != before[g.name]["score"]:
            return g.name
    return None


# Named models: -model NAME needs no -api / -base-url. HeliosLM is served by an
# OpenAI-compatible server (llama-server --jinja, vLLM ...), by default on this
# machine; $HELIOSLM_URL and $HELIOSLM_MODEL point elsewhere.
# -- self-improvement (RSI) -----------------------------------------------------
PLAYBOOK_HEAD = """

## Your playbook
Lessons from your earlier runs on this kind of task. Follow them unless the task
in front of you shows they do not apply; the engines still judge every result.

"""
AGENT_NAMES = ("ask", "triage", "lintfix", "covclose", "fix", "support")


def playbook_dir(a):
    return os.path.abspath(os.path.expanduser(getattr(a, "playbooks", None) or os.environ.get("MAGENT_PLAYBOOKS")
                                              or os.path.join("~", ".minisim", "magent", "playbooks")))


def read_playbook(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read().strip()
    except OSError:
        return ""


def record_history(pdir, agent, r):
    """One line per run: what the agent was scored on, so magent improve (and a
    person) can see how each agent does over time."""
    try:
        os.makedirs(pdir, exist_ok=True)
        rec = {"time": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()), "agent": agent, "model": r.get("model"),
               "score": task_score(agent, r, {}), "metrics": r.get("metrics"),
               "playbook": _sha(read_playbook(os.path.join(pdir, agent + ".md")))}
        with open(os.path.join(pdir, "history.jsonl"), "a", encoding="utf-8") as f:
            f.write(json.dumps(rec, default=str) + "\n")
    except OSError:
        pass


def _sha(text):
    import hashlib
    return hashlib.sha256(text.encode()).hexdigest()[:12] if text else None


def task_score(agent, r, task):
    """0..1 for one run, from the engines' measurements in its report (and the
    task's expectations), never from what the model says about itself."""
    m = r.get("metrics") or {}
    if r.get("error"):
        return 0.0
    if agent == "fix":
        if r.get("closed"):
            return 1.0
        g = m.get("gates") or 1
        return round(0.5 * (m.get("passing_after") or 0) / g, 4)
    if agent == "lintfix":
        before = m.get("findings_before") or 0
        if m.get("added"):
            return 0.0
        return 1.0 if before == 0 else round((m.get("removed") or 0) / before, 4)
    if agent == "covclose":
        if m.get("goal_met"):
            return 1.0
        goal, after = m.get("goal") or {}, m.get("after") or {}
        parts = [min(1.0, (after.get(k) or 0) / v) for k, v in goal.items() if v]
        return round(0.9 * sum(parts) / len(parts), 4) if parts else 0.0
    if agent == "triage":
        if m.get("labelled"):
            return round(((m.get("category_correct") or 0) + (m.get("location_correct") or 0)) / (2 * m["labelled"]), 4)
        n = m.get("groups") or 0
        return round((m.get("diagnosed") or 0) / n, 4) if n else 0.0
    if agent in ("ask", "support"):
        text = r.get("answer") or ""
        exp = task.get("expect") or []
        bad = task.get("reject") or []
        ok = all(re.search(x, text, re.I | re.S) for x in exp) and not any(re.search(x, text, re.I | re.S) for x in bad)
        for f in task.get("expect_files") or []:
            ok = ok and f in (r.get("changed") or [])
        return 1.0 if ok else 0.0
    return 0.0


def bench_dirs():
    out = [os.path.join(HERE, "..", "share", "minisim", "agent", "bench"), os.path.join(HERE, "..", "tests", "agent_bench")]
    return [os.path.realpath(d) for d in out if os.path.isdir(d)]


def load_tasks(paths, modules=()):
    """Tasks: {"id", "agent", "dir" (a tree copied for every run), "args" (the
    agent's arguments), optional "expect"/"reject" regexes for ask and support,
    "product" and "question" for support}. Plug-ins add theirs with magent_bench()."""
    files = []
    for p in paths or bench_dirs():
        if os.path.isdir(p):
            files += sorted(os.path.join(p, f) for f in os.listdir(p) if f.endswith(".json"))
        else:
            files.append(p)
    tasks = []
    for f in files:
        with open(f, encoding="utf-8") as fh:
            data = json.load(fh)
        for t in data if isinstance(data, list) else [data]:
            t = dict(t)
            if t.get("dir") and not os.path.isabs(t["dir"]):
                t["dir"] = os.path.normpath(os.path.join(os.path.dirname(f), t["dir"]))
            t.setdefault("id", f"{os.path.basename(f)}:{len(tasks)}")
            tasks.append(t)
    for m in modules:
        if hasattr(m, "magent_bench"):
            tasks += list(m.magent_bench())
    return tasks


def split_tasks(tasks, holdout):
    """Learn on most tasks, hold some out (by a stable hash of the id) to catch a
    playbook that only fits the tasks it learned from."""
    import hashlib
    ranked = sorted(tasks, key=lambda t: hashlib.sha256(t["id"].encode()).hexdigest())
    k = max(1, int(round(len(ranked) * holdout))) if len(ranked) >= 2 and holdout > 0 else 0
    return ranked[k:], ranked[:k]


IMPROVE_SYSTEM = """You improve another agent by rewriting its playbook: the lessons appended to its
instructions on every run. You get the agent's current playbook and, for each benchmark task, its score
(0 to 1, measured by the engines), its metrics and the end of its log. Find what made the failures fail
and the costly runs costly, and write general lessons that would have helped: which tool to use first,
what to read before editing, what to check, which mistakes to avoid. Do not name a task, a file or an
answer from the tasks: the new playbook is kept only if it does better on these tasks and is no worse on
tasks you do not see. Keep what still helps, drop what did not. Call propose_playbook once with the whole
new playbook (markdown, short bullet points) and the reason."""


def _brief(task, r, score, log_lines):
    m = r.get("metrics") or {}
    rec = {"task": task["id"], "score": score, "metrics": m}
    if r.get("error"):
        rec["error"] = str(r["error"])[:500]
    if task.get("agent") == "fix":
        rec["gates"] = [{"gate": g["gate"], "after": g["after"].get("status")} for g in r.get("gates") or []]
        rec["rejected"] = [x.get("why") or x.get("reason") for x in (r.get("rejected") or [])][:6]
    rec["log"] = log_lines[-12:]
    return rec


def improve_main(srv, a, modules, backend=None, make_backend=None):
    """RSI over the agents: measure, propose, measure again, adopt only what is
    better everywhere and was checked on tasks it did not learn from.

    make_backend(purpose, task) gives a fresh model per run (purpose 'run',
    'improve' or 'support'); without it every run uses backend_from(a).
    Shadow by default: nothing is written without -apply."""
    import concurrent.futures
    import contextlib
    import io
    import threading
    pdir = playbook_dir(a)
    tasks = load_tasks(a.bench, modules)
    want = set(a.agent.split(",")) if a.agent else None
    if want:
        tasks = [t for t in tasks if t.get("agent") in want]
    if a.task_rx:
        tasks = [t for t in tasks if re.search(a.task_rx, t["id"])]
    if a.list_tasks:
        for t in tasks:
            print(f"{t['agent']:9} {t['id']}")
        return 0
    if not tasks:
        raise SystemExit("magent improve: no tasks (give -bench, or check -agent)")
    mk = make_backend or (lambda purpose, task: backend or backend_from(a))
    t0 = time.time()
    report = {"agent": "improve", "mode": "apply" if a.apply else "shadow", "playbooks": pdir, "agents": {},
              "tasks": {t["id"]: task_fingerprint(t) for t in tasks}, "metrics": {}}

    class Budget:
        """One hard limit on model calls and seconds for the whole run, every task,
        repeat and proposal together. Once it is spent nothing more is adopted."""
        def __init__(self):
            self.calls, self.lock = 0, threading.Lock()

        def spend(self, n):
            with self.lock:
                self.calls += n

        def out(self):
            return ((a.max_model_calls and self.calls >= a.max_model_calls) or
                    (a.max_seconds and time.time() - t0 >= a.max_seconds))
    budget = Budget()
    coach = read_playbook(os.path.join(pdir, "improve.md"))
    coach_candidate = read_playbook(os.path.join(pdir, "improve.candidate.md"))
    coach_log = []

    def run_task(task, playbook):
        """One task with one playbook, in a fresh copy of its tree; returns (score, report, log)."""
        agent = task["agent"]
        lines = []
        if agent == "support":
            res = run_support(task, playbook, mk)
            budget.spend(1)
            return res
        with tempfile.TemporaryDirectory(prefix="magent-bench-") as tmp:
            root = os.path.join(tmp, "t")
            if task.get("dir"):
                shutil.copytree(task["dir"], root)
            else:
                os.makedirs(root)
            pb = os.path.join(tmp, "playbook.md")
            with open(pb, "w", encoding="utf-8") as f:
                f.write(playbook)
            out, logf = os.path.join(tmp, "report.json"), os.path.join(tmp, "log.jsonl")
            argv = [agent] + [x.replace("{root}", root) for x in task.get("args") or []] + [
                "-root", root, "-playbook", pb, "-no-history", "-o", out, "-log", logf,
                "-model", a.model, "-api", a.api, "-effort", a.effort, "-timeout", str(a.timeout)]
            if a.base_url:
                argv += ["-base-url", a.base_url]
            for b in a.bin:
                argv += ["-bin", b]
            for p in a.plugin + list(task.get("plugins") or []):
                argv += ["-plugin", p]
            be = mk("run", task)
            be.calls = 0
            sink = io.StringIO()
            try:
                with contextlib.redirect_stdout(sink):
                    main(argv, backend=be)
                with open(out, encoding="utf-8") as f:
                    r = json.load(f)
            except (SystemExit, OSError, ValueError, RuntimeError, urllib.error.URLError) as e:
                r = {"error": f"{type(e).__name__}: {e}"}
            try:
                with open(logf, encoding="utf-8") as f:
                    lines = [l.strip()[:400] for l in f if l.strip()]
            except OSError:
                pass
        r.setdefault("metrics", {})
        r["metrics"].setdefault("model_calls", getattr(be, "calls", 0))
        budget.spend(r["metrics"].get("model_calls") or 0)
        return task_score(agent, r, task), r, lines

    def measure(ts, playbook):
        """Every task, -repeats times (a model is not deterministic): a task's score is
        its worst repeat, and each fix gate's status its worst too."""
        jobs = [(t, k) for t in ts for k in range(max(1, a.repeats))]
        if a.jobs > 1 and len(jobs) > 1:
            with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
                res = list(ex.map(lambda j: run_task(j[0], playbook), jobs))
        else:
            res = [run_task(t, playbook) for t, _ in jobs]
        per, runs = {}, {}
        for (t, _), (s, r, lines) in zip(jobs, res):
            p = per.setdefault(t["id"], {"score": 1.0, "gates": {}, "calls": 0})
            p["score"] = min(p["score"], s)
            p["calls"] += (r.get("metrics") or {}).get("model_calls") or 0
            for g in r.get("gates") or []:
                st = g["after"].get("status")
                if p["gates"].get(g["gate"]) != "fail":
                    p["gates"][g["gate"]] = "pass" if st == "pass" and p["gates"].get(g["gate"], "pass") == "pass" else (st or "fail")
            runs.setdefault(t["id"], (s, r, lines))
        scores = [p["score"] for p in per.values()]
        return {"score": round(sum(scores) / len(scores), 4) if scores else None,
                "solved": sum(1 for x in scores if x >= 1), "model_calls": sum(p["calls"] for p in per.values()),
                "per_task": per, "runs": [runs[t["id"]] for t in ts]}

    def regressions(new, old):
        """Every task and every gate that did worse: no task's score may drop and no
        gate that passed may stop passing, whatever the others gain."""
        out = []
        for tid, o in old["per_task"].items():
            n = new["per_task"].get(tid)
            if n is None:
                out.append(f"{tid}: not run")
                continue
            if n["score"] < o["score"]:
                out.append(f"{tid}: score {o['score']} -> {n['score']}")
            for g, st in o["gates"].items():
                if st == "pass" and n["gates"].get(g) != "pass":
                    out.append(f"{tid}: gate {g} {st} -> {n['gates'].get(g)}")
        return out

    def gain(new, old):
        """More solved, then a higher mean score, then fewer model calls."""
        return (new["solved"], new["score"], -new["model_calls"]) > (old["solved"], old["score"], -old["model_calls"])

    def judge(new_l, base_l, new_h, base_h, have_holdout):
        if budget.out():
            return False, "the run's budget ran out before the check finished"
        worse = regressions(new_l, base_l) + (regressions(new_h, base_h) if new_h else [])
        if worse:
            return False, "worse on " + "; ".join(worse[:6])
        if not gain(new_l, base_l):
            return False, "not better on the learning tasks"
        if not have_holdout:
            return False, f"better, but fewer than {a.min_holdout} held-out tasks: a candidate only, not adopted"
        return True, "better on the learning tasks, no task or gate worse, held-out tasks no worse"

    by_agent = {}
    for t in tasks:
        by_agent.setdefault(t["agent"], []).append(t)
    total_kept = 0
    coach_ab = None
    for agent, ts in sorted(by_agent.items()):
        learn, held = split_tasks(ts, a.holdout)
        have_holdout = len(held) >= a.min_holdout
        cur = read_playbook(os.path.join(pdir, agent + ".md"))
        base_l, base_h = measure(learn, cur), (measure(held, cur) if held else None)
        row = {"tasks": len(ts), "learn": [t["id"] for t in learn], "held_out": [t["id"] for t in held],
               "before": {"learn": _summ(base_l), "held_out": _summ(base_h)}, "proposals": [], "candidate": None}
        for rnd in range(a.rounds):
            if budget.out():
                row["stopped"] = "budget spent"
                break
            if base_l["solved"] == len(learn) and base_l["model_calls"] <= len(learn) * max(1, a.repeats):
                row["stopped"] = "every task solved at the least cost"
                break
            briefs = [_brief(t, r, s, lines) for t, (s, r, lines) in zip(learn, base_l["runs"])]
            coaches = [("current", coach)]
            if coach_candidate and coach_ab is None:
                coaches.append(("candidate", coach_candidate))         # the coach is A/B tested like the agents
            results = []
            for name, pb in coaches:
                prop = propose_playbook(srv, mk("improve", {"agent": agent}), agent, cur, briefs, pb, coach_log,
                                        a.max_playbook)
                budget.spend(1)
                if not prop:
                    results.append((name, None, None, None, False, "no proposal"))
                    continue
                new_l = measure(learn, prop["playbook"])
                new_h = measure(held, prop["playbook"]) if held else None
                kept, why = judge(new_l, base_l, new_h, base_h, have_holdout)
                results.append((name, prop, new_l, new_h, kept, why))
            if len(results) == 2:
                (_, _, la, ha, ka, _), (_, _, lb, hb, kb, _) = results
                coach_ab = bool(lb and (kb and not ka or (kb and ka and gain(lb, la) and not regressions(lb, la))))
            for name, prop, new_l, new_h, kept, why in results:
                rec = {"round": rnd + 1, "coach": name, "kept": kept, "why": why}
                if prop:
                    rec.update(reason=prop["reason"][:500], learn=_summ(new_l), held_out=_summ(new_h),
                               chars=len(prop["playbook"]), playbook_sha=_sha(prop["playbook"]))
                row["proposals"].append(rec)
                coach_log.append({"agent": agent, "coach": name, "kept": kept, "why": why,
                                  "reason": (prop or {}).get("reason", "")[:300]})
            best = [x for x in results if x[4]]
            if best:
                _, prop, new_l, new_h, _, _ = max(best, key=lambda x: (x[2]["solved"], x[2]["score"], -x[2]["model_calls"]))
                cur, base_l, base_h = prop["playbook"], new_l, new_h
                total_kept += 1
            else:
                cand = [x for x in results if x[1] and "candidate only" in x[5]]
                if cand:
                    row["candidate"] = cand[0][1]["playbook"]
        row["after"] = {"learn": _summ(base_l), "held_out": _summ(base_h)}
        row["playbook"] = cur
        row["changed"] = cur != read_playbook(os.path.join(pdir, agent + ".md"))
        if a.apply and row["changed"]:
            os.makedirs(pdir, exist_ok=True)
            with open(os.path.join(pdir, agent + ".md"), "w", encoding="utf-8") as f:
                f.write(cur + "\n")
        if a.apply and row["candidate"]:
            os.makedirs(pdir, exist_ok=True)
            with open(os.path.join(pdir, agent + ".candidate.md"), "w", encoding="utf-8") as f:
                f.write(row["candidate"] + "\n")
        report["agents"][agent] = row
    # The coach: an A/B-tested candidate is adopted; a new candidate is written
    # from this run's record and tested on the next run, never adopted untested.
    coach_row = {"ab_tested": coach_ab is not None, "candidate_adopted": bool(coach_ab)}
    if a.apply and coach_ab is not None:
        if coach_ab:
            with open(os.path.join(pdir, "improve.md"), "w", encoding="utf-8") as f:
                f.write(coach_candidate + "\n")
            coach = coach_candidate
        os.remove(os.path.join(pdir, "improve.candidate.md"))
    if coach_log and not budget.out():
        new_coach = improve_improver(srv, mk("improve", {"agent": "improve"}), coach, coach_log, a.max_playbook)
        budget.spend(1)
        coach_row["new_candidate"] = bool(new_coach)
        if new_coach and a.apply:
            os.makedirs(pdir, exist_ok=True)
            with open(os.path.join(pdir, "improve.candidate.md"), "w", encoding="utf-8") as f:
                f.write(new_coach + "\n")
    report["coach"] = coach_row
    if a.apply and coach_log:
        os.makedirs(pdir, exist_ok=True)
        with open(os.path.join(pdir, "history.jsonl"), "a", encoding="utf-8") as f:
            for rec in coach_log:
                f.write(json.dumps(dict(rec, time=time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                                        agent_improved=rec["agent"], agent="improve")) + "\n")
    report["metrics"] = {"agents": len(report["agents"]), "proposals": len(coach_log), "kept": total_kept,
                         "model_calls": budget.calls, "budget_spent": bool(budget.out()),
                         "seconds": round(time.time() - t0, 1), "mode": report["mode"]}
    text = json.dumps(report, indent=1, default=str)
    if a.report:
        with open(a.report, "w", encoding="utf-8") as f:
            f.write(text + "\n")
        print(json.dumps(report["metrics"]))
    else:
        print(text)
    return 0


def task_fingerprint(t):
    """What a task was: its definition, and a hash of every file of its tree, so a
    report says exactly what the scores were measured on."""
    import hashlib
    h = hashlib.sha256()
    if t.get("dir") and os.path.isdir(t["dir"]):
        for dp, dn, fn in os.walk(t["dir"]):
            dn.sort()
            for f in sorted(fn):
                full = os.path.join(dp, f)
                h.update(os.path.relpath(full, t["dir"]).encode() + b"\0")
                with open(full, "rb") as fh:
                    h.update(hashlib.sha256(fh.read()).digest())
    cfg = json.dumps({k: v for k, v in t.items() if k != "dir"}, sort_keys=True, default=str)
    return {"config": hashlib.sha256(cfg.encode()).hexdigest()[:12], "tree": h.hexdigest()[:12] if t.get("dir") else None}


def _summ(m):
    return None if m is None else {k: m[k] for k in ("score", "solved", "model_calls")}


def propose_playbook(srv, backend, agent, current, briefs, improver_pb, improver_log, limit):
    got = {}

    def take(x):
        text = (x.get("playbook") or "").strip()
        if not text:
            raise ValueError("empty playbook")
        if len(text) > limit:
            raise ValueError(f"playbook is {len(text)} characters; the limit is {limit}")
        got.update(playbook=text, reason=x.get("reason") or "")
        return {"ok": True}
    local = {"propose_playbook": ("Give the whole new playbook for the agent, and why.",
                                  obj({"playbook": S, "reason": S}, ["playbook", "reason"]), take)}
    sess = Session(srv, backend, [], local, 4)
    system = IMPROVE_SYSTEM + ((PLAYBOOK_HEAD + improver_pb) if improver_pb else "")
    intro = {"agent": agent, "current_playbook": current or "(empty)", "runs": briefs,
             "earlier_proposals": improver_log[-10:]}
    backend.playbook = ""
    try:
        sess.run(system, json.dumps(intro, indent=1, default=str))
    except (OSError, RuntimeError, urllib.error.URLError):
        return None
    return got or None


IMPROVER_SYSTEM = """You keep the playbook of an agent that improves other agents' playbooks. You get its
current playbook and every proposal it made in this run: which agent, the reason it gave, whether the
proposal was kept (it did better on benchmark tasks) and why not. Write lessons on how to propose
changes that get kept: what kinds of change helped, what kinds did not. Call propose_playbook once with
the whole new playbook (short bullet points) and the reason; call nothing if there is nothing to learn."""


def improve_improver(srv, backend, current, log, limit):
    got = {}

    def take(x):
        text = (x.get("playbook") or "").strip()
        if not text or len(text) > limit:
            raise ValueError(f"the playbook must be 1 to {limit} characters")
        got["playbook"] = text
        return {"ok": True}
    local = {"propose_playbook": ("Give the improver's whole new playbook, and why.",
                                  obj({"playbook": S, "reason": S}, ["playbook", "reason"]), take)}
    sess = Session(srv, backend, [], local, 3)
    backend.playbook = ""
    try:
        sess.run(IMPROVER_SYSTEM, json.dumps({"current_playbook": current or "(empty)", "proposals": log}, indent=1))
    except (OSError, RuntimeError, urllib.error.URLError):
        return None
    return got.get("playbook")


def run_support(task, playbook, mk):
    """A support desk (msupport) answering one question with a playbook."""
    ms = _load_sibling("msupport")
    if ms is None:
        return 0.0, {"error": "msupport is not installed"}, []
    try:
        products = ms.load_products(task.get("products"))
        desk = ms.Desk(products[task["product"]], allow_run=False, playbook=playbook,
                       client=getattr(mk("support", task), "client", None))
        text, usage = desk.answer([], task["question"])
    except (KeyError, OSError, RuntimeError, ValueError, ImportError, SystemExit) as e:
        return 0.0, {"error": f"{type(e).__name__}: {e}"}, []
    r = {"answer": text, "metrics": {"model_calls": 1, **{k: v for k, v in (usage or {}).items() if k != "model"}}}
    return task_score("support", r, task), r, []


def builtin_models():
    return {"helioslm": {"api": "openai", "base_url": os.environ.get("HELIOSLM_URL", "http://127.0.0.1:8080/v1"),
                         "model": os.environ.get("HELIOSLM_MODEL", "helioslm"), "key_env": "HELIOSLM_API_KEY"}}


def model_presets(srv):
    """The named models: built in, then plug-ins' (magent_models() -> {name: {api,
    base_url, model, key_env}})."""
    out = builtin_models()
    for mod in getattr(srv, "modules", []):
        if hasattr(mod, "magent_models"):
            try:
                out.update(mod.magent_models() or {})
            except Exception as e:          # a broken plug-in must not stop the agent
                print(f"magent: {getattr(mod, '__name__', 'plug-in')}: magent_models: {e}", file=sys.stderr)
    return out


def use_model_preset(a, srv):
    p = model_presets(srv).get(a.model)
    if not p:
        return
    if a.api == "anthropic" and p.get("api"):
        a.api = p["api"]
    if not a.base_url and p.get("base_url"):
        a.base_url = p["base_url"]
    if p.get("model"):
        a.model = p["model"]
    if p.get("key_env") and os.environ.get(p["key_env"]) and not os.environ.get("MAGENT_API_KEY"):
        os.environ["MAGENT_API_KEY"] = os.environ[p["key_env"]]


def agent_modules(srv):
    """mmcp plug-ins that also extend magent fix (they define magent_gates)."""
    return [m for m in getattr(srv, "modules", []) if hasattr(m, "magent_gates")]


# -- main -----------------------------------------------------------------------
def build_parser(modules=()):
    ap = argparse.ArgumentParser(prog="magent", description="verification agents judged by the minisim engines")
    ap.add_argument("-version", action="version", version=f"magent {VERSION}")
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("-root", default=".")
    common.add_argument("-bin", action="append", default=[])
    common.add_argument("-plugin", action="append", default=[])
    common.add_argument("-model", default=DEFAULT_MODEL)
    common.add_argument("-api", choices=["anthropic", "openai"], default="anthropic")
    common.add_argument("-base-url", dest="base_url")
    common.add_argument("-effort", default="high", choices=["low", "medium", "high", "xhigh", "max"])
    common.add_argument("-max-steps", dest="max_steps", type=int, default=40, help="model turns at most")
    common.add_argument("-timeout", type=float, default=600)
    common.add_argument("-o", dest="report", help="write the JSON report here (default: print it)")
    common.add_argument("-out", help="work directory under the root")
    common.add_argument("-log", help="append each model turn as a JSON line")
    common.add_argument("-show", action="store_true", help="print each tool call on stderr as it happens")
    common.add_argument("-playbooks", help="playbook directory (default $MAGENT_PLAYBOOKS or ~/.minisim/magent/playbooks)")
    common.add_argument("-playbook", help="this run's playbook file (default <playbooks>/<agent>.md)")
    common.add_argument("-no-playbook", dest="no_playbook", action="store_true", help="run without the playbook")
    common.add_argument("-no-history", dest="no_history", action="store_true", help="do not record this run in history.jsonl")
    sub = ap.add_subparsers(dest="cmd", required=True)
    t = sub.add_parser("triage", parents=[common], help="explain each failure group of a regression")
    t.add_argument("-results", required=True, help="mregress output directory")
    t.add_argument("-max-groups", dest="max_groups", type=int, default=10)
    t.add_argument("-labels", help="JSON of known causes, to score the run")
    l = sub.add_parser("lintfix", parents=[common], help="fix lint findings, checked by the engines")
    l.add_argument("files", nargs="+")
    l.add_argument("-top", required=True)
    l.add_argument("-only", help="rules or groups to fix (mlint -only)")
    l.add_argument("-lint-args", dest="lint_args", nargs="*", default=[])
    l.add_argument("-regress", help="a test list that must still pass after every edit")
    l.add_argument("-no-equiv", dest="no_equiv", action="store_true", help="skip the mequiv check")
    l.add_argument("-apply", action="store_true", help="copy the accepted edits back to the design files")
    c = sub.add_parser("covclose", parents=[common], help="write tests until coverage reaches a goal")
    c.add_argument("files", nargs="+", help="design files")
    c.add_argument("-tb", required=True, help="the existing testbench")
    c.add_argument("-tb-top", dest="tb_top", default="tb")
    c.add_argument("-goal", help="metric=percent,... (default line=100,branch=100)")
    c.add_argument("-rounds", type=int, default=6, help="tests the model may write")
    c.add_argument("-exclude", help="regex of files left out of the score (default: the testbenches)")
    c.add_argument("-sim-args", dest="sim_args", nargs="*", default=[])
    f = sub.add_parser("fix", parents=[common], help="change the design until the regression and every other gate passes")
    f.add_argument("files", nargs="+", help="design files (the ones the agent may change)")
    f.add_argument("-top", required=True)
    f.add_argument("-regress", action="append", required=True, help="test list; may repeat")
    f.add_argument("-stages", help="only these gates, comma separated (default: every gate whose tools are installed)")
    f.add_argument("-cov-goal", dest="cov_goal", help="coverage gate: metric=percent,... (e.g. line=95,branch=90)")
    f.add_argument("-cov-exclude", dest="cov_exclude", help="regex of files left out of coverage (default: all but the design files)")
    f.add_argument("-no-lint", dest="no_lint", action="store_true", help="leave the lint gate out")
    f.add_argument("-lint-args", dest="lint_args", nargs="*", default=[])
    f.add_argument("-waivers", action="append", default=[], help="mlint waiver file")
    f.add_argument("-upf", help="UPF file: lint checks it with the design")
    f.add_argument("-apply", action="store_true", help="copy the accepted changes back to the tree")
    for m in modules:
        if hasattr(m, "magent_args"):
            m.magent_args(f)
    f.set_defaults(max_steps=80)
    i = sub.add_parser("improve", parents=[common], help="improve the agents' playbooks on benchmark tasks (RSI)")
    i.add_argument("-agent", help="agents to improve, comma separated (default: every agent the tasks cover)")
    i.add_argument("-bench", action="append", default=[],
                   help="task file (JSON list) or directory of them; default: the tasks shipped with magent")
    i.add_argument("-tasks", dest="task_rx", help="only the tasks whose id matches this regex")
    i.add_argument("-rounds", type=int, default=3, help="proposals per agent")
    i.add_argument("-holdout", type=float, default=0.34, help="share of each agent's tasks kept out of learning")
    i.add_argument("-jobs", type=int, default=1, help="tasks run at once")
    i.add_argument("-repeats", type=int, default=1, help="runs of each task; its score is the worst one")
    i.add_argument("-min-holdout", dest="min_holdout", type=int, default=1,
                   help="held-out tasks an agent needs before a proposal can be adopted (else a candidate only)")
    i.add_argument("-max-model-calls", dest="max_model_calls", type=int, default=500,
                   help="model calls for the whole run, all tasks and proposals (0: no limit)")
    i.add_argument("-max-seconds", dest="max_seconds", type=float, default=3600,
                   help="seconds for the whole run (0: no limit)")
    i.add_argument("-max-playbook", dest="max_playbook", type=int, default=6000, help="playbook size limit, characters")
    i.add_argument("-apply", action="store_true", help="write the improved playbooks to the playbook directory")
    i.add_argument("-list", dest="list_tasks", action="store_true", help="list the tasks and exit")
    for name, hlp in (("ask", "do one request in plain language (any language), with every engine as a tool"),
                      ("chat", "talk to the minisim agent, one request after another")):
        q = sub.add_parser(name, parents=[common], help=hlp)
        if name == "ask":
            q.add_argument("request", nargs="+", help="what to do; - reads it from stdin")
        q.add_argument("-write", action="store_true", help="let the agent create and edit files under the root")
        q.add_argument("-docs", action="append", default=[], help="another directory of manuals for search_docs")
    return ap


AGENTS = {"triage": triage, "lintfix": lintfix, "covclose": covclose}


def main(argv=None, backend=None, make_backend=None):
    pre = argparse.ArgumentParser(add_help=False)
    for k in ("-bin", "-plugin"):
        pre.add_argument(k, action="append", default=[])
    p0, _ = pre.parse_known_args(argv)
    probe = mmcp.Server(".", p0.bin, p0.plugin)          # plug-ins may add fix gates and their options
    modules = agent_modules(probe)
    ap = build_parser(modules)
    a = ap.parse_args(argv)
    srv = mmcp.Server(a.root, a.bin, a.plugin, a.timeout)
    modules = agent_modules(srv)
    use_model_preset(a, srv)
    if a.cmd == "improve":
        return improve_main(srv, a, modules, backend, make_backend)
    pdir = playbook_dir(a)
    backend = backend or backend_from(a)
    backend.playbook = "" if a.no_playbook else read_playbook(a.playbook or os.path.join(pdir, a.cmd + ".md"))
    logf = open(a.log, "a", encoding="utf-8") if a.log else None
    log = (lambda rec: (logf.write(json.dumps(rec, default=str) + "\n"), logf.flush())) if logf else None
    if a.show:
        log = _show(log)
    try:
        if a.cmd == "fix":
            r = fix_main(srv, backend, a, log, modules)
        elif a.cmd in ("ask", "chat"):
            r = (ask_main if a.cmd == "ask" else chat_main)(srv, backend, a, log, make_backend)
        else:
            r = AGENTS[a.cmd](srv, backend, a, log)
    except mmcp.ToolError as e:
        print(f"magent: {e}", file=sys.stderr)
        return 2
    finally:
        if logf:
            logf.close()
    r["model"] = getattr(backend, "model", type(backend).__name__)
    if not a.no_history:
        record_history(pdir, a.cmd, r)
    text = json.dumps(r, indent=1, default=str)
    if a.cmd in ("ask", "chat"):
        if a.report:
            with open(a.report, "w", encoding="utf-8") as f:
                f.write(text + "\n")
        if a.cmd == "ask":
            print(r["answer"])
        if r["patch"]:
            print(f"\nmagent: changed {', '.join(r['changed'])} (patch in the report, -o)", file=sys.stderr)
        return 0
    if a.report:
        with open(a.report, "w", encoding="utf-8") as f:
            f.write(text + "\n")
        print(json.dumps(r.get("metrics", r), default=str))
    else:
        print(text)
    return 1 if r.get("error") or r.get("closed") is False else 0


if __name__ == "__main__":
    sys.exit(main())
