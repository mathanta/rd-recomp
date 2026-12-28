# Every texture on the disc, decoded, with the name the texture loader looks for.
import os, glob, struct, sys
import numpy as np
from lz import lz10
from xx import xxh64

TILE = {0: (8, 8, 4), 1: (8, 4, 8), 2: (8, 4, 8), 3: (4, 4, 16), 4: (4, 4, 16), 5: (4, 4, 16),
        6: (4, 4, 32), 8: (8, 8, 4), 9: (8, 4, 8), 14: (8, 8, 4)}

def exp(v, bits): return v * 255 // ((1 << bits) - 1)
def rgb565(v): return np.stack([exp(v >> 11, 5), exp((v >> 5) & 63, 6), exp(v & 31, 5), np.full(v.shape, 255)], -1)
def rgb5a3(v):
    o = v & 0x8000
    return np.stack([np.where(o, exp((v >> 10) & 31, 5), exp((v >> 8) & 15, 4)),
                     np.where(o, exp((v >> 5) & 31, 5), exp((v >> 4) & 15, 4)),
                     np.where(o, exp(v & 31, 5), exp(v & 15, 4)), np.where(o, 255, exp((v >> 12) & 7, 3))], -1)

def decode(raw, w, h, fmt, pal):
    bw, bh, bpp = TILE[fmt]
    W, H = (w + bw - 1) // bw * bw, (h + bh - 1) // bh * bh
    n = (W // bw) * (H // bh)
    b = np.frombuffer(raw, np.uint8)
    if fmt in (0, 8):
        v = np.stack([b >> 4, b & 15], -1).reshape(n, bh, bw).astype(np.int32)
    elif fmt in (1, 2, 9):
        v = b.reshape(n, bh, bw).astype(np.int32)
    elif fmt in (3, 4, 5):
        v = np.frombuffer(raw, '>u2').reshape(n, bh, bw).astype(np.int32)
    if fmt == 0: c = np.repeat((v * 17)[..., None], 4, -1)
    elif fmt == 1: c = np.repeat(v[..., None], 4, -1)
    elif fmt == 2: c = np.stack([(v & 15) * 17] * 3 + [(v >> 4) * 17], -1)
    elif fmt == 3: c = np.stack([v & 255] * 3 + [v >> 8], -1)
    elif fmt == 4: c = rgb565(v)
    elif fmt == 5: c = rgb5a3(v)
    elif fmt == 6:
        t = b.reshape(n, 64)
        c = np.stack([t[:, 1:32:2], t[:, 32::2], t[:, 33::2], t[:, 0:32:2]], -1).reshape(n, 4, 4, 4)
    elif fmt in (8, 9):
        p = np.frombuffer(pal[1], '>u2').astype(np.int32)
        lut = rgb565(p) if pal[0] == 1 else rgb5a3(p) if pal[0] == 2 else np.stack([p & 255] * 3 + [p >> 8], -1)
        c = np.concatenate([lut, np.zeros((256, 4), lut.dtype)])[v]
    elif fmt == 14:
        s = b.reshape(n * 4, 8)
        c0 = (s[:, 0].astype(int) << 8) | s[:, 1]
        c1 = (s[:, 2].astype(int) << 8) | s[:, 3]
        a, d = rgb565(c0), rgb565(c1)
        gt = (c0 > c1)[:, None]
        p2 = np.where(gt, (2 * a + d) // 3, (a + d) // 2)
        p3 = np.where(gt, (a + 2 * d) // 3, (a + d) // 2)
        p3[~gt[:, 0], 3] = 0
        lut = np.stack([a, d, p2, p3], 1)
        ix = np.stack([(s[:, 4:] >> sh) & 3 for sh in (6, 4, 2, 0)], -1)
        c = lut[np.arange(n * 4)[:, None, None], ix].reshape(n, 2, 2, 4, 4, 4).swapaxes(2, 3).reshape(n, 8, 8, 4)
    c = c.reshape((H // bh, W // bw, bh, bw, 4)).swapaxes(1, 2).reshape(H, W, 4)
    return c[:h, :w].astype(np.uint8)

def unpack(data):
    """The files inside a 'pack' archive."""
    count = struct.unpack('>H', data[4:6])[0]
    for i in range(count):
        _, name, offset, size = struct.unpack('>IIII', data[8 + 16 * i:24 + 16 * i])
        yield data[name:data.index(b'\0', name)].decode('ascii', 'replace'), data[offset:offset + size]

def opened(data):
    """LZ10 data unpacked, anything else as it is."""
    if data[:1] == b'\x10' and len(data) > 8:
        try:
            return lz10(data)
        except Exception:
            pass
    return data

def inside(rel, d):
    """Every texture list in a file: whole, inside 'pack' archives, or embedded in other data."""
    d = opened(d)
    if d[:4] == b'pack':
        for name, inner in unpack(d):
            yield from inside(f'{rel}/{name}', inner)
        return
    at, number = d.find(b'\x00\x20\xaf\x30'), 0
    while at >= 0:
        if at % 4 == 0:
            yield (rel if at == 0 else f'{rel}@{number}'), d[at:]
            number += 1
        at = d.find(b'\x00\x20\xaf\x30', at + 4)

def sources(root):
    for path in sorted(glob.glob(root + '/**/*', recursive=True)):
        if not os.path.isfile(path) or path.lower().endswith(('.thp', '.adp', '.dsp', '.hps')):
            continue
        rel = os.path.relpath(path, root).replace(os.sep, '/')
        try:
            yield from inside(rel, open(path, 'rb').read())
        except Exception as e:
            print('skip', rel, repr(e)[:80], file=sys.stderr)

def textures(root):
    """(file, number, loader name, raw bytes, width, height, format, palette) under the disc's files folder."""
    for rel, d in sources(root):
        try:
            if d[:4] != b'\x00\x20\xaf\x30':
                continue
            n, tab = struct.unpack('>II', d[4:12])
            for i in range(n):
                ih, ph = struct.unpack('>II', d[tab + 8 * i:tab + 8 * i + 8])
                h, w, fmt, off = struct.unpack('>HHII', d[ih:ih + 12])
                if fmt not in TILE or not 0 < w <= 1024 or not 0 < h <= 1024:
                    continue
                pal = None
                if ph:
                    cnt, _, _, pf, po = struct.unpack('>HBBII', d[ph:ph + 12])
                    pal = (pf, d[po:po + cnt * 2])
                if fmt in (8, 9) and not pal:
                    continue
                bw, bh, bpp = TILE[fmt]
                size = ((w + bw - 1) // bw) * ((h + bh - 1) // bh) * bw * bh * bpp // 8
                raw = d[off:off + size]
                if len(raw) < size:
                    continue
                middle = ''
                if fmt in (8, 9):  # the loader hashes the part of the palette the picture uses
                    ix = np.frombuffer(raw, np.uint8)
                    if fmt == 8:
                        ix = np.concatenate([ix >> 4, ix & 15])
                    used = pal[1][int(ix.min()) * 2:(int(ix.max()) + 1) * 2]
                    middle = f'{xxh64(used):016x}_'
                yield rel, i, f'tex1_{w}x{h}_{xxh64(raw):016x}_{middle}{fmt}', raw, w, h, fmt, pal
        except Exception as e:
            print('skip', rel, repr(e)[:80], file=sys.stderr)
    yield from font_pages(root)

def font_pages(root):
    """The lettering sheets inside the .gcf font files: 256x256, 4 bits a pixel."""
    for path in sorted(glob.glob(root + '/Fonts/*.gcf')):
        d = opened(open(path, 'rb').read())
        start = struct.unpack('>I', d[0x24:0x28])[0]
        for i in range((len(d) - start) // 32768):
            raw = d[start + i * 32768:start + (i + 1) * 32768]
            yield os.path.relpath(path, root).replace(os.sep, '/'), i, f'tex1_256x256_{xxh64(raw):016x}_0', raw, 256, 256, 0, None
