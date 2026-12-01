# Patch files: the library as folders of patches

A proof of concept of the proposal from the developers' thread of 2026-11-30: every patch is one file, a bank is a folder, and nothing in a file points at another file. It is on the branch `patch-store-poc` and is not merged. This page says what it does, what it does not do yet, and what was measured.

## The file

A patch file is a `.fsvr`, version 2: a zip with two files in it.

```
014 Solid Bass.fsvr
├── meta.json    what the sysex cannot say
└── patch.syx    the sysex that loads the patch
```

`patch.syx` is plain sysex. For a performance it is the performance bulk, then the voice of each part, each sent to the part it plays on, then the Fseq. An FS1R takes it as it is. For a DX7 voice it is the voice's VCED (after its ACED when it has one), which a DX7 takes as it is. A voice or an Fseq that no performance plays is a file of its own.

```json
{
  "fsvr": 2,
  "kind": "performance",
  "name": "Solid Bass",
  "category": "Bass",
  "author": "",
  "description": "",
  "tags": ["DX7", "Live set"],
  "origin": {"file": "ROM1A.syx", "imported": "2026-12-01"}
}
```

The name and the category are the sysex's own. `meta.json` repeats them so the file can be read without knowing the FS1R's bytes, and FSVR rewrites both when the patch is renamed.

Three properties are deliberate:

- **Stored, not compressed.** The sysex is there to see in a hex editor, and a patch is a few kilobytes. Files another tool has repacked with deflate still read.
- **No dates in the zip.** The same patch always gives the same bytes, so a sync tool or a diff sees a change only when there is one.
- **What this version does not know is kept.** A member of `meta.json` it has no name for, and any other file in the zip, are written back when FSVR edits the file. A later version can add `params.json`, an icon or a history without an older FSVR destroying them.

Version 1 (XML with the sysex in base64) still reads. Export Preset now writes version 2, so an exported preset and a file in the library are the same thing.

## The library

```
Documents/FSVR/Library/
├── DX7 Cartridges/
│   ├── bank.json
│   ├── ROM1A/
│   │   ├── bank.json
│   │   ├── 001 BRASS 1.fsvr
│   │   └── 002 BRASS 2.fsvr ...
│   └── ROM1B/ ...
├── My Presets/
│   └── Fat Pad.fsvr
├── Old Bank.syx          a bank as every bank was: still read, never touched
└── Deleted/              where a deleted file or folder goes
```

- A folder that holds patch files is a bank. A folder that holds only folders groups them. Folders nest six deep.
- A bank's files are read in name order. An imported bank numbers its files so that order is the source's: `014 Solid Bass`. The number is the performance's place in the bank. Voices and Fseqs that no performance plays count apart, `V003` and `F001`.
- `bank.json` records where a bank came from. FSVR writes it and does not read it yet.
- A `.syx` or `.fs1` in the library's own folder is a bank as before. Convert to Patch Files, on the bank's right-click menu, makes a folder of it and moves the `.syx` to Deleted.

## What Import does

Loading a file converts it. Each performance takes along the voices and the Fseq it plays:

- those that came right after it in the file, as before;
- **those its parts name by number in the same file.** An FS1R's own dump holds 128 performances that name its 128 Int voices by number. Each performance gets a copy of its voices, so a file no longer depends on the bank it sits in, on the other files, or on the order of the library.

A factory voice a part names stays a reference: the ROM does not change.

A folder of files comes in as a folder of banks, under the folders the files were in. A file that holds one patch becomes a patch of the folder it was in. This holds when each file reads on its own. Files that need each other (a DX7II's supplement in one file and its bank in the next, a performance bank that names voices in another file) are read together into one bank, as before.

A bank of more than 1,024 patches stays one `.syx`. A merged DX7 file can hold 40,000 voices, and that many files in one folder is no library.

A DX performance is kept as the FS1R performance FSVR built from it at import. Until now it was built again on every read, so a later change to that mapping does not reach a bank imported earlier. A DX voice with no performance is still given one on every read, and only the voice is stored.

## The browser

- The Bank column is the Library: a tree with an icon for the built-in banks, folders and `.syx` files.
- A folder's row shows everything in it and in the folders under it.
- A Tags column. Import sets `DX7` and `Fseq` from what the patch holds. The Filter box searches the tags with the other columns.
- A voice a performance's file holds is shown by its name in Parts, since no bank and number finds it. The same voice in several performances' files is listed once on the Voices tab.
- Edit Attributes has Tags, Author and Notes for a patch file. They go into `meta.json`.
- Rename renames the file after its number. Delete moves the file, or the folder, to Deleted. Save to Bank writes one more file, or writes the same file again and keeps its tags.

## What it does not do

- **Parameters the FS1R does not have.** Nothing writes them. They would go in a `params.json` beside the sysex.
- **Icon, history, variations, the original file kept apart from its changes.** Not written. The format keeps them if something else adds them.
- **MIDI bank and program by folder.** The Code column still shows U numbers, which are places in the list. They are in no file any more, but program change still goes by them.
- **An index file.** The library keeps each file as last read, by its path, size and time, and reads only what changed. Nothing is written to disk. See the numbers below.
- **Reading `bank.json`.**
- **The factory set as files.** It stays compiled in.
- **Show in Explorer.** The framework opens web links only.
- **A voice inside a performance's file cannot be deleted on its own.** It is the performance's.
- `docs/plugin_guide.md` still describes banks as `.syx` files.

`FSVR_LIBRARY_FORMAT=syx` in the environment keeps new banks as one `.syx` each, as on `main`. `tests/check_plugin.cpp` runs its older part that way, and has a part of its own for the patch files.

## Measured

One run on one machine (Windows 11, NVMe, files just written and so in the system's cache), 2026-12-01. Nothing here says how a cold disk or a slow one does.

The repository's whole `presets/` folder was imported as patch files: 1,152 DX7 voices, 256 FS1R voices, 384 performances, 90 Fseqs and the four Bonus sets, 2,549 files and 3.4 MiB in all.

| What | Time |
|---|---|
| A new instance with those 2,549 files in the library | 766 to 871 ms over three starts |
| A new instance with an empty library | 570 ms |
| Import of 1,152 one-voice files | 8.2 s, about 7 ms a file |
| Import of the four Bonus dumps, 667 files | 4.2 s |

So reading, unzipping and listing 2,549 files costs 200 to 300 ms at start, about 0.1 ms a file. At this size the library needs no index on disk and no database. Writing is the slow side, and it happens once.

The zip code was checked against Python's `zipfile` both ways: archives it wrote stored and deflated at levels 1 and 9 read back byte for byte, and what `zip::write` wrote passed its `testzip()`. 60,000 archives with bits flipped or the end cut off were refused or read, with no crash.

`build.bat test` passes. `check_gui` passes. `check_plugin` passed seven runs of nine. Both failures were the same line of its older part, "A013 did not load": the check waits for the browser's list and then sets `perf.bank`, while Save to Bank, which filled that list, is still about to set `perf.bank` back. This branch does not change the order Save to Bank works in, and the check was not run against `main` to see how often it fails there.

## Where the code is

| File | What |
|---|---|
| `src/patchfiles/zip.h`, `zip.cpp` | the zip reader and writer |
| `src/patchfiles/container_fsvr.cpp` | a version 2 `.fsvr` read as the sysex it holds, anywhere a patch file is read |
| `plugin/patchfile.h`, `patchfile.cpp` | a patch file: `meta.json` and `patch.syx` read and written, the rest kept |
| `plugin/library.h`, `library.cpp` | the folders as banks; a bank split into patches that each load alone; edits, renames and deletes as files |
| `plugin/plugin.cpp` | the lists the browser shows, Import's report, Edit Attributes, Convert, Export Preset |
| `plugin/skin/views/library_browser.json`, `dialog_attributes.json` | the Library tree, the Tags column, the three fields |

The framework in `hollow/` is not changed.
