# The About box's Analog Whispers, the installer's typeface, as Hollow glyph strips (hollow/docs/skin-format.md,
# Fonts) at every scale the skin ships: fonts/aw_<ink>_<px>.png at 1x and scales/<s>/fonts/ at the others, each
# rasterized at its own size, so the box is as sharp at 2x as at 1x. The font files stay beside the Installer
# (../../Installer, not in this repository): the free edition, with the few marks it lacks (BORROWED) taken from
# the licensed one; every other code in the strips is blank.
#   python blender/scripts/aw_font.py       (from the repo root, needs Pillow; FSVR_THEME=dark writes the dark strips)
from pathlib import Path
import math, os
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[2]
THEME = os.environ.get('FSVR_THEME', 'light').lower()
if THEME not in ('light', 'dark'):
    raise SystemExit('FSVR_THEME must be light or dark')
SKIN = ROOT / 'plugin' / ('skin_dark' if THEME == 'dark' else 'skin')
TTF = ROOT.parent / 'Installer' / 'Analog Whispers FREE.ttf'
LICENSED = ROOT.parent / 'Installer' / 'Analog Whispers.ttf'
BORROWED = "'+;:/()"
BLACK, GREY = ((232, 239, 242), (158, 170, 179)) if THEME == 'dark' else ((0, 0, 0), (0x78, 0x74, 0x78))   # installer ink, or the dark skin's light strips
SCALES = [0.5, 0.75, 1, 1.5, 2]   # kit.SCALES; kit itself needs Blender


def lround(v):   # kit.lround: std::lround, as the runtime rounds a scaled size
    return int(math.floor(v + 0.5))


STRIPS = [('black', BLACK, 16), ('black', BLACK, 24), ('grey', GREY, 13), ('grey', GREY, 16), ('grey', GREY, 24)]


def glyph_strip(px, ink):
    free, lic = ImageFont.truetype(str(TTF), px), ImageFont.truetype(str(LICENSED), px)
    asc, desc = free.getmetrics()
    h = asc + desc
    cells = []
    for c in range(256):
        ch = chr(c)
        f = lic if ch in BORROWED else free
        printable = 32 <= c < 127 or c >= 160
        w = max(1, round(f.getlength(ch))) if printable else 1
        im = Image.new('L', (w, h), 0)
        if printable and c != 32:
            ImageDraw.Draw(im).text((0, asc - f.getmetrics()[0]), ch, font=f, fill=255)   # on the free edition's baseline
        cells.append(im)
    strip = Image.new('RGBA', (sum(i.width for i in cells), h + 1), (0, 0, 0, 0))
    x = 0
    for im in cells:
        strip.putpixel((x, 0), (255, 255, 255, 255))   # the marker row: a glyph starts here
        strip.paste(Image.new('RGBA', im.size, ink + (255,)), (x, 1), im)
        x += im.width
    return strip


if __name__ == '__main__':
    for name, ink, px in STRIPS:
        for s in SCALES:
            out = SKIN / 'fonts' if s == 1 else SKIN / 'scales' / ('%g' % s) / 'fonts'
            out.mkdir(parents=True, exist_ok=True)
            glyph_strip(lround(px * s), ink).save(out / ('aw_%s_%d.png' % (name, px)))
        print('aw_%s_%d' % (name, px))
