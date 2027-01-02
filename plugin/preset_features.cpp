#include "preset_features.h"
#include <set>

namespace fsvr {

std::vector<std::string> featuresOf(const Item& it, const std::vector<Item>& voices, const std::vector<Item>& presets) {
    std::set<std::string> uses;
    auto voice = [&](const Item& v, bool fseq) {   // the Data List's: 112 common bytes, then 62 for each operator
        if (!v.address) return;                    // a DX voice has none of these
        const uint8_t* d = v.data();
        if (fseq && (d[40] | d[41] | d[42] | d[43])) uses.insert("feature:fseq");   // the operators that follow the Fseq
        for (const uint8_t* op = d + 112; op < d + 608; op += 62) {
            const bool noise = op[46] > 0, frmt = op[22] > 0 && (op[4] & 7) == 7;   // the levels, and the voiced form
            if (noise) uses.insert("feature:unvoiced");
            if (noise || frmt) uses.insert("feature:formant");
        }
    };
    if (it.address == 0x10 || it.address == 0x11) {
        const uint8_t* d = it.data();
        for (int p = 0; p < 4; ++p) {
            const uint8_t* part = d + 192 + 52 * p;
            const size_t bank = part[1], preset = (bank - 2) * 128 + part[2];
            if (!bank || part[4] == 127) continue;   // off, or receiving on no channel
            uses.insert(part[5] ? "feature:poly" : "feature:mono");
            const bool fseq = d[21] == p + 1;
            if (it.partVoice[p] >= 0) voice(voices[(size_t)it.partVoice[p]], fseq);
            else if (bank >= 2 && preset < presets.size()) voice(presets[preset], fseq);
        }
    } else if (it.address >= 0x40 && it.address < 0x60) {
        voice(it, true);
    }
    return {uses.begin(), uses.end()};
}

std::vector<std::string> effectsOf(const Item& it, const EffectTypes& types) {
    static constexpr int kType[3] = {175, 171, 168};   // the Data List's 10 01 2F, 2B and 28
    std::vector<std::string> out;
    if (it.address != 0x10 && it.address != 0x11) return out;
    for (int b = 0; b < 3; ++b)
        if (const size_t type = it.data()[kType[b]]; type < types[b].size()) out.push_back(std::string(kEffectTags[b]) + ":" + types[b][type]);
    return out;
}

} // namespace fsvr
