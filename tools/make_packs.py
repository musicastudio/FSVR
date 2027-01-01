#!/usr/bin/env python3
"""Zips the banks built into the plug-in, each a sound pack (synp's format.md, 7.2).

    python tools/make_packs.py   -> plugin/generated/<name>.synpack

plugin/packs/<name>/ holds what a pack says of itself and its covers; the presets go in as .syx files. A folder is a
section of the bank, a page of 128 programs as bank select counts them, so the folders' order is the bank's: a number
that is its folder's place, as in "2 Popular", sorts it and is not shown.

- Yamaha FS1R: the preset banks as the unit has them, A to C of performances and A to K of voices, and the Fseqs, out of
  presets/. A native voice there is addressed to part 1; in the pack it is the current voice's, for whichever part loads
  it. Its items.json has the DX voices' categories, which their sysex has no room for, from the skin's
  data/dx_categories.json
- FS1R Bonus: its four sets, each a dump of the internal memory
- Templates

There is no index.json: nothing reads one of a built-in pack. A pack that already holds these files is not written again.

A pack's uid stays for good. Once a version is published it never changes (synp's download.md), so raise the version in
its pack.json with the next change to what is in it, covers too.
"""
import json
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PACKS = ROOT / "plugin" / "packs"
OUT = ROOT / "plugin" / "generated"
DX_CATEGORIES = ROOT / "plugin" / "skin" / "data" / "dx_categories.json"   # by number, one for each voice from C001 on
CODES = "-- Pf Cp Or Gt Ba St En Br Rd Pi Ld Pd Fx Et Pc Se Dr Sc Vo Co Wv Sq".split()
SHARED = ("-- Piano Percussion Organ Guitar Bass Strings Ensemble Brass Winds Winds SynLead SynPad MFX Other Drums SFX Drums "
          "SynComp Vocal Ensemble Other Other").split()   # the names every synth's patches share in a library
BONUS = ["1 Best of DX", "2 Popular", "3 Cyber", "4 WX5"]


def dumps(folder):
    return [p.read_bytes() for p in sorted((ROOT / "presets" / folder).glob("*.syx"), key=lambda p: int(p.name.split("_")[0]))]


def current(voice):
    b = bytearray(voice)
    b[6] = 0x51
    b[-2] = -sum(b[4:-2]) & 0x7F
    return bytes(b)


def pages(files, name, dumps):
    for at in range(0, len(dumps), 128):
        files[f"Preset {chr(ord('A') + at // 128)}/{name}.syx"] = b"".join(dumps[at:at + 128])


def categories():
    """items.json, by <file>#<its place there>."""
    items = {f"Preset {chr(ord('C') + n // 128)}/Voices.syx#{n % 128}": {"category": [SHARED[c]], "categoryNative": CODES[c]}
             for n, c in enumerate(json.loads(DX_CATEGORIES.read_text()))}
    return json.dumps(items, indent=1).encode()


def build():
    """Every pack's files, path to bytes."""
    packs = {}
    for folder in ("Yamaha FS1R", "FS1R Bonus", "Templates"):
        packs[folder] = {p.relative_to(PACKS / folder).as_posix(): p.read_bytes() for p in (PACKS / folder).rglob("*") if p.is_file()}
        for path, data in packs[folder].items():
            if path.endswith(".json"):
                packs[folder][path] = data.replace(b"\r\n", b"\n")   # as git keeps it, whatever the checkout has
    pages(packs["Yamaha FS1R"], "Performances", dumps("performances"))
    pages(packs["Yamaha FS1R"], "Voices", [current(v) for v in dumps("native")] + dumps("dx7"))
    packs["Yamaha FS1R"]["items.json"] = categories()
    packs["Yamaha FS1R"]["Fseqs.syx"] = b"".join(dumps("fseq"))
    for name in BONUS:
        packs["FS1R Bonus"][f"{name}/Presets.syx"] = (ROOT / "presets" / "bonus" / (name.replace(" ", "_") + ".syx")).read_bytes()
    packs["Templates"]["Templates.syx"] = (ROOT / "presets" / "templates.syx").read_bytes()
    return packs


def read(name):
    """The files in a pack as it was written; none when it is not there."""
    path = OUT / (name + ".synpack")
    if not path.exists():
        return {}
    with zipfile.ZipFile(path) as z:
        return {i.filename: z.read(i) for i in z.infolist()}


def main():
    for name, files in build().items():
        path = OUT / (name + ".synpack")
        if read(name) != files:
            with zipfile.ZipFile(path, "w") as z:
                for f in sorted(files):
                    z.writestr(zipfile.ZipInfo(f), files[f], zipfile.ZIP_STORED if f.endswith(".png") else zipfile.ZIP_DEFLATED, 9)
        print(f"{path.relative_to(ROOT)}: {len(files)} files, {path.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
