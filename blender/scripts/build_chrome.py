# Builds blender/chrome.blend: the main window's chrome from layout.py. One sheet of the mottled aqua chrome
# with the wells cut into it (the content, the operator column and the keyboard), 45 degree walls, brushed
# floors; the page tabs as raised plates, each with a cutter that sinks it into the content well instead; the
# slots the two wheels lie in.
#   In Blender (blender/scripts on sys.path): import build_chrome; build_chrome.build()
#   or: blender -b -P blender/scripts/build_chrome.py
import os, sys, math
import bpy
HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import kit, layout as L

TAB_PLATE = 4       # how far a raised tab stands off the sheet, px
RIM = 1.5           # the dark rim round a raised tab


def kit_srgb(c):
    return tuple(((v / 255 + 0.055) / 1.055) ** 2.4 if v / 255 > 0.04045 else v / 255 / 12.92 for v in c)


def trim_path(x, y, w, h, inset, r, segs=6):
    """The top and sides of a tab's opening, as a polyline for the active tab's cyan rim."""
    x0, x1 = x + inset, x + w - inset
    y0, y1 = y + inset, y + h
    r = min(r, (x1 - x0) / 2)
    pts = [(x0, y1), (x0, y0 + r)]
    for i in range(segs + 1):
        a = math.radians(180 + 90 * i / segs)
        pts.append((x0 + r + r * math.cos(a), y0 + r + r * math.sin(a)))
    for i in range(segs + 1):
        a = math.radians(270 + 90 * i / segs)
        pts.append((x1 - r + r * math.cos(a), y0 + r + r * math.sin(a)))
    pts += [(x1, y1)]
    return pts


def trapezoid(x, y, w, h, slant, r=3, inset=0.0):
    """A tab's outline: its foot (x, y + h) to (x + w, y + h), its top `slant` in from each end; with inset, the
    same shape every edge moved in by that many pixels."""
    if inset:
        cos = h / (h * h + slant * slant) ** 0.5
        dx = slant * inset / h + inset / cos
        x, w, y, h, slant = x + dx, w - 2 * dx, y + inset, h - 2 * inset, slant * (h - 2 * inset) / h
        r = max(r - inset / 2, 0.5)
    return kit.rounded_poly([(x, y + h), (x + slant, y), (x + w - slant, y), (x + w, y + h)], r, 6)


def tab_shape(x, y, w, h, inset, r=4):
    """A raised tab's outline: its top and sides moved in by `inset`, its foot (y + h) left where it is, square,
    so the tab runs into the well's lip like a folder's tab rather than standing on the chrome as a button."""
    eps = 0.02   # a foot corner with an edge this short beside it keeps (next to) no rounding
    return kit.rounded_poly([(x + inset, y + h), (x + inset, y + h - eps), (x + inset, y + inset), (x + w - inset, y + inset),
                             (x + w - inset, y + h - eps), (x + w - inset, y + h)], r, 6)


def square_top_left(pts, x, y, r, segs=8):
    """kit.rounded_rect's outline with its top-left corner square: the corner's segs + 1 points (its last) laid
    along the two edges instead of round the arc, so a pocket's top and floor outlines keep as many points."""
    half = segs // 2
    return pts[:-(segs + 1)] + [(x, y + r * (1 - k / half)) for k in range(half)] +         [(x + r * (k - half) / (segs - half), y) for k in range(half, segs + 1)]


def well(name, rect, material, cutters, radius=L.RADIUS, depth=L.DEPTH, square_tl=False):
    """A well's cutter; square_tl leaves its top-left corner square, for the tab that opens into it there."""
    x, y, w, h = rect
    rf = max(radius - depth, 0.5)
    top = kit.rounded_rect(x, y, w, h, radius, 8)
    floor = kit.rounded_rect(x + depth, y + depth, w - 2 * depth, h - 2 * depth, rf, 8)
    if square_tl:
        top, floor = square_top_left(top, x, y, radius), square_top_left(floor, x + depth, y + depth, rf)
    return kit.pocket(name, top, floor, depth, material, cutters)


def build(save=True):
    bpy.ops.wm.read_homefile(use_empty=True)
    sc = kit.studio(samples=48)
    sc.name = 'Chrome'
    trim_mat = None
    if kit.DARK:
        aqua = kit.graphite()
        kit.graphite('GraphiteHover', tint=(1.22, 1.22, 1.22)).use_fake_user = True
        floor = kit.brushed('Brushed45', colour=(0.015, 0.019, 0.023), streak=0.16)
        keybed = kit.brushed('Keybed', colour=(0.008, 0.010, 0.013), streak=0.12)
        rim = kit.plain('TabRim', (0.012, 0.015, 0.019), metallic=0.3, roughness=0.45)
        trim_mat = kit.plain('TabTrim', (0.012, 0.038, 0.044), metallic=0.1, roughness=0.4,
                             emission=kit_srgb((0x4b, 0xa8, 0xb8)), strength=0.85)
        tab_face = kit.graphite('GraphiteTab', tint=(1.10, 1.10, 1.10))
    else:
        aqua = kit.aqua()
        kit.aqua('AquaHover', tint=(1.08, 1.08, 1.08)).use_fake_user = True   # a raised tab under the pointer; kept when saved
        floor = kit.brushed('Brushed45', colour=(0.42, 0.50, 0.52), streak=0.14)
        keybed = kit.brushed('Keybed', colour=(0.16, 0.19, 0.20), streak=0.10)
        rim = kit.plain('TabRim', (0.05, 0.07, 0.08), metallic=0.2, roughness=0.5)
    sheet_c = kit.clear('Sheet')
    cut_c = kit.clear('Cutters')
    cut_c.hide_render = True
    cut_c.hide_viewport = True
    tabs_c = kit.clear('Tabs')
    off_c = kit.clear('TabCutters')   # the cutters of tabs that are raised: not cutting
    off_c.hide_render = True
    off_c.hide_viewport = True

    sheet = kit.prism('Sheet', kit.rounded_rect(0, 0, L.W, L.H, 0), -14, 0, aqua, collection=sheet_c)
    kit.bevel(sheet, 1.5, 2)
    well('ContentWell', L.CONTENT, floor, cut_c, square_tl=True)   # the first tab opens into it there
    well('OpWell', L.OPCOL, floor, cut_c)
    well('KeyWell', L.KEYWELL, keybed, cut_c)
    md = sheet.modifiers.new('Wells', 'BOOLEAN')
    md.operation, md.operand_type, md.collection = 'DIFFERENCE', 'COLLECTION', cut_c
    md.solver, md.material_mode = 'EXACT', 'TRANSFER'
    sheet.modifiers.move(len(sheet.modifiers) - 1, 0)   # cut first, then bevel the outer edge

    for i, (name, caption, page) in enumerate(L.TABS):
        x, y, w, h = L.tab_rect(i)
        base = kit.prism('TabRim_' + name, tab_shape(x, y, w, h, 0), 0, 1.0, rim, collection=tabs_c)
        plate = kit.prism('Tab_' + name, tab_shape(x, y, w, h, RIM), 1.0, 1.0 + TAB_PLATE, aqua,
                          collection=tabs_c, top_outline=tab_shape(x, y, w, h, RIM + TAB_PLATE - 1))
        kit.bevel(plate, 0.8, 2)
        for o in (base, plate):   # a tab casts no shadow onto the well it opens into
            o.visible_shadow = False
        # sunk: the same outline down into the content well, deep enough that its floor meets the well's floor
        hd = h + L.DEPTH + 12
        c = kit.prism('TabCut_' + name, trapezoid(x, y, w, hd, L.TAB_SLANT * hd / h, 4, L.DEPTH), -L.DEPTH, 1.0,
                      tab_face if kit.DARK else floor,
                      collection=off_c, top_outline=trapezoid(x, y, w, hd, L.TAB_SLANT * hd / h, 4, -1.0))
        c['tab'] = name
        if kit.DARK:
            # the selected tab's cyan rim, drawn inside the opening along its top and sides
            cu = bpy.data.curves.new('TabTrim_' + name, 'CURVE')
            cu.dimensions = '3D'
            cu.bevel_depth = 0.65 * kit.PX
            cu.bevel_resolution = 2
            cu.use_fill_caps = True
            sp = cu.splines.new('POLY')
            path = trim_path(x, y, w, h, 1.2, 4.5)
            sp.points.add(len(path) - 1)
            for p, (px_, py_) in zip(sp.points, path):
                v = kit.W(px_, py_, 0.15)
                p.co = (v.x, v.y, v.z, 1)
            trim = bpy.data.objects.new('TabTrim_' + name, cu)
            tabs_c.objects.link(trim)
            trim.data.materials.append(trim_mat)
            trim.visible_shadow = False
            trim['tab'] = name
            trim['trim'] = True
        for o in (base, plate):
            o['tab'] = name

    if save and not kit.DARK:
        bpy.ops.wm.save_as_mainfile(filepath=os.path.join(kit.ROOT, 'blender', 'chrome.blend'))
    return sc


def key_well(rect):
    """Cuts the keyboard's well at rect in place of the one there (the compact keyboard's is shorter)."""
    old = bpy.data.objects.get('KeyWell')
    if old:
        bpy.data.objects.remove(old, do_unlink=True)
    well('KeyWell', rect, bpy.data.materials['Keybed'], bpy.data.collections['Cutters'])


def sink(name):
    """Sinks tab `name` into the content well (None: every tab raised)."""
    cut_c, off_c = bpy.data.collections['Cutters'], bpy.data.collections['TabCutters']
    for o in list(cut_c.objects) + list(off_c.objects):
        t = o.get('tab')
        if t is None:
            continue
        want = cut_c if t == name else off_c
        if o.name not in want.objects:
            for c in o.users_collection:
                c.objects.unlink(o)
            want.objects.link(o)
    for o in bpy.data.collections['Tabs'].objects:
        if o.get('trim'):
            o.hide_render = o.get('tab') != name
        else:
            o.hide_render = o.get('tab') == name


def hover(name, on):
    """A raised tab under the pointer: its plate a little lighter."""
    for o in bpy.data.collections['Tabs'].objects:
        if o.get('tab') == name and o.name.startswith('Tab_'):
            hi, lo = ('GraphiteHover', 'Graphite') if kit.DARK else ('AquaHover', 'Aqua')
            o.data.materials[0] = bpy.data.materials[hi if on else lo]


if __name__ == '__main__':
    build()
