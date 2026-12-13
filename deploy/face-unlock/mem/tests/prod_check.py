import json
import socket
import sys

SOCK = sys.argv[1]
req = json.loads(sys.argv[2])
max_events = int(sys.argv[3]) if len(sys.argv) > 3 else 1
timeout = float(sys.argv[4]) if len(sys.argv) > 4 else 12.0

s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(timeout)
s.connect(SOCK)
s.sendall((json.dumps(req) + "\n").encode())
buf = b""
events = []
try:
    while True:
        chunk = s.recv(65536)
        if not chunk:
            break
        buf += chunk
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            if line.strip():
                ev = json.loads(line.decode())
                events.append(ev)
                print(json.dumps(ev, ensure_ascii=False)[:300], flush=True)
        if len(events) >= max_events:
            break
except socket.timeout:
    print("(timeout waiting for more events)", flush=True)
s.close()
print("events=%d" % len(events), flush=True)
