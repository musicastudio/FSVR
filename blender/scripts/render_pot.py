# Renders the pot filmstrips from pot.blend into the skin at every scale: knobs/rotary_large and rotary_small,
# and rotary_small_orange (the operator panel's, its cap a muted sunset orange so it reads off the grey panel, its pointer
# groove painted dark so the position reads at a glance), 128 frames each, frame 0 pointing at 7:30 and frame 127 at 4:30, as the skin's knob kind expects.
#   In Blender, with pot.blend open (blender/scripts on sys.path): import render_pot; render_pot.run()
# The groove is shaped for the pot's size at 1x and the frame is only rendered larger or smaller, so every
# scale shows the same pot.
import bmesh, math, os, sys
import bpy
import numpy as np
HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
import kit

FRAMES = 128
# px square at 1x (ortho_scale 2.0 fills the frame either way), then the groove's inner and outer end as a
# fraction of the half-width. The small pot draws a shorter pointer than a straight scale of the large one,
# and the same ~2.4 px width at both sizes; the groove keeps both.
SIZES = {"rotary_large": (56, 0.09, 0.52), "rotary_small": (44, 0.14, 0.50), "rotary_small_orange": (44, 0.14, 0.50)}
CAPS = {"rotary_small_orange": (0.2307, 0.0887, 0.0578)}   # a cap colour other than the graphite, linear RGB (#845444)
GROOVE_INK = {"rotary_small_orange": (0.012, 0.012, 0.014)}   # the groove painted, linear RGB; else it shows the cap
CAP_GRAPHITE = (0.004, 0.0055, 0.007)   # the alt theme's cap, linear RGB
GROOVE_LIGHT = {"rotary_large": (0.52, 0.58, 0.64), "rotary_small": (0.52, 0.58, 0.64),
                "rotary_small_orange": (0.52, 0.58, 0.64)}
TICK_TOP = (0.42, 0.47, 0.52)           # the 12 o'clock tick, linear RGB
TICK_SIDE = (0.12, 0.14, 0.16)          # the lower ticks, linear RGB
GROOVE_PX = 2.6     # width across the top of the cap
GROOVE_DEPTH = 0.12 # scene units
CAP_TOP = 0.30


def shape_groove(cap, cut, px, r0, r1):
    # a capsule lying along the pointer, sunk so its chord at the cap top is GROOVE_PX wide; built in the cap's
    # local units since it is parented to the cap
    hw = GROOVE_PX / px                        # half width in scene units (half-width = px/2)
    rho = (hw ** 2 + GROOVE_DEPTH ** 2) / (2 * GROOVE_DEPTH)
    a, b = r0 + hw, r1 - hw
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=48, v_segments=24, radius=rho)
    s = cap.scale.x
    for v in bm.verts:
        v.co.y += b if v.co.y > 0 else a
        v.co.x /= s
        v.co.y /= s
        v.co.z += CAP_TOP + rho - GROOVE_DEPTH
    bm.to_mesh(cut.data)
    bm.free()


def run(scales=kit.SCALES, samples=96, only=None):
    sc = bpy.context.scene
    cap = bpy.data.objects["Cap"]
    bsdf = next(n for n in bpy.data.materials["CapMat"].node_tree.nodes if n.type == 'BSDF_PRINCIPLED')
    graphite = tuple(bsdf.inputs['Base Color'].default_value)
    if kit.DARK:
        cap.rotation_euler.z = 0
        capbsdf = bpy.data.materials["CapMat"].node_tree.nodes["Principled BSDF"]
        capbsdf.inputs['Base Color'].default_value = (*CAP_GRAPHITE, 1)
        capbsdf.inputs['Coat Weight'].default_value = 0.22
        capbsdf.inputs['Roughness'].default_value = 0.36
        bpy.data.objects["Pointer"].hide_render = True
        side_tick = bpy.data.materials["TickMat"].node_tree.nodes["Emission"]
        side_tick.inputs['Color'].default_value = (*TICK_SIDE, 1)
        top_tick = kit.plain('TickTop', (0, 0, 0), roughness=1, emission=TICK_TOP, strength=1.0)
        bpy.data.objects["Tick0"].data.materials[0] = top_tick
    cut = bpy.data.objects["PointerGroove"]
    try:
        prefs = bpy.context.preferences.addons['cycles'].preferences
        prefs.compute_device_type = 'OPTIX'
        prefs.get_devices()
        for d in prefs.devices:
            d.use = d.type != 'CPU'
        sc.cycles.device = 'GPU'
    except Exception:
        pass
    sc.cycles.samples = samples
    tmp = os.path.join(bpy.app.tempdir, "pot_frame.png")
    sc.render.image_settings.file_format = 'PNG'
    sc.render.image_settings.color_mode = 'RGBA'
    sc.render.filepath = tmp
    for name, (px, r0, r1) in SIZES.items():
        if only and name not in only:
            continue
        if kit.DARK:
            bsdf.inputs['Base Color'].default_value = (*CAP_GRAPHITE, 1)
        else:
            bsdf.inputs['Base Color'].default_value = (*CAPS[name], 1) if name in CAPS else graphite
        shape_groove(cap, cut, px, r0, r1)
        groove = cap.modifiers['Groove']   # its cut faces take the cutter's material: dark ink or the light pointer
        cut.data.materials.clear()
        if kit.DARK and name in GROOVE_LIGHT:
            cut.data.materials.append(kit.plain('PointerInk', GROOVE_LIGHT[name], roughness=0.42,
                                                emission=GROOVE_LIGHT[name], strength=0.12))
            groove.material_mode = 'TRANSFER'
        elif not kit.DARK and name in GROOVE_INK:
            cut.data.materials.append(kit.plain('GrooveInk', GROOVE_INK[name], roughness=0.55))
            groove.material_mode = 'TRANSFER'
        else:
            groove.material_mode = 'INDEX'
        for s in scales:
            n = kit.lround(px * s)
            sc.render.resolution_x = sc.render.resolution_y = n
            strip = []
            for k in range(FRAMES):
                cap.rotation_euler.z = math.radians(135 - 270 * k / (FRAMES - 1))
                bpy.ops.render.render(write_still=True)
                img = bpy.data.images.load(tmp)
                strip.append(np.array(img.pixels[:], dtype=np.float32).reshape(n, n, 4)[::-1].copy())
                bpy.data.images.remove(img)
            kit.save(np.concatenate(strip), "knobs/" + name, s)
        kit.meta("knobs/" + name, tiles=FRAMES, surface=False)
    bsdf.inputs['Base Color'].default_value = graphite
    cap.modifiers['Groove'].material_mode = 'INDEX'
    cut.data.materials.clear()
    cap.rotation_euler.z = 0
    sc.render.resolution_x = sc.render.resolution_y = 56


if __name__ == '__main__':
    run()
