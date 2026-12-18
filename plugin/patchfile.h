// One patch as a file: a .synp, the patch file of synp (the submodule synp/, its spec synp/spec/format.md), which
// other editors read and write too. It is a zip that holds
//
//   meta.json              what the sysex cannot say: its uid, name, kind and category, creators, description, tags,
//                          where it came from, and the payload list, which names the files below and what each holds
//   data/performance.syx   the sysex that loads it, a file for each thing, as an FS1R takes them: the performance,
//   data/voice-<n>.syx     the voice of each part it plays, sent to that part, and its Fseq; a voice and its
//   data/fseq.syx          Fseq as data/voice.syx and data/fseq.syx
//   patch.syx              or all of it in one file: a voice or an Fseq alone, a DX voice as a DX7 takes it
//
// and whatever another writer puts beside them, kept as it was. The name and the category are the sysex's own,
// and meta.json repeats them so the file can be read without knowing the FS1R's bytes. Nothing in it points at
// another file, so one file is one whole patch wherever it is copied. Export Preset and the Init Patch write one;
// Import reads one, its sysex read as any patch file's is (src/patchfiles).
#pragma once
#include "patchfiles/patchfiles.h"
#include "synp/synp.h"
#include <cstdint>
#include <string>
#include <vector>

namespace fsvr {

struct PatchFile {
    std::string kind;        // "performance", "voice" or "fseq"
    std::string name;
    int category = 0;        // the FS1R's category byte, 0 for none
    std::vector<uint8_t> syx;
    // Everything as read, which this version writes back: meta.json's members, and the zip's other entries.
    synp::Patch file;
};

// False when the file is no patch file, or holds no sysex. One with no meta.json reads, with nothing said about it;
// an XML .fsvr as FSVR wrote it before reads too (synp reads it as the format's version 0).
bool readPatchFile(const std::vector<uint8_t>& file, PatchFile& out);
// The file of p: meta.json from what p says over what was read, a uid given once, and the sysex split by what it
// holds; deflated. Empty when `over`, the file it would be written over, holds p's content already: saving p would
// change nothing, so nothing is written.
std::vector<uint8_t> writePatchFile(const PatchFile& p, const std::vector<uint8_t>& over = {});

} // namespace fsvr
