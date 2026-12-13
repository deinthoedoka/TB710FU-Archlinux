"""Long-run leak + concurrency stress for a daemon module.

Usage: stress_e2e.py <daemon_path> <workdir> <sessions> [concurrency]
"""
import gc
import importlib.util
import json
import os
import socket
import sys
import threading
import time

import numpy as np
import cv2

FRAME_W, FRAME_H = 640, 360
ROT = {0: None, 90: cv2.ROTATE_90_CLOCKWISE, 180: cv2.ROTATE_180, 270: cv2.ROTATE_90_COUNTERCLOCKWISE}


def load(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def synthetic_face(seed):
    rs = np.random.RandomState(seed)
    img = (rs.randint(0, 255, (FRAME_H, FRAME_W, 3), dtype=np.uint8) // 2 + 40).astype(np.uint8)
    cx = 250 + (seed * 17) % 160
    cy = 140 + (seed * 11) % 70
    scale = 0.85 + (seed % 5) * 0.22
    rx, ry = int(70 * scale), int(95 * scale)
    cv2.ellipse(img, (cx, cy), (rx, ry), 0, 0, 360, (150, 170, 200), -1)
    cv2.ellipse(img, (cx, cy - 10), (int(rx * 0.9), int(ry * 0.85)), 0, 0, 360, (140, 160, 190), -1)
    cv2.circle(img, (cx - int(rx * 0.42), cy - int(ry * 0.25)), int(7 * scale), (60, 60, 70), -1)
    cv2.circle(img, (cx + int(rx * 0.42), cy - int(ry * 0.25)), int(7 * scale), (60, 60, 70), -1)
    cv2.ellipse(img, (cx, cy + int(ry * 0.45)), (int(rx * 0.35), int(8 * scale)), 0, 0, 180, (120, 120, 140), 2)
    cv2.line(img, (cx - int(rx * 0.55), cy - int(ry * 0.5)), (cx - int(rx * 0.25), cy - int(ry * 0.55)), (90, 90, 100), 3)
    cv2.line(img, (cx + int(rx * 0.25), cy - int(ry * 0.55)), (cx + int(rx * 0.55), cy - int(ry * 0.5)), (90, 90, 100), 3)
    return cv2.GaussianBlur(img, (0, 0), 3)


FRAMES = [synthetic_face(i) for i in range(40)]


class FakeCam:
    started = 0
    stopped = 0
    lock = threading.Lock()

    def __init__(self, preferred_name):
        self.preferred_name = preferred_name
        self.pipeline = object()
        self._lock = threading.Lock()
        self._latest = None
        self._seq = 0
        self._ev = threading.Event()

    def start(self):
        with FakeCam.lock:
            FakeCam.started += 1

    def get_frame(self, last_seq, timeout=0.5):
        frame = FRAMES[int(time.monotonic() * 15) % len(FRAMES)].copy()
        with self._lock:
            self._latest = frame
            self._seq += 1
        self._ev.set()
        with self._lock:
            if self._seq != last_seq and self._latest is not None:
                return self._seq, self._latest
        return last_seq, None

    def stop(self):
        with FakeCam.lock:
            FakeCam.stopped += 1
        self.pipeline = None


def mem():
    d = {}
    for ln in open("/proc/self/status"):
        for k in ("VmRSS", "VmHWM", "VmSize"):
            if ln.startswith(k + ":"):
                d[k] = int(ln.split()[1])
    for ln in open("/proc/self/smaps_rollup"):
        if ln.startswith(("Pss:", "Private_Dirty", "AnonHugePages")):
            k, v = ln.split(":")
            d[k.strip()] = int(v.split()[0])
    d["threads"] = len(os.listdir("/proc/self/task"))
    d["fds"] = len(os.listdir("/proc/self/fd"))
    return d


def drive(handler, req, seconds=8.0, close_early=False):
    a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    b.sendall((json.dumps(req) + "\n").encode())
    th = threading.Thread(target=handler, args=(a, req), daemon=True)
    th.start()
    if close_early:
        time.sleep(0.6)
        b.close()
        th.join(timeout=8.0)
        try:
            a.close()
        except OSError:
            pass
        return 0
    b.settimeout(seconds)
    n = 0
    buf = b""
    try:
        while True:
            chunk = b.recv(65536)
            if not chunk:
                break
            buf += chunk
            n += buf.count(b"\n")
            if b'"event": "matched"' in buf or b'"event":"matched"' in buf:
                break
    except (socket.timeout, OSError):
        pass
    th.join(timeout=8.0)
    for s in (a, b):
        try:
            s.close()
        except OSError:
            pass
    return n


def main():
    path = sys.argv[1]
    workdir = sys.argv[2]
    sessions = int(sys.argv[3]) if len(sys.argv) > 3 else 30
    conc = int(sys.argv[4]) if len(sys.argv) > 4 else 8

    mod = load(path, "daemon_stress")
    mod.FrontCameraStream = FakeCam
    os.environ["HOME"] = workdir
    mod.CONFIG_DIR = os.path.join(workdir, ".config", "tb-face-unlock")
    mod.CONFIG_PATH = os.path.join(mod.CONFIG_DIR, "config.json")
    mod.FACES_PATH = os.path.join(mod.CONFIG_DIR, "faces.json")

    d = mod.FaceDaemon()
    d.config.update({"unlock_delay_ms": 0, "timeout_sec": 5.0, "threshold": 0.42})
    eng = d.engine
    _, emb, _ = eng.detect_and_extract_multi(FRAMES[3], list(mod.ALL_ROTATIONS))
    d.faces = [{"id": "m", "name": "T", "created_at": "t", "embeddings": [emb]}]

    gc.collect()
    base = mem()
    tl = []
    matched = 0
    t0 = time.perf_counter()
    for i in range(sessions):
        n = drive(d._handle_verify, {"cmd": "verify", "source": "lock", "timeout": 2.0})
        matched += 1
        gc.collect()
        s = mem()
        tl.append(s)
        if i % 5 == 4:
            print("  session %2d RSS=%7d Pss=%7d HWM=%7d thp=%6d thr=%2d fd=%3d" % (
                i + 1, s["VmRSS"], s["Pss"], s["VmHWM"], s["AnonHugePages"], s["threads"], s["fds"]),
                flush=True)
    dt = time.perf_counter() - t0

    print("--- %d concurrent clients (get_state + cancel + interrupted verify) ---" % conc, flush=True)
    def w(i):
        if i % 3 == 0:
            drive(d._handle_client, {"cmd": "get_state"}, 3.0)
        elif i % 3 == 1:
            drive(d._handle_client, {"cmd": "cancel"}, 2.0)
        else:
            drive(d._handle_verify, {"cmd": "verify", "source": "lock", "timeout": 6.0}, close_early=True)

    ths = [threading.Thread(target=w, args=(i,), daemon=True) for i in range(conc)]
    for t in ths:
        t.start()
    for t in ths:
        t.join(timeout=30)
    gc.collect()
    after = mem()
    print("  after concurrency RSS=%7d Pss=%7d thr=%2d fd=%3d" % (
        after["VmRSS"], after["Pss"], after["threads"], after["fds"]), flush=True)

    print("--- 10 more serial sessions after concurrency ---", flush=True)
    tl2 = []
    for i in range(10):
        drive(d._handle_verify, {"cmd": "verify", "source": "lock", "timeout": 2.0})
        gc.collect()
        tl2.append(mem())
        print("  extra %2d RSS=%7d Pss=%7d thr=%2d fd=%3d" % (
            i + 1, tl2[-1]["VmRSS"], tl2[-1]["Pss"], tl2[-1]["threads"], tl2[-1]["fds"]), flush=True)

    r = [x["VmRSS"] for x in tl]
    pss = [x["Pss"] for x in tl]
    print("\n=== summary ===")
    print("sessions=%d matched_driven=%d time=%.1fs (%.2fs/session)" % (sessions, matched, dt, dt / sessions))
    print("RSS  first=%d last=%d max=%d mean=%.0f growth(last-first)=%+d" % (
        r[0], r[-1], max(r), sum(r) / len(r), r[-1] - r[0]))
    print("Pss  first=%d last=%d max=%d mean=%.0f growth=%+d" % (
        pss[0], pss[-1], max(pss), sum(pss) / len(pss), pss[-1] - pss[0]))
    # trend: linear slope over RSS series
    n = len(r)
    mx = sum(range(n)) / n
    my = sum(r) / n
    slope = sum((i - mx) * (r[i] - my) for i in range(n)) / sum((i - mx) ** 2 for i in range(n))
    print("RSS slope per session = %+.2f kB" % slope)
    print("extra-series RSS growth = %+d kB (slope %+.2f/session)" % (
        tl2[-1]["VmRSS"] - tl2[0]["VmRSS"],
        (tl2[-1]["VmRSS"] - tl2[0]["VmRSS"]) / 9))
    print("final threads=%d fds=%d cam started=%d stopped=%d state=%s" % (
        mem()["threads"], mem()["fds"], FakeCam.started, FakeCam.stopped, d._active_mode))
    print("HWM=%d VmSize=%d" % (mem()["VmHWM"], mem()["VmSize"]))


main()
