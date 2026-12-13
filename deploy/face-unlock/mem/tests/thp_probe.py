import os
import sys


def thp():
    d = {}
    for ln in open("/proc/self/smaps_rollup"):
        if ln.startswith(("AnonHugePages", "Pss:", "Rss:")):
            k, v = ln.split(":")
            d[k.strip()] = int(v.split()[0])
    return d


def alloc_mb(n):
    # churn: allocate then free large byte objects (pymalloc/glibc path)
    keep = []
    for i in range(n):
        keep.append(bytearray(1 << 20))
    del keep
    import gc
    gc.collect()


tag = sys.argv[1] if len(sys.argv) > 1 else "?"
s = thp()
print("%-22s thp=%6d rss=%6d pss=%6d  (PYTHONTHP=%s, tunables=%s)" % (
    tag, s.get("AnonHugePages", 0), s.get("Rss", 0), s.get("Pss", 0),
    os.environ.get("PYTHONTHP"), os.environ.get("GLIBC_TUNABLES")))

# big numpy allocations (openblas / numpy arrays go through glibc malloc/mmap)
import numpy as np
a = [np.zeros((4 << 20), dtype=np.uint8) for _ in range(16)]
del a
s = thp()
print("%-22s thp=%6d rss=%6d pss=%6d  (after numpy churn)" % (tag, s.get("AnonHugePages", 0), s.get("Rss", 0), s.get("Pss", 0)))

alloc_mb(64)
s = thp()
print("%-22s thp=%6d rss=%6d pss=%6d  (after bytearray churn)" % (tag, s.get("AnonHugePages", 0), s.get("Rss", 0), s.get("Pss", 0)))

import cv2
det = cv2.FaceDetectorYN.create(
    "/opt/tb-face-unlock/models/face_detection_yunet_2023mar.onnx", "", (640, 360), 0.72, 0.3, 10)
rec = cv2.FaceRecognizerSF.create(
    "/opt/tb-face-unlock/models/face_recognition_sface_2021dec.onnx", "")
s = thp()
print("%-22s thp=%6d rss=%6d pss=%6d  (models loaded)" % (tag, s.get("AnonHugePages", 0), s.get("Rss", 0), s.get("Pss", 0)))
