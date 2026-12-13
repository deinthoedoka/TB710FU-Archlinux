"""Cross-version compatibility: embeddings REGISTERED by the original engine
must VERIFY identically under the optimized engine, and vice versa.
This is the critical invariant for the user's already-enrolled face data."""
import importlib.util
import json
import os

import numpy as np
import cv2


def load(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


A = load("/tmp/tb-face-daemon.orig.py", "orig_mod")
B = load("/tmp/tb-face-daemon.opt.py", "opt_mod")

ea, eb = A.FaceEngine(), B.FaceEngine()


def synthetic_face(seed):
    rs = np.random.RandomState(seed)
    img = (rs.randint(0, 255, (360, 640, 3), dtype=np.uint8) // 2 + 40).astype(np.uint8)
    cx = 250 + (seed * 17) % 160
    cy = 140 + (seed * 11) % 70
    sc = 0.85 + (seed % 5) * 0.22
    rx, ry = int(70 * sc), int(95 * sc)
    cv2.ellipse(img, (cx, cy), (rx, ry), 0, 0, 360, (150, 170, 200), -1)
    cv2.ellipse(img, (cx, cy - 10), (int(rx * 0.9), int(ry * 0.85)), 0, 0, 360, (140, 160, 190), -1)
    cv2.circle(img, (cx - int(rx * 0.42), cy - int(ry * 0.25)), int(7 * sc), (60, 60, 70), -1)
    cv2.circle(img, (cx + int(rx * 0.42), cy - int(ry * 0.25)), int(7 * sc), (60, 60, 70), -1)
    cv2.ellipse(img, (cx, cy + int(ry * 0.45)), (int(rx * 0.35), int(8 * sc)), 0, 0, 180, (120, 120, 140), 2)
    cv2.line(img, (cx - int(rx * 0.55), cy - int(ry * 0.5)), (cx - int(rx * 0.25), cy - int(ry * 0.55)), (90, 90, 100), 3)
    cv2.line(img, (cx + int(rx * 0.25), cy - int(ry * 0.55)), (cx + int(rx * 0.55), cy - int(ry * 0.5)), (90, 90, 100), 3)
    return cv2.GaussianBlur(img, (0, 0), 3)


frames = [synthetic_face(i) for i in range(40)]

# 1. register with ORIG, verify with OPT (and reverse), across all rotations
pairs = []
for rot_order in [list(A.ALL_ROTATIONS), [270, 0, 90, 180], [90, 180, 270, 0], [0], [270], [90], [180]]:
    for i, f in enumerate(frames):
        _, emb_a, ra = ea.detect_and_extract_multi(f, rot_order)
        _, emb_b, rb = eb.detect_and_extract_multi(f, rot_order)
        if emb_a is None:
            continue
        # orig-registered vector scored by the optimized engine's comparison fn
        s_ab = B.FaceEngine.cosine_similarity(emb_a, emb_b)
        s_ba = A.FaceEngine.cosine_similarity(emb_b, emb_a)
        pairs.append((s_ab, s_ba, ra == rb, emb_a == emb_b))

n = len(pairs)
exact = sum(1 for p in pairs if p[3])
cos_min = min(min(p[0], p[1]) for p in pairs)
rot_same = sum(1 for p in pairs if p[2])
print("comparison pairs (orig-reg -> opt-verify / opt-reg -> orig-verify): n=%d" % n)
print("bit-exact embeddings: %d/%d" % (exact, n))
print("rotation choice identical: %d/%d" % (rot_same, n))
print("min cross-version cosine: %.15f (threshold used by daemon: 0.42)" % cos_min)

# 2. the user's REAL stored embeddings must still be usable: load faces.json
#    read-only and re-verify similarity behaviour against itself.
faces_path = "/home/alarm/.config/tb-face-unlock/faces.json"
if os.path.exists(faces_path):
    faces = json.load(open(faces_path))
    print("\nreal enrolled faces: %d" % len(faces))
    for entry in faces:
        embs = entry.get("embeddings", [])
        print("  name=%r samples=%d dim=%d" % (entry.get("name"), len(embs), len(embs[0]) if embs else 0))
        # self-similarity under both engines must stay 1.0 (data untouched)
        if embs:
            s_a = A.FaceEngine.cosine_similarity(embs[0], embs[0])
            s_b = B.FaceEngine.cosine_similarity(embs[0], embs[0])
            print("  self-similarity orig=%.6f opt=%.6f identical=%s" % (s_a, s_b, s_a == s_b))
        # a mismatched reference must stay below threshold under both engines
        other = np.random.RandomState(77).randn(128).astype(np.float32).tolist()
        n_a = A.FaceEngine.cosine_similarity(embs[0], other) if embs else 0
        n_b = B.FaceEngine.cosine_similarity(embs[0], other) if embs else 0
        print("  negative-pair score orig=%.6f opt=%.6f identical=%s" % (n_a, n_b, n_a == n_b))

# 3. threshold decision equivalence on many random pairs (no false accept/reject flips)
flips = 0
rs = np.random.RandomState(4242)
THRESH = 0.42
for _ in range(4000):
    x = rs.randn(128).astype(np.float32)
    y = rs.randn(128).astype(np.float32)
    y = (y + x * rs.uniform(0.3, 1.2))
    y = (y / np.linalg.norm(y)).tolist()
    xn = (x / np.linalg.norm(x)).tolist()
    sa = A.FaceEngine.cosine_similarity(xn, y)
    sb = B.FaceEngine.cosine_similarity(xn, y)
    if (sa >= THRESH) != (sb >= THRESH):
        flips += 1
print("\nthreshold decisions compared: 4000, accept/reject flips = %d" % flips)
