#!/usr/bin/env python3
"""magent (tools/magent.py): the triage, lint-fix and coverage-closure agents
with a scripted model, so the engines' verdicts are what is tested; and the
OpenAI-compatible backend against a local fake endpoint. No network, no key.

    magent_test.py <source dir> <bin dir with msim, mlint, mdebug>
"""
import importlib.util
import json
import os
import shutil
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

SRC = Path(sys.argv[1]).resolve()
BIN = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else None
HAVE = BIN is not None and (BIN / "msim").exists()
os.environ["MAGENT_PLAYBOOKS"] = tempfile.mkdtemp(prefix="magent-playbooks-")   # never the user's own
spec = importlib.util.spec_from_file_location("magent", SRC / "tools" / "magent.py")
ma = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ma)


class Scripted(ma.Backend):
    """A model that follows a script: each step gets the last tool results and returns the next calls."""
    model = "scripted"

    def __init__(self, steps):
        self.steps, self.seen = list(steps), []

    def start(self, system, text, tools):
        self.system, self.text, self.tool_names = system, text, [t["name"] for t in tools]
        self.last = []

    def turn(self):
        self.calls += 1
        if not self.steps:
            return "done", []
        step = self.steps.pop(0)
        calls = step(self) if callable(step) else step
        return "", [(f"c{self.calls}_{i}", n, x) for i, (n, x) in enumerate(calls)]

    def answer(self, results):
        self.last = [json.loads(out) for _, out, _ in results]
        self.seen.append(self.last)

    def follow(self, text):
        self.text = text
        self.followed = getattr(self, "followed", []) + [text]


LATCHY = """\
module m(input logic [7:0] a, output logic [3:0] y);
  logic [3:0] u;
  always_comb begin
    y = a[3:0];
  end
endmodule
"""

DUT = """\
module dut(input logic clk, rst, load, input logic [3:0] d, output logic [3:0] q);
  always_ff @(posedge clk) begin
    if (rst) q <= 0;
    else if (load) q <= d;
    else q <= q + 1;
  end
endmodule
"""
TB = """\
module tb;
  logic clk = 0, rst = 1, load = 0;
  logic [3:0] d = 0, q;
  dut u(.clk, .rst, .load, .d, .q);
  always #5 clk = ~clk;
  initial begin
    #22 rst = 0;
    #40 $display("TEST PASSED");
    $finish;
  end
endmodule
"""
LOAD_TEST = """\
module tb_load;
  logic clk = 0, rst = 1, load = 0;
  logic [3:0] d = 4'd7, q;
  dut u(.clk, .rst, .load, .d, .q);
  always #5 clk = ~clk;
  initial begin
    #22 rst = 0; load = 1;
    #10 load = 0;
    if (q !== 4'd7) $fatal(1, "load failed: q=%0d", q);
    $display("TEST PASSED");
    $finish;
  end
endmodule
"""


def run(argv, backend):
    with tempfile.NamedTemporaryFile("r", suffix=".json", delete=False) as f:
        path = f.name
    rc = ma.main(argv + ["-o", path], backend=backend)
    with open(path) as f:
        r = json.load(f)
    os.remove(path)
    return rc, r


@unittest.skipUnless(HAVE, "needs msim, mlint and mdebug")
class LintFix(unittest.TestCase):
    def test_edits_are_judged(self):
        with tempfile.TemporaryDirectory() as root:
            Path(root, "m.sv").write_text(LATCHY)
            steps = [
                [("read_file", {"path": "m.sv"})],
                [("edit_file", {"file": "m.sv", "old": "logic [3:0] u;", "new": "logic [3:0] u", "reason": "typo"})],
                [("edit_file", {"file": "m.sv", "old": "  y = a[3:0];", "new": "  y = a[3:0];\n    begin end", "reason": "noop"}),
                 ("edit_file", {"file": "m.sv", "old": "  logic [3:0] u;\n", "new": "", "reason": "unused"})],
                [("edit_file", {"file": "m.sv", "old": "  always_comb", "new": "  logic [7:0] v;\n  always_comb", "reason": "adds one"})],
                [("edit_file", {"file": "m.sv", "old": "nope", "new": "x", "reason": "missing"})],
                [("finish", {})],
                [("read_file", {"path": "m.sv"})],          # never reached: finish ends the session
            ]
            b = Scripted(steps)
            rc, r = run(["lintfix", "m.sv", "-top", "m", "-root", root, "-bin", str(BIN), "-no-equiv"], b)
            self.assertEqual(rc, 0, r)
            m = r["metrics"]
            self.assertEqual(m["edits_accepted"], 1, r)
            self.assertEqual(m["removed"], 1)
            self.assertEqual(m["added"], 0)
            self.assertTrue(m["compiles"])
            self.assertEqual(m["edits_rejected"], 3, r["rejected"])
            why = [x["verdict"] for x in r["rejected"]]
            self.assertFalse(why[0]["compiles"])                   # the syntax error was undone
            self.assertTrue(why[2]["added"])                       # the new unused signal was undone
            self.assertIn("occurs 0 times", json.dumps(b.seen[4]))
            patch = Path(root, r["patch"]).read_text()
            self.assertIn("-  logic [3:0] u;", patch)
            self.assertIn("logic [3:0] u;", Path(root, "m.sv").read_text())   # no -apply: untouched
            self.assertEqual(b.steps, [[("read_file", {"path": "m.sv"})]])

    def test_apply(self):
        with tempfile.TemporaryDirectory() as root:
            Path(root, "m.sv").write_text(LATCHY)
            b = Scripted([[("edit_file", {"file": "m.sv", "old": "  logic [3:0] u;\n", "new": "", "reason": "unused"})],
                          [("finish", {})]])
            rc, r = run(["lintfix", "m.sv", "-top", "m", "-root", root, "-bin", str(BIN), "-no-equiv", "-apply"], b)
            self.assertEqual(r["applied"], ["m.sv"])
            self.assertNotIn("logic [3:0] u;", Path(root, "m.sv").read_text())


BUGGY = DUT.replace("else if (load) q <= d;", "else if (load) q <= d + 1;")
COUNT_TEST = """\
module tb_count;
  logic clk = 0, rst = 1, load = 0;
  logic [3:0] d = 0, q;
  dut u(.clk, .rst, .load, .d, .q);
  always #5 clk = ~clk;
  initial begin
    #22 rst = 0;
    #30 if (q !== 4'd3) $fatal(1, "count failed: q=%0d", q);
    $display("TEST PASSED");
    $finish;
  end
endmodule
"""
FIX_LIST = "count: ../rtl/dut.sv tb_count.sv -top tb_count\nload: ../rtl/dut.sv tb_load.sv -top tb_load\n"


def fix_tree(root, rtl=BUGGY):
    Path(root, "rtl").mkdir()
    Path(root, "tb").mkdir()
    Path(root, "rtl", "dut.sv").write_text(rtl)
    Path(root, "tb", "tb_count.sv").write_text(COUNT_TEST)
    Path(root, "tb", "tb_load.sv").write_text(LOAD_TEST)
    Path(root, "tb", "tests.list").write_text(FIX_LIST)


@unittest.skipUnless(HAVE and BIN and (BIN / "mregress").exists() or HAVE and (SRC / "tools" / "mregress.py").exists(),
                     "needs msim and mregress")
class Fix(unittest.TestCase):
    def argv(self, root, *extra):
        return ["fix", "rtl/dut.sv", "-top", "dut", "-regress", "tb/tests.list", "-root", root,
                "-bin", str(BIN), "-bin", str(SRC / "tools")] + list(extra)

    def test_loop_closes_the_regression(self):
        with tempfile.TemporaryDirectory() as root:
            fix_tree(root)
            steps = [
                [("gate_status", {})],
                [("edit_files", {"edits": [{"file": "rtl/dut.sv", "old": "q <= q + 1;", "new": "q <= q + 2;"}],
                                 "reason": "breaks the passing test too"})],
                [("edit_files", {"edits": [{"file": "rtl/dut.sv", "old": "q <= d + 1;", "new": "q <= d;"}],
                                 "reason": "load takes d as it is"})],
                [("finish", {"summary": "fixed the load value"})],
            ]
            b = Scripted(steps)
            rc, r = run(self.argv(root), b)
            self.assertEqual(rc, 0, r)
            self.assertTrue(r["closed"], r)
            first = json.loads(b.text)
            self.assertEqual(first["first_failing"], "regress")
            self.assertEqual(first["gates"]["regress"]["failed"], 1)
            self.assertIn("load failed", json.dumps(first["failures"]))
            self.assertIn("edit_files", b.tool_names)
            self.assertEqual(r["metrics"]["edits_accepted"], 1, r)
            self.assertEqual(r["metrics"]["edits_rejected"], 1)
            self.assertIn("regress", r["rejected"][0]["why"])
            self.assertTrue(b.seen[2][0]["all_pass"])
            reg = next(g for g in r["gates"] if g["gate"] == "regress")
            self.assertEqual((reg["before"]["failed"], reg["after"]["failed"]), (1, 0))
            patch = Path(root, r["patch"]).read_text()
            self.assertIn("+    else if (load) q <= d;", patch)
            self.assertIn("d + 1", Path(root, "rtl", "dut.sv").read_text())        # no -apply: untouched

    def test_apply_and_not_closed(self):
        with tempfile.TemporaryDirectory() as root:
            fix_tree(root)
            b = Scripted([[("edit_files", {"edits": [{"file": "tb/tb_load.sv", "old": "4'd7)", "new": "4'd8)"}],
                                           "reason": "weaken the test"})],
                          [("finish", {"left": ["gave up"]})]])
            rc, r = run(self.argv(root, "-apply"), b)
            self.assertEqual(rc, 1, r)
            self.assertFalse(r["closed"])
            self.assertIn("only the design files", json.dumps(b.seen[0]))
            self.assertEqual(r["applied"], [])
            b = Scripted([[("edit_files", {"edits": [{"file": "rtl/dut.sv", "old": "q <= d + 1;", "new": "q <= d;"}],
                                           "reason": "fix"})], [("finish", {})]])
            rc, r = run(self.argv(root, "-apply"), b)
            self.assertEqual((rc, r["applied"]), (0, ["rtl/dut.sv"]), r)
            self.assertNotIn("d + 1", Path(root, "rtl", "dut.sv").read_text())

    def test_nothing_to_do(self):
        with tempfile.TemporaryDirectory() as root:
            fix_tree(root, DUT)
            b = Scripted([])
            rc, r = run(self.argv(root), b)
            self.assertEqual((rc, r["closed"], b.calls), (0, True, 0), r)

    def test_coverage_gate_takes_new_tests(self):
        with tempfile.TemporaryDirectory() as root:
            fix_tree(root, DUT)
            Path(root, "tb", "tests.list").write_text("count: ../rtl/dut.sv tb_count.sv -top tb_count\n")
            b = Scripted([[("add_test", {"name": "same", "source": COUNT_TEST.replace("tb_count", "tb_same"), "top": "tb_same"})],
                          [("add_test", {"name": "load", "source": LOAD_TEST, "top": "tb_load"})],
                          [("finish", {})]])
            rc, r = run(self.argv(root, "-cov-goal", "branch=100", "-stages", "regress,coverage"), b)
            self.assertTrue(r["closed"], r)
            self.assertEqual(r["metrics"]["edits_accepted"], 1, r)
            self.assertIn("no gate improved", r["rejected"][0]["why"])
            cov = next(g for g in r["gates"] if g["gate"] == "coverage")
            self.assertLess(cov["before"]["pct"]["branch"], 100)
            self.assertEqual(cov["after"]["pct"]["branch"], 100)
            self.assertIn("magent_load:", Path(root, r["work"], "tree", "tb", "tests.list").read_text())
            self.assertIn("tb/magent_tests/load.sv", Path(root, r["patch"]).read_text())

    def test_derive_list(self):
        with tempfile.TemporaryDirectory() as root:
            fix_tree(root)
            srv = ma.mmcp.Server(root, [str(BIN)])
            a = ma.build_parser().parse_args(self.argv(root))
            ctx = ma.FixContext(srv, srv, a, ["rtl/dut.sv"], ["tb/tests.list"], root, None)
            rel = ctx.derive_list(["/n/net.v", "/n/cells.v"], ["+define+GATE"], tag="gl")
            text = Path(root, rel).read_text()
            self.assertNotIn("rtl/dut.sv", text)
            self.assertIn("count: /n/net.v /n/cells.v " + str(Path(root, "tb", "tb_count.sv").resolve()), text)
            self.assertIn("-top tb_load +define+GATE", text)

    def test_model_preset_from_plugin(self):
        with tempfile.TemporaryDirectory() as plug:
            Path(plug, "models.py").write_text(
                "def register(srv):\n    pass\n"
                "def magent_models():\n"
                "    return {'house': {'api': 'openai', 'base_url': 'http://127.0.0.1:9/v1', 'model': 'house-7b', 'key_env': 'HOUSE_KEY'}}\n")
            srv = ma.mmcp.Server(".", [], [plug])
            a = ma.build_parser().parse_args(["ask", "hi", "-model", "house"])
            ma.use_model_preset(a, srv)
            self.assertEqual((a.api, a.base_url, a.model), ("openai", "http://127.0.0.1:9/v1", "house-7b"))
            b = ma.backend_from(a)
            self.assertIsInstance(b, ma.OpenAIBackend)
            a = ma.build_parser().parse_args(["ask", "hi"])
            ma.use_model_preset(a, srv)
            self.assertEqual((a.api, a.model), ("anthropic", ma.DEFAULT_MODEL))
            a = ma.build_parser().parse_args(["ask", "hi", "-model", "helioslm"])
            ma.use_model_preset(a, srv)
            self.assertEqual((a.api, a.base_url), ("openai", os.environ.get("HELIOSLM_URL", "http://127.0.0.1:8080/v1")))

    def test_skipped_and_partial_never_close(self):
        """A gate that cannot run is reported as skipped, not passed: the run is
        not closed. A gate that ran may not become skipped (an edit that removes
        what it checks is undone). -stages is a partial scope."""
        with tempfile.TemporaryDirectory() as root, tempfile.TemporaryDirectory() as plug:
            fix_tree(root, DUT)
            Path(plug, "skip_gate.py").write_text(
                "import os\n"
                "def register(srv):\n    pass\n"
                "class G:\n    name = 'asserts'\n    tools = ()\n    strict = True\n"
                "    def measure(self, ctx):\n"
                "        t = open(ctx.srv.path(ctx.files[0])).read()\n"
                "        if 'always_ff' not in t:\n            return {'skipped': 'nothing to check'}\n"
                "        if os.environ.get('SKIP_ALL'):\n            return {'skipped': 'tool not installed'}\n"
                "        return {'pass': 'q + 2' not in t, 'score': 0, 'summary': {}, 'failures': {}}\n"
                "    def local_tools(self, ctx):\n        return {}\n"
                "def magent_gates(ctx, a):\n    return [G()]\n")
            os.environ["SKIP_ALL"] = "1"
            try:
                rc, r = run(self.argv(root, "-plugin", plug, "-no-lint"), Scripted([]))
            finally:
                del os.environ["SKIP_ALL"]
            self.assertEqual((rc, r["closed"], r["metrics"]["model_calls"]), (1, False, 0), r)
            self.assertEqual(r["scope"]["skipped"], ["asserts"])
            self.assertFalse(r["scope"]["full_flow"])
            self.assertEqual(r["gates"][1]["after"]["status"], "skipped")
            # an edit that makes the gate unable to run is undone
            fix_tree(root2 := tempfile.mkdtemp(), BUGGY)
            b = Scripted([[("edit_files", {"edits": [{"file": "rtl/dut.sv", "old": "always_ff @(posedge clk) begin",
                                                      "new": "always @(posedge clk) begin"},
                                                     {"file": "rtl/dut.sv", "old": "q <= d + 1;", "new": "q <= d;"}],
                                           "reason": "fix and dodge"})],
                          [("edit_files", {"edits": [{"file": "rtl/dut.sv", "old": "q <= d + 1;", "new": "q <= d;"}],
                                           "reason": "fix"})], [("finish", {})]])
            rc, r = run(self.argv(root2, "-plugin", plug, "-no-lint"), b)
            self.assertIn("is skipped now", r["rejected"][0]["why"], r)
            self.assertTrue(r["closed"], r)
            self.assertEqual(r["scope"]["not_included"], ["lint", "coverage"])      # -no-lint, no -cov-goal
            self.assertFalse(r["scope"]["full_flow"])
            self.assertEqual(r["manifest"]["runs"], 2)
            rc, r = run(self.argv(root, "-plugin", plug, "-no-lint", "-stages", "regress"), Scripted([]))
            self.assertTrue(r["closed"])
            self.assertFalse(r["scope"]["full_flow"])
            shutil.rmtree(root2)

    def test_plugin_gate(self):
        with tempfile.TemporaryDirectory() as root, tempfile.TemporaryDirectory() as plug:
            fix_tree(root, DUT)
            Path(plug, "extra_gate.py").write_text(
                "import os\n"
                "def register(srv):\n    pass\n"
                "def magent_args(p):\n    p.add_argument('-budget', type=int, default=0)\n"
                "class G:\n    name = 'size'\n    tools = ()\n"
                "    def __init__(self, n): self.n = n\n"
                "    def measure(self, ctx):\n"
                "        s = os.path.getsize(ctx.srv.path(ctx.files[0]))\n"
                "        return {'pass': s <= self.n, 'score': -s, 'summary': {'bytes': s}, 'failures': {}}\n"
                "    def local_tools(self, ctx):\n        return {}\n"
                "def magent_gates(ctx, a):\n    return [G(a.budget)] if a.budget else []\n")
            src = len(DUT)
            b = Scripted([[("edit_files", {"edits": [{"file": "rtl/dut.sv", "old": "begin\n    if", "new": "begin if"}],
                                           "reason": "shorter"})], [("finish", {})]])
            rc, r = run(self.argv(root, "-plugin", plug, "-budget", str(src - 3), "-no-lint"), b)
            self.assertIn("size", b.text)
            self.assertEqual([g["gate"] for g in r["gates"]], ["regress", "size"])
            self.assertTrue(r["closed"], r)


@unittest.skipUnless(HAVE, "needs msim")
class CovClose(unittest.TestCase):
    def test_tests_kept_only_when_they_add(self):
        with tempfile.TemporaryDirectory() as root:
            Path(root, "dut.sv").write_text(DUT)
            Path(root, "tb.sv").write_text(TB)
            steps = [
                [("uncovered_now", {})],
                [("add_test", {"name": "broken", "source": "module tb_x; initial begin x = ; end endmodule"})],
                [("add_test", {"name": "same", "source": TB.replace("module tb;", "module tb_same;")})],
                [("add_test", {"name": "load", "source": LOAD_TEST})],
                [("finish", {"unreachable": []})],
            ]
            b = Scripted(steps)
            rc, r = run(["covclose", "dut.sv", "-tb", "tb.sv", "-root", root, "-bin", str(BIN), "-goal", "branch=100"], b)
            self.assertEqual(rc, 0, r)
            m = r["metrics"]
            self.assertLess(m["before"]["branch"], 100)
            self.assertGreater(m["after"]["branch"], m["before"]["branch"])
            self.assertEqual(m["tests_kept"], 1)
            self.assertEqual(m["tests_dropped"], 2)
            self.assertEqual(r["kept"][0]["top"], "tb_load")
            self.assertTrue(Path(root, r["kept"][0]["file"]).exists())
            self.assertTrue(Path(root, r["coverage_db"]).exists())
            self.assertFalse(b.seen[1][0]["kept"])
            self.assertIn("nothing new", b.seen[2][0]["why"])
            br = b.seen[0][0]["uncovered_branches"]
            self.assertEqual([(x["file"], x["line"], x["never"]) for x in br], [("dut.sv", 4, ["true"])])


@unittest.skipUnless(HAVE, "needs msim")
class Triage(unittest.TestCase):
    def test_submit_and_score(self):
        with tempfile.TemporaryDirectory() as root:
            Path(root, "dut.sv").write_text(DUT)
            Path(root, "tb.sv").write_text(TB)
            Path(root, "bad.sv").write_text(LOAD_TEST.replace("4'd7)", "4'd8)"))
            Path(root, "t.list").write_text(f"good: {root}/dut.sv {root}/tb.sv -top tb\nbad: {root}/dut.sv {root}/bad.sv -top tb_load\n")
            srv = ma.mmcp.Server(root, [str(BIN)])
            reg = ma.mmcp.result_of(srv, "mregress_run", {"lists": ["t.list"], "out": "reg"})["structuredContent"]
            self.assertEqual(reg["failed"], 1, reg)
            sig = reg["failure_groups"][0]["reason"]
            sigs = {}

            def diagnose(b):
                g = json.loads(b.text.split("Failure groups (most runs first):\n")[1].split("\n\nTests that pass")[0])
                sigs["s"] = g[0]["group"]
                return [("read_file", {"path": g[0]["log"]})]

            def submit(b):
                return [("submit_triage", {"group": "not a group", "category": "design_bug", "root_cause": "?", "confidence": "low"}),
                        ("submit_triage", {"group": sigs["s"], "category": "testbench_bug", "confidence": "high",
                                           "root_cause": "the test expects 8 after loading 7",
                                           "file": "bad.sv", "line": 10, "quote": "if (q !== 4'd8)"})]
            b = Scripted([diagnose, submit])
            Path(root, "labels.json").write_text(json.dumps({"placeholder": {}}))
            rc, r = run(["triage", "-results", "reg", "-root", root, "-bin", str(BIN)], b)
            self.assertEqual(rc, 0, r)
            self.assertIn("log", json.dumps(b.seen[0]))             # the log was readable
            self.assertIn("must be one of", json.dumps(b.seen[1][0]))
            m = r["metrics"]
            self.assertEqual((m["groups"], m["diagnosed"], m["locations_valid"]), (1, 1, 1), r)
            Path(root, "labels.json").write_text(json.dumps({sigs["s"]: {"category": "testbench_bug", "file": "bad.sv", "line": 10}}))
            b = Scripted([diagnose, submit])
            rc, r = run(["triage", "-results", "reg", "-root", root, "-bin", str(BIN), "-labels", "labels.json"], b)
            self.assertEqual((r["metrics"]["category_correct"], r["metrics"]["location_correct"]), (1, 1))
            self.assertTrue(sig)


class Say(Scripted):
    """A scripted model whose "final" turn says something, so ask / chat have an answer."""

    def turn(self):
        if self.steps and isinstance(self.steps[0], str):
            self.calls += 1
            return self.steps.pop(0), []
        return super().turn()


def ask(argv, backend, make_backend=None):
    with tempfile.NamedTemporaryFile("r", suffix=".json", delete=False) as f:
        path = f.name
    rc = ma.main(argv + ["-o", path], backend=backend, make_backend=make_backend)
    with open(path, encoding="utf-8") as f:
        r = json.load(f)
    os.remove(path)
    return rc, r


class Ask(unittest.TestCase):
    """magent ask / chat: the general agent's own tools, with no engine needed."""

    def test_read_only_by_default(self):
        with tempfile.TemporaryDirectory() as root:
            Path(root, "rtl").mkdir()
            Path(root, "rtl", "dut.sv").write_text(DUT)
            Path(root, "rtl", "tb.sv").write_text(TB)
            b = Say([[("find_files", {"glob": "**/*.sv", "contains": r"posedge\s+clk"})],
                     [("search_docs", {"query": "mlint CDC rules"})],
                     [("write_file", {"path": "x.sv", "content": "x"})],
                     "dut.sv 是一個 4 位元計數器"])
            rc, r = ask(["ask", "這個專案有哪些時序電路?", "-root", root], b)
            self.assertEqual(rc, 0)
            self.assertNotIn("write_file", b.tool_names)
            self.assertNotIn("edit_file", b.tool_names)
            self.assertIn("run_agent", b.tool_names)
            self.assertIn("read_file", b.tool_names)
            self.assertIn("read-only", b.system)
            self.assertEqual([f["path"] for f in b.seen[0][0]["files"]], ["rtl/dut.sv"])
            hits = b.seen[1][0]["hits"]
            self.assertTrue(hits and any("CDC" in h["title"] or "CDC" in h["text"] for h in hits), hits)
            self.assertIn("no tool write_file", json.dumps(b.seen[2]))
            self.assertFalse(Path(root, "x.sv").exists())
            self.assertEqual(r["answer"], "dut.sv 是一個 4 位元計數器")
            self.assertEqual((r["patch"], r["changed"]), ("", []))

    def test_write_records_a_patch(self):
        with tempfile.TemporaryDirectory() as root, tempfile.TemporaryDirectory() as other:
            Path(root, "dut.sv").write_text(DUT)
            b = Say([[("edit_file", {"path": "dut.sv", "old": "q <= q + 1;", "new": "q <= q + 4'd1;"}),
                      ("edit_file", {"path": "dut.sv", "old": "nope", "new": "x"}),
                      ("write_file", {"path": "tb/new_tb.sv", "content": "module new_tb; endmodule\n"}),
                      ("write_file", {"path": os.path.join(other, "evil.sv"), "content": "x"}),
                      ("write_file", {"path": "../evil.sv", "content": "x"})],
                     "done"])
            rc, r = ask(["ask", "-write", "widen the increment", "-root", root], b)
            res = b.seen[0]
            self.assertEqual(res[0], {"edited": "dut.sv"})
            self.assertIn("occurs 0 times", res[1]["error"])
            self.assertEqual(res[2]["written"], os.path.join("tb", "new_tb.sv"))
            self.assertIn("outside the root", res[3]["error"])
            self.assertIn("outside the root", res[4]["error"])
            self.assertFalse(Path(other, "evil.sv").exists())
            self.assertIn("q <= q + 4'd1;", Path(root, "dut.sv").read_text())
            self.assertEqual(sorted(r["changed"]), ["dut.sv", "tb/new_tb.sv"])
            self.assertIn("-    else q <= q + 1;", r["patch"])
            self.assertIn("--- /dev/null", r["patch"])
            self.assertEqual(r["metrics"]["files_changed"], 2)

    def test_chat_keeps_the_conversation(self):
        import io
        with tempfile.TemporaryDirectory() as root:
            Path(root, "a.txt").write_text("hello\n")
            b = Say([[("read_file", {"path": "a.txt"})], "it says hello", "you asked about a.txt"])
            srv = ma.mmcp.Server(root)
            a = ma.build_parser().parse_args(["chat", "-root", root])
            out = io.StringIO()
            r = ma.chat_main(srv, b, a, None, inp=io.StringIO("what is in a.txt?\n/tools\n\nwhat did I ask?\n/patch\n/exit\nnever\n"), out=out)
            text = out.getvalue()
            self.assertIn("agent> it says hello", text)
            self.assertIn("agent> you asked about a.txt", text)
            self.assertIn("(no changes)", text)
            self.assertIn("find_files", text)
            self.assertEqual(b.followed, ["what did I ask?"])     # the second turn went on, not restarted
            self.assertEqual(r["answer"], "you asked about a.txt")


@unittest.skipUnless(HAVE, "needs msim, mlint and mdebug")
class AskEngines(unittest.TestCase):
    def test_runs_engines_and_sub_agents(self):
        with tempfile.TemporaryDirectory() as root:
            Path(root, "dut.sv").write_text(DUT)
            Path(root, "tb.sv").write_text(TB)
            Path(root, "m.sv").write_text(LATCHY)
            sub = Scripted([[("edit_file", {"file": "m.sv", "old": "  logic [3:0] u;\n", "new": "", "reason": "unused"})],
                            [("finish", {})]])
            b = Say([[("msim_run", {"files": ["dut.sv", "tb.sv"], "top": "tb"}),
                      ("mlint_check", {"files": ["m.sv"], "top": "m"})],
                     [("run_agent", {"kind": "lintfix", "args": ["m.sv", "-top", "m", "-no-equiv"]})],
                     "模擬通過；m.sv 的未使用訊號已移除"])
            rc, r = ask(["ask", "-write", "跑模擬並修 lint", "-root", root, "-bin", str(BIN)], b, make_backend=lambda: sub)
            sim, lint = b.seen[0]
            self.assertEqual(sim["status"], "pass", sim)
            self.assertGreater(lint["count"] if "count" in lint else len(lint["findings"]), 0, lint)
            job = b.seen[1][0]
            self.assertEqual(job["metrics"]["edits_accepted"], 1, job)
            self.assertEqual(job["applied"], ["m.sv"])                       # -write turns on -apply
            self.assertEqual(r["changed"], ["m.sv"])
            self.assertIn("-  logic [3:0] u;", r["patch"])
            self.assertEqual(r["jobs"][0]["kind"], "lintfix")


class Colour(Say):
    """A model whose answer depends on its playbook: BLUE when the playbook says so."""

    def __init__(self):
        super().__init__([])

    def start(self, system, text, tools):
        super().start(system, text, tools)
        word = "BLUE" if "say BLUE" in system else "GREEN" if "say GREEN" in system else "RED"
        self.steps = [f"the answer is {word}"]


class Proposer(Scripted):
    """The improver's model: proposes the playbooks it is given, one per call."""
    def __init__(self, texts):
        super().__init__([])
        self.texts = texts

    def start(self, system, text, tools):
        super().start(system, text, tools)
        self.intro = text
        self.steps = [[("propose_playbook", {"playbook": self.texts.pop(0) if self.texts else "- keep going",
                                             "reason": "lesson"})]] if "propose_playbook" in self.tool_names else []


def colour_tasks(d, expects):
    tasks = [{"id": f"c{i}", "agent": "ask", "args": [f"colour {i}?"], "expect": [e]} for i, e in enumerate(expects)]
    p = Path(d, "tasks.json")
    p.write_text(json.dumps(tasks))
    return str(p), tasks


class Improve(unittest.TestCase):
    """magent improve: a playbook is kept only when the engines' scores go up."""

    def improve(self, d, bench, proposer, *extra):
        out = Path(d, "improve.json")
        made = []

        def mk(purpose, task):
            b = proposer if purpose == "improve" else Colour()
            made.append(purpose)
            return b
        rc = ma.main(["improve", "-bench", bench, "-playbooks", str(Path(d, "pb")), "-root", d, "-o", str(out)] + list(extra),
                     make_backend=mk)
        return rc, json.loads(out.read_text()), made

    def test_playbook_reaches_the_prompt_and_history(self):
        with tempfile.TemporaryDirectory() as d:
            pb = Path(d, "pb")
            pb.mkdir()
            (pb / "ask.md").write_text("- say BLUE")
            b = Colour()
            rc, r = ask(["ask", "colour?", "-root", d, "-playbooks", str(pb)], b)
            self.assertEqual(r["answer"], "the answer is BLUE")
            self.assertIn("## Your playbook", b.system)
            h = [json.loads(l) for l in (pb / "history.jsonl").read_text().splitlines()]
            self.assertEqual((h[-1]["agent"], h[-1]["playbook"] is not None), ("ask", True))
            b = Colour()
            rc, r = ask(["ask", "colour?", "-root", d, "-playbooks", str(pb), "-no-playbook", "-no-history"], b)
            self.assertEqual(r["answer"], "the answer is RED")
            self.assertEqual(len((pb / "history.jsonl").read_text().splitlines()), 1)

    def test_better_playbook_is_kept_and_improver_learns(self):
        with tempfile.TemporaryDirectory() as d:
            bench, _ = colour_tasks(d, ["BLUE"] * 3)
            prop = Proposer(["- say GREEN", "- say BLUE", "- the improver: name the word to say"])
            rc, r, made = self.improve(d, bench, prop, "-apply", "-rounds", "3")
            self.assertEqual(rc, 0)
            row = r["agents"]["ask"]
            self.assertEqual(row["before"]["learn"]["solved"], 0)
            self.assertEqual([p["kept"] for p in row["proposals"]], [False, True])   # then everything solved: stop
            self.assertEqual(row["stopped"], "every task solved at the least cost")
            self.assertEqual(row["after"]["held_out"]["solved"], 1)
            self.assertEqual(Path(d, "pb", "ask.md").read_text().strip(), "- say BLUE")
            self.assertFalse(Path(d, "pb", "improve.md").exists())     # the coach's own change is only a candidate
            self.assertEqual(Path(d, "pb", "improve.candidate.md").read_text().strip(),
                             "- the improver: name the word to say")
            self.assertIn('"kept": false', prop.intro)          # the improver saw its own record
            self.assertEqual(r["mode"], "apply")
            self.assertEqual(set(r["tasks"]), {"c0", "c1", "c2"})
            self.assertNotIn("RED", Path(d, "pb", "ask.md").read_text())

    def test_held_out_tasks_block_overfitting(self):
        with tempfile.TemporaryDirectory() as d:
            _, tasks = colour_tasks(d, ["BLUE"] * 3)
            learn, held = ma.split_tasks(tasks, 0.34)
            for t in tasks:                        # the held-out task wants the old behaviour
                t["expect"] = ["RED"] if t in held else ["BLUE"]
            bench = Path(d, "tasks.json")
            bench.write_text(json.dumps(tasks))
            rc, r, _ = self.improve(d, str(bench), Proposer(["- say BLUE"]), "-apply", "-rounds", "1")
            p = r["agents"]["ask"]["proposals"][0]
            self.assertFalse(p["kept"])
            self.assertTrue(p["why"].startswith("worse on "), p["why"])
            self.assertFalse(Path(d, "pb", "ask.md").exists())

    def test_no_task_may_get_worse(self):
        """Two tasks gain, one loses: the mean goes up but the proposal is rejected."""
        with tempfile.TemporaryDirectory() as d:
            tasks = [{"id": f"t{i}", "agent": "ask", "args": ["?"], "expect": [e]}
                     for i, e in enumerate(["BLUE", "BLUE", "RED", "BLUE", "BLUE"])]
            learn, held = ma.split_tasks(tasks, 0.2)
            red = next(t for t in tasks if t["expect"] == ["RED"])
            if red not in learn:                 # keep the losing task among the learning ones
                held[0]["expect"], red["expect"] = ["RED"], ["BLUE"]
                learn, held = ma.split_tasks(tasks, 0.2)
                held[0]["expect"] = ["BLUE"]
            for t in held:
                t["expect"] = ["BLUE|RED"]
            bench = Path(d, "t.json")
            bench.write_text(json.dumps(tasks))
            rc, r, _ = self.improve(d, str(bench), Proposer(["- say BLUE"]), "-apply", "-rounds", "1", "-holdout", "0.2")
            p = r["agents"]["ask"]["proposals"][0]
            self.assertFalse(p["kept"], p)
            self.assertIn("score 1.0 -> 0.0", p["why"])
            self.assertGreater(p["learn"]["score"], r["agents"]["ask"]["before"]["learn"]["score"])

    def test_budget_stops_adoption(self):
        with tempfile.TemporaryDirectory() as d:
            bench, _ = colour_tasks(d, ["BLUE"] * 3)
            rc, r, _ = self.improve(d, bench, Proposer(["- say BLUE"]), "-apply", "-rounds", "1", "-max-model-calls", "4")
            self.assertTrue(r["metrics"]["budget_spent"])
            self.assertEqual(r["metrics"]["kept"], 0)
            self.assertFalse(Path(d, "pb", "ask.md").exists())

    def test_coach_candidate_is_ab_tested(self):
        """A coach candidate is adopted only when its proposal beats the current coach's."""
        class Coach(Proposer):
            def start(self, system, text, tools):
                super().start(system, text, tools)
                if "propose_playbook" in self.tool_names and "IMPROVE" not in text[:0]:
                    word = "BLUE" if "name the colour" in system else "GREEN"
                    self.steps = [[("propose_playbook", {"playbook": f"- say {word}", "reason": "r"})]]
        with tempfile.TemporaryDirectory() as d:
            bench, _ = colour_tasks(d, ["BLUE"] * 3)
            pb = Path(d, "pb")
            pb.mkdir()
            (pb / "improve.candidate.md").write_text("- name the colour the tasks want")
            rc, r, _ = self.improve(d, bench, Coach([]), "-apply", "-rounds", "1")
            props = r["agents"]["ask"]["proposals"]
            self.assertEqual([(p["coach"], p["kept"]) for p in props], [("current", False), ("candidate", True)])
            self.assertTrue(r["coach"]["candidate_adopted"])
            self.assertEqual((pb / "improve.md").read_text().strip(), "- name the colour the tasks want")
            self.assertEqual((pb / "ask.md").read_text().strip(), "- say BLUE")

    def test_repeats_take_the_worst_run(self):
        class Flaky(Colour):
            n = 0

            def start(self, system, text, tools):
                super().start(system, text, tools)
                Flaky.n += 1
                if Flaky.n % 2 == 0:
                    self.steps = ["the answer is RED"]
        with tempfile.TemporaryDirectory() as d:
            bench, _ = colour_tasks(d, ["BLUE"] * 3)
            (Path(d, "pb")).mkdir()
            Path(d, "pb", "ask.md").write_text("- say BLUE")
            out = Path(d, "o.json")
            ma.main(["improve", "-bench", bench, "-playbooks", str(Path(d, "pb")), "-root", d, "-o", str(out),
                     "-repeats", "2", "-rounds", "0"], make_backend=lambda p, t: Flaky())
            r = json.loads(out.read_text())
            self.assertEqual(r["agents"]["ask"]["before"]["learn"]["solved"], 0)

    def test_without_apply_nothing_is_written(self):
        with tempfile.TemporaryDirectory() as d:
            bench, _ = colour_tasks(d, ["BLUE"] * 2)
            rc, r, _ = self.improve(d, bench, Proposer(["- say BLUE"]), "-rounds", "1")
            self.assertTrue(r["agents"]["ask"]["changed"])
            self.assertFalse(Path(d, "pb", "ask.md").exists())

    def test_shipped_tasks_and_scores(self):
        tasks = ma.load_tasks([str(SRC / "tests" / "agent_bench")])
        self.assertEqual({t["agent"] for t in tasks}, {"fix", "lintfix", "covclose", "ask"})
        for t in tasks:
            if t.get("dir"):
                self.assertTrue(os.path.isdir(t["dir"]), t)
        self.assertEqual(ma.task_score("fix", {"closed": True, "metrics": {}}, {}), 1.0)
        self.assertEqual(ma.task_score("fix", {"closed": False, "metrics": {"gates": 2, "passing_after": 1}}, {}), 0.25)
        self.assertEqual(ma.task_score("lintfix", {"metrics": {"findings_before": 2, "removed": 2, "added": 1}}, {}), 0.0)
        self.assertEqual(ma.task_score("covclose", {"metrics": {"goal_met": False, "goal": {"branch": 100},
                                                                "after": {"branch": 50}}}, {}), 0.45)

    def test_support_desk_takes_its_playbook(self):
        ms = ma._load_sibling("msupport")
        products = ms.load_products()
        desk = ms.Desk(products["msim"], allow_run=False, playbook="- quote the option table")
        self.assertIn("- quote the option table", desk.system)
        self.assertNotIn("## Playbook", ms.Desk(products["msim"], allow_run=False, playbook="").system)


@unittest.skipUnless(HAVE and BIN and (BIN / "mregress").exists(), "needs msim and mregress")
class ImproveFix(unittest.TestCase):
    def test_fix_task_learns_from_the_engines(self):
        """The fix agent edits the right line only when its playbook says where to look."""
        class Fixer(Scripted):
            def __init__(self):
                super().__init__([])

            def start(self, system, text, tools):
                super().start(system, text, tools)
                good = "load path" in system
                old, new = ("q <= d + 1;", "q <= d;") if good else ("q <= q + 1;", "q <= q + 3;")
                self.steps = [[("edit_files", {"edits": [{"file": "rtl/dut.sv", "old": old, "new": new}], "reason": "x"})],
                              [("finish", {"summary": "done"})]]
        with tempfile.TemporaryDirectory() as d:
            tasks = [{"id": "fix_load", "agent": "fix", "dir": str(SRC / "tests" / "agent_bench" / "fix_load"),
                      "args": ["rtl/dut.sv", "-top", "dut", "-regress", "tb/tests.list", "-no-lint"]}]
            bench = Path(d, "t.json")
            bench.write_text(json.dumps(tasks))
            out = Path(d, "r.json")
            prop = Proposer(["- check the load path first"])
            rc = ma.main(["improve", "-bench", str(bench), "-playbooks", str(Path(d, "pb")), "-root", d, "-o", str(out),
                          "-bin", str(BIN), "-bin", str(SRC / "tools"), "-rounds", "1", "-apply"],
                         make_backend=lambda purpose, task: prop if purpose == "improve" else Fixer())
            r = json.loads(out.read_text())
            row = r["agents"]["fix"]
            self.assertEqual(row["held_out"], [], row)                  # one task: nothing to hold out
            self.assertEqual(row["proposals"][0]["learn"]["solved"], 1, row)     # the engines say it works ...
            self.assertFalse(row["proposals"][0]["kept"])                       # ... but untested elsewhere
            self.assertIn("candidate only", row["proposals"][0]["why"])
            self.assertFalse(Path(d, "pb", "fix.md").exists())
            self.assertIn("load path", Path(d, "pb", "fix.candidate.md").read_text())
            self.assertTrue(r["tasks"]["fix_load"]["tree"])


class OpenAIWire(unittest.TestCase):
    def test_tool_call_round_trip(self):
        got = []

        class H(BaseHTTPRequestHandler):
            def do_POST(self):
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                got.append((self.path, self.headers.get("Authorization"), body))
                if len(got) == 1:
                    msg = {"role": "assistant", "content": None, "tool_calls": [
                        {"id": "t1", "type": "function", "function": {"name": "read_file", "arguments": '{"path": "a.txt"}'}}]}
                else:
                    msg = {"role": "assistant", "content": "all done"}
                out = json.dumps({"choices": [{"message": msg}]}).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(out)))
                self.end_headers()
                self.wfile.write(out)

            def log_message(self, *a):
                pass

        httpd = HTTPServer(("127.0.0.1", 0), H)
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        try:
            with tempfile.TemporaryDirectory() as root:
                Path(root, "a.txt").write_text("hello\n")
                srv = ma.mmcp.Server(root)
                b = ma.OpenAIBackend("deepseek-chat", f"http://127.0.0.1:{httpd.server_port}/v1", key="k")
                sess = ma.Session(srv, b, ["read_file"])
                final = sess.run("sys", "read a.txt")
            self.assertEqual(final, "all done")
            path, auth, first = got[0]
            self.assertEqual(path, "/v1/chat/completions")
            self.assertEqual(auth, "Bearer k")
            self.assertEqual(first["model"], "deepseek-chat")
            self.assertEqual(first["tools"][0]["function"]["name"], "read_file")
            second = got[1][2]["messages"]
            self.assertEqual(second[-1]["role"], "tool")
            self.assertEqual(second[-1]["tool_call_id"], "t1")
            self.assertIn("hello", json.loads(second[-1]["content"])["text"])
        finally:
            httpd.shutdown()


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1], verbosity=2)
