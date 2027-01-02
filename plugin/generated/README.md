# Generated

Every file in this folder but one is written by a tool. **Do not hand-edit them.** An edit here survives until the next time someone runs the generator, then disappears without warning, and the diff that removes it will look like the generator is broken.

They are committed rather than built, so the plugin needs no Python at build time. `plugin/CMakeLists.txt` embeds the three sound packs (Yamaha's two unless `FSVR_EMBED_PACKS` is off), the effect presets and the contributors in the binary (`hollow_embed_files`); the parameter descriptions are what the editor's params and their sysex table in `plugin/skin` were made from.

| File | Generator | Source |
|---|---|---|
| `parameterDescriptions_fs1r.json` | none, written once | the Data List MIDI tables: 893 parameters with sysex addresses and bit layouts. The skin's params were made from it, and it is no longer regenerated |
| `Yamaha FS1R.synpack`, `FS1R Bonus.synpack` and `Templates.synpack` | `tools/make_packs.py` | the plug-in's built-in banks as sound packs (synp's `format.md`, 7.2): the FS1R's 1408 voices, 384 performances and 90 Fseqs in `presets/` by preset bank, `presets/bonus` by set, `presets/templates.syx`, and the details and covers in `plugin/packs`. The renderers and `tests/check_presets.py` read them too |
| `fs1r_fx_presets.json` | `tools/make_fx_presets.py` | the Effects page's Preset menus: the firmware's type defaults from `src/fs1r/rom_tables.cpp` and the presets in `presets/fx/effect_presets.json` |
| `contributors.txt` | `tools/contributors.py` | GitHub's contributor list for the repository, less jameshansen, rgwan, WouterVanNifterick, mkruselj (credited by name above it) and bots: the About box's credit line. The build workflow runs it before every build |

To change what is in one of these, change the generator or its source and re-run it. `tests/check_presets.py` reads the banks back and runs under `build.bat test`, so a stale or hand-edited file fails the build.

The same rule applies to generated files that are not here, because they are text and carry the warning in their own header: `src/fs1r/tables.h` by `tools/extract_tables.py` and `src/fs1r/rom_tables.h` and `rom_tables.cpp` by `tools/extract_vop3_rom.py`, both from a ROM image you dump yourself. The editor's skin in `plugin/skin` is not generated: it is edited in place with Hollow's web editor (see `docs/editor.md`), so a change to the parameter descriptions reaches its `params.json` and `data/fs1r_sysex.json` only by editing them too.
