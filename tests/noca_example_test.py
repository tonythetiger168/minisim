#!/usr/bin/env python3
"""Checks examples/noca: the registry entry starts a working mmcp, setup.sh
registers what servers.yaml shows, and gui_smoke.py skips cleanly without a
browser service. With `noca` on PATH it also runs `noca mcp check`, and with
GUI_SMOKE_URL set (and msim/mdebug built) it runs the GUI smoke test.

usage: noca_example_test.py <source dir> [<bin dir>]
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

SRC = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
BIN = sys.argv[2] if len(sys.argv) > 2 else ""
EX = os.path.join(SRC, "examples", "noca")
MMCP = os.path.join(SRC, "tools", "mmcp.py")


def registry(path):
    """The one server entry of servers.yaml: command, args, cwd, summary."""
    text = open(path).read()
    cmd = re.search(r"^\s+command:\s*(\S+)", text, re.M).group(1)
    args = json.loads(re.search(r"^\s+args:\s*(\[.*\])", text, re.M).group(1))
    cwd = re.search(r"^\s+cwd:\s*(\S+)", text, re.M).group(1)
    where = re.search(r"^\s+execution_host:\s*(\S+)", text, re.M).group(1)
    summ = re.search(r"summary: >-\n((?:\s{6}.*\n)+)", text).group(1)
    return cmd, args, cwd, where, " ".join(summ.split())


def mcp_session(argv, cwd, requests):
    p = subprocess.run(argv, cwd=cwd, input="".join(json.dumps(r) + "\n" for r in requests),
                       capture_output=True, text=True, timeout=60)
    return [json.loads(l) for l in p.stdout.splitlines() if l.strip()]


class Example(unittest.TestCase):
    def test_registry_entry_starts_mmcp(self):
        cmd, args, cwd, where, summary = registry(os.path.join(EX, "servers.yaml"))
        self.assertEqual((cmd, where, cwd), ("mmcp", "agent", "/work"))
        self.assertLessEqual(len(summary), 600)          # the client's limit on a summary
        self.assertEqual(args[:2], ["-root", "/work"])
        with tempfile.TemporaryDirectory() as root:
            argv = [sys.executable, MMCP] + [root if a == "/work" else a for a in args]
            if BIN:
                argv += ["-bin", BIN]
            out = mcp_session(argv, root, [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize",
                 "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                            "clientInfo": {"name": "test", "version": "0"}}},
                {"jsonrpc": "2.0", "method": "notifications/initialized"},
                {"jsonrpc": "2.0", "id": 2, "method": "tools/list"}])
        self.assertEqual(out[0]["result"]["serverInfo"]["name"], "minisim")
        names = [t["name"] for t in out[1]["result"]["tools"]]
        self.assertIn("mregress_run", names)
        if BIN:                      # the engine tools are offered when their programs are found
            task = open(os.path.join(EX, "task.md")).read()
            for t in ("msim_run", "mlint_check", "mcov_report", "mdebug_query"):
                self.assertIn(t, names)
                self.assertIn(t, task)

    def test_setup_registers_the_same_entry(self):
        with tempfile.TemporaryDirectory() as d:
            log = os.path.join(d, "calls")
            fake = os.path.join(d, "client")
            with open(fake, "w") as f:
                f.write('#!/bin/sh\nfor a in "$@"; do printf "%%s\\n" "$a"; done >> %s\n'
                        'echo ---- >> %s\n' % (log, log))
            os.chmod(fake, 0o755)
            env = dict(os.environ, CLIENT=fake, REGISTRY=os.path.join(d, "r.yaml"))
            r = subprocess.run(["sh", os.path.join(EX, "setup.sh")], env=env,
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            calls = [c.strip().split("\n") for c in open(log).read().split("----") if c.strip()]
            self.assertEqual(len(calls), 1)
            a = calls[0]
            self.assertEqual(a[:2], ["mcp", "add"])
            self.assertEqual(a[2], "minisim")
            self.assertEqual(a[a.index("--command") + 1], "mmcp")
            self.assertEqual(a[a.index("--execution-host") + 1], "agent")
            self.assertEqual(a[a.index("--cwd") + 1], "/work")
            self.assertEqual(a[a.index("--registry") + 1], os.path.join(d, "r.yaml"))
            self.assertEqual(a[a.index("--") + 1:], ["-root", "/work"])
            self.assertLessEqual(len(a[a.index("--summary") + 1]), 600)

            open(log, "w").close()
            proj = os.path.join(d, "my proj")
            os.mkdir(proj)
            shim = os.path.join(d, "bin")                # mmcp as installed: a program named mmcp
            os.mkdir(shim)
            os.symlink(MMCP, os.path.join(shim, "mmcp"))
            r = subprocess.run(["sh", os.path.join(EX, "setup.sh"), "host", proj],
                               env=dict(env, PATH=shim + os.pathsep + env["PATH"]),
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            calls = [c.strip().split("\n") for c in open(log).read().split("----") if c.strip()]
            self.assertEqual([c[:2] for c in calls], [["mcp", "add"], ["mcp", "check"]])
            a = calls[0]
            self.assertEqual(a[a.index("--execution-host") + 1], "host")
            self.assertTrue(os.path.isabs(a[a.index("--command") + 1]))
            self.assertEqual(a[a.index("--cwd") + 1], proj)          # a path with a space stays one argument
            self.assertEqual(a[a.index("--") + 1:], ["-root", proj])

    def test_dockerfile_installs_released_package(self):
        text = open(os.path.join(EX, "Dockerfile")).read()
        self.assertRegex(text, r"(?m)^ARG BASE$")
        self.assertNotRegex(text, r"(?m)^ARG BASE=")              # no image named by default
        self.assertIn("releases/download/v${MINISIM_VERSION}/minisim_${MINISIM_VERSION}_amd64.deb", text)
        self.assertRegex(text, r"(?m)^USER 10001$")               # back to the agent user
        self.assertIn("mmcp -list", text)

    def test_gui_smoke_skips_without_browser_service(self):
        env = {k: v for k, v in os.environ.items()
               if k not in ("GUI_SMOKE_URL", "NOCA_SERVICE_AUTH_TOKEN_FILE")}
        r = subprocess.run([sys.executable, os.path.join(EX, "gui_smoke.py")], env=env,
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 77, r.stdout + r.stderr)
        self.assertIn("SKIP", r.stdout)

    @unittest.skipUnless(shutil.which("noca"), "noca not installed")
    def test_noca_mcp_check(self):
        with tempfile.TemporaryDirectory() as d:
            shim = os.path.join(d, "mmcp")
            os.symlink(MMCP, shim)
            reg = os.path.join(d, "servers.yaml")
            subprocess.run(["noca", "mcp", "add", "minisim", "--registry", reg, "--command", shim,
                            "--execution-host", "host", "--cwd", d, "--summary", "minisim tools",
                            "--", "-root", d], check=True, capture_output=True, text=True)
            r = subprocess.run(["noca", "mcp", "check", "minisim", "--registry", reg, "-o", "json"],
                               capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertRegex(r.stdout, r'"tool_count":\s*1[1-9]')

    @unittest.skipUnless(os.environ.get("GUI_SMOKE_URL") and BIN, "no browser service or no built msim")
    def test_gui_smoke(self):
        r = subprocess.run([sys.executable, os.path.join(EX, "gui_smoke.py"), "-bin", BIN],
                           capture_output=True, text=True, timeout=600)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main(argv=sys.argv[:1], verbosity=1)
