// One patch as a file: a .fsvr, version 2. It is a zip that holds
//
//   meta.json   what the sysex cannot say: author, description, tags, where it came from
//   patch.syx   the sysex that loads it: a performance with its four voices and its Fseq, or a voice or an
//               Fseq alone, as an FS1R takes them (a DX voice as a DX7 does)
//
// and whatever a later version puts beside them. The name and the category are the sysex's own, and meta.json
// repeats them only so the file can be read without knowing the FS1R's bytes. Nothing in it points at another
// file, so one file is one whole patch wherever it is copied.
#pragma once
#include "patchfiles/patchfiles.h"
#include "patchfiles/zip.h"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fsvr {

constexpr const char* kPatchMeta = "meta.json";
constexpr int kPatchVersion = 2;

struct PatchFile {
    std::string kind;        // "performance", "voice" or "fseq"
    std::string name;
    std::string category;    // the FS1R's, by name; empty for none
    Meta meta;
    std::vector<uint8_t> syx;
    // What this version does not know is kept and written back: meta.json's other members, each as JSON, and
    // the zip's other files.
    std::vector<std::pair<std::string, std::string>> members;
    std::vector<zip::Entry> others;
};

// False when the file is no zip or has no patch.syx. One with no meta.json reads, with nothing said about it.
bool readPatchFile(const std::vector<uint8_t>& file, PatchFile& out);
std::vector<uint8_t> writePatchFile(const PatchFile& p);

// "DX7, Fseq" to its tags and back: split at commas, trimmed, the empty ones dropped, each once.
std::vector<std::string> splitTags(const std::string& s);
std::string joinTags(const std::vector<std::string>& tags);

} // namespace fsvr
