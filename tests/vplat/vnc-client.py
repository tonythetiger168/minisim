#!/usr/bin/env python3
"""A small VNC (RFB 3.8) client for the mvplat test: connects to PORT, asks for
the screen, checks that a picture comes, asks for 16-bit pixels, then types
TEXT (and Return) and moves the pointer. Usage: PORT TEXT TIMEOUT [LOG]. Exit 0 when the server answered as RFC 6143 says."""
import socket, struct, sys, time

port, text, wait = int(sys.argv[1]), sys.argv[2], float(sys.argv[3])
ready = sys.argv[4] if len(sys.argv) > 4 else ""  # a file (the console log): type once it shows a "Shell>" prompt
deadline = time.time() + wait
s = None
while s is None:
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=5)
    except OSError:
        if time.time() > deadline: sys.exit("no VNC server on port %d" % port)
        time.sleep(0.2)
s.settimeout(wait)

def rd(n):
    b = b""
    while len(b) < n:
        k = s.recv(n - len(b))
        if not k: sys.exit("the server closed the connection")
        b += k
    return b

assert rd(12) == b"RFB 003.008\n", "version"
s.sendall(b"RFB 003.008\n")
n = rd(1)[0]
types = rd(n)
assert 1 in types, "no security type None"
s.sendall(b"\x01")
assert rd(4) == b"\0\0\0\0", "security result"
s.sendall(b"\x01")  # shared
w, h = struct.unpack(">HH", rd(4))
pf = rd(16)
name = rd(struct.unpack(">I", rd(4))[0])
print("server %s %dx%d bpp %d" % (name.decode(), w, h, pf[0]))
s.sendall(struct.pack(">BxH3i", 2, 3, 0, -223, 1))  # Raw, DesktopSize, CopyRect

def update(incremental):
    s.sendall(struct.pack(">BBHHHH", 3, incremental, 0, 0, w, h))

def read_update():
    global w, h
    t = rd(1)[0]
    assert t == 0, "message type %d" % t
    rd(1)
    nrect, = struct.unpack(">H", rd(2))
    lit = 0
    for _ in range(nrect):
        x, y, rw, rh, enc = struct.unpack(">HHHHi", rd(12))
        if enc == -223:
            w, h = rw, rh
            continue
        assert enc == 0, "encoding %d" % enc
        px = rd(rw * rh * 4)
        lit += sum(1 for i in range(0, len(px), 4) if px[i] | px[i + 1] | px[i + 2])
    return nrect, lit

# wait for a picture with something on it (the firmware's text)
lit = 0
while lit == 0:
    if time.time() > deadline: sys.exit("no picture with anything on it")
    update(0)
    nrect, lit = read_update()
print("picture %dx%d, %d lit pixels" % (w, h, lit))
# a 16-bit pixel format: the next full update must have 2 bytes a pixel
s.sendall(struct.pack(">Bxxx BBBB HHH BBB xxx", 0, 16, 16, 0, 1, 31, 63, 31, 11, 5, 0))
update(0)
t = rd(1)[0]; rd(1)
nrect, = struct.unpack(">H", rd(2))
for _ in range(nrect):
    x, y, rw, rh, enc = struct.unpack(">HHHHi", rd(12))
    if enc == 0: rd(rw * rh * 2)
print("16-bit update: %d rectangles" % nrect)
# type the text, then Return, once the UEFI shell waits for a command (its
# first key after the prompt is taken by the shell, so a space goes first)
while ready and b"Shell>" not in open(ready, "rb").read():
    if time.time() > deadline: sys.exit("no shell prompt")
    time.sleep(0.2)
time.sleep(1)
text = " " + text
for ch in text:
    ks = ord(ch)
    shift = ch.isupper()
    if shift: s.sendall(struct.pack(">BBxxI", 4, 1, 0xffe1))
    s.sendall(struct.pack(">BBxxI", 4, 1, ks) + struct.pack(">BBxxI", 4, 0, ks))
    time.sleep(0.05)
    if shift: s.sendall(struct.pack(">BBxxI", 4, 0, 0xffe1))
s.sendall(struct.pack(">BBxxI", 4, 1, 0xff0d) + struct.pack(">BBxxI", 4, 0, 0xff0d))
s.sendall(struct.pack(">BBHH", 5, 0, 100, 100) + struct.pack(">BBHH", 5, 1, 120, 90))
time.sleep(3)
print("typed")
s.close()
