// What a preset uses, read from its sysex, as synp's tags (synp/spec/format.md, section 5).
#pragma once
#include "patchfiles/patchfiles.h"
#include <array>

namespace fsvr {

// feature: fseq, formant, unvoiced, mono, poly. A performance has what its playing parts use: the voices that came with it, by
// Item::partVoice, else the presets, PrA to PrK one after another.
std::vector<std::string> featuresOf(const Item& it, const std::vector<Item>& voices, const std::vector<Item>& presets);

// The names of the insertion, variation and reverb types, and the tags a performance's three have: insertion:Flanger,
// variation:Chorus, reverb:Hall1. None for anything else.
using EffectTypes = std::array<std::vector<std::string>, 3>;
inline constexpr const char* kEffectTags[3] = {"insertion", "variation", "reverb"};
std::vector<std::string> effectsOf(const Item& it, const EffectTypes& types);

} // namespace fsvr
