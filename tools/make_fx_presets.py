#!/usr/bin/env python3
"""Builds the effect preset menus' data.

    python tools/make_fx_presets.py            # writes plugin/generated/fs1r_fx_presets.json
    python tools/make_fx_presets.py --check    # fails if that file is not what a fresh run writes

Every insertion, variation and reverb type gets:

- used: the slots that are parameters of the type, a bit each from slot 1;
- init: the sixteen values the firmware loads when the type is chosen (src/fs1r/rom_tables.cpp);
- presets: the ones presets/fx/effect_presets.json has for it, named per type, with a group where the
  type has too many for one column.

sectionParams are the 71 params of a performance's whole effect section, types included.

Values are raw words, as the sysex table addresses them. A slot the firmware leaves unrestricted
(0..16383) is no parameter of its type and is written as 0.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ROM = ROOT / "src" / "fs1r" / "rom_tables.cpp"
PARAMS = ROOT / "plugin" / "skin" / "params.json"
SYSEX = ROOT / "plugin" / "skin" / "data" / "fs1r_sysex.json"
PRESETS = ROOT / "presets" / "fx" / "effect_presets.json"
OUT = ROOT / "plugin" / "generated" / "fs1r_fx_presets.json"

BLOCKS = ("ins", "var", "rev")
UNUSED = (0, 16383)

# ---- the firmware's tables -----------------------------------------------------------------------

src = ROM.read_text(encoding="utf-8")


def numbers_of(name):
    m = re.search(rf"\b{name}\s*(\[[^\]]*\])+\s*=\s*\{{", src)
    if not m:
        raise SystemExit(f"{name} not found in {ROM}")
    i = src.index("{", m.start())
    depth, start = 0, i
    while True:
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                break
        i += 1
    return [int(t, 16) if "x" in t else int(t) for t in re.findall(r"0x[0-9a-fA-F]+|\d+", src[start:i + 1])]


def chunk(xs, n):
    return [xs[i:i + n] for i in range(0, len(xs), n)]


def group_defaults(group):
    m = re.search(rf"PresetGroup {group}(\[\d+\])?\s*=\s*(\{{.*?\}});", src, re.S)
    if not m:
        raise SystemExit(f"{group} not found in {ROM}")
    return [f"{x}_DEFAULTS" for x in re.findall(r"(\w+)_DEFAULTS\b", m.group(2))]


def rom_types(block):
    """Per type id: (ranges of slots 1..16, the sixteen defaults), as EffectHost::loadTypeDefaults picks them."""
    name = {"ins": "INSERTION", "var": "VARIATION", "rev": "REVERB"}[block]
    tmap = chunk(numbers_of(f"TYPE_MAP_{name}"), 2)
    rows = chunk(chunk(numbers_of(f"{name}_PARAMS"), 3), 24 if block == "rev" else 31)
    groups = {"rev": group_defaults("REVERB_PRESETS")[0:1], "var": group_defaults("VARIATION_PRESETS"),
              "ins": group_defaults("INSERTION_PRESETS")}[block]
    delay = group_defaults("REVERB_DELAY_PRESETS")
    out = []
    for tid, (msb, lsb) in enumerate(tmap):
        row = rows[tid]
        # reverb slots 1..8 are two bytes, 9..16 one; a slot's range is the entry at its first byte
        ranges = [tuple(row[(16 + k - 8) if block == "rev" and k >= 8 else 2 * k][:2]) for k in range(16)]
        if tid == 0:
            defaults = [0] * 16
        elif block == "rev":
            defaults = chunk(numbers_of(delay[8] if msb else groups[0]), 16)[lsb]
        else:
            defaults = chunk(numbers_of(groups[msb]), 16)[lsb]
        out.append((ranges, defaults))
    return out


ROMT = {b: rom_types(b) for b in BLOCKS}


def norm(block, t, values):
    return [0 if ROMT[block][t][0][k] == UNUSED else v for k, v in enumerate(values)]


# ---- the params ----------------------------------------------------------------------------------

params = json.loads(PARAMS.read_text(encoding="utf-8"))
LABELS = {b: next(p["labels"] for p in params if p["id"] == f"fx.{b}.type") for b in BLOCKS}
SYS = json.loads(SYSEX.read_text(encoding="utf-8"))
SECTION = [p["id"] for p in params if p["id"].startswith("fx.") and p["id"] in SYS]   # the performance's effect bytes


# ---- building ------------------------------------------------------------------------------------

def build():
    presets = json.loads(PRESETS.read_text(encoding="utf-8"))
    blocks = {}
    for b in BLOCKS:
        types = []
        for t, tname in enumerate(LABELS[b]):
            if t == 0:
                types.append({"type": 0, "name": tname})
                continue
            used = sum(1 << k for k in range(16) if ROMT[b][t][0][k] != UNUSED)
            types.append({"type": t, "name": tname, "used": used, "init": norm(b, t, ROMT[b][t][1]), "presets": presets[b].get(tname, [])})
        blocks[b] = types
    return {"_generated": "by tools/make_fx_presets.py from presets/fx/effect_presets.json and src/fs1r/rom_tables.cpp. Do not hand-edit.",
            "sectionParams": SECTION, "blocks": blocks}


def rows(entries, pad):
    return ",\n".join(pad + json.dumps(e, ensure_ascii=False) for e in entries)


def type_text(t):
    if t["type"] == 0:
        return "   " + json.dumps(t)
    head = json.dumps({k: v for k, v in t.items() if k != "presets"})[:-1]
    presets = f'[\n{rows(t["presets"], "     ")}\n    ]' if t["presets"] else "[]"
    return f'   {head},\n    "presets": {presets}\n   }}'


def dump(data):
    """One entry per line, so a diff of the file reads entry by entry."""
    blocks = ",\n".join(f'  "{b}": [\n' + ",\n".join(map(type_text, data["blocks"][b])) + "\n  ]" for b in BLOCKS)
    return (f'{{\n "_generated": {json.dumps(data["_generated"])},\n "sectionParams": {json.dumps(data["sectionParams"])},\n'
            f' "blocks": {{\n{blocks}\n }}\n}}\n')


def main():
    d = build()
    text = dump(d)
    if "--check" in sys.argv:
        if not OUT.exists() or OUT.read_text(encoding="utf-8") != text:
            print(f"{OUT.relative_to(ROOT)} is not what tools/make_fx_presets.py writes: run it", file=sys.stderr)
            return 1
        return 0
    OUT.write_text(text, encoding="utf-8", newline="\n")
    counts = {b: sum(len(t.get("presets", [])) for t in d["blocks"][b]) for b in BLOCKS}
    print(f"wrote {OUT.relative_to(ROOT)}: {counts} effect presets")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
