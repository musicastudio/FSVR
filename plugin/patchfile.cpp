#include "patchfile.h"
#include "core/core.h"
#include <algorithm>

namespace fsvr {

using hollow::Json;
using hollow::jsonQuote;

std::vector<std::string> splitTags(const std::string& s) {
    std::vector<std::string> tags;
    for (size_t a = 0; a <= s.size();) {
        const size_t e = std::min(s.find(',', a), s.size());
        size_t from = a, to = e;
        while (from < to && s[from] == ' ') ++from;
        while (to > from && s[to - 1] == ' ') --to;
        const std::string t = s.substr(from, to - from);
        if (!t.empty() && std::find(tags.begin(), tags.end(), t) == tags.end()) tags.push_back(t);
        a = e + 1;
    }
    return tags;
}

std::string joinTags(const std::vector<std::string>& tags) {
    std::string s;
    for (auto& t : tags) s += (s.empty() ? "" : ", ") + t;
    return s;
}

bool readPatchFile(const std::vector<uint8_t>& file, PatchFile& out) {
    std::vector<zip::Entry> entries;
    if (!zip::read(file, entries)) return false;
    out = {};
    bool found = false;
    std::string meta;
    for (auto& e : entries) {
        if (e.name == kPatchSysex) { out.syx = std::move(e.data); found = true; }
        else if (e.name == kPatchMeta) meta.assign(e.data.begin(), e.data.end());
        else out.others.push_back(std::move(e));
    }
    if (!found) return false;
    Json j;
    if (meta.empty() || !hollow::parseJson(meta, j) || j.type != Json::Object) return true;
    for (auto& m : j.members) {
        const std::string& key = m.first;
        const Json& v = m.second;
        if (key == "fsvr") continue;   // written new each time
        else if (key == "kind") out.kind = v.str();
        else if (key == "name") out.name = v.str();
        else if (key == "category") out.category = v.str();
        else if (key == "author") out.meta.author = v.str();
        else if (key == "description") out.meta.description = v.str();
        else if (key == "tags" && v.type == Json::Array) {
            for (auto& t : v.items)
                if (t.type == Json::String && !t.s.empty()) out.meta.tags.push_back(t.s);
        } else if (key == "origin" && v.type == Json::Object) {
            out.meta.source = v["file"].str();
            out.meta.imported = v["imported"].str();
        } else {
            out.members.push_back({key, hollow::writeJson(v)});
        }
    }
    return true;
}

// meta.json is written a member a line, so it reads in a text editor and a change to one shows as one line.
std::vector<uint8_t> writePatchFile(const PatchFile& p) {
    std::string tags;
    for (auto& t : p.meta.tags) tags += (tags.empty() ? "" : ", ") + jsonQuote(t);
    std::string m = "{\n  \"fsvr\": " + std::to_string(kPatchVersion) +
                    ",\n  \"kind\": " + jsonQuote(p.kind) +
                    ",\n  \"name\": " + jsonQuote(p.name) +
                    ",\n  \"category\": " + jsonQuote(p.category) +
                    ",\n  \"author\": " + jsonQuote(p.meta.author) +
                    ",\n  \"description\": " + jsonQuote(p.meta.description) +
                    ",\n  \"tags\": [" + tags + "]";
    if (!p.meta.source.empty() || !p.meta.imported.empty())
        m += ",\n  \"origin\": {\"file\": " + jsonQuote(p.meta.source) + ", \"imported\": " + jsonQuote(p.meta.imported) + "}";
    for (auto& kv : p.members) m += ",\n  " + jsonQuote(kv.first) + ": " + kv.second;
    m += "\n}\n";
    std::vector<zip::Entry> entries;
    entries.push_back({kPatchMeta, std::vector<uint8_t>(m.begin(), m.end())});
    entries.push_back({kPatchSysex, p.syx});
    entries.insert(entries.end(), p.others.begin(), p.others.end());
    return zip::write(entries);
}

} // namespace fsvr
