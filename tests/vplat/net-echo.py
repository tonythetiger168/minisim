#!/usr/bin/env python3
"""For the mvplat -net-fwd test: connects to 127.0.0.1:PORT (waiting up to
TIMEOUT seconds for the guest's listener), sends N random bytes, closes its sending
side and checks that the same bytes come back (an echo server in the guest)."""
import os, socket, sys, time

port, n, wait = int(sys.argv[1]), int(sys.argv[2]), float(sys.argv[3])
data = os.urandom(n)
t0 = time.time()
# until the guest's server listens, the gateway's connection to it is reset:
# try again
while True:
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=wait)
        s.settimeout(wait)
        s.sendall(data)
        s.shutdown(socket.SHUT_WR)
        got = b""
        while True:
            k = s.recv(65536)
            if not k:
                break
            got += k
        if got or n == 0:
            break
    except OSError:
        pass
    if time.time() - t0 > wait:
        sys.exit("no echo from the guest on port %d" % port)
    time.sleep(1)
print("echo: sent %d, got %d back, %s" % (n, len(got), "same" if got == data else "DIFFERENT"))
sys.exit(0 if got == data else 1)
