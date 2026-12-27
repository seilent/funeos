import hashlib
import sys

import numpy as np
from PIL import Image

PICTURES = [
    ("g_recmenu", "recovery-500-menu.png", [2, 3]),
    ("g_to_fastboot", "nav-500-reboot-2.png", [4, 5]),
    ("g_to_recovery", "nav-500-reboot-1.png", [3, 4]),
    ("g_restore_unit", "settings-500-focus-restore.png", [9, 10, 11]),
    ("g_usb_debug", "settings-500-focus-usbdebug.png", [4, 5]),
    ("handoff", "recovery-500-install.png", [2, 3]),
]


def text_rows(a):
    lit = (a.max(axis=2) > 110).any(axis=1)
    runs, start = [], None
    for y, v in enumerate(lit):
        if v and start is None:
            start = y
        if not v and start is not None:
            runs.append((start, y - 1))
            start = None
    if start is not None:
        runs.append((start, len(lit) - 1))
    return runs


shots, out = sys.argv[1], sys.argv[2]
for name, shot, rows in PICTURES:
    a = np.asarray(Image.open(f"{shots}/{shot}").convert("RGB"))
    runs = text_rows(a)
    first, last = runs[rows[0]], runs[rows[-1]]
    top = first[0] - (first[0] - runs[rows[0] - 1][1] - 1) // 2
    below = runs[rows[-1] + 1][0] if rows[-1] + 1 < len(runs) else len(a)
    bottom = last[1] + (below - last[1] - 1) // 2
    if (bottom - top + 1) % 2:
        bottom += 1
    crop = a[top : bottom + 1]
    h, w = crop.shape[:2]
    half = ((crop.astype(np.uint32).reshape(h // 2, 2, w // 2, 2, 3).sum(axis=(1, 3)) + 2) // 4).astype(np.uint8)
    for dpi, img in (("192", crop), ("96", half)):
        path = f"{out}/{name}_{dpi}.bmp"
        Image.fromarray(img, "RGB").save(path)
        md5 = hashlib.md5(open(path, "rb").read()).hexdigest()
        print(f"{name}_{dpi}.bmp from {shot} rows {top}-{bottom}, {img.shape[1]}x{img.shape[0]}, md5 {md5}")
