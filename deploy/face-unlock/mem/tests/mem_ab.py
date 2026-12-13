"""Deterministic A/B harness: identical allocation workload, no camera content
dependency. Exercises the exact production allocation path:
  frame -> 4x cv2.rotate -> YuNet setInputSize/detect (blob alloc)
  -> SFace alignCrop/feature (inference alloc) -> cosine
  -> flip/resize/imencode preview path
Face detection result is irrelevant: we always drive alignCrop+feature with a
synthetic box so the SFace inference buffers are exercised every iteration.
"""
import base64
import ctypes
import gc
import os
import sys
import threading
import time

import numpy as np
import cv2

FRAME_W, FRAME_H = 640, 360
PREVIEW_W, PREVIEW_H = 420, 236
ROT = {0: None, 90: cv2.ROTATE_90_CLOCKWISE, 180: cv2.ROTATE_180,
       270: cv2.ROTATE_90_COUNTERCLOCKWISE}
ALL_ROT = (0, 270, 90, 180)

libc = ctypes.CDLL("libc.so.6")
malloc_trim = libc.malloc_trim
malloc_trim.argtypes = [ctypes.c_size_t]


def stats():
    d = {}
    for ln in open("/proc/self/status"):
        for k in ("VmRSS", "VmHWM", "RssAnon", "VmData"):
            if ln.startswith(k + ":"):
                d[k] = int(ln.split()[1])
    for ln in open("/proc/self/smaps_rollup"):
        if ln.startswith(("Pss:", "AnonHugePages")):
            k, v = ln.split(":")
            d[k.strip()] = int(v.split()[0])
    d["threads"] = len(os.listdir("/proc/self/task"))
    return d


def fmt(tag, s=None):
    s = s or stats()
    print("%-30s RSS=%7d HWM=%7d anon=%7d Pss=%7d data=%8d thp=%6d thr=%2d" % (
        tag, s.get("VmRSS", 0), s.get("VmHWM", 0), s.get("RssAnon", 0),
        s.get("Pss", 0), s.get("VmData", 0), s.get("AnonHugePages", 0), s["threads"]))


det = cv2.FaceDetectorYN.create(
    "/opt/tb-face-unlock/models/face_detection_yunet_2023mar.onnx", "", (FRAME_W, FRAME_H), 0.72, 0.3, 10)
rec = cv2.FaceRecognizerSF.create(
    "/opt/tb-face-unlock/models/face_recognition_sface_2021dec.onnx", "")

frame = np.full((FRAME_H, FRAME_W, 3), 90, dtype=np.uint8)
np.random.RandomState(7).seed()
noise = np.random.RandomState(7).randint(0, 255, (FRAME_H, FRAME_W, 3), dtype=np.uint8)
frame = (frame // 2 + noise // 2).astype(np.uint8)
cv2.rectangle(frame, (200, 60), (440, 300), (170, 160, 150), -1)

# Synthetic face row exactly like YuNet output: 15 floats
FAKE_ROW = np.array([220.0, 70.0, 200.0, 220.0, -0.2, 0.4, -0.3, 0.5, -0.2, 0.3,
                     -0.2, 0.3, -0.1, 0.2, 0.95], dtype=np.float32)

REFS = [np.random.RandomState(i).randn(128).astype(np.float32) for i in range(5)]


def session(n_frames=12, do_infer=True):
    for _ in range(n_frames):
        src = frame.copy()
        for rot in ALL_ROT:
            code = ROT.get(rot % 360)
            work = src if code is None else cv2.rotate(src, code)
            h, w = work.shape[:2]
            det.setInputSize((w, h))
            det.detect(work)
            if do_infer:
                row = FAKE_ROW.copy()
                row[2] = min(row[2], w - row[0] - 1)
                row[3] = min(row[3], h - row[1] - 1)
                aligned = rec.alignCrop(work, row)
                vec = rec.feature(aligned).flatten().astype(np.float32)
                nrm = float(np.linalg.norm(vec))
                emb = vec / nrm if nrm > 1e-6 else vec
                for r in REFS:
                    _ = float(np.dot(emb, r))
                del aligned, vec, emb
            work = None
        display = cv2.flip(src, 1)
        vis = display.copy()
        small = cv2.resize(vis, (PREVIEW_W, PREVIEW_H), interpolation=cv2.INTER_AREA)
        ok, jpg = cv2.imencode(".jpg", small, [int(cv2.IMWRITE_JPEG_QUALITY), 78])
        _ = base64.b64encode(jpg.tobytes()).decode("ascii") if ok else ""
        src = display = vis = small = jpg = None


label = sys.argv[1] if len(sys.argv) > 1 else "run"
print("LABEL=%s  ARENA=%s TRIM=%s THP=%s TUN=%s cv2threads=%d" % (
    label, os.environ.get("MALLOC_ARENA_MAX"), os.environ.get("MALLOC_TRIM_THRESHOLD_"),
    os.environ.get("PYTHONTHP"), os.environ.get("GLIBC_TUNABLES"), cv2.getNumThreads()))
fmt("models loaded")
fmt("before sessions")

times = []
for i in range(1, 7):
    t0 = time.perf_counter()
    session(12)
    times.append(time.perf_counter() - t0)
    s = stats()
    fmt("session %d (%.2fs)" % (i, times[-1]), s)

# concurrent clients like real daemon: several threads doing sessions
def worker():
    session(10)

th0 = time.perf_counter()
ths = [threading.Thread(target=worker, daemon=True) for _ in range(4)]
for t in ths:
    t.start()
for t in ths:
    t.join()
fmt("4 concurrent clients (%.2fs)" % (time.perf_counter() - th0))

gc.collect()
fmt("after gc")
malloc_trim(0)
fmt("after malloc_trim(0)")

t0 = time.perf_counter()
for _ in range(5):
    session(12)
dt = time.perf_counter() - t0
fmt("5 more sessions (%.2fs)" % dt)
print("AVG session time %.3fs  MAX RSS(HWM) %d" % (sum(times) / len(times), stats().get("VmHWM", 0)))
