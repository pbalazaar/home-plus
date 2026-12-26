"""The pictures net_test.c asks its stand-in service for: solid colours, so they're small files that
decode big, and something like a photograph for the JPEGs. usage: make-fixtures.py <dir>"""
import os
import random
import sys

from PIL import Image, ImageDraw

out = sys.argv[1]
os.makedirs(out, exist_ok=True)


def path(name):
    return os.path.join(out, name)


def read(name):
    with open(path(name), 'rb') as f:
        return f.read()


def write(name, data):
    with open(path(name), 'wb') as f:
        f.write(data)


def solid(name, w, h, rgb):
    Image.new('RGB', (w, h), rgb).save(path(name))


def photo(w, h):
    """Soft colours, some grain and hard edges, the same at each run."""
    rnd = random.Random(1)

    def noise(nw, nh, how):
        return Image.frombytes('RGB', (nw, nh), rnd.randbytes(nw * nh * 3)).resize((w, h), how)

    im = Image.blend(noise(16, 9, Image.BICUBIC), noise(w // 3, h // 3, Image.BILINEAR), 0.15)
    draw = ImageDraw.Draw(im)
    for i in range(24):
        x, y = rnd.randrange(w), rnd.randrange(h)
        box = (x, y, x + rnd.randrange(8, w // 5), y + rnd.randrange(8, h // 5))
        [draw.rectangle, draw.ellipse, draw.line][i % 3](box, fill=tuple(rnd.randrange(256) for _ in range(3)))
    return im


solid('big.png', 2048, 2048, (40, 80, 120))    # 16 MB decoded: the allowance for pictures waiting
solid('huge.png', 4000, 4000, (120, 40, 80))   # 61 MB decoded, and its 1920 x 1920 copy: past the decode allowance
solid('uhd.png', 3840, 2160, (80, 120, 40))    # TMDB's largest: decoded, and kept at 1920 x 1080
solid('hd.png', 1920, 1080, (60, 60, 60))      # 8 MB decoded
for n in 'abcdxyz':
    solid(f'{n}.png', 64, 64, (10, 20, 30))
data = read('hd.png')
write('truncated.png', data[:len(data) // 2])
write('garbage.bin', b'not a picture ' * 100)
write('empty.gif',  # no pixels, which stb decodes: 0 x 0, with an image of 0 x 0
      b'GIF89a' + bytes([0, 0, 0, 0, 0x80, 0, 0, 0, 0, 0, 255, 255, 255]) + b',' + bytes(9) + bytes([2, 2, 0x4c, 1, 0]) + b';')

# JPEGs: each way of storing the colours (subsampling 0 is 4:4:4, 1 is 4:2:2, 2 is 4:2:0), in one scan or several
im = photo(1280, 720)
for name, sub in ('444', 0), ('422', 1), ('420', 2):
    im.save(path(f'{name}.jpg'), quality=90, subsampling=sub)
    im.save(path(f'{name}-progressive.jpg'), quality=90, subsampling=sub, progressive=True)
im.convert('L').save(path('grey.jpg'), quality=90)
im.convert('L').save(path('grey-progressive.jpg'), quality=90, progressive=True)
im.crop((0, 0, 1001, 563)).save(path('odd.jpg'), quality=90, subsampling=2)  # its last blocks are cut off on both sides
im.convert('CMYK').save(path('cmyk.jpg'), quality=90)
im.resize((3840, 2160)).save(path('uhd.jpg'), quality=80, subsampling=2)
im.resize((3840, 2160)).save(path('uhd-progressive.jpg'), quality=80, subsampling=2, progressive=True)
Image.new('RGB', (4000, 4000), (120, 40, 80)).save(path('huge.jpg'))  # as huge.png, but by rows it holds only its copy

# one whose parts are named R, G and B: those are its colours as they are, whatever its header says
data = bytearray(read('444.jpg'))
for marker, first, step in (0xc0, 10, 3), (0xda, 5, 2):  # the frame's header, the scan's: where they name the parts
    at = data.index(bytes([0xff, marker]))
    for i, part in enumerate(b'RGB'):
        data[at + first + i * step] = part
write('named-rgb.jpg', data)

# broken ones: cut in the middle, cut in the header, and with a stretch of something else in the middle
for name in '420', '420-progressive':
    data = read(f'{name}.jpg')
    write(f'{name}-cut.jpg', data[:len(data) // 2])
    write(f'{name}-broken.jpg', data[:len(data) // 2] + b'\x55\xaa\x33' * 200 + data[len(data) // 2 + 600:])
write('header.jpg', read('420.jpg')[:200])

# PNGs to shrink: opaque, and with every alpha there is, some of it next to none at all
photo(1000, 563).save(path('opaque.png'))
clear = photo(700, 500)
alpha = Image.linear_gradient('L').resize((700, 500))
ImageDraw.Draw(alpha).rectangle((100, 100, 300, 250), fill=0)
ImageDraw.Draw(alpha).rectangle((400, 100, 600, 250), fill=1)
ImageDraw.Draw(alpha).ellipse((200, 200, 500, 450), fill=255)
clear.putalpha(alpha)
clear.save(path('clear.png'))
