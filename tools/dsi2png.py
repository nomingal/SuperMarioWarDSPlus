#!/usr/bin/env python3
"""Decode a DSI1 image back to PNG (for checking the converter)."""
import struct, subprocess, sys, tempfile, os
import numpy as np
from PIL import Image

def lz_decode(c):
    n = c[1] | c[2] << 8 | c[3] << 16
    out = bytearray(); i = 4
    while len(out) < n:
        fl = c[i]; i += 1
        for b in range(8):
            if len(out) >= n: break
            if fl & 0x80:
                v = c[i] << 8 | c[i+1]; i += 2
                ln = (v >> 12) + 3; d = (v & 0xfff) + 1
                for _ in range(ln): out.append(out[-d])
            else:
                out.append(c[i]); i += 1
            fl <<= 1
    return bytes(out[:n])

def load(path):
    d = open(path, 'rb').read()
    kind, _, npal, w, h, pw, ph, xn, xd, yn, yd, raw, comp = struct.unpack('<BBHHHHHBBBBII', d[4:28])
    o = 28
    pal = struct.unpack('<%dH' % npal, d[o:o+2*npal]); o += 2*npal
    data = lz_decode(d[o:]) if comp else d[o:o+raw]
    if kind == 0:
        pitch = (pw*3+3)&~3
        a = np.frombuffer(data, np.uint8).reshape(ph, pitch)[:, :pw*3].reshape(ph, pw, 3)
        return Image.fromarray(a.copy())
    def c(v): return ((v & 31) << 3, ((v >> 5) & 31) << 3, ((v >> 10) & 31) << 3)
    pitch = (pw+3)&~3
    a = np.frombuffer(data, np.uint8).reshape(ph, pitch)[:, :pw]
    lut = np.array([c(p) for p in pal] + [(0,0,0)]*(256-len(pal)), np.uint8)
    return Image.fromarray(lut[a])

if __name__ == '__main__':
    im = load(sys.argv[1]); im.save(sys.argv[2]); print(im.size)
