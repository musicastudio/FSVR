// The Effects page's preset menus; see fx_presets.h.
#include "fx_presets.h"
#include <hollow/hollow.h>
#include "core/core.h"
#include <algorithm>
#include <initializer_list>

namespace fsvr {

using hollow::Json;
using hollow::menuLine;
using Entry = FxPresets::Entry;

const char* const FxPresets::kBlock[kBlocks + 1] = {"ins", "var", "rev", "section"};

namespace {

std::vector<int> words(const Json& j) {
    std::vector<int> v;
    for (auto& x : j.items) v.push_back((int)x.integer());
    return v;
}

std::string list(const std::vector<int>& v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + std::to_string(v[i]);
    return s + "]";
}

// Entries side by side in memory, a list of them or one alone, and the number the first has in its menu.
struct Entries {
    const Entry* at;
    size_t n, first;
    Entries(const std::vector<Entry>& v, size_t first) : at(v.data()), n(v.size()), first(first) {}
    Entries(const Entry& e, size_t first) : at(&e), n(1), first(first) {}
};

// The menu's number of the first entry `match` takes, the one last applied before any other; -1 when none is.
template <class Match>
int firstMatch(std::initializer_list<Entries> lists, const std::string& applied, Match match) {
    for (const bool onlyApplied : {true, false}) {
        if (onlyApplied && applied.empty()) continue;
        for (const Entries& es : lists)
            for (size_t i = 0; i < es.n; ++i)
                if ((!onlyApplied || es.at[i].name == applied) && match(es.at[i].values)) return int(es.first + i);
    }
    return -1;
}

}  // namespace

int FxPresets::blockOf(const std::string& menu) {
    for (int b = 0; b <= kSection; ++b)
        if (menu == kBlock[b]) return b;
    return -1;
}

bool FxPresets::load(const std::string& generated) {
    Json j;
    if (!hollow::parseJson(generated, j)) return false;
    for (auto& p : j["sectionParams"].items) sectionParams_.push_back(p.str());
    sectionSlot_.assign(sectionParams_.size(), {-1, -1});
    const auto at = [&](const std::string& id) {
        const auto p = std::find(sectionParams_.begin(), sectionParams_.end(), id);
        return p == sectionParams_.end() ? -1 : int(p - sectionParams_.begin());
    };
    for (int b = 0; b < kBlocks; ++b) {
        const std::string blk = std::string("fx.") + kBlock[b] + ".";
        sectionType_[b] = at(blk + "type");
        for (int k = 0; k < 16; ++k)
            if (const int i = at(blk + "p" + std::to_string(k + 1)); i >= 0) sectionSlot_[(size_t)i] = {b, k};
    }
    for (int b = 0; b < kBlocks; ++b)
        for (auto& t : j["blocks"][kBlock[b]].items) {
            Type ty;
            ty.name = t["name"].str();
            ty.used = (int)t["used"].integer();
            ty.init = {"Init", words(t["init"])};
            for (auto& e : t["presets"].items) ty.presets.push_back({e["name"].str(), words(e["values"]), e["group"].str()});
            types_[b].push_back(std::move(ty));
        }
    for (int b = 0; b < kBlocks; ++b)
        if (sectionType_[b] < 0) return false;
    return types_[0].size() > 1;
}

const std::string& FxPresets::typeName(int block, int type) const {
    static const std::string none;
    return type >= 0 && type < types(block) ? types_[block][(size_t)type].name : none;
}

bool FxPresets::written(int block, int type, int slot) const {
    if (block != 0 && slot == kDryWet) return false;
    return type > 0 && type < types(block) && (types_[block][(size_t)type].used >> slot & 1);
}

// ---- the user's -----------------------------------------------------------------------------------------

std::vector<Entry>* FxPresets::userOf(int block, int type) {
    if (block == kSection) return &userSections_;
    return block >= 0 && block < kBlocks && type > 0 && type < types(block) ? &types_[block][(size_t)type].user : nullptr;
}

bool FxPresets::loadUser(const std::string& json) {
    Json j;
    if (!json.empty() && !hollow::parseJson(json, j)) return false;
    for (auto& types : types_)
        for (auto& t : types) t.user.clear();
    userSections_.clear();
    for (int b = 0; b < kBlocks; ++b)
        for (auto& m : j[kBlock[b]].members)
            for (auto& t : types_[b])
                if (t.name == m.first)
                    for (auto& e : m.second.items)
                        if (e["values"].items.size() == 16) t.user.push_back({e["name"].str(), words(e["values"])});
    for (auto& e : j["sections"].items)
        if (e["values"].items.size() == sectionParams_.size()) userSections_.push_back({e["name"].str(), words(e["values"])});
    return true;
}

std::string FxPresets::userJson() const {
    std::string s = "{";
    bool first = true;
    auto entries = [&](const std::vector<Entry>& es, const char* indent) {
        std::string t = "[";
        for (size_t i = 0; i < es.size(); ++i)
            t += std::string(i ? "," : "") + "\n" + indent + "{\"name\": " + hollow::jsonQuote(es[i].name) + ", \"values\": " + list(es[i].values) + "}";
        return t + "\n" + std::string(indent).substr(2) + "]";
    };
    for (int b = 0; b < kBlocks; ++b) {
        std::string blk;
        for (auto& t : types_[b])
            if (!t.user.empty()) blk += std::string(blk.empty() ? "" : ",") + "\n    " + hollow::jsonQuote(t.name) + ": " + entries(t.user, "      ");
        if (blk.empty()) continue;
        s += std::string(first ? "" : ",") + "\n  \"" + kBlock[b] + "\": {" + blk + "\n  }";
        first = false;
    }
    if (!userSections_.empty()) s += std::string(first ? "" : ",") + "\n  \"sections\": " + entries(userSections_, "    ");
    return s + "\n}\n";
}

void FxPresets::addUser(int block, int type, const std::string& name, const std::vector<int>& values) {
    std::vector<Entry>* es = userOf(block, type);
    if (!es) return;
    for (auto& e : *es)
        if (e.name == name) { e.values = values; return; }   // a name saved again is that preset, replaced
    es->push_back({name, values});
}

std::string FxPresets::userName(int block, int type, int index) {
    const std::vector<Entry>* es = userOf(block, type);
    return es && index >= 0 && index < (int)es->size() ? (*es)[(size_t)index].name : "";
}

bool FxPresets::deleteUser(int block, int type, const std::string& name) {
    std::vector<Entry>* es = userOf(block, type);
    if (!es) return false;
    const auto e = std::find_if(es->begin(), es->end(), [&](const Entry& x) { return x.name == name; });
    if (e == es->end()) return false;
    es->erase(e);
    return true;
}

// ---- the menus ------------------------------------------------------------------------------------------

std::string FxPresets::menu(int block, int type) {
    std::vector<Entry>& cs = choices_[block];
    cs.clear();
    std::string m;
    auto add = [&](const std::string& text, const Entry& e) {
        m += text + "\n";
        cs.push_back(e);
    };
    const std::vector<Entry>* mine = userOf(block, type);
    if (block == kSection) {
        m += mine->empty() ? "#None saved yet\n" : "#Mine\n";
        for (auto& e : *mine) add(menuLine(e.name), e);
    } else {
        if (!mine) return "#No effect\n";
        const Type& t = types_[block][(size_t)type];
        add("Init (the FS1R's own)", t.init);
        for (auto& e : t.presets) add((e.group.empty() ? "" : menuLine(e.group) + ">") + menuLine(e.name), e);
        if (!mine->empty()) m += "#Mine\n";
        for (auto& e : *mine) add(menuLine(e.name), e);
    }
    // the commands: lines that set fxp.request rather than the menu's param, so the keys never step onto one
    const std::string blk = kBlock[block];
    m += "-\n";
    m += std::string(block == kSection ? "Save the effects as..." : "Save as...") + "\tfxp.request=ask:" + blk + "\n";
    for (size_t i = 0; i < mine->size(); ++i) m += "Delete>" + menuLine((*mine)[i].name) + "\tfxp.request=delete:" + blk + ":" + std::to_string(i) + "\n";
    return m;
}

const Entry* FxPresets::choice(int block, size_t n) const {
    return n < choices(block) ? &choices_[block][n] : nullptr;
}

// ---- naming what plays ----------------------------------------------------------------------------------

int FxPresets::find(int block, int type, const std::vector<int>& w, const std::string& applied) const {
    if (type <= 0 || type >= types(block)) return -1;
    const Type& t = types_[block][(size_t)type];
    const auto same = [&](const std::vector<int>& v) {
        if (v.size() != 16) return false;
        for (int k = 0; k < 16; ++k)
            if (written(block, type, k) && w[(size_t)k] != v[(size_t)k]) return false;
        return true;
    };
    return firstMatch({{t.init, 0}, {t.user, 1 + t.presets.size()}, {t.presets, 1}}, applied, same);   // numbered as menu() lists them
}

std::vector<int> FxPresets::normal(std::vector<int> v) const {
    for (size_t i = 0; i < v.size() && i < sectionSlot_.size(); ++i)
        if (const std::array<int, 2> s = sectionSlot_[i]; s[0] >= 0 && !written(s[0], v[(size_t)sectionType_[s[0]]], s[1])) v[i] = 0;
    return v;
}

int FxPresets::findSection(const std::vector<int>& v, const std::string& applied) const {
    return firstMatch({{userSections_, 0}}, applied, [&](const std::vector<int>& e) { return normal(e) == v; });   // numbered as menu() lists them
}

}  // namespace fsvr
