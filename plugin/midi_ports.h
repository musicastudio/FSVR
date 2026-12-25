// The computer's MIDI ports, for the link to an FS1R (midi_link.h): the system's own, through RtMidi, or a test's.
// The plug-in opens them itself, in every format, since a host hands a plug-in one MIDI stream with no ports
// in it and many pass no sysex at all.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fsvr {

struct MidiPorts {
    // What an open input hands over, on a thread of its own: a whole message, or a long sysex in pieces.
    using Heard = std::function<void(const uint8_t* bytes, size_t size)>;
    struct In {
        virtual ~In() = default;   // closing it ends the calls
    };
    struct Out {
        virtual ~Out() = default;
        // Returns once the driver has the bytes, which for a sysex may be when they have left: never for the
        // audio thread.
        virtual void send(const uint8_t* bytes, size_t size) = 0;
    };

    virtual ~MidiPorts() = default;
    // The ports there are now, by name. Two of one name get a number, "UM-ONE" and "UM-ONE (2)".
    virtual std::vector<std::string> inputs() = 0;
    virtual std::vector<std::string> outputs() = 0;
    // Null when there is no such port or it does not open (another program has it).
    virtual std::unique_ptr<In> openIn(const std::string& name, Heard heard) = 0;
    virtual std::unique_ptr<Out> openOut(const std::string& name) = 0;
};

// The system's ports; null where the system has no MIDI. A test puts its own here before it makes a processor.
extern std::function<std::unique_ptr<MidiPorts>()> makeMidiPorts;

}  // namespace fsvr
