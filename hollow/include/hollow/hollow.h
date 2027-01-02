// Hollow: a small plug-in framework whose GUI is a data-driven skin (docs/skin-format.md).
// This header is the whole public API. A product implements pluginInfo() and, if it makes
// sound, createProcessor(); the format layers (CLAP, VST2, DXi, and VST3/AU/standalone through
// clap-wrapper) and the editor do the rest.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace hollow {

// ---- product description ------------------------------------------------------------------

struct Info {
    const char* id;            // reverse-DNS, e.g. "com.example.my-synth"
    const char* name;          // "My Synth"
    const char* vendor;
    const char* url;
    const char* version;       // "1.0.0"
    const char* description;
    bool instrument = true;    // false = audio effect
    int inputs = 0;            // audio input channels (0 or 2)
    int outputs = 2;           // audio output channels
    bool midiIn = true;
    bool midiOut = false;
};

// ---- parameters (the skin's params.json) ---------------------------------------------------

struct ParamDef {
    std::string id, name, unit, format;
    double min = 0, max = 1, def = 0;
    int steps = 0;                        // 0 = continuous, n = n + 1 values
    bool log = false;                     // params.json "taper": "log"
    double skip[2] = {0, 0};              // params.json "skip": [lo, hi], the values strictly between not allowed
    bool host = true;                     // params.json "host": false keeps it off the host's list (still saved)
    std::vector<std::string> labels;
    uint32_t hostId = 0;                  // fnv1a32(id) & 0x7fffffff
};

class Skin;                               // a loaded skin; opaque outside the core

// The product's skin: the copy embedded at build time, or HOLLOW_SKIN_DIR when set.
std::shared_ptr<Skin> loadSkin();
const std::vector<ParamDef>& skinParams(const Skin&);
class State;
// A fresh instance's default MIDI assignments (the skin's learn.defaults); the formats call it once
// after creating the State.
void applyLearnDefaults(State&, const Skin&);

// Parameter values and GUI state of one plug-in instance, shared by the audio thread, the
// host wrapper and the editor. Values are plain (min..max). get/set are lock-free.
class State {
public:
    explicit State(std::vector<ParamDef> defs);
    ~State();
    size_t size() const;
    const ParamDef& def(size_t i) const;
    int indexOfHostId(uint32_t hostId) const;   // -1 if unknown
    int indexOf(const std::string& id) const;   // -1 if unknown
    double get(size_t i) const;
    void set(size_t i, double plain);           // clamps and snaps to steps
    double toNormal(size_t i, double plain) const;
    double fromNormal(size_t i, double normal) const;
    std::string text(size_t i, double plain) const;
    bool parse(size_t i, const std::string& text, double& plain) const;

    // Whole-instance state for the host (param values by id plus the GUI state), and back.
    std::string save() const;
    bool load(const std::string& blob);
    // Counts loads, odd while one is running: a processor that acts on param changes compares it
    // to tell a restored session from an edit.
    unsigned loads() const;

    // GUI state (open pages, toggled widgets, scale) kept here so it outlives the editor.
    std::string ui() const;
    void setUi(const std::string& s);

    // The params hosts see, in params.json order (VST2 index k = hostParam(k)).
    size_t hostCount() const;
    size_t hostParam(size_t k) const;           // State index of the k-th host param
    int hostSlot(size_t i) const;               // host position of State index i, -1 for host: false

    // Text data saved with the instance (editable text, envelope shapes), keyed by the skin. GUI thread.
    std::string data(const std::string& key) const;
    bool hasData(const std::string& key) const;   // true once set, even to ""
    void setData(const std::string& key, const std::string& value);
    // A number that changes whenever the text under key does (0 while it has none), so a reader can tell
    // its copy is current without comparing the text.
    uint64_t dataRevision(const std::string& key) const;

    // MIDI the GUI plays (on-screen keys, wheels): the editor pushes on the GUI thread, the format
    // layer pops on the audio thread and hands each message to Processor::midi at offset 0.
    void pushMidi(const uint8_t* bytes, int size);   // up to 3 bytes
    bool popMidi(uint8_t bytes[3], int& size);

    // What the audio side knows and the GUI shows. The format layer calls midiIn for every incoming
    // MIDI message and addLoad once per block (audio thread); a Processor may call setVoices.
    void midiIn(const uint8_t* bytes, int size);   // key and wheel display, MIDI learn, assigned CCs
    void setLoad(double fraction);                 // time spent in process() / block duration, shown as it is
    void addLoad(double busy, double audio);       // seconds in process() and of audio made: load() is their ratio over half a second
    void setVoices(int voices);
    bool noteHeld(int note) const;                  // from a note on to its note off; a sustain pedal is not followed
    int pitchBend() const;                          // -8192..8191
    int cc(int number) const;                       // last value 0..127, -1 if never received
    unsigned noteOns(int note) const;                // grows with every note on of it, so that one that is off again leaves a trace
    unsigned midiInCount() const;                   // grows with every incoming message
    double load() const;
    int voices() const;                             // -1 if never reported
    bool modified() const;                          // a value changed since the last save or load

    // The output monitor. The format layer reports each block's peak per channel; the GUI takes the
    // highest since it last looked (a meter's "source": "level_l" / "level_r"). A processor may publish
    // up to 256 values 0..1 for a plot's "source": "scope" (a spectrum, a waveform); any thread.
    void peak(float left, float right);
    float takePeak(int channel);
    void setScope(const float* values, int count);
    int scope(float* out, int max) const;           // the count; copies up to max values
    unsigned scopeCount() const;                    // grows with every setScope

    // MIDI learn: the next incoming CC after learn(param) is assigned to that param (saved with the
    // instance); an assigned CC then sets its param's normalized value.
    void learn(int param);                          // -1 stops learning
    int learning() const;
    std::vector<std::pair<int, int>> midiMap() const;   // (cc, param) sorted by cc
    void assign(int cc, int param);                  // param -1 removes the assignment
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ---- sound (optional) -----------------------------------------------------------------------

class Processor {
public:
    virtual ~Processor() = default;
    virtual void prepare(double sampleRate, int maxFrames) { (void)sampleRate; (void)maxFrames; }
    virtual void midi(int frameOffset, const uint8_t* bytes, int size) { (void)frameOffset; (void)bytes; (void)size; }
    // in/out: channel pointers; outputs arrive zeroed, so a hollow product can leave them alone.
    virtual void process(const float* const* in, float* const* out, int frames) { (void)in; (void)out; (void)frames; }

    // The host's transport at the first frame of the block process() renders, set by the format layer just
    // before it: tempo in quarter notes a minute and the song position in quarter notes. valid is false where
    // the host gives neither (DXi, a standalone with no host).
    struct Transport { bool valid = false, playing = false; double tempo = 0, beats = 0; } transport;

    // The host is about to save the instance (main thread): put what State does not hold into its
    // text data now.
    virtual void saving() {}

    // Set by the format layer; call from process() to send MIDI out (needs Info::midiOut).
    std::function<void(int frameOffset, const uint8_t* bytes, int size)> sendMidi;
    // Set by the format layer; any thread. The processor changed params itself (a patch load), so the
    // host re-reads every value; it records none of them as automation.
    std::function<void()> paramsChanged;
};

// ---- envelope models (optional) ---------------------------------------------------------------

// A stage_env widget with "model": "<name>" draws the curve that model returns, on a time axis in seconds.
// `in` holds the widget's "inputs" by name: a param's value or a number.
// During a drag the values are fractional, between a param's steps.
// Called on the GUI thread, many times per mouse move and a few hundred times at a press (where the
// held point can go), so keep it fast. A drag assumes a point moves monotonically with each of its
// params, and that a stage's length follows from its own time and its two levels, not from the stages
// before it.
struct StageCurve {
    std::vector<float> t, v;         // vertices: seconds and level. [0, keyOff) from key on, the rest from key off
    int keyOff = 0;
    std::vector<int> corner;         // per point: the vertex where it is reached, -1 if never
    double lo = 0, hi = 1;           // level range
    bool db = false;                 // levels are in dB
};
using StageModel = std::function<StageCurve(const std::map<std::string, double>& in)>;
void registerStageModel(const std::string& name, StageModel model);

// What one band of an "eq" widget does to n tones, in dB, for a widget with "model": `param` is its gain's, or a
// filter's frequency's. False draws the band's usual shape. Called at every paint and mouse move over the plot.
using EqModel = std::function<bool(const State& state, int param, const double* hz, int n, double* db)>;
void registerEqModel(const std::string& name, EqModel model);

// What the models below answer. One that takes long works on a thread of its own and says Late until it is done, with its
// last answer if that fits the same axes, else with an empty one: the widget draws that and asks again a frame later.
enum class Answer { None, Ready, Late };   // nothing to draw, what was asked, not yet

// What an effect makes of a click, for a "taps" widget ("model" in docs/skin-format.md): the first `ms` milliseconds as
// n points, each the output furthest from zero there, 1 the click itself. out[(2 * from + to) * n + i]: from 0 the click
// in the left input, 1 in the right, 2 in both, to 0 the left output and 1 the right. `type` is the param the widget's
// model names. With n 0 it only says when the last echo comes, in out[0] in ms, for a tap that stands there, and at once.
using ClickModel = std::function<Answer(const State& state, int type, double ms, int n, std::vector<float>& out)>;
void registerClickModel(const std::string& name, ClickModel model);

// What an effect's LFO does to the sound over time, for a "sweep" widget: the first `ms` milliseconds as columns, each
// `rows` levels, 1 the sound as it goes in, from the bottom up: of the delays from lo to hi ms ("delay"; hi comes as 0,
// for the model to set), of the tones from lo to hi Hz ("tone"), or the one row of the whole sound ("level"); or what
// a touch wah does to the tones as a tone at `at` dB goes in for the first half and stops ("touch").
// out[((2 * from + to) * rows + row) * columns + column], from and to as a click model's. The rest is as there, too.
struct SweepView {
    std::string show;
    double ms = 0;
    int columns = 0, rows = 0;
    double lo = 0, hi = 0;
    double at = 0;
};
using SweepModel = std::function<Answer(const State& state, int type, SweepView& view, std::vector<float>& out)>;
void registerSweepModel(const std::string& name, SweepModel model);

// What a drive or a dynamics effect makes of a tone, for a "drive" widget: the levels in dB that come out for those going
// in, and beside them either two periods of the tone at level `at` as it goes in and as it comes out, or how the gain in
// dB follows a step up and then one down, each over a time the model chooses. The rest is as a click model's.
struct DriveView {
    std::vector<double> in;        // asked
    double at = 0;
    bool time = false;             // the gain over time, not the wave
    int n = 0;                     // points for each of its halves
    std::vector<double> out;       // answered
    std::vector<float> wave;       // the one going in, then the one coming out
    double ms[2] = {};
    std::vector<double> gain;      // after the step up, then after the one down
};
using DriveModel = std::function<Answer(const State& state, int type, DriveView& view)>;
void registerDriveModel(const std::string& name, DriveModel model);

// How a reverb dies away, for a "decay" widget: how much of the sound in the octave around each of the hz is still to
// come, in dB below all of it, at n moments over the first `ms` milliseconds: left[tone * n + i]. The rest is as a click
// model's.
using DecayModel = std::function<Answer(const State& state, int type, double ms, int n, const std::vector<double>& hz, std::vector<double>& left)>;
void registerDecayModel(const std::string& name, DecayModel model);

// ---- implemented once per product (plugins/<name>/plugin.cpp) ---------------------------------

const Info& pluginInfo();
std::unique_ptr<Processor> createProcessor(State& state);

// ---- the editor window ------------------------------------------------------------------------

// The keys the editor knows by name. Letters and digits are not here: they travel beside these as the
// physical key's ASCII code, so this stays a list of editing commands and the keys that type nothing.
// KeyMenu is a PC keyboard's context menu key.
enum Key {
    KeyNone, KeyLeft, KeyRight, KeyUp, KeyDown, KeyHome, KeyEnd, KeyBackspace, KeyDelete, KeyEnter, KeyEscape, KeyTab, KeySelectAll,
    KeyPageUp, KeyPageDown, KeyF1, KeyF2, KeyF3, KeyF4, KeyF5, KeyF6, KeyF7, KeyF8, KeyF9, KeyF10, KeyF11, KeyF12, KeyMenu
};

// Opt-in keyboard diagnostics, for working out where a host's keys go: with HOLLOW_KEYLOG set to a file
// path, the keyboard path appends what it sees there. One pointer test when the variable is unset.
void keyLog(const char* fmt, ...);
bool keyLogOn();

// One of the standalone's audio and MIDI settings, for a modal of the skin's: its items and the chosen ones.
struct DeviceList {
    std::vector<std::string> items;
    std::vector<int> on;
};

class Editor {
public:
    // Implemented by the format layer; called on the GUI thread, for host params only.
    struct Host {
        virtual ~Host() = default;
        virtual void beginEdit(size_t param) = 0;
        virtual void edit(size_t param, double plain) = 0;   // value is already in State
        virtual void endEdit(size_t param) = 0;
        virtual bool resize(int width, int height) { (void)width; (void)height; return false; }
        // True in the standalone app, whose audio and MIDI settings a skin's "standalone" action opens.
        virtual bool standalone() const { return false; }
        // The standalone's audio and MIDI setup: six lists, the audio API, output, input, sample rate and
        // buffer size (each one choice) and the MIDI inputs (any of them). False where the host has none.
        virtual bool devices(std::vector<DeviceList>& out) { (void)out; return false; }
        // Picks an item of one of those lists; for the MIDI inputs it opens or closes that one.
        virtual void setDevice(int list, int item) { (void)list; (void)item; }
        // The standalone's own audio and MIDI settings window, where it has one.
        virtual bool showDevices() { return false; }
    };

    Editor(std::shared_ptr<Skin> skin, State& state, Host& host);
    ~Editor();
    bool attach(void* parent);            // HWND on Windows, NSView* on macOS, an X11 Window id on Linux
    void detach();
    int width() const;                    // window size in pixels: root view size * scale
    int height() const;
    double scale() const;                 // one of the skin's "scales", else 1..4; remembered in State::ui()
    void setScale(double s);              // resizes the window and calls Host::resize
    // The display's own factor, which the standalone app passes on (DPI / 96 on Windows): the editor is drawn
    // at the skin scale nearest scale() times it, so the chosen size looks the same on any display.
    void setDisplayScale(double f);
    // A key the host delivered through its plug-in API rather than to the window, for the hosts that keep
    // the keyboard to themselves (REAPER's "send all keyboard input to plugin"). `character` is what the key
    // typed, as the host reported it and so as the layout made it, 0 for a key that types nothing; which key
    // that was is worked out here. True when the editor used it, which is what such a host takes as "mine";
    // false leaves the key to the host.
    bool key(Key k, unsigned character, bool shift, bool ctrl, bool alt);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Offscreen render of a view (tools and tests): RGBA8 straight alpha, row-major.
bool renderView(const Skin& skin, const std::string& view, std::vector<uint8_t>& rgba, int& width, int& height,
                const std::string& stateBlob = {},   // stateBlob: a saved state ("hollow-state 1") to render with
                double scale = 0);                   // one of the skin's "scales" (0: the state's, else 1x)

} // namespace hollow
