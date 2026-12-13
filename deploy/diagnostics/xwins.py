#!/usr/bin/env python3
"""Minimal X11 window lister / grabber (ctypes + libX11), for Xwayland clients.

usage: xwins.py list
       xwins.py shot <winid> <out.png>
"""
import ctypes
import sys

xlib = ctypes.CDLL("libX11.so.6")


class XWindowAttributes(ctypes.Structure):
    _fields_ = [
        ("x", ctypes.c_int),
        ("y", ctypes.c_int),
        ("width", ctypes.c_int),
        ("height", ctypes.c_int),
        ("border_width", ctypes.c_int),
        ("depth", ctypes.c_int),
        ("visual", ctypes.c_void_p),
        ("root", ctypes.c_ulong),
        ("c_class", ctypes.c_int),
        ("bit_gravity", ctypes.c_int),
        ("win_gravity", ctypes.c_int),
        ("backing_store", ctypes.c_int),
        ("backing_planes", ctypes.c_ulong),
        ("backing_pixel", ctypes.c_ulong),
        ("save_under", ctypes.c_int),
        ("colormap", ctypes.c_ulong),
        ("map_installed", ctypes.c_int),
        ("map_state", ctypes.c_int),
        ("all_event_masks", ctypes.c_long),
        ("your_event_mask", ctypes.c_long),
        ("do_not_propagate_mask", ctypes.c_long),
        ("override_redirect", ctypes.c_int),
        ("screen", ctypes.c_void_p),
    ]


class XImage(ctypes.Structure):
    _fields_ = [
        ("width", ctypes.c_int),
        ("height", ctypes.c_int),
        ("xoffset", ctypes.c_int),
        ("format", ctypes.c_int),
        ("data", ctypes.c_void_p),
        ("byte_order", ctypes.c_int),
        ("bitmap_unit", ctypes.c_int),
        ("bitmap_bit_order", ctypes.c_int),
        ("bitmap_pad", ctypes.c_int),
        ("depth", ctypes.c_int),
        ("bytes_per_line", ctypes.c_int),
        ("bits_per_pixel", ctypes.c_int),
        ("red_mask", ctypes.c_ulong),
        ("green_mask", ctypes.c_ulong),
        ("blue_mask", ctypes.c_ulong),
        ("obdata", ctypes.c_void_p),
        ("f", ctypes.c_void_p * 6),
    ]


xlib.XOpenDisplay.restype = ctypes.c_void_p
xlib.XOpenDisplay.argtypes = [ctypes.c_char_p]
xlib.XDefaultRootWindow.restype = ctypes.c_ulong
xlib.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
xlib.XQueryTree.argtypes = [
    ctypes.c_void_p, ctypes.c_ulong,
    ctypes.POINTER(ctypes.c_ulong), ctypes.POINTER(ctypes.c_ulong),
    ctypes.POINTER(ctypes.POINTER(ctypes.c_ulong)), ctypes.POINTER(ctypes.c_uint),
]
xlib.XGetWindowAttributes.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                      ctypes.POINTER(XWindowAttributes)]
xlib.XFetchName.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                            ctypes.POINTER(ctypes.c_char_p)]
xlib.XFree.argtypes = [ctypes.c_void_p]


def children(d, win):
    root_ret = ctypes.c_ulong()
    parent = ctypes.c_ulong()
    kids = ctypes.POINTER(ctypes.c_ulong)()
    n = ctypes.c_uint()
    if not xlib.XQueryTree(d, win, ctypes.byref(root_ret), ctypes.byref(parent),
                           ctypes.byref(kids), ctypes.byref(n)):
        return []
    out = [kids[i] for i in range(n.value)]
    if kids:
        xlib.XFree(kids)
    return out


def name_of(d, win):
    p = ctypes.c_char_p()
    if xlib.XFetchName(d, win, ctypes.byref(p)) and p.value:
        s = p.value.decode("utf-8", "replace")
        xlib.XFree(p)
        return s
    return ""


def cmd_list(d, root):
    def walk(win, depth, parent_id):
        for w in children(d, win):
            attrs = XWindowAttributes()
            if not xlib.XGetWindowAttributes(d, w, ctypes.byref(attrs)):
                continue
            if attrs.map_state == 2 and depth <= 2:
                print("0x%08x parent=0x%08x %dx%d+%d+%d depth=%d name=%r"
                      % (w, parent_id, attrs.width, attrs.height, attrs.x, attrs.y,
                         attrs.depth, name_of(d, w)))
            if depth < 2:
                walk(w, depth + 1, w)

    walk(root, 0, root)


def cmd_shot(d, win, out):
    attrs = XWindowAttributes()
    if not xlib.XGetWindowAttributes(d, win, ctypes.byref(attrs)):
        sys.exit("XGetWindowAttributes failed")
    w, h = attrs.width, attrs.height
    xlib.XGetImage.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                               ctypes.c_int, ctypes.c_int, ctypes.c_uint,
                               ctypes.c_uint, ctypes.c_ulong, ctypes.c_int]
    xlib.XGetImage.restype = ctypes.POINTER(XImage)
    img = xlib.XGetImage(d, win, 0, 0, w, h, ~0, 2)  # ZPixmap
    if not img:
        sys.exit("XGetImage failed")
    im = img.contents
    n = im.bytes_per_line * im.height
    buf = ctypes.string_at(im.data, n)
    bpp = im.bits_per_pixel // 8
    stride = im.bytes_per_line
    w = im.width
    h = im.height
    # write binary PPM; assume little-endian BGRX / BGR
    rows = bytearray()
    for y in range(h):
        row = buf[y * stride:y * stride + w * bpp]
        px = bytearray(w * 3)
        if bpp >= 3:
            px[0::3] = row[2::bpp]
            px[1::3] = row[1::bpp]
            px[2::3] = row[0::bpp]
        rows += px
    with open(out, "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (w, h))
        f.write(bytes(rows))
    print("saved %s %dx%d bpp=%d stride=%d" % (out, w, h, im.bits_per_pixel, stride))


def main():
    d = xlib.XOpenDisplay(None)
    if not d:
        sys.exit("cannot open display (DISPLAY=%r)" % __import__("os").environ.get("DISPLAY"))
    root = xlib.XDefaultRootWindow(d)
    if len(sys.argv) >= 2 and sys.argv[1] == "shot":
        cmd_shot(d, int(sys.argv[2], 0), sys.argv[3])
    else:
        cmd_list(d, root)


main()
