// patchfiles/zip.h - a zip archive's files, read and written. Ours.
//
// Enough of the format for a patch file. Entries stored or deflated are read, so a file another tool has
// repacked still loads. What is written is stored, with no dates in it: the sysex inside is there to see in a
// hex editor, and the same patch always gives the same bytes.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fsvr::zip {

struct Entry {
    std::string name;             // its path in the archive, forward slashes
    std::vector<uint8_t> data;
};

bool is(const std::vector<uint8_t>& file);   // it starts as a zip does
// Every file in the archive, in its directory's order. False for a file that is no zip, or a damaged one: a
// size past the file's end, a method other than stored and deflated, a checksum that does not match.
bool read(const std::vector<uint8_t>& file, std::vector<Entry>& out);
std::vector<uint8_t> write(const std::vector<Entry>& entries);

} // namespace fsvr::zip
