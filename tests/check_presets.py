#!/usr/bin/env python3
"""Check the bundled presets.

    python tests/check_presets.py

The .synpack files the plugin embeds must hold what tools/make_packs.py puts in them now.

The FS1R's own must be the 1408 voices, 384 performances and 90 Fseqs, each a dump the loader will find with its
checksum right. A voice's name must be the one presets/index.csv has for its place, a performance's at the three banks'
bounds the Data List's own, and an Fseq's frame count must agree with its length: an Fseq bulk's byte count cannot
express a 512 frame dump, which is exactly why the header is what says how long it is.

plugin/generated/fs1r_fx_presets.json, the effect preset menus, must be what tools/make_fx_presets.py
writes now. The firmware's defaults and the presets must sit inside the firmware's range
for their type and slot, each name once in its type and short enough for the caption. A performance's effect section keeps the performance's bytes, which only have
to fit their param: some performances store a value past the type's range (Glacial's Symphonic, the WX
bank's reverbs), and the engine reads it clamped, as the unit does.

Exits non-zero on the first mismatch. No dependencies beyond the standard library.
"""
import csv
import importlib.util
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FX = ROOT / "plugin" / "generated" / "fs1r_fx_presets.json"
NATIVE = 256           # voices 0..255 are native dumps, the rest DX7 VCED
# The first name of each preset performance bank, from the Data List's own performance lists, and the
# last name in the table. Banks A, B, C in order; Preset C is the one the manual describes as the G50
# guitar bank, and 256-383 is the only block whose receive channels stop at 6.
PERF_BANKS = {0: "Zap !", 128: "Sweepy Voice", 256: "UprightPiano", 383: "Drum Kit 2"}


def dumps(blob):
    i = 0
    while i < len(blob):
        if blob[i] != 0xF0:
            raise ValueError(f"byte {i} is {blob[i]:#04x}, expected a sysex start")
        j = blob.index(0xF7, i)
        yield blob[i:j + 1]
        i = j + 1


def name_of(d, n):
    # A native bulk carries the 10-character name at the front of its 608 data bytes; a DX7 VCED
    # carries it at the end of its 155, which is where tools/extract_presets.py moved it from.
    return (d[9:19] if n < NATIVE else d[6 + 145:6 + 155]).decode("latin1").rstrip()


def check_performances(fails, d):
    if len(d) != 384:
        fails.append(f"{len(d)} performances, expected 384")
        return
    for n, m in enumerate(d):
        if m[3] != 0x5E or (m[4] << 7 | m[5]) != 400 or m[6] != 0x10 or len(m) != 411:
            fails.append(f"performance {n} is not a 400 byte current-performance bulk")
            break
        if (-sum(m[4:-2])) & 0x7F != m[-2]:
            fails.append(f"performance {n} has a bad checksum")
            break
    for n, want in PERF_BANKS.items():
        got = d[n][9:9 + 12].decode("latin1").rstrip()
        if got != want:
            fails.append(f"performance {n} is {got!r}, the Data List says {want!r}")
    # The Preset C fingerprint, owner's manual page 21: no part above receive channel A6 and every
    # pitch bend range -12..+12. Only the third bank looks like this, which is what names it.
    for n in range(256, 384):
        for part in range(4):
            p = d[n][9 + 192 + 52 * part: 9 + 192 + 52 * (part + 1)]
            if p[1] == 0:
                continue                     # bank off: the part is unused
            if p[4] < 16 and p[4] > 5:
                fails.append(f"performance {n} part {part + 1} receives on A{p[4] + 1}, above Preset C's A6")
            if (p[38], p[39]) != (76, 52):
                fails.append(f"performance {n} part {part + 1} bends {p[38] - 64}..{p[39] - 64}, not -12..+12")
        if len(fails) > 5:
            break


def check_fseqs(fails, d):
    if len(d) != 90:
        fails.append(f"{len(d)} Fseqs, expected 90")
        return
    for n, m in enumerate(d):
        if m[3] != 0x5E or m[6] != 0x70:
            fails.append(f"Fseq {n} is not an Fseq bulk")
            break
        frames = 128 * ((m[9 + 0x1B] & 3) + 1)
        if len(m) != 11 + 32 + frames * 50:
            fails.append(f"Fseq {n} says {frames} frames but is {len(m)} bytes")
            break
        if frames != (512 if n < 10 else 128):
            fails.append(f"Fseq {n} has {frames} frames; 0-9 are 512 and 10-89 are 128")
            break
        if (-sum(m[4:-2])) & 0x7F != m[-2]:
            fails.append(f"Fseq {n} has a bad checksum")
            break


def tool(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / "tools" / (name + ".py"))
    return spec, importlib.util.module_from_spec(spec)


def check_packs(fails):
    """The FS1R's own dumps as its pack has them, by the name of the file they are in."""
    spec, gen = tool("make_packs")
    spec.loader.exec_module(gen)
    for name, files in gen.build().items():
        if gen.read(name) != files:
            fails.append(f"{name}.synpack is not what tools/make_packs.py writes now; run it")
    out = {"Performances.syx": [], "Voices.syx": [], "Fseqs.syx": []}
    for path, data in sorted(gen.read("Yamaha FS1R").items()):
        if path.endswith(".syx"):
            out[path.split("/")[-1]] += dumps(data)
    return out.values()


def check_voices(fails, d):
    names = {}
    for r in csv.DictReader((ROOT / "presets" / "index.csv").open(encoding="utf-8")):
        if r["bank"] in ("native", "dx7"):
            names[int(r["index"]) + (0 if r["bank"] == "native" else NATIVE)] = r["name"].strip()
    if len(d) != 1408 or sorted(names) != list(range(1408)):
        fails.append(f"{len(d)} voices and {len(names)} index rows, expected 1408")
        return
    for n, m in enumerate(d):
        # The loader in src/presets/rom.cpp matches these two shapes and nothing else.
        native = m[3] == 0x5E and (m[4] << 7 | m[5]) == 608 and m[6] == 0x51
        dx7 = m[3:6] == b"\x00\x01\x1b" and len(m) == 163
        if not (native if n < NATIVE else dx7):
            fails.append(f"voice {n} is not a dump the loader will pick: {m[:8].hex(' ')}")
        if -sum(m[4:-2] if native else m[6:-2]) & 0x7F != m[-2]:
            fails.append(f"voice {n} has a bad checksum")
        if name_of(m, n) != names[n]:
            fails.append(f"voice {n} is named {name_of(m, n)!r}, the index says {names[n]!r}")
        if len(fails) > 5:
            break


def check_fx_presets(fails):
    spec, gen = tool("make_fx_presets")
    try:
        spec.loader.exec_module(gen)
        fresh = gen.dump(gen.build())
    except SystemExit as e:
        fails.append(f"tools/make_fx_presets.py stopped: {e}")
        return 0
    text = FX.read_text(encoding="utf-8")
    if text != fresh:
        fails.append(f"{FX.name} is not what tools/make_fx_presets.py writes now; run it")
    d = json.loads(text)
    count = 0

    def inside(block, t, values, where):
        ranges = gen.ROMT[block][t][0]
        for k, v in enumerate(values):
            lo, hi = ranges[k]
            if (lo, hi) == gen.UNUSED:
                if v != 0:
                    fails.append(f"{where}: slot {k + 1}, no parameter of the type, is {v}, not 0")
            elif not lo <= v <= hi:
                fails.append(f"{where}: slot {k + 1} is {v}, outside {lo}..{hi}")

    for b in gen.BLOCKS:
        for t in d["blocks"][b][1:]:
            names = ["Init"]
            for e in t["presets"]:
                where = f"{b} {t['name']}: {e['name']!r}"
                if e["name"] in names or len(e["name"]) > 18:
                    fails.append(f"{where} is there twice, or longer than 18 characters")
                names.append(e["name"])
                inside(b, t["type"], e["values"], where)
                count += 1
            inside(b, t["type"], t["init"], f"{b} {t['name']} init")
    return count


def main():
    fails = []
    performances, voices, fseqs = check_packs(fails)
    check_voices(fails, voices)
    check_performances(fails, performances)
    check_fseqs(fails, fseqs)
    fx = check_fx_presets(fails)

    for f in fails:
        print("check_presets: " + f)
    if fails:
        print("check_presets: the bundled bank and its index have drifted")
        return 1
    print(f"check_presets: {len(voices)} voices, {len(performances)} performances and {len(fseqs)} Fseqs; names, checksums, "
          f"bank boundaries and dump shapes all match; {fx} effect presets fit")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
