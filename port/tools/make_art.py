#!/usr/bin/env python3
"""
The 3DS app's HOME Menu art, drawn from scratch (no game art, logos or
screenshots): a dark field, a red band and "CODE: VERONICA X 3DS" in a small
pixel font ("Old 3DS" under it for the Old 3DS build).

    make_art.py OUTDIR [--o3ds]

writes OUTDIR/icon.png (48x48, for the SMDH of the .3dsx and the CIA),
OUTDIR/banner.png (256x128) and OUTDIR/banner.wav (the HOME Menu banner
sound, under 3 seconds).  Only the standard library: PNG through zlib +
struct, the sound through wave.
"""
import math
import os
import struct
import sys
import wave
import zlib

# ---- pixel fonts (only the letters the art uses) -----------------------------
# 5x7 for the banner
FONT5 = {
    "A": ["01110", "10001", "10001", "11111", "10001", "10001", "10001"],
    "C": ["01110", "10001", "10000", "10000", "10000", "10001", "01110"],
    "D": ["11110", "10001", "10001", "10001", "10001", "10001", "11110"],
    "E": ["11111", "10000", "10000", "11110", "10000", "10000", "11111"],
    "I": ["01110", "00100", "00100", "00100", "00100", "00100", "01110"],
    "N": ["10001", "11001", "10101", "10011", "10001", "10001", "10001"],
    "O": ["01110", "10001", "10001", "10001", "10001", "10001", "01110"],
    "R": ["11110", "10001", "10001", "11110", "10100", "10010", "10001"],
    "S": ["01111", "10000", "10000", "01110", "00001", "00001", "11110"],
    "V": ["10001", "10001", "10001", "10001", "10001", "01010", "00100"],
    "X": ["10001", "10001", "01010", "00100", "01010", "10001", "10001"],
    "3": ["11110", "00001", "00001", "01110", "00001", "00001", "11110"],
    ":": ["00000", "00100", "00100", "00000", "00100", "00100", "00000"],
    "l": ["01100", "00100", "00100", "00100", "00100", "00100", "01110"],
    "d": ["00001", "00001", "01101", "10011", "10001", "10011", "01101"],
    " ": ["00000"] * 7,
}
# 4x5 for the 48x48 icon
FONT4 = {
    "A": ["0110", "1001", "1111", "1001", "1001"],
    "C": ["0111", "1000", "1000", "1000", "0111"],
    "D": ["1110", "1001", "1001", "1001", "1110"],
    "E": ["1111", "1000", "1110", "1000", "1111"],
    "I": ["1110", "0100", "0100", "0100", "1110"],
    "N": ["1001", "1101", "1011", "1001", "1001"],
    "O": ["0110", "1001", "1001", "1001", "0110"],
    "R": ["1110", "1001", "1110", "1010", "1001"],
    "S": ["0111", "1000", "0110", "0001", "1110"],
    "V": ["1001", "1001", "1001", "0110", "0110"],
    "X": ["1001", "1001", "0110", "1001", "1001"],
    "3": ["1110", "0001", "0110", "0001", "1110"],
    ":": ["0000", "0100", "0000", "0100", "0000"],
    "l": ["1100", "0100", "0100", "0100", "1110"],
    "d": ["0001", "0001", "0111", "1001", "0111"],
    " ": ["0000"] * 5,
}


class Image:
    def __init__(self, w, h, rgb):
        self.w, self.h = w, h
        self.px = [[list(rgb) for _ in range(w)] for _ in range(h)]

    def put(self, x, y, rgb):
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[y][x] = list(rgb)

    def rect(self, x0, y0, x1, y1, rgb):
        for y in range(max(0, y0), min(self.h, y1)):
            for x in range(max(0, x0), min(self.w, x1)):
                self.px[y][x] = list(rgb)

    def png(self, path):
        raw = b"".join(b"\0" + bytes(c for p in row for c in (p[0], p[1], p[2], 255))
                       for row in self.px)

        def chunk(kind, data):
            return (struct.pack(">I", len(data)) + kind + data
                    + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n")
            f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", self.w, self.h, 8, 6, 0, 0, 0)))
            f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
            f.write(chunk(b"IEND", b""))


def text_width(font, s, scale):
    gw = len(font["A"][0])
    return (len(s) * (gw + 1) - 1) * scale


def draw_text(img, font, s, x, y, scale, rgb, shadow=None):
    gw = len(font["A"][0])
    for layer, (dx, dy, col) in enumerate(((scale, scale, shadow), (0, 0, rgb))):
        if col is None:
            continue
        cx = x
        for ch in s:
            for gy, row in enumerate(font[ch]):
                for gx, bit in enumerate(row):
                    if bit == "1":
                        img.rect(cx + gx * scale + dx, y + gy * scale + dy,
                                 cx + (gx + 1) * scale + dx, y + (gy + 1) * scale + dy, col)
            cx += (gw + 1) * scale


def centred(img, font, s, y, scale, rgb, shadow=None):
    draw_text(img, font, s, (img.w - text_width(font, s, scale)) // 2, y, scale, rgb, shadow)


def field(img):
    """the dark field: a faint vertical fade, darker at the edges"""
    for y in range(img.h):
        t = y / max(1, img.h - 1)
        for x in range(img.w):
            e = abs(x / max(1, img.w - 1) - 0.5) * 2
            v = 22 - 10 * t - 8 * e * e
            img.px[y][x] = [int(v), int(v * 0.8), int(v * 0.9)]


def band(img, y0, y1):
    """the red band, brighter in the middle, with thin dark-red rules"""
    for y in range(y0, y1):
        t = (y - y0) / max(1, y1 - y0 - 1)
        k = 1 - abs(t - 0.5) * 1.2
        for x in range(img.w):
            img.px[y][x] = [int(110 + 60 * k), int(8 + 6 * k), int(14 + 8 * k)]
    img.rect(0, y0 - 1, img.w, y0, (60, 4, 8))
    img.rect(0, y1, img.w, y1 + 1, (60, 4, 8))


WHITE = (236, 230, 222)
GREY = (150, 140, 136)
SHADOW = (40, 2, 4)
PALE_RED = (200, 70, 70)


def make_icon(path, o3ds):
    img = Image(48, 48, (0, 0, 0))
    field(img)
    band(img, 15, 28)
    centred(img, FONT4, "CODE:", 7, 1, GREY)
    centred(img, FONT4, "VERONICA", 19, 1, WHITE)
    if o3ds:
        centred(img, FONT4, "X 3DS", 31, 1, WHITE)
        centred(img, FONT4, "Old 3DS", 39, 1, PALE_RED)
    else:
        centred(img, FONT4, "X 3DS", 34, 1, WHITE)
    img.png(path)


def make_banner(path, o3ds):
    img = Image(256, 128, (0, 0, 0))
    field(img)
    band(img, 44, 76)
    centred(img, FONT5, "CODE: VERONICA X 3DS", 53, 2, WHITE, SHADOW)
    if o3ds:
        centred(img, FONT5, "Old 3DS", 88, 2, PALE_RED)
    img.png(path)


def make_sound(path):
    """a low, fading two-note sting (about 1.6 s, 16-bit mono)"""
    rate, secs = 22050, 1.6
    n = int(rate * secs)
    frames = bytearray()
    for i in range(n):
        t = i / rate
        env = min(1.0, t / 0.02) * math.exp(-2.2 * t)
        f = 110.0 if t < 0.5 else 82.41
        v = (0.55 * math.sin(2 * math.pi * f * t)
             + 0.25 * math.sin(2 * math.pi * f * 1.5 * t)
             + 0.12 * math.sin(2 * math.pi * f * 2.0 * t))
        frames += struct.pack("<h", int(max(-1.0, min(1.0, v * env)) * 20000))
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(frames))


def main(argv):
    args = [a for a in argv if not a.startswith("--")]
    if len(args) != 1:
        sys.stderr.write("usage: make_art.py OUTDIR [--o3ds]\n")
        return 2
    out, o3ds = args[0], "--o3ds" in argv
    os.makedirs(out, exist_ok=True)
    make_icon(os.path.join(out, "icon.png"), o3ds)
    make_banner(os.path.join(out, "banner.png"), o3ds)
    make_sound(os.path.join(out, "banner.wav"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
