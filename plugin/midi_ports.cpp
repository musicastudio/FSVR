// The system's MIDI ports through RtMidi: WinMM, CoreMIDI or the ALSA sequencer (plugin/CMakeLists.txt).
#include "midi_ports.h"
#include <RtMidi.h>
#include <algorithm>

namespace fsvr {
namespace {

// RtMidi throws or prints where it has no callback for an error. A port that fails reads as not open, and
// that is all the link needs to know.
void quiet(RtMidiError::Type, const std::string&, void*) {}

std::vector<std::string> names(RtMidi& midi) {
    std::vector<std::string> out;
    for (unsigned i = 0, n = midi.getPortCount(); i < n; ++i) {
        const std::string name = midi.getPortName(i);
        std::string unique = name;
        for (int k = 2; std::find(out.begin(), out.end(), unique) != out.end(); ++k) unique = name + " (" + std::to_string(k) + ")";
        out.push_back(unique);
    }
    return out;
}

bool openNamed(RtMidi& midi, const std::string& name) {
    const std::vector<std::string> all = names(midi);
    const auto it = std::find(all.begin(), all.end(), name);
    if (it == all.end()) return false;
    midi.openPort((unsigned)(it - all.begin()), "FSVR");
    return midi.isPortOpen();
}

struct PortIn final : MidiPorts::In {
    RtMidiIn midi{RtMidi::UNSPECIFIED, "FSVR"};
    MidiPorts::Heard heard;

    bool open(const std::string& name, MidiPorts::Heard h) {
        heard = std::move(h);
        midi.setErrorCallback(quiet);
        midi.ignoreTypes(false, true, true);   // sysex is the point; clock and active sensing say nothing here
        midi.setCallback([](double, std::vector<unsigned char>* m, void* self) {
            if (m && !m->empty()) static_cast<PortIn*>(self)->heard(m->data(), m->size());
        }, this);
        return openNamed(midi, name);
    }
};

struct PortOut final : MidiPorts::Out {
    RtMidiOut midi{RtMidi::UNSPECIFIED, "FSVR"};
    void send(const uint8_t* bytes, size_t size) override { midi.sendMessage(bytes, size); }
};

struct System final : MidiPorts {
    RtMidiIn in{RtMidi::UNSPECIFIED, "FSVR"};     // these two only list the ports
    RtMidiOut out{RtMidi::UNSPECIFIED, "FSVR"};
    System() {
        in.setErrorCallback(quiet);
        out.setErrorCallback(quiet);
    }
    std::vector<std::string> inputs() override { return names(in); }
    std::vector<std::string> outputs() override { return names(out); }

    std::unique_ptr<MidiPorts::In> openIn(const std::string& name, Heard heard) override {
        try {
            auto p = std::make_unique<PortIn>();
            if (p->open(name, std::move(heard))) return p;
        } catch (const RtMidiError&) {}
        return nullptr;
    }
    std::unique_ptr<MidiPorts::Out> openOut(const std::string& name) override {
        try {
            auto p = std::make_unique<PortOut>();
            p->midi.setErrorCallback(quiet);
            if (openNamed(p->midi, name)) return p;
        } catch (const RtMidiError&) {}
        return nullptr;
    }
};

}  // namespace

std::function<std::unique_ptr<MidiPorts>()> makeMidiPorts = []() -> std::unique_ptr<MidiPorts> {
    try {
        return std::make_unique<System>();
    } catch (const RtMidiError&) {   // no sequencer on this machine
        return nullptr;
    }
};

}  // namespace fsvr
