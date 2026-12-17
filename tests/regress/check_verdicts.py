"""Exercise mregress with synthetic process output, not an HDL simulation."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

MR = Path(__file__).resolve().parents[2] / "tools" / "mregress.py"
if len(sys.argv) == 2:  # allow a before/after check against another checkout
    MR = Path(sys.argv[1]).resolve()
REPORT = "UVM_ERROR tb.sv(20) @ 5: uvm_test_top [CMP] mismatch"
CUTOFF = "msim: stopped by -maxtime at time 25ns with events still pending"
EXPECT = {
    "clean_zero": "pass",
    "nonzero_total": "fail",
    "unhandled_report": "fail",
    "fatal_report": "fail",
    "cutoff": "fail",
    "golden_cutoff": "fail",
    "expected_cutoff": "pass",
    "expected_report": "pass",
    "ordinary_text": "pass",
    "tb_error": "fail",      # a self-checking testbench's own lines (issue #862)
    "tb_failed": "fail",
}
with tempfile.TemporaryDirectory(prefix="mregress-verdict-") as tmp:
    d = Path(tmp)
    stub = d / "sim"
    stub.write_text("#!" + sys.executable + "\n" +
                    "import sys\n"
                    "c = next(x.split('=', 1)[1] for x in sys.argv if x.startswith('+CASE='))\n"
                    + f"report = {REPORT!r}\ncutoff = {CUTOFF!r}\n" +
                    "if c == 'clean_zero': print('  UVM_ERROR : 000\\nUVM_FATAL : 0')\n"
                    "if c == 'nonzero_total': print('  UVM_ERROR : 002')\n"
                    "if c in ('unhandled_report', 'expected_report'): print(report)\n"
                    "if c == 'fatal_report': print(report.replace('UVM_ERROR', 'UVM_FATAL'), file=sys.stderr)\n"
                    "if c in ('cutoff', 'golden_cutoff', 'expected_cutoff'): print(cutoff, file=sys.stderr)\n"
                    "if c == 'golden_cutoff': print('done')\n"
                    "if c == 'ordinary_text': print('UVM_ERROR is a label, not a report')\n"
                    "if c == 'tb_error': print('ERROR: data mismatch @100')\n"
                    "if c == 'tb_failed': print('*** TEST FAILED: 1 errors ***')\n"
                    "sys.exit(4 if c == 'expected_cutoff' else 0)\n", encoding="utf-8")
    stub.chmod(0o755)
    (d / "message.sv").write_text("//> " + REPORT + "\n", encoding="utf-8")
    (d / "done.sv").write_text("//> done\n", encoding="utf-8")
    cases = {
        "golden_cutoff": " done.sv @expect=inline",
        "expected_cutoff": " @exit=4",
        "expected_report": " message.sv @expect=inline",
    }
    plan = d / "verdict.list"
    plan.write_text("".join(f"{case}: +CASE={case}{cases.get(case, '')}\n" for case in EXPECT), encoding="utf-8")
    for lane, flags in [("plain", []), ("compile-arguments", ["-compile"])]:
        outdir = d / lane
        p = subprocess.run([sys.executable, str(MR), str(plan), "-exe", str(stub),
                            "-seed", "7", "-j", "1", "-o", str(outdir), *flags], capture_output=True, text=True)
        assert p.returncode == 1, p.stdout + p.stderr
        runs = json.loads((outdir / "results.json").read_text(encoding="utf-8"))["runs"]
        actual = {x["test"]: x["status"] for x in runs}
        assert actual == EXPECT, f"{lane}: {actual} != {EXPECT}"
        assert {x["seed"] for x in runs} == {7}, runs
        assert "-maxtime" in next(x["reason"] for x in runs if x["test"] == "golden_cutoff"), runs
        assert ET.parse(outdir / "junit.xml").getroot().attrib["failures"] == "7"
        print(f"{lane}: {len(runs)} matched verdicts, seed=7, 0 skipped (synthetic simulator)")
