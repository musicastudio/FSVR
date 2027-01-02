// The browser's search and its stars, both synp's library's (synp/cpp, spec/library.md): a catalog in SQLite of every
// preset in the library folder and the built-in banks, with its tags, author and notes, and the stars, in
// library-state.json beside it.
#pragma once
#include "patchfiles/patchfiles.h"
#include "preset_features.h"
#include "synp/json.h"
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace synp { class Library; }

namespace fsvr {

inline synp::json::Value valueOf(std::vector<std::pair<std::string, synp::json::Value>> members) {
    synp::json::Value v = synp::json::Value::object();
    v.members = std::move(members);
    return v;
}

std::string failure(const synp::json::Value& answer);   // why a request failed, "" when it did not

class LibrarySearch {
public:
    ~LibrarySearch();   // sends the last change first
    // userData is the folder of the catalog and the stars, folder the user's banks, builtin the plug-in's own files, which read gives,
    // factoryBank the presets, and effects what the effect types are called.
    bool open(const std::string& userData, const std::string& folder, std::vector<std::string> builtin,
              std::function<bool(const std::string&, std::vector<uint8_t>&)> read, const Bank& factoryBank, const EffectTypes& effects, std::string& err);
    // Keeps the presets a query finds (synp's catalog.md, section 3) under a name, junk too; none for a query that is Null.
    void find(const std::string& name, synp::json::Value query);
    int found(const std::string& name, const std::string& key) const;   // 0, else the preset's colour, 1 without one
    // A request that puts its keys among those found under a name, as found() gives them, or at 0 takes them out.
    void change(synp::json::Value request, const std::string& name, int as);
    // Any other request of synp's library (spec/library.md, sections 7 and 8); done gets the answer in a later poll. Closing
    // waits for a change to keep, and for a request without a done.
    void call(synp::json::Value request, std::function<void(const synp::json::Value&)> done, bool keep = false);
    // The request pack's answer, with its cover, for a bank; Null when the library does not list it.
    void pack(const Bank& bank, std::function<void(const synp::json::Value&)> done);
    // Takes in what the library answered since the last poll: true when something else is found, or the library changed.
    bool poll();
    int changes() const { return changes_; }   // how often the library changed

private:
    struct Inbox;
    struct Query {
        synp::json::Value query;
        int asked = 0;       // the last request, the only one whose answer counts
        bool fresh = false;  // not answered yet
        std::map<std::string, int> keys, coming;
    };
    void ask(const std::string& name, size_t offset = 0);
    std::shared_ptr<synp::Library> lib_;
    std::shared_ptr<Inbox> inbox_;
    std::map<std::string, Query> queries_;
    bool wrote_ = false, news_ = false;
    int changes_ = 0;
};

} // namespace fsvr
