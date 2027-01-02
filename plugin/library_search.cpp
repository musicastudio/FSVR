#include "library_search.h"
#include "library.h"
#include "sounds.h"
#include "synp/library.h"
#include "synp/synp.h"
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <utility>

namespace fsvr {

using synp::json::Value;

namespace {

constexpr size_t kPage = 10000;   // the most synp answers at once

// Tells synp what a .syx holds, item by item, as readPatches reads it.
class Adapter final : public synp::Adapter {
    const std::shared_ptr<const Bank> factory;   // its voices are what a performance plays from PrA to PrK
    const EffectTypes effects;

public:
    Adapter(std::shared_ptr<const Bank> f, const EffectTypes& e) : factory(std::move(f)), effects(e) {}
    std::string id() const override { return "fsvr"; }
    std::string version() const override { return factory->empty() ? "4 no factory" : "4"; }   // what it says of a performance takes the factory's voices
    std::vector<std::string> synths() const override { return {"fs1r", "dx7"}; }
    std::vector<std::string> extensions() const override { return {"syx", "fs1"}; }

    bool sniff(const std::string&, const std::vector<uint8_t>& bytes, Sniffed& out) const override {
        std::vector<Item> items;
        if (!contents(bytes, items)) return false;
        out.kind = items.size() == 1 ? items[0].kind : "bank";
        out.synth = items[0].synth;
        return true;
    }

    bool contents(const std::vector<uint8_t>& bytes, std::vector<Item>& out) const override {
        Bank b = readPatches(bytes, "");
        tieInternals(b);
        auto add = [&](const std::vector<fsvr::Item>& items, const char* kind) {
            for (auto& it : items) {
                if (it.ofVoice) continue;   // made for a voice, not in the file
                Item one;
                one.name = it.name;
                one.kind = kind;
                one.synth = it.address ? "fs1r" : "dx7";
                if (it.address && it.category > 0 && it.category < 23) {
                    one.category = {synp::midiCategory(it.category)};
                    one.categoryNative = synp::kFs1rCodes[it.category];
                }
                one.generated = featuresOf(it, b.voices, factory->voices);
                for (std::string& tag : effectsOf(it, effects)) one.generated.push_back(std::move(tag));
                one.bytes = it.syx;
                one.loads = loadsOf(it, b);
                out.push_back(std::move(one));
            }
        };
        add(b.perfs, "performance");
        add(b.voices, "voice");
        add(b.fseqs, "fseq");
        return !out.empty();
    }
};

} // namespace

// The library answers on its own thread, into here.
struct LibrarySearch::Inbox {
    std::mutex m;
    bool changed = false;   // something in the catalog or the stars did: ask again
    std::vector<std::function<void()>> answers;
};

std::string failure(const Value& answer) {
    const Value* error = answer.get("error");
    return error ? error->get("message")->str() : answer.get("ok") ? "" : "The library is not open";
}

LibrarySearch::~LibrarySearch() {
    if (!lib_) return;
    lib_->onEvent(nullptr);
    if (wrote_) lib_->callNow(Value::object());   // the library drops what still waits when it closes: this waits behind the change
}

bool LibrarySearch::open(const std::string& userData, const std::string& folder, std::vector<std::string> builtin,
                         std::function<bool(const std::string&, std::vector<uint8_t>&)> read, const Bank& factoryBank, const EffectTypes& effects, std::string& err) {
    synp::LibraryConfig c;
    c.userData = userData;
    c.builder = "FSVR";
    c.raw = {"syx", "fs1"};
    c.watch = 0;   // FSVR looks for changes itself, and asks for a refresh
    const auto presets = std::make_shared<const Bank>(factoryBank);
    c.adapters = {std::make_shared<Adapter>(presets, effects)};
    const auto play = [presets](const synp::AnalyserItem& it, int key, int velocity, double seconds, synp::Sound& out) {
        return playNote(*presets, it, key, velocity, seconds, out);
    };
    c.analysers = {synp::characterAnalyser(play, presets->empty() ? "1 no factory" : "1")};   // another when the engine sounds different
    synp::LibrarySource factory, user;
    factory.id = "factory";
    factory.root = "packs";
    factory.files = std::move(builtin);
    factory.read = std::move(read);
    user.id = "user";
    user.path = folder;
    user.writable = true;
    user.ignore = {"Deleted"};
    c.sources = {factory, user};
    inbox_ = std::make_shared<Inbox>();
    lib_ = synp::Library::open(c, err);
    if (!lib_) return false;
    lib_->onEvent([box = inbox_](const Value& e) {
        const Value* name = e.get("event");
        if (!name || (name->str() != "changed" && name->str() != "ready")) return;
        std::lock_guard<std::mutex> g(box->m);
        box->changed = true;
    });
    for (auto& q : queries_) ask(q.first);
    return true;
}

void LibrarySearch::call(Value request, std::function<void(const Value&)> done, bool keep) {
    if (!lib_) {
        if (done) done(Value());
        return;
    }
    wrote_ |= keep || !done;
    lib_->call(std::move(request), [box = inbox_, done = std::move(done)](Value answer) {
        if (!done) return;
        std::lock_guard<std::mutex> g(box->m);
        box->answers.push_back([done, answer = std::move(answer)] { done(answer); });
    });
}

void LibrarySearch::pack(const Bank& bank, std::function<void(const Value&)> done) {
    call(valueOf({{"op", Value::string("packs")}}), [this, at = std::filesystem::u8path(bank.path), name = bank.name, done](const Value& answer) {
        if (const Value* ok = answer.get("ok"))
            for (auto& p : ok->get("packs")->items) {
                const Value* where = p.get("dir") ? p.get("dir") : p.get("file");
                if (where ? std::filesystem::u8path(where->str()) != at : !at.empty() || p.get("title")->str() != name) continue;   // one built in has no place on disk
                return call(valueOf({{"op", Value::string("pack")}, {"pack", *p.get("slug")}, {"cover", Value::boolean(true)}}),
                            [done](const Value& answer) { done(answer.get("ok") ? *answer.get("ok") : Value()); });
            }
        done(Value());
    });
}

void LibrarySearch::ask(const std::string& name, size_t offset) {
    Query& q = queries_[name];
    if (!offset) ++q.asked, q.coming.clear();
    if (q.query.type != Value::Object) {
        news_ = true;
        return;
    }
    const Value request = valueOf({{"op", Value::string("search")}, {"query", q.query}, {"fold", Value::boolean(false)},
                                   {"offset", Value::number((double)offset)}, {"limit", Value::number((double)kPage)}});
    call(request, [this, name, asked = q.asked, offset](const Value& answer) {
        Query& q = queries_[name];
        const Value* ok = answer.get("ok");
        const Value* rows = ok ? ok->get("rows") : nullptr;
        if (!rows || asked != q.asked) return;
        for (auto& row : rows->items) q.coming[row.get("key")->str()] = std::max(1, (int)row.get("mark")->n);
        if (rows->items.size() == kPage) return ask(name, offset + kPage);
        news_ |= q.fresh || q.coming != q.keys;
        q.fresh = false;
        q.keys = std::move(q.coming);
    });
}

void LibrarySearch::find(const std::string& name, Value query) {
    Query& q = queries_[name];
    if (query.type == Value::Object) {
        query.set("entries", Value::boolean(true));
        if (!query.get("junk")) query.set("junk", Value::string("show"));
    }
    q.query = std::move(query);
    q.keys.clear();
    q.fresh = true;
    ask(name);
}

int LibrarySearch::found(const std::string& name, const std::string& key) const {
    const auto q = queries_.find(name);
    if (q == queries_.end()) return 0;
    const auto k = q->second.keys.find(key);
    return k == q->second.keys.end() ? 0 : k->second;
}

void LibrarySearch::change(Value request, const std::string& name, int as) {
    for (auto& key : request.get("keys")->stringList()) {
        if (as) queries_[name].keys[key] = as;
        else queries_[name].keys.erase(key);
    }
    news_ = true;
    call(std::move(request), nullptr);
    ask(name);
}

bool LibrarySearch::poll() {
    if (!lib_) return false;
    bool changed;
    std::vector<std::function<void()>> answers;
    {
        std::lock_guard<std::mutex> g(inbox_->m);
        changed = std::exchange(inbox_->changed, false);
        answers.swap(inbox_->answers);
    }
    for (auto& a : answers) a();
    if (changed) {
        news_ = true;
        ++changes_;
        for (auto& q : queries_) ask(q.first);
    }
    return std::exchange(news_, false);
}

} // namespace fsvr
