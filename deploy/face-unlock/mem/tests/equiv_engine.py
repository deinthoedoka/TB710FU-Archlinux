import numpy as np, cv2, os, sys, time

YUNET = "/opt/tb-face-unlock/models/face_detection_yunet_2023mar.onnx"
SFACE = "/opt/tb-face-unlock/models/face_recognition_sface_2021dec.onnx"
FRAME_W, FRAME_H = 640, 360
ROT = {0: None, 90: cv2.ROTATE_90_CLOCKWISE, 180: cv2.ROTATE_180, 270: cv2.ROTATE_90_COUNTERCLOCKWISE}

def orig_engine():
    det = cv2.FaceDetectorYN.create(YUNET, "", (FRAME_W, FRAME_H), 0.72, 0.3, 10)
    rec = cv2.FaceRecognizerSF.create(SFACE, "")
    def run(bgr, rotations):
        partial_row = None; partial_rot = rotations[0] if rotations else 0
        for rot in rotations:
            code = ROT.get(rot % 360)
            work = bgr if code is None else cv2.rotate(bgr, code)
            h, w = work.shape[:2]
            det.setInputSize((w, h))
            _, faces = det.detect(work)
            if faces is None or len(faces) == 0:
                row, emb = None, None
            else:
                best = max(faces, key=lambda r: float(r[2]) * float(r[3]))
                score = float(best[14]); bw = float(best[2])
                if score < 0.72 or bw < 56:
                    row, emb = best, None
                else:
                    aligned = rec.alignCrop(work, best)
                    feat = rec.feature(aligned)
                    vec = feat.flatten().astype(np.float32)
                    norm = float(np.linalg.norm(vec))
                    if norm > 1e-6:
                        vec = vec / norm
                    row, emb = best, vec.tolist()
            if emb is not None:
                return row, emb, rot
            if row is not None and partial_row is None:
                partial_row = row; partial_rot = rot
        return partial_row, None, partial_rot
    return run

def opt_engine():
    det = cv2.FaceDetectorYN.create(YUNET, "", (FRAME_W, FRAME_H), 0.72, 0.3, 10)
    rec = cv2.FaceRecognizerSF.create(SFACE, "")
    scratch = {}
    def buf(shape, dtype):
        key = (shape, dtype)
        b = scratch.get(key)
        if b is None:
            b = np.zeros(shape, dtype=dtype); scratch[key] = b
        return b
    def run(bgr, rotations):
        partial_row = None; partial_rot = rotations[0] if rotations else 0
        for rot in rotations:
            code = ROT.get(rot % 360)
            if code is None:
                work = bgr
            else:
                src_h, src_w = bgr.shape[:2]
                if code == cv2.ROTATE_180:
                    work = buf((src_h, src_w, 3), np.uint8)
                else:
                    work = buf((src_w, src_h, 3), np.uint8)
                cv2.rotate(bgr, code, work)
            h, w = work.shape[:2]
            det.setInputSize((w, h))
            _, faces = det.detect(work)
            if faces is None or len(faces) == 0:
                row, emb = None, None
            else:
                best = max(faces, key=lambda r: float(r[2]) * float(r[3]))
                score = float(best[14]); bw = float(best[2])
                if score < 0.72 or bw < 56:
                    row, emb = best, None
                else:
                    aligned = buf((112, 112, 3), np.uint8)
                    rec.alignCrop(work, best, aligned)
                    feat = buf((1, 128), np.float32)
                    rec.feature(aligned, feat)
                    vec = feat.reshape(-1)
                    norm = float(np.linalg.norm(vec))
                    if norm > 1e-6:
                        vec = vec / norm
                    row, emb = best, vec.tolist()
            if emb is not None:
                return row, emb, rot
            if row is not None and partial_row is None:
                partial_row = row; partial_rot = rot
        return partial_row, None, partial_rot
    return run

def cosine(a, b):
    x = np.asarray(a, dtype=np.float32); y = np.asarray(b, dtype=np.float32)
    na = float(np.linalg.norm(x)); nb = float(np.linalg.norm(y))
    if na < 1e-6 or nb < 1e-6: return -1.0
    return float(np.dot(x, y) / (na * nb))

def make_frames():
    frames = []
    rs = np.random.RandomState(11)
    for i in range(24):
        img = rs.randint(0, 255, (FRAME_H, FRAME_W, 3), dtype=np.uint8)
        # vary: brighten, blur-ish, put a synthetic face blob of varied size/pos
        img = (img // 2 + 40).astype(np.uint8)
        cx = 150 + (i * 23) % 300; cy = 90 + (i * 17) % 180
        w = 60 + (i * 11) % 260; h = 90 + (i * 7) % 200
        cv2.rectangle(img, (cx, cy), (min(cx + w, FRAME_W - 1), min(cy + h, FRAME_H - 1)), (180, 170, 160), -1)
        cv2.rectangle(img, (cx + 10, cy + 20), (cx + 25, cy + 35), (70, 60, 55), -1)
        cv2.rectangle(img, (cx + w - 25, cy + 20), (cx + w - 10, cy + 35), (70, 60, 55), -1)
        if i % 5 == 0:
            img[:] = 0
        frames.append(img)
    return frames

frames = make_frames()
orig = orig_engine(); opt = opt_engine()
REFS = [np.random.RandomState(k).randn(128).astype(np.float32).tolist() for k in range(5)]
ALL = (0, 270, 90, 180)

mismatch = 0
for rot_order in [(0, 270, 90, 180), (270, 0, 90, 180), (90, 180, 270, 0), (180, 90, 0, 270), (0,), (270,), (90,)]:
    for i, f in enumerate(frames):
        r1, e1, g1 = orig(f, list(rot_order))
        r2, e2, g2 = opt(f, list(rot_order))
        s1 = max([cosine(e1, r) for r in REFS]) if e1 else None
        s2 = max([cosine(e2, r) for r in REFS]) if e2 else None
        ok_row = (r1 is None and r2 is None) or (
            r1 is not None and r2 is not None and np.array_equal(np.asarray(r1), np.asarray(r2)))
        ok_emb = (e1 is None and e2 is None) or (e1 is not None and e2 is not None and e1 == e2)
        if not (ok_row and ok_emb and g1 == g2 and s1 == s2):
            mismatch += 1
            print(f"MISMATCH frame={i} order={rot_order} row_ok={ok_row} emb_ok={ok_emb} rot {g1}!={g2} score {s1}!={s2}")
        # repeated reuse of scratch must be stable
        r3, e3, g3 = opt(f, list(rot_order))
        if (e3 is None) != (e1 is None) or (e3 is not None and e3 != e2):
            mismatch += 1
            print(f"REUSE MISMATCH frame={i} order={rot_order}")
print("cases:", len(rot_order_orders := [(0,270,90,180),(270,0,90,180),(90,180,270,0),(180,90,0,270),(0,),(270,),(90,)]),
      "frames:", len(frames), "mismatches:", mismatch)

# timing
def bench(engine):
    t0 = time.perf_counter()
    for _ in range(6):
        for f in frames[:8]:
            engine(f, list(ALL))
    return (time.perf_counter() - t0) / 48 * 1000
print("orig %.2f ms/frame  opt %.2f ms/frame" % (bench(orig), bench(opt)))
