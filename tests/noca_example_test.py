#!/usr/bin/env python3
"""Checks examples/noca: the registry entry starts a working mmcp, setup.sh
registers what servers.yaml shows, and gui_smoke.py skips cleanly without a
browser service. With `noca` on PATH it also runs `noca mcp check`, and with
GUI_SMOKE_URL set (and msim/mdebug built) it runs the GUI smoke test.

usage: noca_example_test.py <source dir> [<bin dir>]
"""
import http.server
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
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


def closed_port():
    with socket.socket() as so:
        so.bind(("127.0.0.1", 0))
        return so.getsockname()[1]


def alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    try:                                 # a zombie is not running
        with open("/proc/%d/stat" % pid) as f:
            return f.read().split(") ", 1)[1][0] != "Z"
    except OSError:
        return True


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

    def setup_env(self, d):
        """A fake client (a path with a space) that records its argv as JSON and
        does nothing else, and an mmcp on PATH, as installed."""
        bindir = os.path.join(d, "fake bin")
        os.mkdir(bindir)
        log = os.path.join(d, "calls.jsonl")
        fake = os.path.join(bindir, "client")
        with open(fake, "w") as f:
            f.write("#!%s\nimport json, os, sys\n"
                    "open(%r, 'a').write(json.dumps(sys.argv[1:]) + '\\n')\n"
                    "sys.exit(int(os.environ.get('FAKE_CHECK_RC', '0')) if sys.argv[2:3] == ['check'] else 0)\n"
                    % (sys.executable, log))
        os.chmod(fake, 0o755)
        os.symlink(MMCP, os.path.join(bindir, "mmcp"))
        env = {k: v for k, v in os.environ.items() if k not in ("REGISTRY", "FAKE_CHECK_RC")}
        env.update(CLIENT=fake, PATH=bindir + os.pathsep + env.get("PATH", "/usr/bin:/bin"))
        return env, log, bindir

    def run_setup(self, env, *args):
        return subprocess.run(["sh", os.path.join(EX, "setup.sh")] + list(args), env=env,
                              capture_output=True, text=True, timeout=60)

    @staticmethod
    def calls(log):
        if not os.path.exists(log):
            return []
        with open(log) as f:
            return [json.loads(l) for l in f]

    def test_setup_agent_registers_the_registry_entry(self):
        cmd, args, cwd, where, _ = registry(os.path.join(EX, "servers.yaml"))
        with tempfile.TemporaryDirectory() as d:
            env, log, _ = self.setup_env(d)
            r = self.run_setup(env)
            self.assertEqual(r.returncode, 0, r.stderr)
            [a] = self.calls(log)                      # add only: no check in the sandbox case
            summary = a[a.index("--summary") + 1]
            self.assertLessEqual(len(summary), 600)
            self.assertEqual(a, ["mcp", "add", "minisim", "--command", cmd, "--execution-host", where,
                                 "--cwd", cwd, "--summary", summary, "--"] + args)

    def test_setup_host_passes_values_unchanged(self):
        with tempfile.TemporaryDirectory() as d:
            env, log, bindir = self.setup_env(d)
            # Spaces, quotes, $, ;, backquotes, a glob and a command substitution: each must
            # arrive as the same single argument, and none may run.
            odd = os.path.join(d, "my proj 'a' \"b\" $HOME ; `touch BQ` $(touch SUB) *")
            os.mkdir(odd)
            reg = os.path.join(d, "reg $(touch REG) 'x'.yaml")
            env["REGISTRY"] = reg
            r = self.run_setup(env, "host", odd)
            self.assertEqual(r.returncode, 0, r.stderr)
            add, check = self.calls(log)
            self.assertEqual(add[:3], ["mcp", "add", "minisim"])
            self.assertEqual(add[add.index("--registry") + 1], reg)
            self.assertEqual(add[add.index("--command") + 1], os.path.join(bindir, "mmcp"))
            self.assertEqual(add[add.index("--execution-host") + 1], "host")
            self.assertEqual(add[add.index("--cwd") + 1], odd)
            self.assertEqual(add[add.index("--") + 1:], ["-root", odd])
            self.assertEqual(check, ["mcp", "check", "minisim", "--registry", reg])
            for side in ("BQ", "SUB", "REG"):          # nothing was run as a command
                for where in (d, odd, EX, os.getcwd()):
                    self.assertFalse(os.path.exists(os.path.join(where, side)), side)

    def test_setup_rejects_bad_where_and_reports_failures(self):
        with tempfile.TemporaryDirectory() as d:
            env, log, bindir = self.setup_env(d)
            r = self.run_setup(env, "sandbox")
            self.assertEqual(r.returncode, 2)
            self.assertIn("usage", r.stderr)
            self.assertEqual(self.calls(log), [])      # the client is not run

            r = self.run_setup(dict(env, FAKE_CHECK_RC="3"), "host", d)
            self.assertNotEqual(r.returncode, 0)      # a failed check fails setup
            self.assertEqual([c[:2] for c in self.calls(log)], [["mcp", "add"], ["mcp", "check"]])

            os.remove(os.path.join(bindir, "mmcp"))   # host without mmcp on PATH
            open(log, "w").close()
            r = self.run_setup(dict(env, PATH=bindir + os.pathsep + "/usr/bin:/bin"), "host", d)
            if shutil.which("mmcp", path="/usr/bin:/bin") is None:
                self.assertEqual(r.returncode, 1)
                self.assertIn("mmcp is not on PATH", r.stderr)
                self.assertEqual(self.calls(log), [])

            r = self.run_setup(env, "host", os.path.join(d, "missing"))
            self.assertNotEqual(r.returncode, 0)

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

    def fake_tools(self, d, mdebug_body):
        """msim that writes run.fst, and an mdebug with the given shell body."""
        b = os.path.join(d, "bin")
        os.mkdir(b)
        with open(os.path.join(b, "msim"), "w") as f:
            f.write("#!/bin/sh\n: > run.fst\n")
        with open(os.path.join(b, "mdebug"), "w") as f:
            f.write("#!/bin/sh\necho $$ > %s\n%s\n" % (os.path.join(d, "mdebug.pid"), mdebug_body))
        for n in ("msim", "mdebug"):
            os.chmod(os.path.join(b, n), 0o755)
        tok = os.path.join(d, "token")
        with open(tok, "w") as f:
            f.write("t\n")
        return b, tok

    def gui_fail(self, mdebug_body, timeout="2", stub=True):
        """Run gui_smoke.py with fake msim/mdebug against a local stub browser
        service (plain HTTP, records every request) or, with stub=False, a
        closed port. Returns (report, requests the stub received)."""
        seen = []

        class Stub(http.server.BaseHTTPRequestHandler):
            def do_POST(self):
                seen.append(self.path)
                body = b'{"session_id": "s1"}' if self.path == "/session/initiate" else b'{"result": "ok"}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, *a):
                pass

        srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Stub)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        url = "http://127.0.0.1:%d" % (srv.server_address[1] if stub else closed_port())
        try:
            return self._gui_fail(mdebug_body, timeout, url), seen
        finally:
            srv.shutdown()
            srv.server_close()

    def _gui_fail(self, mdebug_body, timeout, url):
        with tempfile.TemporaryDirectory() as d:
            b, tok = self.fake_tools(d, mdebug_body)
            out = os.path.join(d, "out")
            tmp = os.path.join(d, "tmp")
            os.mkdir(tmp)
            t0 = time.time()
            r = subprocess.run([sys.executable, os.path.join(EX, "gui_smoke.py"), "-bin", b,
                                "-url", url, "-token-file", tok,
                                "-startup-timeout", timeout, "-out", out],
                               env=dict(os.environ, TMPDIR=tmp), capture_output=True, text=True, timeout=60)
            took = time.time() - t0
            self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
            self.assertLess(took, 30)                                   # bounded, not forever
            with open(os.path.join(out, "gui_smoke.json")) as f:        # the receipt is kept on error
                rec = json.load(f)
            self.assertFalse(rec["pass"])
            self.assertEqual(rec["cleanup"], {"browser_session_closed": True, "server_stopped": True,
                                              "work_removed": True})
            self.assertEqual(os.listdir(tmp), [])                       # no work folder left
            with open(os.path.join(d, "mdebug.pid")) as f:
                pid = int(f.read())
            self.assertFalse(alive(pid), "mdebug left running")
            return rec

    @staticmethod
    def started(rec):
        return [c for c in rec["checks"] if c["check"] == "mdebug serves the viewer"]

    def test_gui_smoke_bounded_when_mdebug_never_starts(self):
        # Still running, and its output even contains the word "serving": not started.
        rec, seen = self.gui_fail("echo 'loading; will start serving soon'; exec sleep 300")
        [c] = self.started(rec)
        self.assertFalse(c["pass"])
        self.assertIn("did not start serving within 2 s", c["detail"])
        self.assertEqual(seen, [])                                   # no browser session was opened

    def test_gui_smoke_reports_mdebug_exit(self):
        rec, seen = self.gui_fail("echo 'mdebug: serving http://127.0.0.1:1/'; echo 'bad fst' >&2; exit 4")
        [c] = self.started(rec)
        self.assertFalse(c["pass"])
        self.assertIn("mdebug exited (4) before serving", c["detail"])
        self.assertEqual(seen, [])

    def test_gui_smoke_closes_session_on_failure(self):
        # Started, so a session is opened; the stub's empty page fails the run,
        # and the session must still be closed.
        rec, seen = self.gui_fail("echo 'mdebug: serving http://127.0.0.1:1/'; exec sleep 300")
        self.assertTrue(self.started(rec)[0]["pass"])
        self.assertEqual(seen[0], "/session/initiate")
        self.assertEqual(seen[-1], "/session/cleanup")

    def test_gui_smoke_cleans_up_when_browser_service_is_down(self):
        rec, _ = self.gui_fail("echo 'mdebug: serving http://127.0.0.1:1/'; exec sleep 300", stub=False)
        self.assertIn("URLError", rec["error"])
        self.assertTrue(any(c["check"] == "mdebug serves the viewer" and c["pass"] for c in rec["checks"]))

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
