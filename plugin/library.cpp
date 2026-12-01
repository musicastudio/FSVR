#include "library.h"
#include "core/core.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace fs = std::filesystem;

namespace fsvr {

const char* const kCategories[23] = {"--", "Piano", "Chromatic", "Organ", "Guitar", "Bass", "Strings", "Ensemble", "Brass", "Reed",
                                     "Pipe", "Synth Lead", "Synth Pad", "Synth FX", "Ethnic", "Percussive", "Sound FX", "Drums",
                                     "Synth Comp", "Vocal", "Combination", "Material Wave", "Sequence"};

std::vector<uint8_t> bulk(int ah, int am, int al, const uint8_t* data, size_t size) {
    std::vector<uint8_t> m = {0xF0, 0x43, 0x00, 0x5E, (uint8_t)(size >> 7 & 0x7F), (uint8_t)(size & 0x7F), (uint8_t)ah, (uint8_t)am, (uint8_t)al};
    m.insert(m.end(), data, data + size);
    int sum = 0;
    for (size_t i = 4; i < m.size(); ++i) sum += m[i];
    m.push_back((uint8_t)(-sum & 0x7F));
    m.push_back(0xF7);
    return m;
}

std::vector<uint8_t> readdress(const std::vector<uint8_t>& syx, int ah, int am, int al) {
    if (syx.size() < 12 || syx[3] != 0x5E) return syx;
    return bulk(ah, am, al, syx.data() + 9, syx.size() - 11);
}

int nameLength(const Item& it) { return it.address >= 0x60 ? 8 : it.address >= 0x40 || !it.address ? 10 : 12; }

// The checksum of the last message in syx: a native bulk's over its byte count, address and data, a DX
// VCED's over its 155 data bytes.
static void resum(std::vector<uint8_t>& syx) {
    size_t f = syx.size();
    while (f > 0 && syx[f - 1] != 0xF0) --f;   // just past the last F0: a DX voice's VCED follows its ACED
    if (f == 0 || syx.size() < f + 5) return;
    const size_t start = f - 1 + (syx[f + 2] == 0x5E ? 4 : 6), cs = syx.size() - 2;
    int sum = 0;
    for (size_t i = start; i < cs; ++i) sum += syx[i];
    syx[cs] = (uint8_t)(-sum & 0x7F);
}

std::vector<uint8_t> renamed(const Item& it, const std::string& name) {
    if (it.slot >= 0) return vmemRenamed(it, name);
    std::vector<uint8_t> s = it.syx;
    const int n = nameLength(it);
    size_t at = 9;
    if (!it.address) {   // a DX voice: VCED bytes 145..154, after the ACED
        at = s.size();
        while (at > 0 && s[at - 1] != 0xF0) --at;
        at += 5 + 145;
    }
    if (at + (size_t)n + 2 > s.size()) return s;
    for (int k = 0; k < n; ++k) {
        const char c = k < (int)name.size() ? name[(size_t)k] : ' ';
        s[at + (size_t)k] = (uint8_t)(c >= 32 && c < 127 ? c : ' ');
    }
    resum(s);
    return s;
}

std::vector<uint8_t> recategorized(const Item& it, int category) {
    std::vector<uint8_t> s = it.syx;
    const size_t at = it.address == 0x10 || it.address == 0x11 ? 9 + 14 : it.address >= 0x40 && it.address <= 0x51 ? 9 + 0x0E : 0;
    if (!at || at + 2 > s.size()) return s;
    s[at] = (uint8_t)std::clamp(category, 0, 22);
    resum(s);
    return s;
}

bool readFile(const std::string& utf8Path, std::vector<uint8_t>& out) {
    std::ifstream f(fs::u8path(utf8Path), std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

bool writeFile(const std::string& utf8Path, const std::vector<uint8_t>& bytes) {
    std::error_code ec;
    fs::create_directories(fs::u8path(utf8Path).parent_path(), ec);
    std::ofstream f(fs::u8path(utf8Path), std::ios::binary | std::ios::trunc);
    f.write((const char*)bytes.data(), (std::streamsize)bytes.size());
    return (bool)f;
}

static std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// A name as a file's or a folder's: nothing a file system refuses, no space or dot at its end.
static std::string safeName(std::string s) {
    for (char& c : s)
        if (std::strchr("<>:\"/\\|?*", c) || (unsigned char)c < 32) c = '_';
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    return s.substr(std::min(s.find_first_not_of(' '), s.size()));
}

static std::string today() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char day[16];
    std::strftime(day, sizeof day, "%Y-%m-%d", &tm);
    return day;
}

// Written beside the file and moved over it, so a reader never finds half a file.
static bool writeWhole(const std::string& utf8Path, const std::vector<uint8_t>& bytes) {
    const std::string tmp = utf8Path + ".tmp";
    if (!writeFile(tmp, bytes)) return false;
    std::error_code ec;
    fs::rename(fs::u8path(tmp), fs::u8path(utf8Path), ec);
    if (ec) fs::remove(fs::u8path(tmp), ec);
    return !ec;
}

// A file or a folder into the library's Deleted folder, under a name nothing there has.
static bool discard(const std::string& dir, const fs::path& from, std::string& err) {
    const fs::path bin = fs::u8path(dir) / "Deleted";
    std::error_code ec;
    fs::create_directories(bin, ec);
    fs::path to = bin / from.filename();
    for (int k = 2; fs::exists(to, ec); ++k) to = bin / fs::u8path(from.stem().u8string() + " " + std::to_string(k) + from.extension().u8string());
    fs::rename(from, to, ec);
    if (ec) err = "Cannot move " + from.u8string() + ": " + ec.message();
    return !ec;
}

// ---- a bank as patch files ---------------------------------------------------------------------------

constexpr const char* kPatchExt = ".fsvr";
constexpr const char* kBankInfo = "bank.json";

// Where a performance names a part's voice and its Fseq (Data List: the common block, then four parts).
constexpr int kParts = 192, kPartSize = 52, kPartBank = 1, kPartProgram = 2, kIntBank = 1;
constexpr int kFseqPart = 0x15, kFseqBank = 0x16, kFseqNumber = 0x17;

struct Library::Patch {
    std::string kind, name;
    int category = 0;
    char prefix = 0;                 // in a numbered bank's file names: V a voice on its own, F an Fseq
    std::vector<uint8_t> syx;
    std::vector<std::string> tags;
};

// A bank's internal memory item by its number, as the plug-in finds it when the bank plays: the bulk dumped
// from that number, else the n-th.
static int internalIndex(const std::vector<Item>& items, int n) {
    for (size_t k = 0; k < items.size(); ++k)
        if (items[k].number == n) return (int)k;
    return n >= 0 && n < (int)items.size() ? n : -1;
}

static int partVoiceOf(const Bank& b, const Item& perf, int part) {
    const uint8_t* q = perf.data() + kParts + kPartSize * part;
    return perf.partVoice[part] >= 0 ? perf.partVoice[part] : q[kPartBank] == kIntBank ? internalIndex(b.voices, q[kPartProgram]) : -1;
}

static bool namesIntFseq(const Item& perf) { return (perf.data()[kFseqPart] & 7) != 0 && !(perf.data()[kFseqBank] & 1); }

static int fseqOf(const Bank& b, const Item& perf) {
    return perf.fseq >= 0 ? perf.fseq : namesIntFseq(perf) ? internalIndex(b.fseqs, perf.data()[kFseqNumber]) : -1;
}

// A bank as patches that each load alone. A performance takes its parts' voices and its Fseq along, sent to
// the parts and the Fseq it plays them on, so the reader binds them again (format_fs1r.cpp, format_vced.cpp).
// A DX voice's own performance is not kept: the reader makes it again from the voice. What no performance
// plays is a patch of its own.
static std::vector<Library::Patch> patchesOf(const Bank& b);

Library::Library() {
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)   // read once
#endif
    const char* format = std::getenv("FSVR_LIBRARY_FORMAT");
    patchFiles = !(format && std::string(format) == "syx");
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)
#endif
    const char* env = std::getenv("FSVR_LIBRARY");
    if (env && *env) {
        dir = env;
        return;
    }
    fs::path docs;
#ifdef _WIN32
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p))) docs = p;
    CoTaskMemFree(p);
#else
    const char* home = std::getenv("HOME");
    docs = fs::path(home ? home : ".") / "Documents";
#endif
    dir = (docs / "FSVR" / "Library").u8string();
}

// A folder the system will not let the app read lists as empty, and the banks just vanish. macOS does that to
// ~/Documents for an app it has no grant for, and a new version of an unsigned app is a new app to it.
static std::string unreadable(const std::string& what, const std::error_code& ec) {
    std::string s = "Cannot read " + what + ": " + ec.message();
#ifdef __APPLE__
    if (ec == std::errc::operation_not_permitted)
        s += ". Allow FSVR under System Settings, Privacy & Security, Files & Folders";
#endif
    return s;
}

// The library's folder is walked in name order: a .syx or .fs1 in it is a bank (an .fs1 is a performance and its
// four voices), and so is every folder that holds patch files or a folder that does, down a few levels. Deleted
// is where banks go, and a name that starts with a dot is the system's.
bool Library::rescan(bool force) {
    constexpr int kDeepest = 6;
    struct Node { fs::path path; bool folder; int depth; std::vector<fs::path> files; };
    std::vector<Node> nodes;
    std::map<std::string, std::string> stamps;   // each file's size and time
    std::string stamp;
    error.clear();
    auto key = [](const fs::directory_entry& e) {
        std::error_code ec;
        return lower((e.is_directory(ec) ? e.path().filename() : e.path().stem()).u8string());
    };
    std::function<bool(const fs::path&, int)> walk = [&](const fs::path& d, int depth) {
        std::error_code ec;
        std::vector<fs::directory_entry> entries;
        for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) entries.push_back(*it);
        if (ec && depth == 0 && ec != std::errc::no_such_file_or_directory) error = unreadable(dir, ec);   // no folder yet is an empty library
        std::sort(entries.begin(), entries.end(), [&](const fs::directory_entry& a, const fs::directory_entry& b) { return key(a) < key(b); });
        const size_t self = nodes.size();
        if (depth > 0) nodes.push_back({d, true, depth - 1, {}});
        bool any = false;
        for (auto& e : entries) {
            const std::string name = e.path().filename().u8string();
            if (e.is_directory(ec)) {
                if (name[0] != '.' && !(depth == 0 && name == "Deleted") && depth < kDeepest) any |= walk(e.path(), depth + 1);
                continue;
            }
            const std::string ext = lower(e.path().extension().u8string());
            if (!e.is_regular_file(ec) || (depth == 0 ? ext != ".syx" && ext != ".fs1" : ext != kPatchExt)) continue;
            if (depth == 0) nodes.push_back({e.path(), false, 0, {}});
            else nodes[self].files.push_back(e.path());
            const std::string path = e.path().u8string();
            stamps[path] = std::to_string(e.file_size(ec)) + "|" + std::to_string((long long)e.last_write_time(ec).time_since_epoch().count());
            stamp += path + "|" + stamps[path] + "\n";
            any = true;
        }
        if (depth > 0 && !any) nodes.pop_back();   // an empty folder is no bank
        return any;
    };
    walk(fs::u8path(dir), 0);
    if (!force && stamp == stamp_) return false;
    stamp_ = stamp;
    banks = builtin;
    for (auto& r : read_) r.second.seen = false;
    for (auto& node : nodes) {
        if (!node.folder) {
            std::vector<uint8_t> bytes;
            if (!readFile(node.path.u8string(), bytes)) {
                if (error.empty()) error = "Cannot read " + node.path.u8string();
                continue;
            }
            Bank b = readPatches(bytes, node.path.stem().u8string());
            if (b.empty()) continue;
            b.path = node.path.u8string();
            banks.push_back(std::move(b));
            continue;
        }
        Bank b;
        b.name = node.path.filename().u8string();
        b.path = node.path.u8string();
        b.folder = true;
        b.depth = node.depth;
        size_t end = 0;
        for (auto& f : node.files) {
            const std::string path = f.u8string();
            Read& r = read_[path];
            r.seen = true;
            if (r.stamp != stamps[path]) {
                r = Read{};
                r.stamp = stamps[path];
                r.seen = true;
                std::vector<uint8_t> bytes;
                if (!readFile(path, bytes) || !readPatchFile(bytes, r.file)) {
                    if (error.empty()) error = "Cannot read " + path;
                } else {
                    r.bank = readPatches(r.file.syx, "");
                    r.stream = r.bank.rewrapped.empty() ? std::move(r.file.syx) : r.bank.rewrapped;
                    r.file.syx.clear();
                    // What the file says is about its patch: a performance's file says nothing of the voices and the Fseq in it.
                    const auto meta = std::make_shared<const Meta>(r.file.meta);
                    const bool performance = !r.bank.perfs.empty() && !r.bank.perfs[0].ofVoice;
                    for (auto* list : {&r.bank.perfs, &r.bank.voices, &r.bank.fseqs})
                        if (!performance || list == &r.bank.perfs)
                            for (Item& it : *list) it.meta = meta;
                }
            }
            if (r.bank.empty()) continue;
            const int file = (int)b.files.size(), voices = (int)b.voices.size(), fseqs = (int)b.fseqs.size();
            auto placed = [&](Item it) {
                it.at += end;
                it.file = file;
                return it;
            };
            for (auto& it : r.bank.voices) b.voices.push_back(placed(it));
            for (auto& it : r.bank.fseqs) b.fseqs.push_back(placed(it));
            for (auto& perf : r.bank.perfs) {
                Item it = placed(perf);
                for (int& v : it.partVoice)
                    if (v >= 0) v += voices;
                if (it.fseq >= 0) it.fseq += fseqs;
                b.perfs.push_back(std::move(it));
            }
            b.files.push_back({path, end, r.stream.size()});
            end += r.stream.size();
        }
        banks.push_back(std::move(b));
    }
    for (auto it = read_.begin(); it != read_.end();) it = it->second.seen ? std::next(it) : read_.erase(it);
    perfs.clear();
    voices.clear();
    fseqs.clear();
    const int nb = (int)builtin.size();
    for (int j = 0; j < (int)banks.size(); ++j) {
        const int k = (j + nb) % (int)banks.size();   // the folder's banks, then the built-in ones
        for (int i = 0; i < (int)banks[(size_t)k].perfs.size(); ++i) perfs.push_back({k, i});
        for (int i = 0; i < (int)banks[(size_t)k].voices.size(); ++i) voices.push_back({k, i});
        for (int i = 0; i < (int)banks[(size_t)k].fseqs.size(); ++i) fseqs.push_back({k, i});
    }
    return true;
}

// A name no file or folder in the folder has yet (the library's own when none is given), with ext after it.
std::string Library::uniqueName(std::string stem, const std::string& in, const std::string& ext) const {
    stem = safeName(stem);
    if (stem.empty()) stem = "Bank";
    const fs::path folder = fs::u8path(in.empty() ? dir : in);
    std::error_code ec;
    std::string name = stem;
    for (int k = 2; fs::exists(folder / fs::u8path(name + ext), ec); ++k) name = stem + " " + std::to_string(k);
    return name;
}

std::vector<int> Library::under(int bank) const {
    std::vector<int> out;
    if (bank < 0 || bank >= (int)banks.size()) return out;
    out.push_back(bank);
    const Bank& top = banks[(size_t)bank];
    for (size_t k = (size_t)bank + 1; top.folder && k < banks.size() && banks[k].folder && banks[k].depth > top.depth; ++k) out.push_back((int)k);
    return out;
}

static std::vector<Library::Patch> patchesOf(const Bank& b) {
    constexpr int kPerfBulk = 0x10, kVoiceBulk = 0x40, kFseqBulk = 0x60;   // the edit buffers' addresses
    std::vector<Library::Patch> out;
    std::vector<bool> voiceTaken(b.voices.size()), fseqTaken(b.fseqs.size());
    auto add = [](std::vector<uint8_t>& to, const std::vector<uint8_t>& m) { to.insert(to.end(), m.begin(), m.end()); };
    auto voiceBytes = [&](const Item& v, int part) { return v.address ? readdress(v.syx, kVoiceBulk + part, 0, 0) : v.syx; };
    for (const Item& perf : b.perfs) {
        Library::Patch p;
        p.kind = perf.ofVoice ? "voice" : "performance";
        p.name = perf.name;
        p.category = perf.category;
        if (!perf.ofVoice) add(p.syx, readdress(perf.syx, kPerfBulk, 0, 0));
        bool dx = false;
        for (int part = 0; part < 4; ++part) {
            const int v = partVoiceOf(b, perf, part);
            if (v < 0) continue;
            voiceTaken[(size_t)v] = true;
            dx |= !b.voices[(size_t)v].address;
            add(p.syx, voiceBytes(b.voices[(size_t)v], part));
        }
        if (const int f = fseqOf(b, perf); f >= 0) {
            fseqTaken[(size_t)f] = true;
            add(p.syx, readdress(b.fseqs[(size_t)f].syx, kFseqBulk, 0, 0));
            p.tags.push_back("Fseq");
        }
        if (dx) p.tags.insert(p.tags.begin(), "DX7");
        out.push_back(std::move(p));
    }
    for (size_t k = 0; k < b.voices.size(); ++k)
        if (!voiceTaken[k]) {
            const Item& v = b.voices[k];
            Library::Patch p;
            p.kind = "voice";
            p.name = v.name;
            p.category = v.address ? v.category : 0;
            p.prefix = 'V';
            p.syx = voiceBytes(v, 0);
            if (!v.address) p.tags.push_back("DX7");
            out.push_back(std::move(p));
        }
    for (size_t k = 0; k < b.fseqs.size(); ++k)
        if (!fseqTaken[k]) {
            Library::Patch p;
            p.kind = "fseq";
            p.name = b.fseqs[k].name;
            p.prefix = 'F';
            p.syx = readdress(b.fseqs[k].syx, kFseqBulk, 0, 0);
            out.push_back(std::move(p));
        }
    return out;
}

// What a patch file's sysex holds, for its meta.json: its first performance, else voice, else Fseq.
static void describe(PatchFile& f, const Bank& b) {
    const bool perf = !b.perfs.empty() && !b.perfs[0].ofVoice;
    const Item* it = perf ? &b.perfs[0] : !b.voices.empty() ? &b.voices[0] : !b.fseqs.empty() ? &b.fseqs[0] : nullptr;
    if (!it) return;
    f.kind = perf ? "performance" : !b.voices.empty() ? "voice" : "fseq";
    f.name = it->name;
    const int category = perf || (it->address >= 0x40 && it->address < 0x60) ? std::clamp(it->category, 0, 22) : 0;
    f.category = category ? kCategories[category] : "";
}

// A bank's folder says where it came from, when it came from a file. FSVR writes it and does not read it yet.
static void writeBankInfo(const fs::path& folder, const std::string& source) {
    std::error_code ec;
    if (fs::exists(folder / kBankInfo, ec)) return;
    const std::string origin = source.empty() ? "" : ",\n  \"origin\": {\"file\": " + hollow::jsonQuote(source) + ", \"imported\": " + hollow::jsonQuote(today()) + "}";
    const std::string s = "{\n  \"fsvr\": " + std::to_string(kPatchVersion) + ",\n  \"name\": " + hollow::jsonQuote(folder.filename().u8string()) +
                          ",\n  \"author\": \"\"" + origin + "\n}\n";
    writeFile((folder / kBankInfo).u8string(), std::vector<uint8_t>(s.begin(), s.end()));
}

// Each patch as a file in the folder. A numbered bank's files sort in the bank's order, "014 Solid Bass", and
// the number is the performance's place in it; a voice or an Fseq no performance plays counts apart, V and F.
bool Library::writePatches(const std::string& folder, const std::vector<Patch>& patches, const std::string& source, bool numbered, std::string& err) {
    const std::string day = today();
    int count[3] = {};
    for (const Patch& p : patches) {
        PatchFile f;
        f.kind = p.kind;
        f.name = p.name;
        f.category = p.category > 0 && p.category <= 22 ? kCategories[p.category] : "";
        f.meta.tags = p.tags;
        if (!source.empty()) {
            f.meta.source = source;
            f.meta.imported = day;
        }
        f.syx = p.syx;
        std::string stem = safeName(p.name);
        if (stem.empty()) stem = "Untitled";
        if (numbered) {
            char number[16];
            const int n = ++count[p.prefix == 'V' ? 1 : p.prefix == 'F' ? 2 : 0];
            if (p.prefix) std::snprintf(number, sizeof number, "%c%03d ", p.prefix, n);
            else std::snprintf(number, sizeof number, "%03d ", n);
            stem = number + stem;
        }
        const std::string path = (fs::u8path(folder) / fs::u8path(uniqueName(stem, folder, kPatchExt) + kPatchExt)).u8string();
        read_.erase(path);
        if (!writeWhole(path, writePatchFile(f))) {
            err = "cannot write " + path;
            return false;
        }
    }
    return true;
}

int Library::addFolder(const std::string& name, const Bank& b, std::string& err, const std::string& source) {
    const fs::path folder = fs::u8path(dir) / fs::u8path(uniqueName(name, "", ""));
    const std::vector<Patch> patches = patchesOf(b);
    if (!writePatches(folder.u8string(), patches, source, patches.size() > 1, err)) return -1;   // one patch alone needs no number
    writeBankInfo(folder, source);
    rescan(true);
    const int k = bankOf(folder.u8string());
    if (k < 0) err = error.empty() ? "cannot find " + folder.u8string() + " after writing it" : error;
    return k;
}

int Library::convert(int bank, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size() || banks[(size_t)bank].readonly() || banks[(size_t)bank].folder) return -1;
    const Bank b = banks[(size_t)bank];   // a copy: every write below reads the library again
    if (patchesOf(b).size() > kFolderPatches) {
        err = "\"" + b.name + "\" holds more than 1,024 patches: it stays one file";
        return -1;
    }
    const int made = addFolder(b.name, b, err, fs::u8path(b.path).filename().u8string());
    if (made < 0) return -1;
    const std::string folder = banks[(size_t)made].path;
    if (const int old = bankOf(b.path); old >= 0 && !remove(old, err)) return -1;
    return bankOf(folder);
}

bool Library::setMeta(int bank, int file, const Meta& meta, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size() || file < 0 || file >= (int)banks[(size_t)bank].files.size()) return false;
    const std::string path = banks[(size_t)bank].files[(size_t)file].path;
    PatchFile f = read_[path].file;
    f.meta = meta;
    f.syx = read_[path].stream;
    read_.erase(path);
    if (!writeWhole(path, writePatchFile(f))) {
        err = "Cannot write " + path;
        return false;
    }
    rescan(true);
    return true;
}

int Library::bankOf(const std::string& path) const {
    std::error_code ec;
    for (int k = 0; k < (int)banks.size(); ++k)
        if (fs::equivalent(fs::u8path(banks[(size_t)k].path), fs::u8path(path), ec)) return k;
    return -1;
}

int Library::add(const std::string& name, const std::vector<uint8_t>& bytes, std::string& err, const std::string& source) {
    if (patchFiles) {
        const Bank b = readPatches(bytes, "");
        if (!b.empty() && patchesOf(b).size() <= kFolderPatches) return addFolder(name, b, err, source);
    }
    const std::string path = (fs::u8path(dir) / fs::u8path(uniqueName(name) + ".syx")).u8string();
    if (!writeFile(path, bytes)) {
        err = "cannot write " + path;
        return -1;
    }
    rescan(true);
    const int k = bankOf(path);
    if (k < 0) err = error.empty() ? "cannot find " + path + " after writing it" : error;   // written, but the folder cannot be read back
    return k;
}

bool importPaths(const std::vector<std::string>& paths, std::vector<std::string>& files, std::string& err) {
    std::error_code ec;
    for (auto& path : paths) {
        const fs::path p = fs::u8path(path);
        if (!fs::is_directory(p, ec)) { files.push_back(path); continue; }
        std::vector<std::string> found;
        for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().filename().u8string()[0] == '.') {   // .DS_Store, .git
                if (it->is_directory(ec)) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec)) continue;
            if (files.size() + found.size() >= kImportFiles) {
                err = "More than 2,000 files in " + p.filename().u8string() + ": pick a smaller folder";
                return false;
            }
            found.push_back(it->path().u8string());
        }
        std::sort(found.begin(), found.end());
        files.insert(files.end(), found.begin(), found.end());
    }
    return true;
}

// Why nothing could be read in a file: what its reading skipped, without the file's name before it.
static std::string unreadable(const Report& r, const std::string& file) {
    std::string why;
    for (auto& s : r.skipped) {
        const std::string w = s.compare(0, file.size() + 2, file + ": ") == 0 ? s.substr(file.size() + 2) : s;
        if (why.find(w) == std::string::npos) why += (why.empty() ? "" : "; ") + w;
    }
    return why.empty() ? "no performances, voices or Fseqs" : why;
}

static void append(Report* to, const Report& r) {
    if (!to) return;
    to->skipped.insert(to->skipped.end(), r.skipped.begin(), r.skipped.end());
    to->warnings.insert(to->warnings.end(), r.warnings.begin(), r.warnings.end());
}

// The TX802's presets A01-B64 from the library's bank that holds the most of them, for a TX802 performance whose
// own files lack them.
static void presetsOf(const std::vector<Bank>& banks, Pending& p) {
    const Bank* best = nullptr;
    long most = 0;
    for (const Bank& b : banks) {
        const long n = (long)std::count_if(b.tx802Presets.begin(), b.tx802Presets.end(), [](int k) { return k >= 0; });
        if (n > most) { most = n; best = &b; }
    }
    if (!best) return;
    p.presets.clear();
    for (int k : best->tx802Presets) p.presets.push_back(k >= 0 ? Pending::Voice{best->voices[(size_t)k], false, best->name} : Pending::Voice{});
}

int Library::import(const std::string& path, std::string& err, Report* report) {
    std::vector<uint8_t> bytes;
    if (!readFile(path, bytes)) {
        err = "Cannot read " + path;
        return -1;
    }
    const std::string file = fs::u8path(path).filename().u8string();
    Report own;
    Pending pending;
    presetsOf(banks, pending);
    const Bank b = readPatches(bytes, file, &own, &pending);
    if (!pending.unpaired().empty()) own.skipped.push_back(file + ": " + pending.unpaired());   // as readPatches says it with no Pending
    if (b.empty()) {
        err = "Nothing FSVR can read in " + file + ": " + unreadable(own, file);
        return -1;
    }
    append(report, own);
    std::vector<uint8_t> kept = b.libraryPresets;   // the library's presets its performances play, first
    const std::vector<uint8_t>& stream = b.rewrapped.empty() ? bytes : b.rewrapped;
    kept.insert(kept.end(), stream.begin(), stream.end());
    return add(fs::u8path(path).stem().u8string(), kept, err, file);
}

// Whether a file's performances find their voices and Fseqs in any bank it shares: no bulk dumped from a
// numbered internal memory, and every part naming an Int voice (bank byte 1), and an Int Fseq, plays the one
// that came right after its performance rather than one found by number.
static bool selfContained(const Bank& b) {
    auto numbered = [](const std::vector<Item>& v) { return std::any_of(v.begin(), v.end(), [](const Item& it) { return it.number >= 0; }); };
    if (numbered(b.perfs) || numbered(b.voices) || numbered(b.fseqs)) return false;
    for (auto& perf : b.perfs) {
        const uint8_t* d = perf.data();
        for (int p = 0; p < 4; ++p)
            if (d[192 + 52 * p + 1] == 1 && perf.partVoice[p] < 0) return false;
        if ((d[0x15] & 7) != 0 && !(d[0x16] & 1) && perf.fseq < 0) return false;
    }
    return true;
}

// A shared bank holds its files in the order readPatches binds them again. The files holding no FS1R
// performance come first, each as it was (its DX banks keep their bytes, and a voice several DX performances
// name is there once), with a file that only held a supplement before the next of its folder. Then come the FS1R
// files' items: every voice and Fseq no performance claims, then each performance with the voices and Fseq it
// claims right after it. Left where it was, a loose voice after another file's performance would join that
// performance. DX files number their banks per folder, so another folder's go into a bank of their own.
// The files come in any order, a drag's or a folder's names, but a DX performance finds its voices only in the
// banks read before it: so each folder's files are read together, those whose performances name voices last.
// A TX802 performance naming a preset its files lack plays the library's (presetsOf), and those banks are kept
// first in its folder's bytes, so the bank plays them again when the library reads it alone.
// Whether a file's performances play only what the file holds: no DX performance naming another file's bank,
// no Int voice or Fseq the file lacks.
static bool readsAlone(const Bank& b, const Report& r) {
    auto told = [&](const std::vector<std::string>& lines) {
        return std::any_of(lines.begin(), lines.end(), [](const std::string& s) { return s.find("not in the files read") != std::string::npos; });
    };
    if (b.namesVoices || !b.libraryPresets.empty() || told(r.skipped) || told(r.warnings)) return false;
    for (auto& perf : b.perfs) {
        for (int part = 0; part < 4; ++part)
            if (perf.data()[kParts + kPartSize * part + kPartBank] == kIntBank && partVoiceOf(b, perf, part) < 0) return false;
        if (namesIntFseq(perf) && fseqOf(b, perf) < 0) return false;
    }
    return true;
}

// Several files as a folder of banks, when each reads alone; nothing made, and nothing said, when one does not.
std::vector<int> Library::importEach(const std::vector<std::string>& paths, std::string& err, Report* report, const std::string& name) {
    struct One { fs::path path; std::vector<Patch> patches; };
    std::vector<One> files;
    Report all;
    std::string firstUnread, why;
    int unread = 0;
    for (auto& path : paths) {
        std::vector<uint8_t> bytes;
        if (!readFile(path, bytes)) return {};
        const fs::path p = fs::u8path(path);
        const std::string file = p.filename().u8string();
        Report own;
        Pending pending;
        const Bank b = readPatches(bytes, file, &own, &pending);
        if (!pending.unpaired().empty()) return {};
        if (b.empty()) {
            if (!unread++) firstUnread = file + " (" + unreadable(own, file) + ")";
            continue;
        }
        if (!readsAlone(b, own)) return {};
        files.push_back({p, patchesOf(b)});
        if (files.back().patches.size() > kFolderPatches) return {};
        append(&all, own);
    }
    if (files.empty()) return {};
    fs::path from = files[0].path.parent_path();   // the folder they all came in
    auto inside = [&](const fs::path& p) {
        const fs::path rel = p.lexically_relative(from);
        return !rel.empty() && *rel.begin() != "..";
    };
    for (auto& f : files)
        while (!inside(f.path.parent_path()) && from.has_relative_path()) from = from.parent_path();
    const fs::path top = fs::u8path(dir) / fs::u8path(uniqueName(name.empty() ? from.filename().u8string() : name, "", ""));
    for (auto& f : files) {
        fs::path in = top;
        if (inside(f.path.parent_path()))
            for (auto& part : f.path.parent_path().lexically_relative(from))
                if (part != ".") in /= fs::u8path(safeName(part.u8string()));
        const std::string file = f.path.filename().u8string();
        const bool bank = f.patches.size() > 1;   // a file of one patch is a patch of the folder it was in
        if (bank) in /= fs::u8path(uniqueName(f.path.stem().u8string(), in.u8string(), ""));
        if (!writePatches(in.u8string(), f.patches, file, bank, why)) break;
        if (bank) writeBankInfo(in, file);
    }
    writeBankInfo(top, from.filename().u8string());
    rescan(true);
    const std::vector<int> made = under(bankOf(top.u8string()));
    if (made.empty()) return {};
    if (!why.empty()) err = why;
    if (unread == 1) err += (err.empty() ? "" : "; ") + ("nothing FSVR can read in " + firstUnread);
    else if (unread > 1) err += (err.empty() ? "" : "; ") + ("nothing FSVR can read in " + std::to_string(unread) + " files, " + firstUnread + " first");
    append(report, all);
    return made;
}

std::vector<int> Library::importAll(const std::vector<std::string>& paths, std::string& err, Report* report, const std::string& name) {
    if (patchFiles)
        if (std::vector<int> each = importEach(paths, err, report, name); !each.empty()) return each;
    std::vector<std::string> made;   // the files written, the shared bank's first
    std::vector<uint8_t> loose, claimed;
    struct Kept { std::string folder, name; std::vector<uint8_t> bytes; bool presets = false; };
    std::vector<Kept> kept;          // each folder's files that hold no FS1R performance, as they were
    std::vector<uint8_t> held;       // a file that only held a supplement, for the next file of its folder
    std::string heldIn;
    std::string folder = name, firstUnread, waiting;   // waiting: the file that left the supplement pending holds
    int unread = 0;
    Pending pending;   // an AMEM or ACED waiting for the bank or voice in the next file
    presetsOf(banks, pending);
    auto fail = [&](const std::string& why) { err += (err.empty() ? "" : "; ") + why; };
    auto write = [&](const std::string& name, const std::vector<uint8_t>& bytes, bool first) {
        std::string e;
        const int k = add(name, bytes, e);
        if (k < 0) fail(e);
        else made.insert(first ? made.begin() : made.end(), banks[(size_t)k].path);
    };
    struct File { std::string path; std::vector<uint8_t> bytes; size_t folder; bool last; };
    std::vector<File> files;
    std::vector<std::string> folders;   // in the order they first came
    for (auto& path : paths) {
        File f{path, {}, 0, false};
        if (!readFile(path, f.bytes)) { fail("cannot read " + path); continue; }
        const std::string in = fs::u8path(path).parent_path().u8string();
        f.folder = (size_t)(std::find(folders.begin(), folders.end(), in) - folders.begin());
        if (f.folder == folders.size()) folders.push_back(in);
        f.last = readPatches(f.bytes, "").namesVoices;
        files.push_back(std::move(f));
    }
    std::stable_sort(files.begin(), files.end(), [](const File& x, const File& y) { return x.folder != y.folder ? x.folder < y.folder : x.last < y.last; });
    for (auto& f : files) {
        const std::string& path = f.path;
        const std::vector<uint8_t>& bytes = f.bytes;
        const fs::path p = fs::u8path(path);
        const std::string file = p.filename().u8string();
        Report own;
        pending.folder = p.parent_path().u8string();
        const std::vector<uint8_t> aced = pending.aced, amem = pending.amem;
        const Bank b = readPatches(bytes, file, &own, &pending);
        const bool supplement = pending.aced != aced || pending.amem != amem;   // it left one for the next file
        if (supplement) waiting = file;
        if (b.empty() && !supplement) {
            if (!unread++) firstUnread = file + " (" + unreadable(own, file) + ")";
            continue;
        }
        append(report, own);
        const std::vector<uint8_t>& stream = b.rewrapped.empty() ? bytes : b.rewrapped;
        std::vector<uint8_t> asRead;   // the file as kept: after the supplement a file before it left, if any
        if (!held.empty() && heldIn == pending.folder) asRead = held;
        held.clear();
        asRead.insert(asRead.end(), stream.begin(), stream.end());
        if (b.empty()) { held = asRead; heldIn = pending.folder; continue; }
        if (!selfContained(b)) {
            asRead.insert(asRead.begin(), b.libraryPresets.begin(), b.libraryPresets.end());
            write(p.stem().u8string(), asRead, false);
            continue;
        }
        if (std::none_of(b.perfs.begin(), b.perfs.end(), [](const Item& it) { return !it.fromDx; })) {
            auto in = std::find_if(kept.begin(), kept.end(), [&](const Kept& k) { return k.folder == pending.folder; });
            if (in == kept.end()) in = kept.insert(kept.end(), Kept{pending.folder, p.parent_path().filename().u8string(), {}});
            in->bytes.insert(in->bytes.end(), asRead.begin(), asRead.end());
            // The library's presets its performances play go first, so its banks after them start a new dump.
            if (!b.libraryPresets.empty() && !in->presets) {
                in->bytes.insert(in->bytes.begin(), b.libraryPresets.begin(), b.libraryPresets.end());
                in->presets = true;
            }
            if (folder.empty() && in == kept.begin()) folder = in->name;
            continue;
        }
        if (folder.empty()) folder = p.parent_path().filename().u8string();
        std::vector<bool> voiceClaimed(b.voices.size()), fseqClaimed(b.fseqs.size());
        for (auto& perf : b.perfs) {
            for (int v : perf.partVoice)
                if (v >= 0) voiceClaimed[(size_t)v] = true;
            if (perf.fseq >= 0) fseqClaimed[(size_t)perf.fseq] = true;
        }
        for (size_t i = 0; i < b.voices.size(); ++i)
            if (!voiceClaimed[i]) loose.insert(loose.end(), b.voices[i].syx.begin(), b.voices[i].syx.end());
        for (size_t i = 0; i < b.fseqs.size(); ++i)
            if (!fseqClaimed[i]) loose.insert(loose.end(), b.fseqs[i].syx.begin(), b.fseqs[i].syx.end());
        for (auto& perf : b.perfs) {
            claimed.insert(claimed.end(), perf.syx.begin(), perf.syx.end());
            for (int v : perf.partVoice)
                if (v >= 0) claimed.insert(claimed.end(), b.voices[(size_t)v].syx.begin(), b.voices[(size_t)v].syx.end());
            if (perf.fseq >= 0) claimed.insert(claimed.end(), b.fseqs[(size_t)perf.fseq].syx.begin(), b.fseqs[(size_t)perf.fseq].syx.end());
        }
    }
    loose.insert(loose.end(), claimed.begin(), claimed.end());
    if (!kept.empty()) loose.insert(loose.begin(), kept[0].bytes.begin(), kept[0].bytes.end());
    for (size_t k = 1; k < kept.size(); ++k) write(kept[k].name, kept[k].bytes, false);
    if (!loose.empty()) write(folder.empty() ? "Imported" : folder, loose, true);
    if (unread == 1) fail("nothing FSVR can read in " + firstUnread);
    else if (unread > 1) fail("nothing FSVR can read in " + std::to_string(unread) + " files, " + firstUnread + " first");
    if (!pending.unpaired().empty()) fail(waiting + ": " + pending.unpaired());
    std::vector<int> out;   // each add() rescanned, so the indexes are read once all are written
    for (auto& path : made)
        if (const int k = bankOf(path); k >= 0) out.push_back(k);
    return out;
}

bool Library::splice(int bank, std::vector<Splice> edits, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    if (banks[(size_t)bank].readonly()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    const std::string path = banks[(size_t)bank].path;
    std::sort(edits.begin(), edits.end(), [](const Splice& x, const Splice& y) { return x.at > y.at; });   // back to front
    if (banks[(size_t)bank].folder) return spliceFolder(bank, std::move(edits), err);
    std::vector<uint8_t> b;
    if (!readFile(path, b)) { err = "Cannot read " + path; return false; }
    for (size_t k = 1; k < edits.size(); ++k) {   // two edits of the same bytes would cut into each other's
        const size_t at = std::min(edits[k].at, b.size()), end = at + std::min(edits[k].len, b.size() - at);
        if (end > std::min(edits[k - 1].at, b.size())) { err = "Cannot edit " + path + ": two changes overlap"; return false; }
    }
    for (auto& e : edits) {
        e.at = std::min(e.at, b.size());   // past the end: appended
        const size_t len = std::min(e.len, b.size() - e.at);
        b.erase(b.begin() + (long)e.at, b.begin() + (long)(e.at + len));
        b.insert(b.begin() + (long)e.at, e.bytes.begin(), e.bytes.end());
    }
    if (readPatches(b, "").empty()) return remove(bank, err);
    if (!writeFile(path, b)) { err = "Cannot write " + path; return false; }
    rescan(true);
    return true;
}

// The number a numbered bank put before a patch file's name, "014 ", "V003 " or "F01 ": how much of the name it is.
static size_t numberLength(const std::string& stem) {
    size_t i = stem.empty() || (stem[0] != 'V' && stem[0] != 'F') ? 0 : 1;
    const size_t digits = i;
    while (i < stem.size() && std::isdigit((unsigned char)stem[i])) ++i;
    return i > digits && i < stem.size() && stem[i] == ' ' ? i + 1 : 0;
}

// edits come sorted back to front and clear of each other.
bool Library::spliceFolder(int bank, std::vector<Splice> edits, std::string& err) {
    const Bank b = banks[(size_t)bank];   // a copy: the rescan below replaces it
    const size_t end = b.files.empty() ? 0 : b.files.back().at + b.files.back().len;
    std::vector<std::vector<uint8_t>> streams;
    for (auto& f : b.files) streams.push_back(read_[f.path].stream);
    std::vector<uint8_t> added;
    for (auto& e : edits) {
        if (e.at >= end) {
            added.insert(added.begin(), e.bytes.begin(), e.bytes.end());
            continue;
        }
        size_t k = 0;
        while (k + 1 < b.files.size() && e.at >= b.files[k + 1].at) ++k;
        std::vector<uint8_t>& s = streams[k];
        const size_t at = std::min(e.at - b.files[k].at, s.size()), len = std::min(e.len, s.size() - at);
        s.erase(s.begin() + (long)at, s.begin() + (long)(at + len));
        s.insert(s.begin() + (long)at, e.bytes.begin(), e.bytes.end());
    }
    std::error_code ec;
    for (size_t k = 0; k < b.files.size(); ++k) {
        const std::string was = b.files[k].path;
        if (streams[k] == read_[was].stream) continue;
        const fs::path path = fs::u8path(was);
        PatchFile f = read_[was].file;
        const std::string oldName = f.name;
        read_.erase(was);
        const Bank now = readPatches(streams[k], "");
        if (now.empty()) {
            if (!discard(dir, path, err)) return false;
            continue;
        }
        describe(f, now);
        f.syx = streams[k];
        std::string to = was;
        if (f.name != oldName) {   // the file takes its patch's new name, after its number
            const std::string stem = path.stem().u8string(), head = stem.substr(0, numberLength(stem));
            std::string name = safeName(f.name);
            if (name.empty()) name = "Untitled";
            if (lower(head + name) != lower(stem)) to = (path.parent_path() / fs::u8path(uniqueName(head + name, b.path, kPatchExt) + kPatchExt)).u8string();
        }
        read_.erase(to);
        if (!writeWhole(to, writePatchFile(f))) { err = "Cannot write " + to; return false; }
        if (to != was) fs::remove(path, ec);
    }
    if (!added.empty() && !writePatches(b.path, patchesOf(readPatches(added, "")), "", false, err)) return false;
    rescan(true);
    // A folder left with nothing in it goes the way remove() sends it, with what else it held.
    if (bankOf(b.path) < 0 && fs::exists(fs::u8path(b.path), ec)) return discard(dir, fs::u8path(b.path), err);
    return true;
}

bool Library::remove(int bank, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    if (banks[(size_t)bank].readonly()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    if (!discard(dir, fs::u8path(banks[(size_t)bank].path), err)) return false;
    rescan(true);
    return true;
}

bool Library::rename(int bank, const std::string& name, std::string& err, std::string* path) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    if (banks[(size_t)bank].readonly()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    const fs::path from = fs::u8path(banks[(size_t)bank].path);
    std::error_code ec;
    // Only the case changing keeps the name as it is; anything else is made unique like a new bank's.
    const bool folder = banks[(size_t)bank].folder;   // a folder keeps its place among the folders
    const std::string ext = folder ? "" : ".syx", in = from.parent_path().u8string();
    const std::string stem = lower((folder ? from.filename() : from.stem()).u8string()) == lower(name) ? safeName(name) : uniqueName(name, in, ext);
    const fs::path to = from.parent_path() / fs::u8path(stem + ext);
    fs::rename(from, to, ec);
    if (ec) { err = "Cannot rename " + from.u8string() + ": " + ec.message(); return false; }
    if (path) *path = to.u8string();
    rescan(true);
    return true;
}

int Library::number(const std::vector<Ref>& list, int bank, int index) const {
    for (size_t k = 0; k < list.size(); ++k)
        if (list[k].bank == bank && list[k].index == index) return (int)k + 1;
    return 0;
}

} // namespace fsvr
