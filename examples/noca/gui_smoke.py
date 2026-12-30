#!/usr/bin/env python3
"""GUI smoke test of the mdebug viewer and its waveform pane, driven through
a computer-use agent's browser service (NOCA's browser controller here).

It needs no model: it calls the browser service's HTTP API directly, the way
the agent would, and checks what a user would see.

  1. writes a small counter design and simulates it with msim into an FST
     (the mwave writer), then starts `mdebug -fst ... -serve`;
  2. opens the page and checks the hierarchy and the signal list;
  3. clicks the signal q: the active driver and the driver list must show
     `q <= q + 1` at cnt.sv:2, and q must be added to the waves;
  4. in the waves (the mwave reader), steps to the previous change of q and
     then the next one: the cursor must land on 205, 195, then 205 again;
  5. saves a screenshot of the page.

The browser service is HTTPS with a bearer token. Give it with
  -url https://127.0.0.1:8001  (or $GUI_SMOKE_URL)
  -token-file FILE             (or $NOCA_SERVICE_AUTH_TOKEN_FILE)
  -ca FILE                     (or $NOCA_SERVICE_TLS_CA_FILE)
The page must be reachable from the browser at -page-host (default
127.0.0.1), so run this on the machine (or in the sandbox) the browser runs in.

Exit 0 pass, 1 fail, 77 skip (no browser service configured).
Python standard library only.
"""
import argparse
import base64
import json
import os
import re
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import time
import urllib.request

DESIGN = """\
module cnt(input logic clk, rst, output logic [3:0] q);
  always_ff @(posedge clk) if (rst) q <= 0; else q <= q + 1;
endmodule
module tb;
  logic clk = 0, rst = 1; logic [3:0] q;
  cnt u(.clk, .rst, .q);
  always #5 clk = ~clk;
  initial begin #12 rst = 0; #200 $finish; end
endmodule
"""


class Browser:
    """The browser service's HTTP API: sessions, navigation, state, clicks."""

    def __init__(self, url, token, ca):
        ctx = ssl.create_default_context(cafile=ca) if ca else ssl.create_default_context()
        # The service is on this machine: never send it through a proxy.
        self.op = urllib.request.build_opener(urllib.request.ProxyHandler({}),
                                              urllib.request.HTTPSHandler(context=ctx))
        self.url, self.token, self.sid = url.rstrip("/"), token, None

    def post(self, path, body):
        rq = urllib.request.Request(self.url + path, json.dumps(body).encode(),
                                    {"Authorization": "Bearer " + self.token,
                                     "Content-Type": "application/json"})
        with self.op.open(rq, timeout=120) as r:
            return json.loads(r.read())

    def start(self):
        self.sid = self.post("/session/initiate", {})["session_id"]

    def stop(self):
        """Close the browser session; True when none is left open."""
        if not self.sid:
            return True
        try:
            self.post("/session/cleanup", {"session_id": self.sid})
        except (OSError, ValueError):
            return False
        self.sid = None
        return True

    def go(self, url):
        self.post("/navigation/go_to_url", {"session_id": self.sid, "url": url})

    def state(self):
        r = self.post("/state/get_current_state", {"session_id": self.sid})
        st = r["result"]
        return st["url"], st["interactive_elements"], r.get("screenshot")

    def click(self, index):
        self.post("/interaction/click_element", {"session_id": self.sid, "index": int(index)})

    def type(self, index, text):
        self.post("/interaction/input_text", {"session_id": self.sid, "index": int(index), "text": text})


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def find_prog(name, bindir):
    p = os.path.join(bindir, name) if bindir else None
    return p if p and os.access(p, os.X_OK) else shutil.which(name)


def wait_for(what, pred, seconds=20.0):
    """Poll pred until it returns something; a bounded wait, never forever."""
    end = time.time() + seconds
    while True:
        v = pred()
        if v:
            return v
        if time.time() >= end:
            raise TimeoutError("%s: not seen within %.0f s" % (what, seconds))
        time.sleep(0.3)


def state_when(br, what, cond):
    return wait_for(what, lambda: (lambda s: s if cond(*s) else None)(br.state()))


def cursor(url, elements):
    """Cursor time: from the page address (#t=...) and the bar (t = N)."""
    m = re.search(r"[#&]t=(\d+)", url)
    b = re.search(r"\bt = (\d+)", elements)
    return (int(m.group(1)) if m else None, int(b.group(1)) if b else None)


def start_server(argv, cwd, log, seconds):
    """Start mdebug -serve with its output in a file (no pipe that can block),
    and wait at most `seconds` for it to say it is serving. Returns
    (process, started, message); the caller stops the process either way."""
    f = open(log, "w")
    srv = subprocess.Popen(argv, cwd=cwd, stdout=f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
    f.close()
    end = time.time() + seconds
    while True:
        with open(log) as g:
            text = g.read()
        first = text.splitlines()[0] if text.strip() else ""
        if srv.poll() is not None:
            return srv, False, "mdebug exited (%d) before serving: %s" % (srv.returncode, text.strip()[-300:])
        if first.startswith("mdebug: serving http"):
            return srv, True, first
        if time.time() >= end:
            return srv, False, "mdebug did not start serving within %.0f s: %s" % (seconds, text.strip()[-300:])
        time.sleep(0.2)


def stop_server(srv):
    if srv is None:
        return True
    if srv.poll() is None:
        srv.terminate()
        try:
            srv.wait(10)
        except subprocess.TimeoutExpired:
            srv.kill()
            srv.wait(10)
    return srv.poll() is not None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-url", default=os.environ.get("GUI_SMOKE_URL", ""))
    ap.add_argument("-token-file", default=os.environ.get("NOCA_SERVICE_AUTH_TOKEN_FILE", ""))
    ap.add_argument("-ca", default=os.environ.get("NOCA_SERVICE_TLS_CA_FILE", ""))
    ap.add_argument("-bin", default="", help="folder with msim and mdebug (default: PATH)")
    ap.add_argument("-page-host", default="127.0.0.1")
    ap.add_argument("-startup-timeout", type=float, default=30.0, help="seconds for mdebug to start serving")
    ap.add_argument("-out", default="", help="folder for the report and the screenshot (default: a new temporary folder)")
    a = ap.parse_args()
    if not a.url or not a.token_file:
        print("SKIP: no browser service (-url and -token-file, or GUI_SMOKE_URL and "
              "NOCA_SERVICE_AUTH_TOKEN_FILE)")
        return 77
    out = a.out or tempfile.mkdtemp(prefix="gui_smoke_out_")
    os.makedirs(out, exist_ok=True)
    checks = []
    receipt = {"pass": False, "checks": checks, "error": None, "browser_service": a.url,
               "cleanup": {}}

    def check(name, ok, detail=""):
        checks.append({"check": name, "pass": bool(ok), "detail": detail})
        print(("ok   " if ok else "FAIL ") + name + (": " + detail if detail else ""))
        return ok

    work = tempfile.mkdtemp(prefix="gui_smoke_")
    srv = br = None
    try:
        msim, mdebug = find_prog("msim", a.bin), find_prog("mdebug", a.bin)
        if not check("msim and mdebug found", msim and mdebug, "%s, %s" % (msim, mdebug)):
            return 1
        with open(a.token_file) as f:
            token = f.read().split()[0]
        with open(os.path.join(work, "cnt.sv"), "w") as f:
            f.write(DESIGN)
        r = subprocess.run([msim, "cnt.sv", "-top", "tb", "-fst", "run.fst"], cwd=work,
                           capture_output=True, text=True, timeout=300, stdin=subprocess.DEVNULL)
        if not check("msim writes the FST", r.returncode == 0 and os.path.exists(os.path.join(work, "run.fst")),
                     (r.stdout + r.stderr).strip()[-300:]):
            return 1
        port = free_port()
        srv, started, line = start_server([mdebug, "cnt.sv", "-top", "tb", "-fst", "run.fst", "-serve", str(port)],
                                 work, os.path.join(work, "mdebug.log"), a.startup_timeout)
        if not check("mdebug serves the viewer", started, line.strip()):
            return 1
        br = Browser(a.url, token, a.ca)
        br.start()
        br.go("http://%s:%d/" % (a.page_host, port))
        url, el, _ = state_when(br, "the page", lambda u, e, s: "Signals" in e)
        check("page shows the design", "2 instances" in el and "6 signals" in el,
              re.search(r"\d+ instances[^\n]*", el).group(0) if "instances" in el else el[:200])
        sig = el.split("Signals", 1)[1].split("cnt.sv", 1)[0]
        rows = re.findall(r"\[(\d+)\]<div />\n\t(?:\[\d+\]<i />|(\w+))", sig)
        names = [n for _, n in rows]
        check("signal list", names[:2] == ["clk", "rst"] and len(rows) == 3, "%d rows" % len(rows))
        t_end = cursor(url, el)
        check("cursor starts at the end of the run", t_end == (210, 210), str(t_end))

        br.click(rows[-1][0])                       # the third row is q
        url, el, _ = state_when(br, "q selected", lambda u, e, s: "r=tb.q" in u)
        check("q is selected and added to the waves", "r=tb.q" in url, url)
        check("active driver of q", "q <= q + 1" in el and "cnt.sv:2 when !(rst)" in el)
        drv = el.split("\nDrivers\n", 1)[1].split("\nLoads\n", 1)[0] if "\nDrivers\n" in el else ""
        check("driver list of tb.q is the port of u", "cnt u(.clk, .rst, .q);" in drv and "cnt.sv:6" in drv)

        # q changes on the rising edges at 15, 25, ... 205: from 210 the previous change is 205.
        prev = re.search(r"\[(\d+)\]<button id=prev", el).group(1)
        br.click(prev)
        url, el, _ = state_when(br, "cursor moved from 210", lambda u, e, s: cursor(u, e)[0] != 210)
        check("previous change of q", cursor(url, el) == (205, 205), str(cursor(url, el)))
        br.click(prev)
        url, el, _ = state_when(br, "cursor moved from 205", lambda u, e, s: cursor(u, e)[0] != 205)
        check("previous change again", cursor(url, el) == (195, 195), str(cursor(url, el)))
        nxt = re.search(r"\[(\d+)\]<button id=next", el).group(1)
        br.click(nxt)
        url, el, shot = state_when(br, "cursor moved from 195", lambda u, e, s: cursor(u, e)[0] != 195)
        check("next change of q", cursor(url, el) == (205, 205), str(cursor(url, el)))
        if shot:
            png = base64.b64decode(shot)
            path = os.path.join(out, "mdebug_waves.png")
            with open(path, "wb") as f:
                f.write(png)
            check("screenshot", png[:8] == b"\x89PNG\r\n\x1a\n" and len(png) > 10000,
                  "%s, %d bytes" % (path, len(png)))
        else:
            check("screenshot", False, "the browser service returned none")
    except Exception as e:  # report and fail; everything is cleaned up below
        receipt["error"] = "%s: %s" % (type(e).__name__, e)
        check("run", False, receipt["error"])
    finally:
        cl = receipt["cleanup"]
        cl["browser_session_closed"] = br.stop() if br else True
        cl["server_stopped"] = stop_server(srv)
        shutil.rmtree(work, ignore_errors=True)
        cl["work_removed"] = not os.path.exists(work)
        failed = [c for c in checks if not c["pass"]]
        receipt["pass"] = bool(checks) and not failed and all(cl.values())
        with open(os.path.join(out, "gui_smoke.json"), "w") as f:
            json.dump(receipt, f, indent=1)
        print("%s: %d of %d checks passed; report %s" % (
            "PASS" if receipt["pass"] else "FAIL", len(checks) - len(failed), len(checks),
            os.path.join(out, "gui_smoke.json")))
    return 0 if receipt["pass"] else 1


if __name__ == "__main__":
    sys.exit(main())
