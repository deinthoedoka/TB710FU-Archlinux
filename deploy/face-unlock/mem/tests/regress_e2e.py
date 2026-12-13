"""End-to-end regression + memory comparison.

Usage: regress_e2e.py <daemon_path> <workdir> <sessions>
Loads the daemon module, replaces ONLY the camera source with a deterministic
synthetic face stream, drives the real _handle_verify/_handle_enroll handlers
over a socketpair, prints event streams + memory stats as JSON on stdout.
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

    def __init__(self, preferred_name):
        self.preferred_name = preferred_name
        self.pipeline = object()
        self._i = 0
        self._lock = threading.Lock()
        self._latest = None
        self._seq = 0
        self._ev = threading.Event()

    def start(self):
        FakeCam.started += 1

    def _push(self):
        frame = FRAMES[self._i % len(FRAMES)].copy()
        self._i += 1
        with self._lock:
            self._latest = frame
            self._seq += 1
        self._ev.set()

    def get_frame(self, last_seq, timeout=0.5):
        self._push()
        with self._lock:
            if self._seq != last_seq and self._latest is not None:
                return self._seq, self._latest
        return last_seq, None

    def stop(self):
        FakeCam.stopped += 1
        self.pipeline = None


def mem():
    d = {}
    for ln in open("/proc/self/status"):
        for k in ("VmRSS", "VmHWM", "RssAnon", "VmSize"):
            if ln.startswith(k + ":"):
                d[k] = int(ln.split()[1])
    for ln in open("/proc/self/smaps_rollup"):
        if ln.startswith(("Pss:", "Private_Dirty", "AnonHugePages")):
            k, v = ln.split(":")
            d[k.strip()] = int(v.split()[0])
    d["threads"] = len(os.listdir("/proc/self/task"))
    d["fds"] = len(os.listdir("/proc/self/fd"))
    return d


def collect(handler, req, seconds=6.0):
    a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    b.sendall((json.dumps(req) + "\n").encode())
    th = threading.Thread(target=handler, args=(a, req), daemon=True)
    th.start()
    b.settimeout(seconds)
    events = []
    buf = b""
    try:
        while True:
            chunk = b.recv(65536)
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                if line.strip():
                    events.append(json.loads(line.decode()))
    except (socket.timeout, OSError):
        pass
    th.join(timeout=3.0)
    for s in (a, b):
        try:
            s.close()
        except OSError:
            pass
    return events


def normalize(events):
    out = []
    for e in events:
        e = dict(e)
        e.pop("face_id", None)
        e.pop("created_at", None)
        if "jpeg_b64" in e:
            e["jpeg_kb"] = round(len(e["jpeg_b64"]) / 1024, 1)
            e.pop("jpeg_b64")
        out.append(e)
    return out


def main():
    path = sys.argv[1]
    workdir = sys.argv[2]
    sessions = int(sys.argv[3]) if len(sys.argv) > 3 else 6

    mod = load(path, "daemon_under_test")
    mod.FrontCameraStream = FakeCam
    os.environ["HOME"] = workdir
    mod.CONFIG_DIR = os.path.join(workdir, ".config", "tb-face-unlock")
    mod.CONFIG_PATH = os.path.join(mod.CONFIG_DIR, "config.json")
    mod.FACES_PATH = os.path.join(mod.CONFIG_DIR, "faces.json")

    d = mod.FaceDaemon()
    d.config.update({"unlock_delay_ms": 0, "timeout_sec": 5.0, "threshold": 0.42,
                     "enabled": True, "pam_enabled": True})
    d.faces = []
    res = {}

    n0 = FakeCam.started
    res["no_faces"] = normalize(collect(d._handle_verify, {"cmd": "verify", "source": "lock"}, 3.0))
    res["no_faces_no_camera"] = (FakeCam.started == n0)

    d.config["pam_enabled"] = False
    res["pam_off"] = normalize(collect(d._handle_verify, {"cmd": "verify", "source": "pam"}, 3.0))
    d.config.update({"pam_enabled": True, "enabled": False})
    res["lock_off"] = normalize(collect(d._handle_verify, {"cmd": "verify", "source": "lock"}, 3.0))
    d.config["enabled"] = True

    res["enroll"] = normalize(collect(d._handle_enroll,
                                      {"cmd": "enroll", "name": "T", "samples": 3, "timeout": 10.0}, 18.0))
    res["enroll_saved"] = [[f["name"], len(f["embeddings"])] for f in d.faces]
    res["embedding_dim"] = [len(f["embeddings"][0]) if f["embeddings"] else 0 for f in d.faces]

    res["verify"] = normalize(collect(d._handle_verify, {"cmd": "verify", "source": "lock"}, 18.0))

    d.faces = [{"id": "x", "name": "OTHER", "created_at": "t",
                "embeddings": [np.random.RandomState(99).randn(128).tolist()]}]
    res["verify_nomatch"] = normalize(collect(d._handle_verify,
                                              {"cmd": "verify", "source": "lock", "timeout": 1.5}, 12.0))

    a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    b.sendall((json.dumps({"cmd": "verify", "source": "lock", "timeout": 30.0}) + "\n").encode())
    th = threading.Thread(target=d._handle_verify,
                          args=(a, {"cmd": "verify", "source": "lock", "timeout": 30.0}), daemon=True)
    th.start()
    time.sleep(1.2)
    b.close()
    th.join(timeout=6.0)
    res["job_released"] = (d._active_mode == "idle")
    res["camera_released"] = (FakeCam.stopped == FakeCam.started)
    try:
        a.close()
    except OSError:
        pass

    d.faces = [{"id": "z", "name": "N", "created_at": "c", "embeddings": [[1.0] * 128]}]
    st = d.get_state_payload()
    res["state"] = normalize([st])
    res["no_embedding_leak"] = ("embeddings" not in json.dumps(st))

    eng = d.engine
    row, emb, rot = eng.detect_and_extract_multi(FRAMES[3], list(mod.ALL_ROTATIONS))
    res["synthetic_face_detectable"] = (emb is not None)
    res["det_rotation"] = rot
    d.faces = [{"id": "m", "name": "T", "created_at": "t", "embeddings": [emb or [0.0] * 128]}]

    gc.collect()
    base = mem()
    timeline = []
    for i in range(sessions):
        collect(d._handle_verify, {"cmd": "verify", "source": "lock", "timeout": 2.0}, 15.0)
        gc.collect()
        timeline.append(mem())
    res["mem_base"] = base
    res["mem_timeline"] = timeline
    res["mem_final"] = timeline[-1] if timeline else base
    m = mem()
    res["threads_after"] = m["threads"]
    res["fds_after"] = m["fds"]
    res["cam_opens"] = FakeCam.started
    res["cam_balanced"] = (FakeCam.stopped == FakeCam.started)

    print(json.dumps(res))


main()
