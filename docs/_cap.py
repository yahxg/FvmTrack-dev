# -*- coding: utf-8 -*-
"""抓执行器窗口画面（PrintWindow，游戏全屏遮挡也能抓），可选择先点几下。

用法：
  python docs/_cap.py out.png                    # 只抓
  python docs/_cap.py out.png 85,22 520,22       # 先依次点这些物理坐标再抓
坐标是相对窗口客户区的物理像素（截图里的像素坐标）。
"""
import ctypes
import sys
import time
from ctypes import wintypes

import numpy as np
from PIL import Image

u = ctypes.WinDLL("user32")
g = ctypes.WinDLL("gdi32")


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wintypes.DWORD), ("biWidth", wintypes.LONG),
                ("biHeight", wintypes.LONG), ("biPlanes", wintypes.WORD),
                ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
                ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", wintypes.LONG),
                ("biYPelsPerMeter", wintypes.LONG), ("biClrUsed", wintypes.DWORD),
                ("biClrImportant", wintypes.DWORD)]


def find_window():
    CB = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    found = []

    def cb(h, l):
        cls = ctypes.create_unicode_buffer(64)
        u.GetClassNameW(h, cls, 64)
        if cls.value == "EasyXWnd" and u.IsWindowVisible(h):
            found.append(h)
        return True

    u.EnumWindows(CB(cb), 0)
    return found[0] if found else None


def grab(h, path):
    r = wintypes.RECT()
    u.GetClientRect(h, ctypes.byref(r))
    w, hh = r.right, r.bottom
    hdc = u.GetDC(h)
    mem = g.CreateCompatibleDC(hdc)
    bmp = g.CreateCompatibleBitmap(hdc, w, hh)
    g.SelectObject(mem, bmp)
    u.PrintWindow(h, mem, 2)
    bi = BITMAPINFOHEADER()
    bi.biSize = 40
    bi.biWidth = w
    bi.biHeight = -hh
    bi.biPlanes = 1
    bi.biBitCount = 32
    buf = ctypes.create_string_buffer(w * hh * 4)
    g.GetDIBits(mem, bmp, 0, hh, buf, ctypes.byref(bi), 0)
    g.DeleteObject(bmp)
    g.DeleteDC(mem)
    u.ReleaseDC(h, hdc)
    img = np.frombuffer(buf, dtype=np.uint8).reshape(hh, w, 4)[:, :, :3]
    Image.fromarray(img[:, :, ::-1]).save(path)
    return w, hh


def click(h, x, y):
    lp = (y << 16) | (x & 0xFFFF)
    u.PostMessageW(h, 0x0200, 0, lp)
    time.sleep(0.05)
    u.PostMessageW(h, 0x0201, 1, lp)
    time.sleep(0.12)
    u.PostMessageW(h, 0x0202, 0, lp)
    time.sleep(0.9)


if __name__ == "__main__":
    out = sys.argv[1]
    h = find_window()
    if h is None:
        print("no EasyXWnd")
        sys.exit(1)
    for arg in sys.argv[2:]:
        x, y = [int(v) for v in arg.split(",")]
        click(h, x, y)
    print("size", grab(h, out))
