#include "patchfile.h"
#include <algorithm>
#include <ctime>
#include <iterator>

namespace fsvr {

using synp::json::Value;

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

bool readPatchFile(const std::vector<uint8_t>& file, PatchFile& out) {
    synp::Patch p;
    std::string err;
    if (!synp::read(file, p, err)) return false;   // somebody else's zip, a damaged one, or no zip
    out = PatchFile{};
    out.syx = synp::sysex(p);
    if (out.syx.empty()) return false;   // another synth's patch, or one with nothing to load
    out.kind = p.text("kind");
    out.name = p.text("name");
    out.category = std::max(0, synp::fs1rCategory(p.text("categoryNative")));
    out.file = std::move(p);
    return true;
}

static std::string trimmedName(const std::string& s) {
    const size_t a = s.find_first_not_of(' '), e = s.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a, e - a + 1);
}

// The performances a file holds, less those made for a voice of its own on every read, which are not in it.
static std::vector<const Item*> ownPerfs(const Bank& b) {
    std::vector<const Item*> out;
    for (auto& perf : b.perfs)
        if (!perf.ofVoice) out.push_back(&perf);
    return out;
}

// One performance and only the voices it plays on its parts.
static const Item* onePerformance(const Bank& b) {
    const std::vector<const Item*> perfs = ownPerfs(b);
    if (perfs.size() != 1) return nullptr;
    for (int v = 0; v < (int)b.voices.size(); ++v)
        if (std::find(std::begin(perfs[0]->partVoice), std::end(perfs[0]->partVoice), v) == std::end(perfs[0]->partVoice)) return nullptr;
    return perfs[0];
}

static bool dxOnly(const Bank& b) {
    return !b.voices.empty() && b.fseqs.empty() && ownPerfs(b).empty() && std::all_of(b.voices.begin(), b.voices.end(), [](const Item& it) { return !it.address; });
}

// What a patch file's sysex holds as meta.json's contents lists it: for a file of one performance and the voices it
// plays, the voice of each part it plays (a part Bank Off or receiving nothing plays none; "" for a voice not in the
// file), with the part, 1 to 4, then its Fseq; for any other FS1R file every performance, voice and Fseq, a kind at a
// time. A file of DX voices lists nothing.
static Value contentsJson(const Bank& b) {
    constexpr int kParts = 192, kPartSize = 52, kPartBank = 1, kPartChannel = 4, kBankOff = 0, kChannelOff = 0x7F;
    Value out = Value::array();
    auto add = [&](const char* kind, const std::string& name, int part) {
        Value c = Value::object();
        c.set("kind", Value::string(kind));
        c.set("name", Value::string(name));
        if (part) c.set("part", Value::number(part));
        out.items.push_back(std::move(c));
    };
    if (dxOnly(b)) return out;
    if (const Item* perf = onePerformance(b)) {
        for (int part = 0; part < 4; ++part) {
            const uint8_t* p = perf->data() + kParts + kPartSize * part;
            if (perf->syx.size() < 9 + kParts + kPartSize * 4 || p[kPartBank] == kBankOff || p[kPartChannel] == kChannelOff) continue;
            const int v = perf->partVoice[part];
            add("voice", v >= 0 && v < (int)b.voices.size() ? trimmedName(b.voices[(size_t)v].name) : std::string(), part + 1);
        }
        if (perf->fseq >= 0 && perf->fseq < (int)b.fseqs.size()) add("fseq", trimmedName(b.fseqs[(size_t)perf->fseq].name), 0);
        return out;
    }
    for (const Item* perf : ownPerfs(b)) add("performance", trimmedName(perf->name), 0);
    for (auto& v : b.voices) add("voice", trimmedName(v.name), 0);
    for (auto& f : b.fseqs) add("fseq", trimmedName(f.name), 0);
    return out;
}

// The item that is the patch itself: the performance of a file of one, or the one voice or Fseq a file holds.
static const Item* patchItem(const Bank& b) {
    if (const Item* perf = onePerformance(b)) return perf;
    if (!ownPerfs(b).empty() || b.voices.size() + b.fseqs.size() != 1) return nullptr;
    return b.voices.empty() ? &b.fseqs[0] : &b.voices[0];
}

// The sysex split as data/*.syx, a file for each thing it holds, in the order they are sent, each with every message
// of its thing and what it holds: for a performance, the performance, the voice of each part it plays and its Fseq;
// for a voice with its Fseq, the two. Empty, so that it stays patch.syx, for one voice or one Fseq alone, or a stream
// of anything but the FS1R's bulk dumps to its edit buffers, each thing once.
struct SplitFile {
    std::string file, holds;
    std::vector<uint8_t> syx;
};

static std::vector<SplitFile> splitSysex(const std::vector<uint8_t>& syx) {
    constexpr uint8_t kYamaha = 0x43, kFs1r = 0x5E;
    constexpr int kPerfBulk = 0x10, kVoiceBulk = 0x40, kFseqBulk = 0x60;   // the edit buffers' addresses
    std::vector<SplitFile> out;
    bool perf = false;
    int voices = 0;
    for (size_t at = 0; at < syx.size();) {
        const size_t end = (size_t)(std::find(syx.begin() + (long)at, syx.end(), (uint8_t)0xF7) - syx.begin());
        if (syx[at] != 0xF0 || end == syx.size() || end - at < 10 || syx[at + 1] != kYamaha || (syx[at + 2] & 0xF0) != 0 || syx[at + 3] != kFs1r) return {};
        const int address = syx[at + 6];
        SplitFile one;
        if (address == kPerfBulk) {
            one = {"data/performance.syx", "performance", {}};
            perf = true;
        } else if (address >= kVoiceBulk && address < kVoiceBulk + 4) {
            one = {"data/voice-" + std::to_string(address - kVoiceBulk + 1) + ".syx", "voice", {}};
            ++voices;
        } else if (address == kFseqBulk) {
            one = {"data/fseq.syx", "fseq", {}};
        } else {
            return {};
        }
        if (std::any_of(out.begin(), out.end(), [&](const SplitFile& f) { return f.file == one.file; })) return {};
        one.syx.assign(syx.begin() + (long)at, syx.begin() + (long)end + 1);
        out.push_back(std::move(one));
        at = end + 1;
    }
    if (!perf && out.size() < 2) return {};
    if (!perf && voices == 1)   // a voice, with its Fseq: the voice of a patch of one voice
        for (auto& f : out)
            if (f.holds == "voice") f.file = "data/voice.syx";
    return out;
}

// Over meta.json as read, what FSVR knows: the members its sysex says. A member it has no name for stays as it was,
// and a writer's own spelling of one it knows (a category list that starts with the same main one) is kept. synp
// writes format and version itself.
static synp::Patch patchOf(const PatchFile& p) {
    synp::Patch out = p.file;
    Value& m = out.meta;
    if (m.type != Value::Object) m = Value::object();
    if (!m.get("format")) m.set("created", Value::string(today()));   // a patch no file held before
    if (out.text("uid").empty()) m.set("uid", Value::string(synp::newUid()));
    m.set("name", Value::string(p.name));
    if (!p.kind.empty()) m.set("kind", Value::string(p.kind));
    const Bank b = readPatches(p.syx, "");
    m.set("synth", Value::string(dxOnly(b) ? "dx7" : "fs1r"));
    // The category list starts with the one the FS1R's category maps onto; the one the file's said before goes,
    // and any other a writer added stays after it.
    std::vector<std::string> categories = out.list("category");
    const int was = synp::fs1rCategory(out.text("categoryNative"));
    for (const int k : {was, p.category})
        if (k > 0 && k < 23) categories.erase(std::remove(categories.begin(), categories.end(), std::string(synp::midiCategory(k))), categories.end());
    if (p.category > 0 && p.category < 23) {
        categories.insert(categories.begin(), synp::midiCategory(p.category));
        m.set("categoryNative", Value::string(synp::kFs1rCodes[p.category]));
    } else {
        m.erase("categoryNative");
    }
    if (!categories.empty()) m.set("category", Value::strings(categories));
    else m.erase("category");
    const Value contents = contentsJson(b);
    if (!contents.items.empty()) m.set("contents", contents);
    else m.erase("contents");

    // The sysex: split as data/*.syx (splitSysex), or else patch.syx, holding what the patch is when that is one
    // voice or one Fseq. What the file kept as sysex before (patch.syx, data/*.syx, what its payload list names as
    // sysex) goes. The payload list is always written: the payloads it named, or the ones a reader found without
    // it, with these files in the first sysex one's place.
    std::vector<Value> before;
    if (const Value* listed = m.get("payload"); listed && listed->type == Value::Array) {
        before = listed->items;
    } else {
        for (auto& payload : synp::payloads(out)) {
            Value one = Value::object();
            one.set("file", Value::string(payload.file));
            one.set("type", Value::string(payload.type));
            before.push_back(std::move(one));
        }
    }
    auto isSysex = [](const Value& item) { const Value* type = item.get("type"); return type && type->type == Value::String && type->s == "sysex"; };
    std::vector<std::string> gone = {synp::kSysex};
    for (auto& item : before)
        if (const Value* file = item.get("file"); isSysex(item) && file && file->type == Value::String) gone.push_back(file->s);
    out.entries.erase(std::remove_if(out.entries.begin(), out.entries.end(),
                                     [&](const synp::zip::Entry& e) { return synp::isSplitSysex(e.name) || std::find(gone.begin(), gone.end(), e.name) != gone.end(); }),
                      out.entries.end());
    std::vector<Value> mine;
    auto payload = [&](const std::string& file, const std::string& holds) {
        Value one = Value::object();
        one.set("file", Value::string(file));
        one.set("type", Value::string("sysex"));
        if (!holds.empty()) one.set("holds", Value::strings({holds}));
        mine.push_back(std::move(one));
    };
    const std::vector<SplitFile> split = splitSysex(p.syx);
    if (split.empty()) {
        out.put(synp::kSysex, p.syx);
        payload(synp::kSysex, p.kind != "performance" && patchItem(b) ? p.kind : std::string());
    }
    for (auto& s : split) {
        out.put(s.file, s.syx);
        payload(s.file, s.holds);
    }
    Value payloads = Value::array();
    bool placed = false;
    for (auto& item : before) {
        if (!isSysex(item)) { payloads.items.push_back(item); continue; }
        if (!placed) payloads.items.insert(payloads.items.end(), mine.begin(), mine.end());
        placed = true;
    }
    if (!placed) payloads.items.insert(payloads.items.end(), mine.begin(), mine.end());
    m.set("payload", std::move(payloads));
    return out;
}

std::vector<uint8_t> writePatchFile(const PatchFile& p, const std::vector<uint8_t>& over) {
    const synp::Patch file = patchOf(p);
    if (!over.empty() && synp::holds(over, file)) return {};
    return synp::write(file);
}

} // namespace fsvr
