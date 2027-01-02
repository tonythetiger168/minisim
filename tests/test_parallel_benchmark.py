"""Harness tests only, not simulator or performance evidence."""
import importlib.util
import subprocess
import unittest
from pathlib import Path
from unittest.mock import patch
spec=importlib.util.spec_from_file_location("bench_parallel",Path(__file__).resolve().parents[1]/"tools/bench_parallel.py")
b=importlib.util.module_from_spec(spec); spec.loader.exec_module(b)

class BenchmarkTest(unittest.TestCase):
    def test_grid(self):
        def simulated(*args,**kw):
            return subprocess.CompletedProcess(args[0],0,"round 0: 0123\n","")
        with patch.object(b.subprocess,"run",side_effect=simulated) as p:
            rows=b.run("msim",["test.sv"],"tb",[1,2],3,10,r"^round")
        self.assertEqual(len(rows),3)
        self.assertEqual(p.call_count,12)
        self.assertEqual(len({r["trace_sha256"] for r in rows}),1)
        self.assertFalse(rows[-1]["work_stealing"])
        self.assertIn("MSIM_NOSTEAL",p.call_args.kwargs["env"])
    def test_missing_trace_fails(self):
        with patch.object(b.subprocess,"run",return_value=subprocess.CompletedProcess([],0,"","")):
            with self.assertRaisesRegex(RuntimeError,"no trace"):
                b.measure("msim",["a"],"top",1,3,10,"^round")
    def test_divergence_fails(self):
        def simulated(cmd,**kw):
            return subprocess.CompletedProcess(cmd,0,"round 0: "+cmd[-1],"")
        with patch.object(b.subprocess,"run",side_effect=simulated):
            with self.assertRaisesRegex(RuntimeError,"single-thread"):
                b.run("msim",["a"],"top",[1,2],3,10,"^round")
    def test_invalid_grid(self):
        with self.assertRaises(ValueError): b.run("msim",["a"],"top",[2],3,10,"^round")

if __name__=="__main__": unittest.main()
