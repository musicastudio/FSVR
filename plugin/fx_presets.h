// The Effects page's preset menus: what a type's Preset dropdown and the whole section's list, what each
// choice writes, and the name of the setting the effect has now. A preset is only the raw words of
// the performance's effect bytes, as a hardware editor would send them; nothing here renders.
//
// The lists come from plugin/generated/fs1r_fx_presets.json (tools/make_fx_presets.py): per insertion,
// variation and reverb type the firmware's own values and its presets, grouped where a type has many.
// The user's own, and their whole sections, are kept in FxPresets.json beside the options.
#pragma once
#include <array>
#include <string>
#include <vector>

namespace fsvr {

class FxPresets {
public:
    static constexpr int kBlocks = 3;                  // insertion, variation, reverb, as Block numbers them
    static constexpr int kSection = kBlocks;           // the whole section's menu, where a block number is asked
    static const char* const kBlock[kBlocks + 1];      // "ins", "var", "rev", "section": the params' middle word
    static constexpr int kDryWet = 9;                  // a type's Dry/Wet slot, which the variation and reverb hold at full wet

    // A preset, and what a menu's choice writes: 16 words for a type, one per sectionParams() for a section.
    struct Entry {
        std::string name;
        std::vector<int> values;
        std::string group;             // the submenu it is in, "" for none
    };

    static int blockOf(const std::string& menu);       // its number in kBlock, -1 for anything else

    bool load(const std::string& generated);           // false when the file does not parse
    bool loadUser(const std::string& json);            // FxPresets.json in place of the user's lists, "" for none; false, and they stay, when it does not parse
    std::string userJson() const;

    int types(int block) const { return (int)types_[block].size(); }
    const std::string& typeName(int block, int type) const;
    // A slot a preset writes: a parameter of the type, and not the Dry/Wet of a send effect.
    bool written(int block, int type, int slot) const;

    // A menu's lines, for a dropdown's "itemsData", and what its n-th choice writes. A block's menu is its
    // type's. Save as... and Delete are lines of their own that set the text data fxp.request: "ask:<menu>",
    // "delete:<menu>:<n>".
    std::string menu(int block, int type);
    const Entry* choice(int block, size_t n) const;
    size_t choices(int block) const { return block >= 0 && block <= kSection ? choices_[block].size() : 0; }

    // Which choice of the type's menu has these words: the one last applied, else the first among the firmware's
    // values, the user's and the built-in presets. -1 when none has.
    int find(int block, int type, const std::vector<int>& w, const std::string& applied) const;

    const std::vector<std::string>& sectionParams() const { return sectionParams_; }
    int sectionType(int block) const { return sectionType_[block]; }   // where the block's type is among sectionParams()
    // The i-th section param's block and slot when it is one of a type's sixteen words, else {-1, -1}.
    std::array<int, 2> sectionSlot(size_t i) const { return sectionSlot_[i]; }
    // A section's values, one per sectionParams(), with 0 for those that say nothing: a slot its type has not got, or a
    // send effect's Dry/Wet, which hold whatever the engine left there. Two sections are the same when these are.
    std::vector<int> normal(std::vector<int> v) const;
    // Which of the user's sections these normal() values are: the one last applied, else the first. -1 for none.
    int findSection(const std::vector<int>& v, const std::string& applied) const;

    void addUser(int block, int type, const std::string& name, const std::vector<int>& values);   // a section with block kSection, type 0
    std::string userName(int block, int type, int index);   // the menu's n-th of the user's, "" when there is none
    bool deleteUser(int block, int type, const std::string& name);   // false when there is none

private:
    struct Type {
        std::string name;
        int used = 0;
        Entry init;
        std::vector<Entry> presets;    // the built-in ones, each group's together
        std::vector<Entry> user;
    };
    std::vector<Type> types_[kBlocks];
    std::vector<std::string> sectionParams_;
    std::vector<std::array<int, 2>> sectionSlot_;
    int sectionType_[kBlocks] = {-1, -1, -1};
    std::vector<Entry> userSections_;
    std::vector<Entry> choices_[kBlocks + 1];          // the last menu built, per block and the sections
    std::vector<Entry>* userOf(int block, int type);   // the user's list for a type, or the sections; null for none
};

}  // namespace fsvr
