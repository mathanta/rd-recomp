# Makes the port menu's pictures and lettering from your own Radiant Dawn disc.
# usage: menu_art.py <game folder> <play folder>
# The pictures are Nintendo's: they are made on your PC and are not part of the port.
# A picture in <play>/textures with the same name (an upscaled one) is used if present.
import glob, os, struct, sys
from PIL import Image, ImageChops
import disc
from lz import lz10

files, play = os.path.join(sys.argv[1], 'files'), sys.argv[2]
out = os.path.join(play, 'menu')
os.makedirs(out, exist_ok=True)

WANT = {  # (file on the disc, picture number): menu picture
    ('window/always/always.cms', 4): 'top', ('window/always/always.cms', 5): 'edge',
    ('window/always/always.cms', 25): 'paper', ('window/always/always.cms', 35): 'hl_end',
    ('window/always/always.cms', 36): 'hl_mid', ('window/route.tpl', 19): 'hand',
    ('window/arrow.tpl', 0): 'arrow',
}
# Only the files named above are read, not the whole disc.
disc.sources = lambda root: (part for rel in sorted({r for r, _ in WANT})
                             for part in disc.inside(rel, open(os.path.join(root, rel), 'rb').read()))

def save(name, im):
    with open(os.path.join(out, name + '.rgba'), 'wb') as f:
        f.write(struct.pack('<II', *im.size) + im.tobytes())

made = set()
for rel, i, name, raw, w, h, fmt, pal in disc.textures(files):
    want = WANT.get((rel, i))
    if not want:
        continue
    hd = glob.glob(os.path.join(play, 'textures', '**', name + '.*'), recursive=True)
    if hd:
        im = Image.open(hd[0]).convert('RGBA')
    else:
        im = Image.fromarray(disc.decode(raw, w, h, fmt, pal), 'RGBA').resize((w * 4, h * 4), Image.LANCZOS)
    if want.startswith('hl_'):  # a gray glow: its brightness is its opacity
        alpha = ImageChops.multiply(im.getchannel('R'), im.getchannel('A'))
        im = Image.merge('RGBA', [Image.new('L', im.size, 255)] * 3 + [alpha])
    save(want, im)
    made.add(want)
missing = set(WANT.values()) - made
if missing:
    sys.exit('menu pictures not found on the disc: ' + ', '.join(sorted(missing)))

# The lettering: the game's font file, its printable ASCII glyphs at four times size.
data = lz10(open(os.path.join(files, 'Fonts', 'system.cms'), 'rb').read())
start = struct.unpack('>I', data[0x24:0x28])[0]
glyphs = {}
for at in range(0x30, start, 16):
    c, *g = struct.unpack('>HHHHBBbbB', data[at:at + 13])
    glyphs[c] = g

def page(number):  # 256x256, 4 bits a pixel, in 8x8 tiles
    im = Image.new('L', (256, 256))
    px, at = im.load(), start + number * 32768
    for ty in range(0, 256, 8):
        for tx in range(0, 256, 8):
            for y in range(8):
                for x in range(0, 8, 2):
                    b = data[at]
                    at += 1
                    px[tx + x, ty + y], px[tx + x + 1, ty + y] = (b >> 4) * 17, (b & 15) * 17
    return im

pages = {}
atlas = Image.new('RGBA', (2048, 2048), (255, 255, 255, 0))
x = y = row = 0
met = []
for c in range(32, 127):
    pg, gx, gy, gw, gh, left, up, advance = glyphs.get(c, glyphs[32])
    if pg not in pages:
        pages[pg] = page(pg)
    alpha = pages[pg].crop((gx, gy, gx + gw, gy + gh)).resize((gw * 4, gh * 4), Image.LANCZOS)
    if x + gw * 4 + 4 > 2048:
        x, y, row = 0, y + row + 4, 0
    atlas.paste(Image.merge('RGBA', [Image.new('L', alpha.size, 255)] * 3 + [alpha]), (x, y))
    met.append((x, y, gw * 4, gh * 4, left * 4, up * 4, advance * 4))
    x, row = x + gw * 4 + 4, max(row, gh * 4)
save('font', atlas.crop((0, 0, 2048, y + row)))
with open(os.path.join(out, 'font.met'), 'wb') as f:
    f.write(b''.join(struct.pack('<7h', *m) for m in met))
print('menu pictures:', len(made) + 1)
