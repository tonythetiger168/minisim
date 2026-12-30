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
        if self.sid:
            try:
                self.post("/session/cleanup", {"session_id": self.sid})
            except OSError:
                pass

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


def wait_for(pred, seconds=20.0):
    end = time.time() + seconds
    while time.time() < end:
        v = pred()
        if v:
            return v
        time.sleep(0.3)
    return pred()


def cursor(url, elements):
    """Cursor time: from the page address (#t=...) and the bar (t = N)."""
    m = re.search(r"[#&]t=(\d+)", url)
    b = re.search(r"\bt = (\d+)", elements)
    return (int(m.group(1)) if m else None, int(b.group(1)) if b else None)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-url", default=os.environ.get("GUI_SMOKE_URL", ""))
    ap.add_argument("-token-file", default=os.environ.get("NOCA_SERVICE_AUTH_TOKEN_FILE", ""))
    ap.add_argument("-ca", default=os.environ.get("NOCA_SERVICE_TLS_CA_FILE", ""))
    ap.add_argument("-bin", default="", help="folder with msim and mdebug (default: PATH)")
    ap.add_argument("-page-host", default="127.0.0.1")
    ap.add_argument("-out", default="", help="folder for the screenshot and the report")
    a = ap.parse_args()
    if not a.url or not a.token_file:
        print("SKIP: no browser service (-url and -token-file, or GUI_SMOKE_URL and "
              "NOCA_SERVICE_AUTH_TOKEN_FILE)")
        return 77
    msim, mdebug = find_prog("msim", a.bin), find_prog("mdebug", a.bin)
    if not msim or not mdebug:
        print("FAIL: msim or mdebug not found (use -bin)")
        return 1
    token = open(a.token_file).read().split()[0]
    work = tempfile.mkdtemp(prefix="gui_smoke_")
    out = a.out or work
    os.makedirs(out, exist_ok=True)
    checks = []

    def check(name, ok, detail=""):
        checks.append({"check": name, "pass": bool(ok), "detail": detail})
        print(("ok   " if ok else "FAIL ") + name + (": " + detail if detail else ""))
        return ok

    with open(os.path.join(work, "cnt.sv"), "w") as f:
        f.write(DESIGN)
    r = subprocess.run([msim, "cnt.sv", "-top", "tb", "-fst", "run.fst"], cwd=work,
                       capture_output=True, text=True, timeout=300)
    if not check("msim writes the FST", r.returncode == 0 and os.path.exists(os.path.join(work, "run.fst")),
                 (r.stdout + r.stderr).strip()[-300:]):
        return 1
    port = free_port()
    srv = subprocess.Popen([mdebug, "cnt.sv", "-top", "tb", "-fst", "run.fst", "-serve", str(port)],
                           cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    br = Browser(a.url, token, a.ca)
    try:
        line = srv.stdout.readline()
        if not check("mdebug serves the viewer", "serving" in line, line.strip()):
            return 1
        br.start()
        br.go("http://%s:%d/" % (a.page_host, port))
        url, el, _ = wait_for(lambda: (lambda s: s if "Signals" in s[1] else None)(br.state()))
        check("page shows the design", "2 instances" in el and "6 signals" in el,
              re.search(r"\d+ instances[^\n]*", el).group(0) if "instances" in el else el[:200])
        sig = el.split("Signals", 1)[1].split("cnt.sv", 1)[0]
        rows = re.findall(r"\[(\d+)\]<div />\n\t(?:\[\d+\]<i />|(\w+))", sig)
        names = [n for _, n in rows]
        check("signal list", names[:2] == ["clk", "rst"] and len(rows) == 3, "%d rows" % len(rows))
        t_end = cursor(url, el)
        check("cursor starts at the end of the run", t_end[0] == 210 and t_end[1] == 210, str(t_end))

        br.click(rows[-1][0])                       # the third row is q
        url, el, _ = wait_for(lambda: (lambda s: s if "r=tb.q" in s[0] else None)(br.state()))
        check("q is selected and added to the waves", "r=tb.q" in url, url)
        check("active driver of q", "q <= q + 1" in el and "cnt.sv:2 when !(rst)" in el)
        drv = el.split("\nDrivers\n", 1)[1].split("\nLoads\n", 1)[0] if "\nDrivers\n" in el else ""
        check("driver list of tb.q is the port of u", "cnt u(.clk, .rst, .q);" in drv and "cnt.sv:6" in drv)

        prev = re.search(r"\[(\d+)\]<button id=prev", el).group(1)
        br.click(prev)
        url, el, _ = wait_for(lambda: (lambda s: s if cursor(s[0], s[1])[0] != 210 else None)(br.state()))
        t = cursor(url, el)
        # q changes on the rising edges at 15, 25, ... 205: from 210 the previous change is 205.
        check("previous change of q", t == (205, 205), str(t))

        br.click(prev)
        url, el, _ = wait_for(lambda: (lambda s: s if cursor(s[0], s[1])[0] != 205 else None)(br.state()))
        check("previous change again", cursor(url, el) == (195, 195), str(cursor(url, el)))
        nxt = re.search(r"\[(\d+)\]<button id=next", el).group(1)
        br.click(nxt)
        url, el, shot = wait_for(lambda: (lambda s: s if cursor(s[0], s[1])[0] != 195 else None)(br.state()))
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
    except Exception as e:  # report and fail; the server is stopped below
        check("browser session", False, "%s: %s" % (type(e).__name__, e))
    finally:
        br.stop()
        srv.terminate()
        try:
            srv.wait(10)
        except subprocess.TimeoutExpired:
            srv.kill()
    failed = [c for c in checks if not c["pass"]]
    with open(os.path.join(out, "gui_smoke.json"), "w") as f:
        json.dump({"pass": not failed, "checks": checks}, f, indent=1)
    print("%s: %d of %d checks passed" % ("PASS" if not failed else "FAIL",
                                          len(checks) - len(failed), len(checks)))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
