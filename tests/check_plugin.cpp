// check_plugin: the FSVR processor end to end, as a host drives it but without one: its State (the skin's
// params and text data), its worker and its audio, a block at a time. The factory banks, a sysex param
// round trip through a saved session, Import into the bank manager, a pick from a user bank, the
// morph square, Import Audio, program change, panic and the monitor, Save to Bank, .fsvr presets and the
// browser's right-click menus. Exits non-zero on any failure.
//   build/<dir>/Release/check_plugin      (ctest runs it as "plugin")
#include <hollow/hollow.h>
#include "patchfile.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace hollow;
namespace fs = std::filesystem;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("check_plugin: FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++fails; } } while (0)

struct Rig {   // one instance, run a block at a time
    std::shared_ptr<Skin> skin = loadSkin();
    std::unique_ptr<State> st = std::make_unique<State>(skinParams(*skin));
    std::unique_ptr<Processor> proc;
    std::vector<float> l = std::vector<float>(512), r = std::vector<float>(512);
    float peak = 0;
    explicit Rig(bool standalone = false) {   // the format layer tells a standalone's processor so before it starts
        if (standalone) st->setData("live.standalone", "1");
        proc = createProcessor(*st);
        proc->prepare(48000, 512);
    }
    void run(int blocks = 1) {
        float* out[2] = {l.data(), r.data()};
        for (int b = 0; b < blocks; ++b) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            proc->process(nullptr, out, 512);
            for (float v : l) peak = std::max(peak, std::fabs(v));
        }
    }
    template <class F> bool until(F done, int ms = 8000) {   // the worker acts about 30 times a second
        for (auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms); std::chrono::steady_clock::now() < end;) {
            run();
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    int at(const char* id) const { return st->indexOf(id); }
    double get(const char* id) const { return at(id) >= 0 ? st->get((size_t)at(id)) : -1e9; }
    void set(const char* id, double v) { if (at(id) >= 0) st->set((size_t)at(id), v); }
    bool is(const char* id, double v) const { return std::fabs(get(id) - v) < 1e-6; }   // values are snapped to their steps
    void midi(std::initializer_list<uint8_t> b) { proc->midi(0, b.begin(), (int)b.size()); }
    std::string data(const char* key) const { return st->data(key); }
    int lines(const char* key) const { std::string d = st->data(key); return (int)std::count(d.begin(), d.end(), '\n'); }
};

static void writeBytes(const fs::path& p, const std::vector<uint8_t>& b) {
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)b.data(), (std::streamsize)b.size());
}

// One native bulk at ah 00 al onto the end of an image shaped like an FS1R's dump.
static void addBulk(std::vector<uint8_t>& unit, int ah, int al, const std::vector<uint8_t>& d) {
    std::vector<uint8_t> m = {0xF0, 0x43, 0x00, 0x5E, (uint8_t)(d.size() >> 7), (uint8_t)(d.size() & 0x7F), (uint8_t)ah, 0x00, (uint8_t)al};
    m.insert(m.end(), d.begin(), d.end());
    int sum = 0;
    for (size_t i = 4; i < m.size(); ++i) sum += m[i];
    m.push_back((uint8_t)(-sum & 0x7F));
    m.push_back(0xF7);
    unit.insert(unit.end(), m.begin(), m.end());
}

// 1 + the line of a list whose tab-separated field is text, 0 if none.
static int rowOf(const Rig& a, const char* key, const std::string& text, int field = 0) {
    std::string d = a.data(key);
    int n = 1;
    for (size_t p = 0; p < d.size(); ++n) {
        const size_t e = std::min(d.find('\n', p), d.size());
        std::string line = d.substr(p, e - p);
        for (int k = 0; k < field; ++k) line = line.find('\t') == std::string::npos ? std::string() : line.substr(line.find('\t') + 1);
        if (line.substr(0, line.find('\t')) == text) return n;
        p = e + 1;
    }
    return 0;
}

// The fundamental of a held C4 in Hz: the left channel's last 4096 samples after a third of a second,
// from silence, by autocorrelation over 40 Hz to 1.2 kHz.
static double pitchOf(Rig& a) {
    a.set("gui.panic", 1);
    a.run(8);
    a.set("gui.panic", 0);
    a.run(20);
    a.midi({0x90, 60, 100});
    std::vector<float> x;
    for (int b = 0; b < 40; ++b) {
        a.run();
        if (b >= 32) x.insert(x.end(), a.l.begin(), a.l.end());
    }
    a.midi({0x80, 60, 0});
    a.run(4);
    int best = 40;
    double top = -1e30;
    for (int lag = 40; lag < 1200; ++lag) {
        double s = 0;
        for (size_t i = 0; i + (size_t)lag < x.size(); ++i) s += x[i] * x[i + (size_t)lag];
        if (s > top) { top = s; best = lag; }
    }
    return 48000.0 / best;
}

// A DX7 32-voice bank (VMEM): every voice an init voice (op 1 loud), named TEST01..TEST32.
static std::vector<uint8_t> dx7Bank() {
    std::vector<uint8_t> b = {0xF0, 0x43, 0x00, 0x09, 0x20, 0x00};
    for (int v = 0; v < 32; ++v) {
        uint8_t d[128] = {};
        for (int op = 0; op < 6; ++op) {
            uint8_t* p = d + op * 17;
            for (int k = 0; k < 4; ++k) { p[k] = 99; p[4 + k] = k < 3 ? 99 : 0; }
            p[14] = op == 5 ? 99 : 0;   // OP1 (stored last) carries the sound
            p[15] = 1 << 1;             // coarse 1
            p[12] = 7 << 3;             // detune centred
        }
        for (int k = 0; k < 4; ++k) { d[102 + k] = 99; d[106 + k] = 50; }
        d[117] = 24;
        char name[11];
        std::snprintf(name, sizeof name, "TEST%02d    ", v + 1);
        std::memcpy(d + 118, name, 10);
        b.insert(b.end(), d, d + 128);
    }
    int sum = 0;
    for (size_t i = 6; i < b.size(); ++i) sum += b[i];
    b.push_back((uint8_t)(-sum & 0x7F));
    b.push_back(0xF7);
    return b;
}

// A DX7II bank's supplements (AMEM): every slot the default (pitch bend range 2), but slot 2's amp mod sense on OP6.
static std::vector<uint8_t> dx7iiAmem() {
    std::vector<uint8_t> b = {0xF0, 0x43, 0x00, 0x06, 0x08, 0x60};
    for (int v = 0; v < 32; ++v) {
        uint8_t s[35] = {};
        s[5] = 2 << 2;
        if (v == 1) s[1] = 5;
        b.insert(b.end(), s, s + 35);
    }
    int sum = 0;
    for (size_t i = 6; i < b.size(); ++i) sum += b[i];
    b.push_back((uint8_t)(-sum & 0x7F));
    b.push_back(0xF7);
    return b;
}

// One second of a 150 Hz voice-like tone: harmonics shaped by formant bumps at 700 and 1200 Hz, then a
// noise burst, 16-bit mono WAV at 44.1 kHz.
static std::vector<uint8_t> vowelWav() {
    const int sr = 44100, n = sr;
    std::vector<int16_t> s((size_t)n);
    uint32_t noise = 1;
    for (int i = 0; i < n; ++i) {
        double t = (double)i / sr, v = 0;
        if (i < n * 3 / 4) {
            for (int h = 1; h * 150 < 5000; ++h) {
                const double f = h * 150.0;
                const double a = std::exp(-std::pow((f - 700) / 150, 2)) + 0.6 * std::exp(-std::pow((f - 1200) / 200, 2)) + 0.02;
                v += a * std::sin(2 * 3.14159265358979 * f * t);
            }
            v *= 0.25;
        } else {
            noise = noise * 1664525u + 1013904223u;
            v = ((noise >> 9) / double(1 << 23) - 1) * 0.3;
        }
        s[(size_t)i] = (int16_t)std::clamp(v * 32767, -32767.0, 32767.0);
    }
    std::vector<uint8_t> w;
    auto u32 = [&](uint32_t x) { for (int k = 0; k < 4; ++k) w.push_back((uint8_t)(x >> (8 * k))); };
    auto u16 = [&](uint16_t x) { w.push_back((uint8_t)x); w.push_back((uint8_t)(x >> 8)); };
    w.insert(w.end(), {'R', 'I', 'F', 'F'});
    u32(36 + (uint32_t)n * 2);
    w.insert(w.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    u32(16); u16(1); u16(1); u32(sr); u32(sr * 2); u16(2); u16(16);
    w.insert(w.end(), {'d', 'a', 't', 'a'});
    u32((uint32_t)n * 2);
    const uint8_t* p = (const uint8_t*)s.data();
    w.insert(w.end(), p, p + n * 2);
    return w;
}

int main() {
    const fs::path tmp = fs::temp_directory_path() / ("fsvr_check_plugin_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));   // runs side by side
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "Library");
#ifdef _WIN32
    _putenv_s("FSVR_LIBRARY", (tmp / "Library").u8string().c_str());
    _putenv_s("FSVR_LIBRARY_FORMAT", "syx");   // a bank is one .syx here; the library of patch files has its own part below
#else
    setenv("FSVR_LIBRARY", (tmp / "Library").u8string().c_str(), 1);
    setenv("FSVR_LIBRARY_FORMAT", "syx", 1);
#endif

    Rig a;
    CHECK(a.st->size() > 3000, "the skin's params did not load (%zu)", a.st->size());
    CHECK(!a.data("library.dir").empty(), "no library.dir");
    CHECK(!a.data("fsvr.version").empty(), "no fsvr.version for the About box");
    // The CPU readout is busy time over audio time, steady while blocks alternate light and heavy: each block's
    // own ratio, as it was, swung between the two at the GUI's 30 Hz.
    for (int k = 0; k < 64; ++k) a.st->addLoad(k % 2 ? 0.75 / 64 : 0.25 / 64, 1.0 / 64);
    CHECK(a.st->load() == 0.5, "the CPU readout is %g over alternating 25 %% and 75 %% blocks, not 0.5", a.st->load());

    // A fresh instance plays what its LCD names: A001 "Zap !", B021 on part 1, a Sound FX.
    CHECK(a.until([&] { return a.is("part.bank.p1", 3) && a.is("part.program.p1", 21); }), "A001 did not load its part 1 voice B021 (bank %g, program %g)",
          a.get("part.bank.p1"), a.get("part.program.p1"));
    CHECK(a.is("perf.category", 16), "A001's category is %g, not Sound FX (16)", a.get("perf.category"));
    // the worker publishes the voice's name a moment after its bank and number, once the voice's params are in
    CHECK(a.until([&] { const std::string n = a.data("morph.p1.bl"); return !n.empty() && n != "InitEP"; }), "part 1's voice name is \"%s\"",
          a.data("morph.p1.bl").c_str());
    const std::string zapVoice = a.data("morph.p1.bl");

    // A note sounds, the monitor shows its harmonics, and panic silences it: B014 "Full Tines", a piano.
    a.set("perf.program", 141);
    CHECK(a.until([&] { return a.is("perf.category", 1); }), "B014 did not load");
    a.midi({0x90, 60, 100});
    a.run(20);
    CHECK(a.peak > 1e-4f, "the init voice made no sound (peak %g)", a.peak);
    CHECK(a.st->voices() >= 1, "no voice is playing");
    CHECK(a.until([&] { float v[64]; int n = a.st->scope(v, 64); return n == 32 && *std::max_element(v, v + n) > 0; }),
          "the monitor's harmonics never showed");
    // Part 1's operators and output light while it plays, and every level goes back to 0 once it is silenced.
    auto levels = [&] {
        std::vector<double> v;
        for (int p = 1; p <= 4; ++p) {
            const std::string at = "p" + std::to_string(p);
            for (const char* layer : {"v", "u"})
                for (int o = 1; o <= 8; ++o) v.push_back(std::atof(a.data(("live.oplevel." + std::string(layer) + "." + at + "." + std::to_string(o)).c_str()).c_str()));
            v.push_back(std::atof(a.data(("live.partlevel." + at).c_str()).c_str()));
        }
        return v;   // 17 a part: voiced, unvoiced, the part
    };
    CHECK(a.until([&] { auto v = levels(); return *std::max_element(v.begin(), v.begin() + 8) > 0 && v[16] > 0; }), "part 1's levels never showed");
    a.set("gui.panic", 1);
    CHECK(a.until([&] { return a.st->voices() == 0; }), "panic left %d notes", a.st->voices());
    a.set("gui.panic", 0);
    CHECK(a.until([&] { auto v = levels(); return *std::max_element(v.begin(), v.end()) == 0; }), "a level stayed lit after panic");
    CHECK(a.st->save().find("live.oplevel") == std::string::npos, "the levels were saved");

    // Another factory performance: A002 "Shaman" plays B095 on part 1, a Vocal.
    a.set("perf.program", 1);
    CHECK(a.until([&] { return a.is("part.bank.p1", 3) && a.is("part.program.p1", 95) && a.is("perf.category", 19); }),
          "A002 did not load (bank %g, program %g, category %g)", a.get("part.bank.p1"), a.get("part.program.p1"), a.get("perf.category"));
    CHECK(a.until([&] { return a.data("morph.p1.bl") != zapVoice; }), "part 1 still holds %s", zapVoice.c_str());

    // Program change: bank select Preset B (LSB 0x42) then program 6 is B006.
    a.midi({0xB0, 0, 0x3F});
    a.midi({0xB0, 32, 0x42});
    a.midi({0xC0, 5});
    CHECK(a.until([&] { return a.is("perf.program", 133) && a.is("perf.bank", 0); }), "program change reached performance %g", a.get("perf.program"));
    const std::string shaman = a.data("morph.p1.bl");
    CHECK(a.until([&] { return a.data("morph.p1.bl") != shaman; }), "B006 did not load its voices");

    // A param edit reaches the engine and comes back with the session, even saved and reopened at once
    // (saving() finishes what the worker has not reached yet).
    a.set("op.1.v.level.p1", 57);
    a.set("perf.volume", 101);
    a.run(4);
    a.proc->saving();
    const std::string named = a.data("part.voice.p4");
    a.st->setData("part.voice.p4", "");   // as a session saved before the names were published has it
    const std::string blob = a.st->save();
    a.st->setData("part.voice.p4", named);
    // A session that has just come back is not an edit: the format layer tells the host the instance is
    // modified whenever State says so, and a project would then read as changed the moment it opened.
    {
        const std::string whole = a.st->save();
        Rig c;
        c.st->load(whole);
        c.until([] { return false; }, 600);
        if (c.st->modified()) {   // name what moved: the lines of the session that are not as it came
            const std::string now = c.st->save();
            std::string moved;
            for (size_t p = 0; p < now.size();) {
                const size_t e = std::min(now.find('\n', p), now.size());
                const std::string line = now.substr(p, e - p);
                if (whole.find(line + "\n") == std::string::npos && moved.size() < 600) moved += "\n    " + line.substr(0, 160);
                p = e + 1;
            }
            CHECK(false, "the session came back modified:%s", moved.c_str());
        }
    }
    {
        Rig b;
        CHECK(b.until([&] { return b.data("part.voice.p4") == "off"; }), "a fresh instance's part 4 reads \"%s\"", b.data("part.voice.p4").c_str());
        b.st->load(blob);   // part 4 is off in both: the name it published already is the one the session wants
        CHECK(b.is("op.1.v.level.p1", 57) && b.is("perf.volume", 101), "the session's params did not come back (level %g, volume %g)",
              b.get("op.1.v.level.p1"), b.get("perf.volume"));
        b.proc->saving();
        CHECK(b.data("fsvr.engine") == a.data("fsvr.engine"), "the engine did not come back the same");
        CHECK(b.is("perf.program", 133), "the performance number did not come back");
        b.run(20);
        b.proc->saving();
        CHECK(b.data("fsvr.engine") == a.data("fsvr.engine"), "the engine changed after the session came back");
        CHECK(b.until([&] { return b.data("part.voice.p4") == "off"; }), "a session that saved part 4's voice name empty kept it \"%s\"",
              b.data("part.voice.p4").c_str());
    }

    // The built-in banks lead the list, read only, under the factory's: the Bonus Tool Pack's four sets and the Templates.
    const std::string builtins = "Yamaha FS1R (Bonus)\nTemplates\n";
    CHECK(a.data("bank.list") == builtins && a.data("save.bank.list").empty(), "an empty library lists \"%s\", and Save offers \"%s\"",
          a.data("bank.list").c_str(), a.data("save.bank.list").c_str());
    const int nb = 2, bonusVoices = a.lines("voice.user.list");
    CHECK(a.lines("perf.user.list") == 4 * 128 + 7 && bonusVoices == 4 * 128 + 7, "the built-in banks hold %d performances and %d voices",
          a.lines("perf.user.list"), bonusVoices);
    a.set("browse.bank", 1);
    CHECK(a.until([&] { return a.lines("browse.perf.list") == 512; }), "the Bonus bank lists %d performances", a.lines("browse.perf.list"));
    {   // a WX5 performance plays its own set's Int voices, not Best of DX's voice of the same number
        const int wx = rowOf(a, "browse.perf.list", "Wx BadMoog", 1);
        a.set("browse.perf", wx);
        CHECK(wx && a.until([&] { return a.data("perf.user.name") == "Wx BadMoog" && a.data("morph.p1.bl") == "Syn Bass"; }),
              "Wx BadMoog loaded \"%s\" on part 1", a.data("morph.p1.bl").c_str());
        a.st->setData("bank.context", "1\tYamaha FS1R (Bonus)");
        a.run(4);   // the worker describes the row before the request names it
        a.st->setData("live.message", "");
        a.st->setData("bank.request", "delete");
        CHECK(a.until([&] { return a.data("live.message").find("read only") != std::string::npos; }) && a.data("bank.list") == builtins,
              "deleting the Bonus bank said \"%s\"", a.data("live.message").c_str());
        a.st->setData("item.context", "0\tU" + std::to_string(rowOf(a, "perf.user.list", "Wx BadMoog")) + "\tWx BadMoog");
        CHECK(a.until([&] { return a.data("item.name") == "Wx BadMoog" && a.is("item.readonly", 1) && a.data("item.bank") == "Yamaha FS1R (Bonus)"; }),
              "a Bonus preset did not describe itself read only");
    }
    a.set("browse.bank", 2);
    CHECK(a.until([&] { return a.lines("browse.perf.list") == 7; }), "the Templates bank lists %d performances", a.lines("browse.perf.list"));
    a.set("browse.perf", 1);
    CHECK(a.until([&] { return a.data("perf.user.name") == "Init Patch"; }), "the Init Patch template did not load");
    {
        const double hz = pitchOf(a);
        CHECK(hz > 255 && hz < 270, "the Init Patch plays C4 at %.1f Hz", hz);
    }
    // Every template sounds but the two silences, and they are exactly 0.0, on every platform: an operator at output
    // level 0 played -95.6 dB before the chip's cut, and the notes before left the effect section on -1 DAC step.
    for (int row = 1; row <= 7; ++row) {
        static const char* const kNames[7] = {"Init Patch", "Silence", "Silence EG 0", "FM Pair", "Additive", "Formant", "Noise"};
        a.set("browse.perf", row);
        CHECK(a.until([&] { return a.data("perf.user.name") == kNames[row - 1]; }), "template %d did not load as \"%s\"", row, kNames[row - 1]);
        a.set("gui.panic", 1);
        a.run(40);
        a.set("gui.panic", 0);
        a.peak = 0;
        for (int note : {0, 60, 127})
            for (int vel : {1, 127}) {
                a.midi({0x90, (uint8_t)note, (uint8_t)vel});
                a.run(30);
                a.midi({0x80, (uint8_t)note, 0});
                a.run(10);
            }
        if (row == 2 || row == 3) CHECK(a.peak == 0, "the \"%s\" template sounds (peak %g)", kNames[row - 1], a.peak);
        else CHECK(a.peak > 1e-3f, "template \"%s\" is silent (peak %g)", a.data("perf.user.name").c_str(), a.peak);
    }
    a.set("perf.bank", 0);
    a.set("perf.program", 0);
    CHECK(a.until([&] { return a.is("perf.category", 16) && a.data("perf.user.name").empty(); }), "A001 did not load again after the templates");

    // Import SysEx: a DX7 bank becomes a bank of its own, named after the file, and its first voice loads.
    const fs::path syx = tmp / "Test Bank.syx";
    writeBytes(syx, dx7Bank());
    a.st->setData("patch.import", syx.u8string());
    CHECK(a.until([&] { return a.data("bank.list") == builtins + "Test Bank\n"; }), "the bank list is \"%s\"", a.data("bank.list").c_str());
    CHECK(a.lines("voice.user.list") == bonusVoices + 32, "%d user voices, not %d", a.lines("voice.user.list"), bonusVoices + 32);
    CHECK(a.is("browse.bank", nb + 1), "the browser is not on the new bank");
    CHECK(a.until([&] { return a.is("part.bank.p1", 1) && a.is("part.user.p1", 1) && a.data("morph.p1.bl") == "TEST01"; }),
          "the first voice did not load (bank %g, user %g, \"%s\")", a.get("part.bank.p1"), a.get("part.user.p1"), a.data("morph.p1.bl").c_str());
    a.st->setData("patch.import", syx.u8string());
    CHECK(a.until([&] { return a.data("bank.list") == builtins + "Test Bank\nTest Bank 2\n"; }), "a second import did not make \"Test Bank 2\"");
    CHECK(a.lines("voice.user.list") == bonusVoices + 64, "%d user voices, not %d", a.lines("voice.user.list"), bonusVoices + 64);
    CHECK(a.data("live.message").rfind("Imported", 0) == 0, "no import message (\"%s\")", a.data("live.message").c_str());
    CHECK(a.until([&] { return a.data("live.message").empty(); }), "the import message stayed up");

    // A pick from the browsed user bank: its third voice into part 2.
    a.set("browse.bank", nb + 1);
    CHECK(a.until([&] { return a.lines("browse.voice.list") == 32; }), "the browsed bank lists %d voices", a.lines("browse.voice.list"));
    a.set("browse.voice.p2", 3);
    CHECK(a.until([&] { return a.is("part.bank.p2", 1) && a.is("part.user.p2", 3) && a.data("morph.p2.bl") == "TEST03"; }), "the pick did not load TEST03");
    // A pick is the processor's own change, made where the host cannot see it, and still marks the instance
    // modified, so the host saves it with the project.
    a.proc->saving();
    a.st->save();
    a.set("browse.voice.p2", 4);
    CHECK(a.until([&] { return a.data("morph.p2.bl") == "TEST04"; }), "the pick did not load TEST04");
    CHECK(a.st->modified(), "a pick from the browser left the instance unmodified");

    // Rename and Delete on a voice of a 32-voice bank work on its slot: the file keeps its 4104 bytes, the name
    // goes into the slot with the checksum redone, and Delete leaves INIT VOICE there.
    {
        const std::string ui = a.st->ui();
        a.st->setUi("{\"vars\":{\"browse\":\"voice\"}}");
        auto onDisk = [&](int slot, const char* name) {
            std::ifstream f(tmp / "Library" / "Test Bank.syx", std::ios::binary);
            const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), {});
            if (b.size() != 4104) return false;
            int sum = 0;
            for (size_t i = 6; i < 6 + 4096; ++i) sum += b[i];
            return b[6 + 4096] == (uint8_t)(-sum & 0x7F) && std::memcmp(b.data() + 6 + 128 * slot + 118, name, 10) == 0;
        };
        a.st->setData("item.context", "1\tU" + std::to_string(rowOf(a, "voice.user.list", "TEST03")) + "\tTEST03");
        CHECK(a.until([&] { return a.data("item.name") == "TEST03"; }), "the VMEM voice row did not describe itself (\"%s\")", a.data("item.name").c_str());
        a.st->setData("item.new_name", "Revoiced");
        a.st->setData("live.message", "");
        a.st->setData("item.request", "rename");
        CHECK(a.until([&] { return onDisk(2, "Revoiced  "); }), "Rename did not write the name into slot 3 of the VMEM (%s)", a.data("live.message").c_str());
        CHECK(a.until([&] { return rowOf(a, "voice.user.list", "Revoiced") == 3 && rowOf(a, "voice.user.list", "TEST01") == 1; }), "the renamed voice moved in the list");
        a.st->setData("item.context", "1\tU4\tTEST04");
        CHECK(a.until([&] { return a.data("item.name") == "TEST04"; }), "the fourth VMEM voice did not describe itself");
        a.st->setData("item.request", "delete");
        CHECK(a.until([&] { return onDisk(3, "INIT VOICE"); }), "Delete did not leave INIT VOICE in slot 4 of the VMEM (%s)", a.data("live.message").c_str());
        CHECK(a.until([&] { return rowOf(a, "voice.user.list", "INIT VOICE") == 4 && rowOf(a, "voice.user.list", "TEST05") == 5; }), "the bank lost its numbering");
        a.st->setUi(ui);
    }

    // Morph is off until it works: a voice picked with corner A chosen reaches every corner, and moving the
    // square changes nothing.
    // a.set("part.morph_edit.p1", 0);
    // a.run(2);
    // a.set("part.bank.p1", 1);
    // a.set("part.user.p1", 5);
    // CHECK(a.until([&] { return a.data("morph.p1.tl") == "TEST05" && a.data("morph.p1.bl") == "TEST01"; }), "corner A is \"%s\", C \"%s\"",
    //       a.data("morph.p1.tl").c_str(), a.data("morph.p1.bl").c_str());
    // a.proc->saving();
    // const std::string atC = a.data("fsvr.engine");
    // a.set("part.morph_y.p1", 100);   // the top left corner: A
    // a.run(4);
    // a.proc->saving();
    // CHECK(a.data("fsvr.engine") != atC, "moving the morph square did not change the voice");
    // a.st->setData("morph.request.p1", "normalize");
    // CHECK(a.until([&] { return a.data("morph.p1.bl") == "TEST05" && a.data("morph.p1.br") == "TEST05"; }), "Normalize did not copy corner A");
    a.set("part.morph_edit.p1", 0);
    a.run(2);
    a.set("part.bank.p1", 1);
    a.set("part.user.p1", 5);
    CHECK(a.until([&] { return a.data("morph.p1.tl") == "TEST05" && a.data("morph.p1.bl") == "TEST05"; }), "corner A is \"%s\", C \"%s\"",
          a.data("morph.p1.tl").c_str(), a.data("morph.p1.bl").c_str());
    a.proc->saving();
    const std::string still = a.data("fsvr.engine");
    a.set("part.morph_y.p1", 100);
    a.run(4);
    a.proc->saving();
    CHECK(a.data("fsvr.engine") == still, "moving the morph square changed the voice");

    // Import Audio: a vowel at 150 Hz becomes a user Fseq, loaded, its pitch the word for 150 Hz.
    const fs::path wav = tmp / "Vowel.wav";
    writeBytes(wav, vowelWav());
    const std::string shown = a.data("fseq.display");   // the list line comes before the load, the display after it
    a.st->setData("fseq.import_audio", wav.u8string());
    CHECK(a.until([&] { return a.lines("fseq.user.list") == 1 && a.data("fseq.display") != shown && !a.data("fseq.display").empty(); }, 20000),
          "Import Audio made no Fseq (%s)", a.data("live.message").c_str());
    CHECK(a.is("fseq.bank", 0) && a.is("fseq.user", 1), "the new Fseq is not selected");
    const std::string disp = a.data("fseq.display");
    const size_t p = disp.find("\"pitch\":\"");
    if (p != std::string::npos) {
        const int hi = std::stoi(disp.substr(p + 9 + 20, 2), nullptr, 16);   // frame 10, well inside the tone
        CHECK(std::abs(hi - 0x62) <= 1, "the pitch word's high byte is %02x, 150 Hz is 62", hi);
    }

    // The Fseq plays from a note on its part, and the page's playback line follows it.
    a.set("fseq.part", 1);
    a.set("fseq.play_mode", 1);   // Fseq, not Scratch
    a.run(2);
    a.midi({0x90, 60, 100});
    CHECK(a.until([&] { return a.get("fseq.position") > 5; }), "the Fseq playback position stayed at %g (speed %g, delay %g, part %g, mode %g, voices %d)", a.get("fseq.position"), a.get("fseq.speed"), a.get("fseq.delay"), a.get("fseq.part"), a.get("fseq.play_mode"), a.st->voices());
    a.midi({0x80, 60, 0});

    // On MIDI clock it stands while the host is stopped and runs on the clock the transport makes once it plays (#108).
    {
        const double speed = a.get("fseq.speed");
        a.set("fseq.speed", 0.2);   // MIDI 1/1, a frame a clock
        a.proc->transport = {true, false, 120, 0};
        a.run(2);
        a.midi({0x90, 60, 100});
        a.until([] { return false; }, 400);
        const double still = a.get("fseq.position");
        a.until([] { return false; }, 400);
        CHECK(a.get("fseq.position") == still, "an Fseq on MIDI clock ran from %g to %g with the host stopped", still, a.get("fseq.position"));
        a.proc->transport.playing = true;
        CHECK(a.until([&] { a.proc->transport.beats += 512 / 48000.0 * 2; return a.get("fseq.position") > still + 5; }),
              "an Fseq on MIDI clock stayed at %g while the host played (it stood at %g stopped)", a.get("fseq.position"), still);
        a.midi({0x80, 60, 0});
        a.proc->transport = {};
        a.set("fseq.speed", speed);
    }

    // Export writes a hardware-shaped dump.
    a.st->setData("sysex.export", (tmp / "out.syx").u8string());
    CHECK(a.until([&] { return fs::exists(tmp / "out.syx") && fs::file_size(tmp / "out.syx") > 3000; }), "Export SysEx wrote nothing");

    // Save to Bank, as the Save modal asks for it: an edit marks the performance edited, the modal opens
    // on its name, and the save makes a new bank holding it as a user performance.
    auto lineOf = [&](const char* key, const std::string& first) { return rowOf(a, key, first); };   // 1 + the line whose first field is first, 0 if none
    auto request = [&](const char* key, const std::string& v) { a.st->setData("live.message", ""); a.st->setData(key, v); };
    auto settle = [&] { a.until([] { return false; }, 400); };   // a right-click's row reaches the worker before its modal opens
    a.set("perf.program", 1);
    CHECK(a.until([&] { return a.is("perf.category", 19) && a.is("gui.edited", 0); }), "A002 did not load clean");
    a.set("perf.volume", 90);
    CHECK(a.until([&] { return a.is("gui.edited", 1); }), "an edit did not mark the performance edited");
    a.st->setData("save.open", "1");
    CHECK(a.until([&] { return a.data("save.name") == "Shaman"; }), "the Save modal opened on \"%s\"", a.data("save.name").c_str());
    a.set("save.bank", 0);
    a.st->setData("save.bank_name", "Saved");
    a.st->setData("save.name", "My Shaman");
    request("save.request", "1");
    CHECK(a.until([&] { return lineOf("bank.list", "Saved") && a.is("perf.bank", 1) && a.data("perf.user.name") == "My Shaman"; }),
          "Save to a new bank did not make \"Saved\" (%s)", a.data("live.message").c_str());
    CHECK(a.is("gui.edited", 0), "the saved performance still reads as edited");
    const int saved = lineOf("bank.list", "Saved");
    a.set("browse.bank", saved);
    CHECK(a.until([&] { return a.lines("browse.perf.list") == 1; }), "the new bank lists %d performances", a.lines("browse.perf.list"));
    a.set("save.bank", rowOf(a, "save.bank.list", "Saved"));
    request("save.request", "1");   // the same name again replaces it
    CHECK(a.until([&] { return !a.data("live.message").empty(); }) && a.lines("browse.perf.list") == 1, "saving \"My Shaman\" again left %d performances (%s)",
          a.lines("browse.perf.list"), a.data("live.message").c_str());
    a.st->setData("save.name", "Second");
    request("save.request", "1");
    CHECK(a.until([&] { return a.lines("browse.perf.list") == 2; }), "a second name did not add a performance (%s)", a.data("live.message").c_str());

    // A saved preset loads back as it was saved: its performance, its four voices and its Fseq, byte for
    // byte but the name, after another performance in between.
    auto unb64 = [](const std::string& s) {
        static const std::string k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::vector<uint8_t> o;
        uint32_t v = 0;
        int bits = 0;
        for (char c : s) {
            size_t p = k.find(c);
            if (p == std::string::npos) continue;
            v = v << 6 | (uint32_t)p;
            if ((bits += 6) >= 8) o.push_back((uint8_t)(v >> (bits -= 8)));
        }
        return o;
    };
    auto bulks = [](const std::vector<uint8_t>& d) {   // address high and data of each bulk but the system's
        std::vector<std::pair<int, std::vector<uint8_t>>> out;
        for (size_t i = 0; i + 11 < d.size();) {
            size_t j = i + 1;
            while (j < d.size() && d[j] != 0xF7) ++j;
            if (d[i + 6] != 0x00) out.push_back({d[i + 6], std::vector<uint8_t>(d.begin() + (long)i + 9, d.begin() + (long)j - 1)});
            i = j + 1;
        }
        return out;
    };
    auto engine = [&] { a.run(4); a.proc->saving(); return bulks(unb64(a.data("fsvr.engine"))); };
    auto saveAs = [&](int bank, const std::string& name) {
        a.st->setData("save.name", "");
        a.st->setData("save.open", "1");
        CHECK(a.until([&] { return a.data("save.name") == a.data("perf.name"); }), "the Save modal did not open on \"%s\"", a.data("perf.name").c_str());
        a.set("save.bank", bank);
        a.st->setData("save.name", name);
        request("save.request", "1");
        CHECK(a.until([&] { return a.data("perf.user.name") == name && a.is("gui.edited", 0); }), "\"%s\" did not save (%s)", name.c_str(), a.data("live.message").c_str());
    };
    auto sound = [&] {   // a note's RMS in dB over three seconds, long enough to average out the free-running effect LFOs
        a.set("gui.panic", 1);
        a.run(8);
        a.set("gui.panic", 0);
        a.run(40);
        a.midi({0x90, 60, 100});
        double sum = 0;
        int n = 0;
        for (int b = 0; b < 288; ++b) {
            a.run();
            for (float v : a.l) { sum += (double)v * v; ++n; }
        }
        a.midi({0x80, 60, 0});
        return 10 * std::log10(sum / n + 1e-20);
    };
    auto same = [&](const char* what, const std::vector<std::pair<int, std::vector<uint8_t>>>& was, std::vector<std::pair<int, std::vector<uint8_t>>> now) {
        CHECK(was.size() == now.size(), "%s: %zu bulks, then %zu", what, was.size(), now.size());
        for (size_t k = 0; k < std::min(was.size(), now.size()); ++k) {
            if (now[k].first == 0x10 && now[k].second.size() >= 12 && was[k].second.size() >= 12)   // but the name
                std::copy(was[k].second.begin(), was[k].second.begin() + 12, now[k].second.begin());
            size_t diff = 0, first = 0;
            for (size_t b = 0; b < std::min(was[k].second.size(), now[k].second.size()); ++b)
                if (was[k].second[b] != now[k].second[b] && !diff++) first = b;
            CHECK(was[k].first == now[k].first && !diff, "%s: bulk %02x has %zu bytes changed, the first at %zu (%d, was %d)", what, was[k].first, diff, first,
                  diff ? now[k].second[first] : 0, diff ? was[k].second[first] : 0);
        }
    };
    auto sameAfterReload = [&](const char* what, double loud, const std::vector<std::pair<int, std::vector<uint8_t>>>& edited) {
        const double afterSave = sound();
        CHECK(std::fabs(afterSave - loud) < 1.0, "%s: saving changed the sound, %.1f dB from %.1f", what, afterSave, loud);
        const auto was = engine();
        same((std::string(what) + ", saving").c_str(), edited, was);
        const int n = (int)a.get("perf.user");
        const std::string name = a.data("perf.user.name");
        a.set("perf.bank", 0);
        a.set("perf.program", 1);
        CHECK(a.until([&] { return a.data("perf.name") == "Shaman"; }), "%s: A002 did not load in between", what);
        a.set("perf.user", n);
        a.set("perf.bank", 1);
        CHECK(a.until([&] { return a.data("perf.name") == name; }), "%s: it did not load back (\"%s\")", what, a.data("perf.name").c_str());
        const auto now = engine();
        const double again = sound();
        CHECK(std::fabs(again - loud) < 1.0, "%s: a note is %.1f dB after the reload, %.1f dB when saved", what, again, loud);
        CHECK(was.size() == now.size(), "%s: %zu bulks saved, %zu loaded", what, was.size(), now.size());
        for (size_t k = 0; k < std::min(was.size(), now.size()); ++k) {
            size_t diff = 0, first = 0;
            for (size_t b = 0; b < std::min(was[k].second.size(), now[k].second.size()); ++b)
                if (was[k].second[b] != now[k].second[b] && !diff++) first = b;
            CHECK(was[k].first == now[k].first && !diff, "%s: bulk %02x came back with %zu bytes changed, the first at %zu (%d, was %d)", what, was[k].first, diff, first,
                  diff ? now[k].second[first] : 0, diff ? was[k].second[first] : 0);
        }
    };

    // A factory performance, edited in a voice and in the performance, saved into a user bank.
    a.set("perf.bank", 0);
    a.set("perf.program", 12);   // A013 Dirt Vocoder
    CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.is("gui.edited", 0); }), "A013 did not load (\"%s\")", a.data("perf.name").c_str());
    a.set("op.1.v.level.p1", 42);
    a.set("perf.volume", 77);
    a.set("part.note_shift.p2", 30);
    a.run(4);
    const double edited = sound();
    const auto editedBytes = engine();
    saveAs(rowOf(a, "save.bank.list", "Saved"), "Round Trip");
    CHECK(a.until([&] { return a.is("browse.bank", saved) && a.get("browse.perf") == lineOf("browse.perf.list", "U" + std::to_string((int)a.get("perf.user"))); }),
          "the saved preset's row is not the lit one (row %g)", a.get("browse.perf"));
    sameAfterReload("a saved factory performance", edited, editedBytes);

    // A bank shaped like a whole FS1R's dump: a performance at 11 00 05 whose parts play the bank's own internal voices (Int, 51 00 nn), loaded, edited and saved back over itself.
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 12);
        CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.is("gui.edited", 0); }), "A013 did not load again");
        const auto parts = engine();
        std::vector<uint8_t> unit;
        for (auto& b : parts) {
            if (b.first != 0x10) continue;
            std::vector<uint8_t> d = b.second;
            std::memcpy(d.data(), "Int Perf    ", 12);
            for (int p = 0; p < 4; ++p) { d[192 + 52 * p + 1] = 1; d[192 + 52 * p + 2] = (uint8_t)(10 + p); }
            addBulk(unit, 0x11, 5, d);
        }
        for (auto& b : parts)
            if (b.first >= 0x40 && b.first <= 0x43) addBulk(unit, 0x51, 10 + b.first - 0x40, b.second);
        const fs::path unitSyx = tmp / "Unit.syx";
        writeBytes(unitSyx, unit);
        a.st->setData("patch.import", unitSyx.u8string());
        CHECK(a.until([&] { return a.data("perf.name") == "Int Perf" && a.data("perf.user.name") == "Int Perf"; }), "the unit bank's performance did not load (\"%s\")",
              a.data("perf.name").c_str());
        const auto loaded = engine();
        for (size_t k = 0; k < loaded.size() && k < parts.size(); ++k)
            if (loaded[k].first >= 0x40 && loaded[k].first <= 0x43)
                CHECK(loaded[k].second == parts[k].second, "part %d did not load the bank's Int voice", loaded[k].first - 0x40 + 1);
        auto voiceName = [&](int n) {   // line n of the user voice list, its name
            std::string d = a.data("voice.user.list");
            size_t p = 0;
            for (int k = 1; k < n && p < d.size(); ++k) p = d.find('\n', p) + 1;
            return p >= d.size() ? std::string() : d.substr(p, d.find('\t', p) - p);
        };
        CHECK(a.is("part.bank.p1", 1) && voiceName((int)a.get("part.user.p1")) == a.data("morph.p1.bl"), "part 1 plays \"%s\" but shows U%g, \"%s\"",
              a.data("morph.p1.bl").c_str(), a.get("part.user.p1"), voiceName((int)a.get("part.user.p1")).c_str());
        a.set("op.2.v.level.p1", 11);
        a.set("perf.volume", 66);
        a.run(4);
        const double intEdited = sound();
        const auto intBytes = engine();
        saveAs(rowOf(a, "save.bank.list", "Unit"), "Int Perf");
        a.set("browse.bank", lineOf("bank.list", "Unit"));
        CHECK(a.until([&] { return a.lines("browse.perf.list") == 1; }), "saving over \"Int Perf\" left %d performances in its bank", a.lines("browse.perf.list"));
        sameAfterReload("a unit bank's performance saved over itself", intEdited, intBytes);

        // Another bank opens on All: a category left from the factory bank never hides a bank's presets.
        a.set("browse.bank", 0);
        CHECK(a.until([&] { return a.lines("browse.perf.list") == 0; }), "the factory bank did not open");   // the worker has seen the change
        a.set("browse.category", 7);   // Guitar
        a.set("browse.bank", lineOf("bank.list", "Unit"));
        CHECK(a.until([&] { return a.is("browse.category", 0) && a.lines("browse.perf.list") == 1; }), "the bank opened on category %g with %d rows",
              a.get("browse.category"), a.lines("browse.perf.list"));
        // ... and with the browser's filter box empty, for the same reason: text typed for one bank never hides another's.
        a.set("browse.bank", 0);
        CHECK(a.until([&] { return a.lines("browse.perf.list") == 0; }), "the factory bank did not open again");
        a.st->setData("live.browse.filter", "zap");
        a.set("browse.bank", lineOf("bank.list", "Unit"));
        CHECK(a.until([&] { return a.data("live.browse.filter").empty() && a.lines("browse.perf.list") == 1; }), "the bank opened with \"%s\" in the filter box",
              a.data("live.browse.filter").c_str());
    }

    // Export Preset writes a .fsvr, a patch file; importing it loads it and opens the Save modal on its name.
    const fs::path preset = tmp / "Int Perf.fsvr";
    request("fsvr.export", preset.u8string());
    CHECK(a.until([&] { std::ifstream f(preset, std::ios::binary); const std::vector<uint8_t> x((std::istreambuf_iterator<char>(f)), {});
                        fsvr::PatchFile p;
                        return fsvr::readPatchFile(x, p) && p.kind == "performance" && p.name == "Int Perf" && bulks(p.syx).size() >= 5; }), "Export Preset wrote no .fsvr");
    a.st->setData("hollow.modal", "");
    request("patch.import", preset.u8string());
    CHECK(a.until([&] { return a.data("hollow.modal") == "dialog_save" && a.data("save.name") == "Int Perf"; }), "one .fsvr did not open the Save modal (%s)",
          a.data("live.message").c_str());
    a.st->setData("hollow.modal", "");

    // The one Import takes anything, picked or dropped: several .fsvr, a mix, a folder walked through its
    // subfolders. Each becomes one bank named after its folder, its first performance plays, and no Save opens.
    // A file nothing can be read in is named on the status line with the reason.
    {
        auto file = [&](const fs::path& p, const std::vector<uint8_t>& b) { fs::create_directories(p.parent_path(), ec); writeBytes(p, b); };
        std::vector<uint8_t> presetBytes;
        { std::ifstream f(preset, std::ios::binary); presetBytes.assign(std::istreambuf_iterator<char>(f), {}); }
        const std::string junkText = "Not a patch, just words.\n";
        const std::vector<uint8_t> junk(junkText.begin(), junkText.end());
        auto imported = [&](const char* bank, int perfs, int voices) {
            a.set("browse.category", 0);
            return a.until([&] { return lineOf("bank.list", bank) > 0 && a.is("browse.bank", lineOf("bank.list", bank)) && a.lines("browse.perf.list") == perfs &&
                                        a.lines("browse.voice.list") == voices && a.data("perf.user.name") == "Int Perf"; });
        };

        file(tmp / "Presets" / "One.fsvr", presetBytes);
        file(tmp / "Presets" / "Two.fsvr", presetBytes);
        request("patch.import", (tmp / "Presets" / "One.fsvr").u8string() + "\n" + (tmp / "Presets" / "Two.fsvr").u8string());
        CHECK(imported("Presets", 2, 8), "two .fsvr made no bank \"Presets\" of 2 performances (%d, %s)", a.lines("browse.perf.list"), a.data("live.message").c_str());
        CHECK(a.data("hollow.modal").empty(), "two .fsvr opened %s", a.data("hollow.modal").c_str());

        file(tmp / "Mixed" / "One.fsvr", presetBytes);
        file(tmp / "Mixed" / "Bank.syx", dx7Bank());
        file(tmp / "Mixed" / "Junk.txt", junk);
        request("patch.import", (tmp / "Mixed" / "One.fsvr").u8string() + "\n" + (tmp / "Mixed" / "Bank.syx").u8string() + "\n" + (tmp / "Mixed" / "Junk.txt").u8string());
        CHECK(imported("Mixed", 1, 36), "a .fsvr, a .syx and a .txt made no bank \"Mixed\" (%d voices, %s)", a.lines("browse.voice.list"), a.data("live.message").c_str());
        CHECK(a.data("live.message").find("nothing FSVR can read in Junk.txt (not a patch file FSVR knows)") != std::string::npos, "the mixed import said \"%s\"",
              a.data("live.message").c_str());
        CHECK(a.data("hollow.modal").empty(), "a mixed import opened %s", a.data("hollow.modal").c_str());

        file(tmp / "Deep" / "a" / "One.fsvr", presetBytes);
        file(tmp / "Deep" / "a" / "b" / "Bank", dx7Bank());   // no extension
        file(tmp / "Deep" / "Junk.txt", junk);
        file(tmp / "Deep" / "Junk2.txt", junk);
        request("patch.import", (tmp / "Deep").u8string());
        CHECK(imported("Deep", 1, 36), "a folder made no bank \"Deep\" (%d voices, %s)", a.lines("browse.voice.list"), a.data("live.message").c_str());
        CHECK(a.data("live.message").find("nothing FSVR can read in 2 files") != std::string::npos, "the folder's import said \"%s\"", a.data("live.message").c_str());

        // A file that reads as nothing is named even while another file's AMEM waits for a bank, and an AMEM
        // no bank followed is named at the end.
        file(tmp / "Waiting" / "A.syx", dx7iiAmem());
        file(tmp / "Waiting" / "B.txt", junk);
        request("patch.import", (tmp / "Waiting").u8string());
        CHECK(a.until([&] { const std::string m = a.data("live.message");
                            return m.find("FSVR can read in B.txt") != std::string::npos && m.find("A.syx: an AMEM with no voice bank after it") != std::string::npos; }),
              "an AMEM and a junk file said \"%s\"", a.data("live.message").c_str());

        // A DX7II dump of a bank and its performances: they import as FS1R performances, and the first plays its
        // two voices on parts 1 and 2, found by number in the bank (#122).
        {
            std::vector<uint8_t> pmem = {0xF0, 0x43, 0x00, 0x7E, (10 + 32 * 51) >> 7, (10 + 32 * 51) & 0x7F, 'L', 'M', ' ', ' ', '8', '9', '7', '3', 'P', 'M'};
            for (int k = 0; k < 32; ++k) {
                uint8_t r[51] = {};
                r[0] = k == 0 ? 1 : 0;   // dual, then singles
                r[1] = 1;                // voice A: TEST02
                r[2] = 2;                // voice B: TEST03
                r[13] = r[14] = 24;
                r[15] = 50;
                r[16] = 99;
                std::memcpy(r + 31, k == 0 ? "DX7II Dual          " : "DX7II Single        ", 20);
                pmem.insert(pmem.end(), r, r + 51);
            }
            int sum = 0;
            for (size_t i = 6; i < pmem.size(); ++i) sum += pmem[i];
            pmem.push_back((uint8_t)(-sum & 0x7F));
            pmem.push_back(0xF7);
            std::vector<uint8_t> dump = dx7iiAmem(), bank = dx7Bank();
            dump.insert(dump.end(), bank.begin(), bank.end());
            dump.insert(dump.end(), pmem.begin(), pmem.end());
            file(tmp / "DX7II" / "DX7II.syx", dump);
            request("patch.import", (tmp / "DX7II" / "DX7II.syx").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "DX7II") > 0 && a.lines("browse.perf.list") == 32 && a.data("perf.user.name") == "DX7II Dual" &&
                                       a.data("morph.p1.bl") == "TEST02" && a.data("morph.p2.bl") == "TEST03"; }),
                  "a DX7II PMEM did not load its first performance (%d performances, \"%s\", parts \"%s\" \"%s\", %s)", a.lines("browse.perf.list"),
                  a.data("perf.user.name").c_str(), a.data("morph.p1.bl").c_str(), a.data("morph.p2.bl").c_str(), a.data("live.message").c_str());

            const fs::path kept = tmp / "Library" / "DX7II.syx";
            auto onDisk = [&] { std::ifstream f(kept, std::ios::binary); return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {}); };
            auto uOf = [&](const char* list, const std::string& name) {   // the U number of a browsed row
                const int row = rowOf(a, list, name, 1);
                std::string d = a.data(list);
                size_t p = 0;
                for (int k = 1; k < row && p < d.size(); ++k) p = d.find('\n', p) + 1;
                return row ? d.substr(p, d.find('\t', p) - p) : std::string();
            };
            const std::vector<uint8_t> amem = dx7iiAmem();
            const size_t vmemAt = amem.size();

            // Delete on a voice of a bank with supplements takes its AMEM slot back to the default as well, so
            // the slot loads as a plain INIT VOICE.
            const std::string ui = a.st->ui();
            a.st->setUi("{\"vars\":{\"browse\":\"voice\"}}");
            a.st->setData("item.context", "1\t" + uOf("browse.voice.list", "TEST02") + "\tTEST02");
            CHECK(a.until([&] { return a.data("item.name") == "TEST02"; }), "the DX7II bank's voice row did not describe itself");
            request("item.request", "delete");
            CHECK(a.until([&] {
                      const std::vector<uint8_t> b = onDisk();
                      int sum = 0;
                      for (size_t i = 6; i < 6 + 1120 && i < b.size(); ++i) sum += b[i];
                      return b.size() == dump.size() && b[6 + 35 + 1] == 0 && b[6 + 35 + 5] == 8 && b[6 + 1120] == (uint8_t)(-sum & 0x7F) &&
                             std::memcmp(b.data() + vmemAt + 6 + 128 + 118, "INIT VOICE", 10) == 0;
                  }),
                  "deleting a voice left its AMEM slot (%s)", a.data("live.message").c_str());
            a.st->setUi(ui);

            // A performance built from the DX7II's PMEM is not a bulk of its own in the file: Delete, Rename and
            // Edit Attributes leave the file as it is and say so, and Save over it adds an FS1R performance.
            const std::vector<uint8_t> pmemKept = onDisk();
            a.st->setData("item.context", "0\t" + uOf("browse.perf.list", "DX7II Single") + "\tDX7II Single");
            CHECK(a.until([&] { return a.data("item.name") == "DX7II Single"; }), "the DX7II performance row did not describe itself");
            for (const char* r : {"delete", "rename", "attributes"}) {
                a.st->setData("item.new_name", "Other");
                a.set("item.category", 5);
                request("item.request", r);
                CHECK(a.until([&] { return a.data("live.message").find("a DX performance") != std::string::npos; }), "%s on a DX7II performance said \"%s\"", r,
                      a.data("live.message").c_str());
                CHECK(onDisk() == pmemKept, "%s on a DX7II performance changed its file", r);
            }
            saveAs(rowOf(a, "save.bank.list", "DX7II"), "DX7II Dual");
            CHECK(a.until([&] { return onDisk().size() > pmemKept.size(); }), "saving over a DX7II performance added nothing (%s)", a.data("live.message").c_str());
            const std::vector<uint8_t> saved = onDisk();
            CHECK(std::equal(pmemKept.begin(), pmemKept.end(), saved.begin()) && a.until([&] { return a.lines("browse.perf.list") == 33; }),
                  "saving over a DX7II performance did not leave the PMEM and add one (%zu bytes, were %zu; %d performances)", saved.size(), pmemKept.size(),
                  a.lines("browse.perf.list"));

            // A folder of DX files, the supplements, the bank and the performances apart, is kept as the files
            // were, one after the other, so the bank keeps its own bytes and each voice is there once.
            file(tmp / "DXSet" / "1 AMEM.syx", dx7iiAmem());
            file(tmp / "DXSet" / "2 VMEM.syx", dx7Bank());
            file(tmp / "DXSet" / "3 PMEM.syx", pmem);
            request("patch.import", (tmp / "DXSet").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "DXSet") > 0 && a.is("browse.bank", lineOf("bank.list", "DXSet")) && a.lines("browse.perf.list") == 32 &&
                                       a.lines("browse.voice.list") == 32; }),
                  "a folder of DX files made no bank of 32 performances and 32 voices (%d, %d, %s)", a.lines("browse.perf.list"), a.lines("browse.voice.list"),
                  a.data("live.message").c_str());
            std::vector<uint8_t> whole = dx7iiAmem(), vmem = dx7Bank();
            whole.insert(whole.end(), vmem.begin(), vmem.end());
            whole.insert(whole.end(), pmem.begin(), pmem.end());
            std::vector<uint8_t> setBytes;
            { std::ifstream f(tmp / "Library" / "DXSet.syx", std::ios::binary); setBytes.assign(std::istreambuf_iterator<char>(f), {}); }
            CHECK(setBytes == whole, "a folder of DX files was not kept as its files (%zu bytes, not %zu)", setBytes.size(), whole.size());

            // The performances bind whatever order the files come in: a folder whose PMEM sorts first, and a drag
            // that hands the PMEM first, are read and kept with the bank before it, as the TX802 factory set's
            // P.SYX and perf_1-64.syx must be.
            auto boundAndKept = [&](const char* bank) {
                a.set("browse.category", 0);
                const bool bound = a.until([&] { return lineOf("bank.list", bank) > 0 && a.is("browse.bank", lineOf("bank.list", bank)) &&
                                                        a.lines("browse.perf.list") == 32 && a.lines("browse.voice.list") == 32; });
                std::vector<uint8_t> b;
                { std::ifstream f(tmp / "Library" / (std::string(bank) + ".syx"), std::ios::binary); b.assign(std::istreambuf_iterator<char>(f), {}); }
                return bound && b == whole;
            };
            file(tmp / "DXFirst" / "0 PMEM.syx", pmem);
            file(tmp / "DXFirst" / "1 AMEM.syx", dx7iiAmem());
            file(tmp / "DXFirst" / "2 VMEM.syx", dx7Bank());
            request("patch.import", (tmp / "DXFirst").u8string());
            CHECK(boundAndKept("DXFirst"), "a folder whose PMEM sorts first lost its performances (%d, %d, %s)", a.lines("browse.perf.list"),
                  a.lines("browse.voice.list"), a.data("live.message").c_str());
            file(tmp / "DXDrag" / "A.syx", dx7iiAmem());
            file(tmp / "DXDrag" / "B.syx", dx7Bank());
            file(tmp / "DXDrag" / "P.syx", pmem);
            request("patch.import", (tmp / "DXDrag" / "P.syx").u8string() + "\n" + (tmp / "DXDrag" / "A.syx").u8string() + "\n" + (tmp / "DXDrag" / "B.syx").u8string());
            CHECK(boundAndKept("DXDrag"), "a drag handing the PMEM first lost its performances (%d, %d, %s)", a.lines("browse.perf.list"),
                  a.lines("browse.voice.list"), a.data("live.message").c_str());

            // A TX802 performance naming a ROM preset its files lack plays the library's presets, taken from a bank
            // that imported them with its performances, and those banks are kept first in the new bank.
            std::vector<uint8_t> tx = {0xF0, 0x43, 0x00, 0x7E};
            {
                uint8_t r[84] = {};
                r[8] = 0x82;                        // TG1 plays preset A03
                r[24] = 99;
                r[32] = 7 << 3 | 3;                 // no detune, both outputs
                for (int t = 0; t < 8; ++t) { r[t] = (uint8_t)(t << 5); r[48 + t] = 127; r[56 + t] = 24; }
                std::memcpy(r + 64, "TX Preset           ", 20);
                const char* hex = "0123456789ABCDEF";
                std::vector<uint8_t> frame = {'L', 'M', ' ', ' ', '8', '9', '5', '2', 'P', 'M'};
                for (uint8_t b : r) { frame.push_back((uint8_t)hex[b >> 4]); frame.push_back((uint8_t)hex[b & 15]); }
                int sum = 0;
                for (uint8_t b : frame) sum += b;
                tx.push_back(0x01);
                tx.push_back(0x28);
                tx.insert(tx.end(), frame.begin(), frame.end());
                tx.push_back((uint8_t)(-sum & 0x7F));
                tx.push_back(0xF7);
            }
            file(tmp / "TXPresets" / "A.syx", dx7Bank());
            file(tmp / "TXPresets" / "B.syx", dx7Bank());
            file(tmp / "TXPresets" / "P.syx", tx);
            request("patch.import", (tmp / "TXPresets").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "TXPresets") > 0 && a.lines("browse.perf.list") == 1; }), "the TX802 presets with a performance did not import (%s)",
                  a.data("live.message").c_str());
            const std::vector<uint8_t> select = {0xF0, 0x43, 0x10, 0x19, 0x4D, 0x00, 0xF7};
            std::vector<uint8_t> own = select, v = dx7Bank();
            own.insert(own.end(), v.begin(), v.end());
            file(tmp / "TXUnit" / "I.syx", own);
            file(tmp / "TXUnit" / "P.syx", tx);
            request("patch.import", (tmp / "TXUnit").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "TXUnit") > 0 && a.is("browse.bank", lineOf("bank.list", "TXUnit")) && a.lines("browse.perf.list") == 1 &&
                                       a.lines("browse.voice.list") == 96 && a.data("perf.user.name") == "TX Preset" && a.data("morph.p1.bl") == "TEST03"; }),
                  "a TX802 performance did not play the library's presets (%d performances, %d voices, %s)", a.lines("browse.perf.list"), a.lines("browse.voice.list"),
                  a.data("live.message").c_str());
            std::vector<uint8_t> unit, want = v;
            want.insert(want.end(), v.begin(), v.end());
            want.insert(want.end(), own.begin(), own.end());
            want.insert(want.end(), tx.begin(), tx.end());
            { std::ifstream f(tmp / "Library" / "TXUnit.syx", std::ios::binary); unit.assign(std::istreambuf_iterator<char>(f), {}); }
            CHECK(unit == want, "the library's presets were not kept before the TX802 set (%zu bytes, not %zu)", unit.size(), want.size());
        }

        for (int k = 0; k <= 2000; ++k) file(tmp / "Huge" / ("f" + std::to_string(k) + ".syx"), {});
        request("patch.import", (tmp / "Huge").u8string());
        CHECK(a.until([&] { return a.data("live.message").find("More than 2,000 files") != std::string::npos; }), "a folder of 2,001 files said \"%s\"",
              a.data("live.message").c_str());
        CHECK(lineOf("bank.list", "Huge") == 0, "a folder of 2,001 files was imported");

        file(tmp / "Junk.txt", junk);
        request("patch.import", (tmp / "Junk.txt").u8string());
        CHECK(a.until([&] { return a.data("live.message") == "Nothing FSVR can read in Junk.txt: not a patch file FSVR knows"; }), "an unreadable file said \"%s\"",
              a.data("live.message").c_str());
    }

    // The right-click menu on a user performance: Rename, Edit Attributes, Paste Attributes, Delete.
    const std::string second = "0\tU" + std::to_string(lineOf("perf.user.list", "Second")) + "\tSecond";
    a.st->setData("item.context", second);
    CHECK(a.until([&] { return a.data("item.name") == "Second" && a.is("item.readonly", 0); }), "the row did not describe itself (\"%s\")", a.data("item.name").c_str());
    a.st->setData("item.new_name", "Renamed");
    request("item.request", "rename");
    CHECK(a.until([&] { return lineOf("perf.user.list", "Renamed") > 0; }), "Rename did not rename (%s)", a.data("live.message").c_str());
    const std::string renamed = "0\tU" + std::to_string(lineOf("perf.user.list", "Renamed")) + "\tRenamed";
    a.st->setData("item.context", renamed);
    settle();
    a.set("item.category", 5);
    request("item.request", "attributes");
    CHECK(a.until([&] { return a.data("perf.user.list").find("Renamed\tBass") != std::string::npos; }), "Edit Attributes did not set Bass (%s)", a.data("live.message").c_str());
    a.st->setData("item.context", "0\tA001\tZap !");   // a factory row: read only, but its attributes copy
    CHECK(a.until([&] { return a.data("item.name") == "Zap !" && a.is("item.readonly", 1) && a.is("item.category", 16); }), "A001 did not describe itself read only");
    request("item.request", "delete");
    CHECK(a.until([&] { return a.data("live.message").find("read only") != std::string::npos; }), "deleting a factory preset said \"%s\"", a.data("live.message").c_str());
    request("item.request", "copy");
    CHECK(a.until([&] { return a.data("live.message").rfind("Copied", 0) == 0; }), "Copy Attributes said \"%s\"", a.data("live.message").c_str());
    a.st->setData("item.context", renamed);
    CHECK(a.until([&] { return a.data("item.name") == "Renamed"; }), "back on the user row");
    request("item.request", "paste");
    CHECK(a.until([&] { return a.data("perf.user.list").find("Renamed\tSound FX") != std::string::npos; }), "Paste Attributes did not paste Sound FX");
    request("item.request", "delete");
    CHECK(a.until([&] { return !lineOf("perf.user.list", "Renamed") && lineOf("perf.user.list", "My Shaman"); }), "Delete did not delete only \"Renamed\"");

    // The right-click menu on a bank: Rename Bank, then Delete Bank, which keeps its file in Deleted.
    a.st->setData("bank.context", std::to_string(lineOf("bank.list", "Saved")) + "\tSaved");
    settle();
    a.st->setData("bank.new_name", "Kept");
    request("bank.request", "rename");
    CHECK(a.until([&] { return lineOf("bank.list", "Kept") && !lineOf("bank.list", "Saved"); }), "Rename Bank did not rename (%s)", a.data("live.message").c_str());
    a.st->setData("bank.context", "0\tYamaha FS1R");
    settle();
    request("bank.request", "delete");
    CHECK(a.until([&] { return a.data("live.message").find("read only") != std::string::npos; }), "deleting the factory bank said \"%s\"", a.data("live.message").c_str());
    a.st->setData("bank.context", std::to_string(lineOf("bank.list", "Kept")) + "\tKept");
    settle();
    request("bank.request", "delete");
    CHECK(a.until([&] { return !lineOf("bank.list", "Kept"); }) && fs::exists(tmp / "Library" / "Deleted" / "Kept.syx"), "Delete Bank did not move \"Kept\" to Deleted");

    // A performance with no Fseq part, saved while the engine held an Fseq, plays at its own pitch when its copy is picked after a close and reopen. The preset carries that Fseq, and the engine's Fseq loader gives a performance without a part the first one, so the copy once played every part 1 note at the frame's pitch, its sequence running. The bank is shaped like an FS1R's dump again, from B014 "Full Tines" (a piano) in Fseq play mode with the Fseq pitch on part 1 alone, as the performance reported was; the Fseq the engine holds is the factory's 43 "ChuckRtm".
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 141);
        CHECK(a.until([&] { return a.data("perf.name") == "Full Tines" && a.is("gui.edited", 0); }), "B014 did not load (\"%s\")", a.data("perf.name").c_str());
        const std::string vowel = a.data("fseq.display");
        a.set("fseq.bank", 1);
        a.set("fseq.number", 42);
        CHECK(a.until([&] { return a.data("fseq.display") != vowel; }), "the factory Fseq did not load");
        std::vector<uint8_t> unit;
        for (auto& b : engine()) {
            if (b.first >= 0x40 && b.first <= 0x43) addBulk(unit, 0x51, 20 + b.first - 0x40, b.second);
            if (b.first != 0x10) continue;
            std::vector<uint8_t> d = b.second;
            std::memcpy(d.data(), "Tines Int   ", 12);
            d[0x15] = 0;   // Fseq part off
            d[0x21] = 2;   // Fseq play mode
            d[0x23] = 0;   // Fseq pitch
            for (int p = 0; p < 4; ++p) { d[192 + 52 * p + 1] = 1; d[192 + 52 * p + 2] = (uint8_t)(20 + p); d[192 + 52 * p + 4] = p ? 127 : 16; }   // part 1 alone, on the Perf channel
            addBulk(unit, 0x11, 7, d);
        }
        const fs::path unitSyx = tmp / "Unit Two.syx";
        writeBytes(unitSyx, unit);
        a.st->setData("patch.import", unitSyx.u8string());
        CHECK(a.until([&] { return a.data("perf.user.name") == "Tines Int" && a.is("gui.edited", 0); }), "Unit Two's performance did not load (\"%s\")", a.data("perf.name").c_str());
        CHECK(a.is("fseq.part", 0), "Tines Int loaded with Fseq part %g", a.get("fseq.part"));
        const double hz = pitchOf(a);
        CHECK(hz > 200 && hz < 330, "Tines Int plays C4 at %.1f Hz", hz);
        a.set("part.attack.p1", 63);
        a.run(4);
        saveAs(rowOf(a, "save.bank.list", "Unit Two"), "Tines Copy");
        a.proc->saving();
        const std::string session = a.st->save();
        Rig b;
        b.st->load(session);
        b.proc->saving();
        CHECK(b.data("fsvr.engine") == a.data("fsvr.engine"), "the engine did not come back with the session");
        b.set("browse.category", 0);
        b.set("browse.bank", rowOf(b, "bank.list", "Unit Two"));
        CHECK(b.until([&] { return b.lines("browse.perf.list") == 2; }), "the reopened instance lists %d performances in Unit Two", b.lines("browse.perf.list"));
        // The session came back with the saved row lit, so the original first: the copy is then a pick, not
        // the engine the session restored.
        b.set("browse.perf", rowOf(b, "browse.perf.list", "Tines Int", 1));
        CHECK(b.until([&] { return b.data("perf.user.name") == "Tines Int"; }), "the reopened instance did not load \"Tines Int\" (\"%s\")", b.data("perf.name").c_str());
        b.set("browse.perf", rowOf(b, "browse.perf.list", "Tines Copy", 1));
        CHECK(b.until([&] { return b.data("perf.user.name") == "Tines Copy" && b.is("part.attack.p1", 63); }), "the pick did not load \"Tines Copy\" (\"%s\")", b.data("perf.name").c_str());
        CHECK(b.is("fseq.part", 0), "Tines Copy came back with Fseq part %g", b.get("fseq.part"));
        const double back = pitchOf(b);
        CHECK(std::fabs(back - hz) < 0.02 * hz, "Tines Copy plays C4 at %.1f Hz after the reopen, %.1f Hz when saved", back, hz);
        const double step = b.get("fseq.position");   // the worker publishes the Fseq's step every tick
        b.midi({0x90, 60, 100});
        b.until([&] { return b.get("fseq.position") != step; }, 400);
        b.midi({0x80, 60, 0});
        CHECK(b.get("fseq.position") == step, "the Fseq ran on Tines Copy, which has no Fseq part (step %g, was %g)", b.get("fseq.position"), step);
    }

    // A performance bulk from the host with no voices behind it plays the voices its parts name, as the FS1R does from its memory: an editor sends A002's performance alone over A013.
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 1);
        CHECK(a.until([&] { return a.data("perf.name") == "Shaman"; }), "A002 did not load for the bulk");
        std::vector<uint8_t> shamanPerf;
        for (auto& b : engine())
            if (b.first == 0x10) shamanPerf = b.second;
        const std::string shamanVoice = a.data("morph.p1.bl");
        a.set("perf.program", 12);
        CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.data("morph.p1.bl") != shamanVoice; }), "A013 did not load before the bulk");
        std::vector<uint8_t> m;
        addBulk(m, 0x10, 0, shamanPerf);
        a.proc->midi(0, m.data(), (int)m.size());
        CHECK(a.until([&] { return a.data("perf.name") == "Shaman" && a.data("morph.p1.bl") == shamanVoice; }),
              "the host's performance bulk left part 1 on \"%s\", not \"%s\"", a.data("morph.p1.bl").c_str(), shamanVoice.c_str());
    }

    // The Parts page's lamp brings back the voice its part held, edits and all. It once reloaded the factory
    // voice the part's bank and number name, so an edited part came back as the stock voice.
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 4);   // away first: the bulk above left the param on A013 and the engine on A002
        CHECK(a.until([&] { return a.data("perf.name") == "Snow Decay"; }), "A005 did not load before the lamp");
        a.set("perf.program", 12);   // A013 Dirt Vocoder, parts 1 and 2 on
        CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.is("gui.edited", 0); }), "A013 did not load for the lamp (\"%s\", edited %g)",
              a.data("perf.name").c_str(), a.get("gui.edited"));
        a.set("op.1.v.level.p1", 42);
        a.run(4);
        auto voiceOf = [&](int bulk) {
            for (auto& b : engine())
                if (b.first == bulk) return b.second;
            return std::vector<uint8_t>();
        };
        const auto held = voiceOf(0x40);
        CHECK(!held.empty(), "part 1 has no voice bulk");
        a.set("part.on.p1", 0);
        CHECK(a.until([&] { return a.is("part.bank.p1", 0); }), "the lamp did not turn part 1 off");
        a.set("part.on.p1", 1);
        CHECK(a.until([&] { return !a.is("part.bank.p1", 0); }), "the lamp did not turn part 1 back on");
        CHECK(voiceOf(0x40) == held, "part 1 came back with another voice than the one it held");
        CHECK(a.is("op.1.v.level.p1", 42), "part 1's edit did not come back (level %g)", a.get("op.1.v.level.p1"));
    }

    // A controller set on a part byte moves that byte, and the editor with it: A088 Fat Line sends KN1 and the wheel to part 1's cutoff at +16 (Synth::ctrl_write writes the byte), and it once swept the filter with the Cutoff shown standing still.
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 87);
        CHECK(a.until([&] { return a.data("perf.name") == "Fat Line"; }), "A088 did not load (\"%s\")", a.data("perf.name").c_str());
        const double rest = a.get("part.cutoff.p1");
        a.midi({0xB0, 1, 127});
        CHECK(a.until([&] { return a.get("part.cutoff.p1") > rest; }), "the wheel left the Cutoff at %g", a.get("part.cutoff.p1"));
        a.midi({0xB0, 1, 0});
        CHECK(a.until([&] { return a.get("part.cutoff.p1") == rest; }), "the Cutoff did not come back to %g with the wheel (%g)", rest, a.get("part.cutoff.p1"));
    }

    // A bank past 16,384 voices: every row loads. A merged DX7 .syx can hold 40,000, and the browser's row
    // params stopped at 16,384, so every row past it loaded row 16,384.
    {
        std::vector<uint8_t> big;
        for (int k = 0; k < 520; ++k) {
            std::vector<uint8_t> b = dx7Bank();
            for (int v = 0; v < 32; ++v) {
                char name[11];
                std::snprintf(name, sizeof name, "B%03dV%02d   ", k, v + 1);
                std::memcpy(b.data() + 6 + v * 128 + 118, name, 10);
            }
            int sum = 0;
            for (size_t i = 6; i + 2 < b.size(); ++i) sum += b[i];
            b[b.size() - 2] = (uint8_t)(-sum & 0x7F);
            big.insert(big.end(), b.begin(), b.end());
        }
        const fs::path bigSyx = tmp / "Zz Big.syx";
        writeBytes(bigSyx, big);
        a.st->setData("patch.import", bigSyx.u8string());
        CHECK(a.until([&] { return lineOf("bank.list", "Zz Big") > 0; }, 30000), "the big bank did not import (%s)", a.data("live.message").c_str());
        a.set("browse.category", 0);
        a.set("browse.bank", lineOf("bank.list", "Zz Big"));
        CHECK(a.until([&] { return a.lines("browse.voice.list") == 520 * 32; }, 30000), "the big bank lists %d voices", a.lines("browse.voice.list"));
        a.set("browse.voice.p1", 16500);
        CHECK(a.is("browse.voice.p1", 16500), "row 16500 became %g", a.get("browse.voice.p1"));
        CHECK(a.until([&] { return a.data("morph.p1.bl") == "B515V20"; }), "row 16500 loaded \"%s\"", a.data("morph.p1.bl").c_str());
    }

    a.proc.reset();
    // Options: a new instance plays the Init Patch. The standalone's app brings back the state it closed with, as a
    // session, as it starts: Load Last Patch keeps it, and otherwise the Init Patch plays over it. A host's session stays.
    {
        std::string closed;   // a standalone's state as its app saves it at the close
        {
            Rig s(true);
            s.set("perf.program", 4);
            CHECK(s.until([&] { return s.data("perf.name") == "Snow Decay"; }), "A005 did not load in the standalone");
            s.st->setData("opt.request", "init_set");
            CHECK(s.until([&] { return fs::exists(tmp / "Init.fsvr") && s.data("opt.init_name") == "Snow Decay"; }), "Use Current wrote no Init.fsvr");
            s.set("perf.program", 2);
            CHECK(s.until([&] { return s.data("perf.name") == "Nightmare"; }), "A003 did not load in the standalone");
            s.set("master.volume", 100);
            s.proc->saving();
            closed = s.st->save();
        }
        {
            Rig s;
            CHECK(s.until([&] { return s.data("perf.user.name") == "Snow Decay" && s.is("perf.bank", 1); }), "a new instance did not play the Init Patch (\"%s\")",
                  s.data("perf.user.name").c_str());
        }
        {
            Rig s;   // a host that picks a performance as the instance starts gets that one, not the Init Patch
            s.set("perf.program", 2);
            CHECK(s.until([&] { return s.data("perf.name") == "Nightmare" && s.is("perf.bank", 0); }), "a performance the host picked at the start gave way to \"%s\"",
                  s.data("perf.name").c_str());
        }
        {
            Rig s(true);
            s.st->load(closed);
            CHECK(s.until([&] { return s.data("perf.name") == "Snow Decay" && s.data("perf.user.name") == "Snow Decay"; }),
                  "Load Last Patch off, the standalone reopened on \"%s\", not the Init Patch", s.data("perf.name").c_str());
            CHECK(s.is("master.volume", 100), "Master Volume came back as %g in the reopened standalone, not 100", s.get("master.volume"));
        }
        std::string settings = "{\"loadLast\": 1}\n";
        writeBytes(tmp / "Settings.json", std::vector<uint8_t>(settings.begin(), settings.end()));
        {
            Rig s(true);
            CHECK(s.is("opt.load_last", 1), "Settings.json's Load Last Patch did not reach the instance");
            s.st->load(closed);
            s.until([] { return false; }, 400);
            CHECK(s.data("perf.name") == "Nightmare", "Load Last Patch on, the standalone reopened on \"%s\"", s.data("perf.name").c_str());
        }
        // Polyphony (Options > Special) reaches the instance from Settings.json, and the engine then plays past the FS1R's 32 channels: A020 Vox Morph layers two parts, so forty keys are eighty channels at 128 voices.
        settings = "{\"poly\": 3}\n";
        writeBytes(tmp / "Settings.json", std::vector<uint8_t>(settings.begin(), settings.end()));
        {
            Rig s;
            CHECK(s.is("opt.poly", 3), "Settings.json's Polyphony did not reach the instance");
            s.set("perf.program", 19);
            CHECK(s.until([&] { return s.data("perf.name") == "Vox Morph"; }), "A020 did not load for the polyphony check");
            for (int k = 0; k < 40; ++k) s.midi({0x90, (uint8_t)(36 + k), 100});
            s.run(4);
            CHECK(s.st->voices() == 80, "at 128 voices, forty keys of a two-part performance left %d channels playing, not 80", s.st->voices());
        }
        settings = "{\"loadLast\": 1}\n";
        writeBytes(tmp / "Settings.json", std::vector<uint8_t>(settings.begin(), settings.end()));
        {
            Rig s;   // a host's session is the session
            s.st->load(closed);
            s.until([] { return false; }, 400);
            CHECK(s.data("perf.name") == "Nightmare", "a host's session came back as \"%s\"", s.data("perf.name").c_str());
            CHECK(s.is("master.volume", 100), "Master Volume came back as %g in a host's session, not 100", s.get("master.volume"));
        }
    }

    // Master Volume is a level on the output: 64 unity, 24 dB down at 0 and up at 128 (#67). The same note on three
    // fresh instances, so each renders the same samples before its level.
    {
        auto peakAt = [&](double vol) {
            Rig s;
            s.set("master.volume", vol);
            s.run(4);
            s.midi({0x90, 60, 100});
            s.peak = 0;
            s.run(20);
            return (double)s.peak;
        };
        const double down = peakAt(0), unity = peakAt(64), up = peakAt(128);
        CHECK(unity > 0 && std::fabs(20 * std::log10(up / unity) - 24) < 0.01 && std::fabs(20 * std::log10(down / unity) + 24) < 0.01,
              "Master Volume 0 and 128 are %+.2f and %+.2f dB from 64, not -24 and +24", 20 * std::log10(down / unity), 20 * std::log10(up / unity));
    }

    // Ratings (#41): a star clicked in the browser's Rating column ("code<TAB>stars<TAB>count") rates the row's preset, for
    // every instance and the next one, a factory preset by its code and a library one by its U number; 0 takes it off,
    // and the same star twice keeps it.
    {
        auto rated = [](Rig& s, const char* key, const std::string& line) {
            const std::string d = s.data(key);
            return ("\n" + d).find("\n" + line + "\n") != std::string::npos;
        };
        int count = 0;
        auto click = [&](Rig& s, const char* kind, const std::string& code, int stars) {
            s.st->setData(std::string("live.rating.click.") + kind, code + "\t" + std::to_string(stars) + "\t" + std::to_string(++count));
        };
        {
            Rig s;
            click(s, "perf", "A003", 3);
            CHECK(s.until([&] { return rated(s, "live.rating.perf", "A003\t3"); }), "A003 was not rated 3 (\"%s\")", s.data("live.rating.perf").c_str());
            CHECK(fs::exists(tmp / "Ratings.json"), "a rating wrote no Ratings.json");
            click(s, "perf", "A003", 3);   // the same star again keeps it
            s.until([] { return false; }, 300);
            CHECK(rated(s, "live.rating.perf", "A003\t3"), "the same star twice left \"%s\"", s.data("live.rating.perf").c_str());
            click(s, "voice", "U1", 5);
            CHECK(s.until([&] { return rated(s, "live.rating.voice", "U1\t5"); }), "U1 was not rated 5 (\"%s\")", s.data("live.rating.voice").c_str());
        }
        {
            Rig s;   // a new instance has them
            CHECK(s.until([&] { return rated(s, "live.rating.perf", "A003\t3") && rated(s, "live.rating.voice", "U1\t5"); }),
                  "a new instance came up with ratings \"%s\" and \"%s\"", s.data("live.rating.perf").c_str(), s.data("live.rating.voice").c_str());
            click(s, "perf", "A003", 0);
            CHECK(s.until([&] { return s.data("live.rating.perf").empty(); }), "0 left A003 at \"%s\"", s.data("live.rating.perf").c_str());
            click(s, "voice", "U1", 0);
            CHECK(s.until([&] { return s.data("live.rating.voice").empty(); }), "0 left U1 at \"%s\"", s.data("live.rating.voice").c_str());
        }
    }

    // ---- a library of patch files ----------------------------------------------------------------------
    // Everything above keeps a bank as one .syx (FSVR_LIBRARY_FORMAT=syx, set at the top). Without it a new bank
    // is a folder with one .fsvr a patch: a zip of meta.json and patch.syx that loads alone.
    {
        auto env = [](const char* key, const std::string& v) {
#ifdef _WIN32
            _putenv_s(key, v.c_str());
#else
            setenv(key, v.c_str(), 1);
#endif
        };
        const fs::path lib = tmp / "Files";
        fs::create_directories(lib);
        env("FSVR_LIBRARY_FORMAT", "");
        env("FSVR_LIBRARY", lib.u8string());
        {
            Rig f;
            const auto npos = std::string::npos;
            auto row = [&](const char* key, const std::string& first) { return rowOf(f, key, first); };
            auto ask = [&](const char* key, const std::string& v) { f.st->setData("live.message", ""); f.st->setData(key, v); };
            auto pause = [&](int ms = 400) { f.until([] { return false; }, ms); };
            auto file = [&](const fs::path& p, const std::vector<uint8_t>& b) { fs::create_directories(p.parent_path(), ec); writeBytes(p, b); };
            auto patchFile = [&](const fs::path& p, fsvr::PatchFile& out) {
                std::ifstream in(p, std::ios::binary);
                const std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), {});
                return fsvr::readPatchFile(b, out);
            };
            auto engineOf = [&](Rig& r) { r.run(4); r.proc->saving(); return bulks(unb64(r.data("fsvr.engine"))); };
            auto context = [&](const std::string& name, const char* lead = "0") {   // a right-click on the performance's row
                f.st->setData("item.context", std::string(lead) + "\tU" + std::to_string(row("perf.user.list", name)) + "\t" + name);
                CHECK(f.until([&] { return f.data("item.name") == name; }), "the row of \"%s\" did not describe itself (\"%s\")", name.c_str(), f.data("item.name").c_str());
                pause();
            };
            CHECK(f.until([&] { return !f.data("perf.name").empty() && f.is("gui.edited", 0); }), "the instance did not start");
            pause();

            // A dump shaped like an FS1R's: two performances whose parts name the bank's Int voices by number, the
            // second playing two of the first's, and a voice neither plays.
            const auto init = engineOf(f);
            std::vector<uint8_t> unit;
            std::vector<std::vector<uint8_t>> voice;
            for (auto& b : init)
                if (b.first >= 0x40 && b.first <= 0x43) {
                    std::vector<uint8_t> d = b.second;
                    const std::string n = std::string("Voice ") + char('A' + voice.size()) + "   ";
                    std::memcpy(d.data(), n.data(), 10);
                    voice.push_back(d);
                }
            CHECK(voice.size() == 4, "the engine dumped %zu voices", voice.size());
            for (auto& b : init)
                if (b.first == 0x10)
                    for (int k = 0; k < 2; ++k) {
                        std::vector<uint8_t> d = b.second;
                        std::memcpy(d.data(), k ? "Other Perf  " : "Solo Perf   ", 12);
                        for (int p = 0; p < 4; ++p) { d[192 + 52 * p + 1] = 1; d[192 + 52 * p + 2] = (uint8_t)(10 + (k ? p % 2 : p)); }
                        addBulk(unit, 0x11, 5 + k, d);
                    }
            for (size_t p = 0; p < voice.size(); ++p) addBulk(unit, 0x51, 10 + (int)p, voice[p]);
            std::vector<uint8_t> loose = voice[0];
            std::memcpy(loose.data(), "Loose     ", 10);
            addBulk(unit, 0x51, 20, loose);
            writeBytes(tmp / "Unit2.syx", unit);

            ask("patch.import", (tmp / "Unit2.syx").u8string());
            CHECK(f.until([&] { return f.data("perf.name") == "Solo Perf" && row("bank.list", "Unit2") > 0; }), "the dump did not import as a bank (%s)", f.data("live.message").c_str());
            const fs::path bank = lib / "Unit2";
            CHECK(fs::is_directory(bank) && !fs::exists(lib / "Unit2.syx"), "the bank is not a folder");
            CHECK(fs::exists(bank / "001 Solo Perf.fsvr") && fs::exists(bank / "002 Other Perf.fsvr") && fs::exists(bank / "V001 Loose.fsvr") && fs::exists(bank / "bank.json"),
                  "the folder does not hold a file a patch, and bank.json");
            CHECK(f.data("live.bank.kind").find("Unit2\t1\n") != npos, "the bank's row is not a folder's (%s)", f.data("live.bank.kind").c_str());
            CHECK(f.data("live.message").find("3 patch files") != npos, "the import said \"%s\"", f.data("live.message").c_str());

            // A performance's file holds the performance and its four voices, sent to the parts they play on:
            // nothing in it names another file.
            fsvr::PatchFile solo;
            CHECK(patchFile(bank / "001 Solo Perf.fsvr", solo) && solo.kind == "performance" && solo.name == "Solo Perf" && solo.meta.source == "Unit2.syx" &&
                  solo.meta.imported.size() == 10, "the file does not say what it is (%s, %s, from %s on %s)", solo.kind.c_str(), solo.name.c_str(), solo.meta.source.c_str(),
                  solo.meta.imported.c_str());
            const auto inFile = bulks(solo.syx);
            CHECK(inFile.size() == 5 && inFile[0].first == 0x10, "the file holds %zu bulks", inFile.size());
            for (size_t p = 0; p < 4 && p + 1 < inFile.size(); ++p)
                CHECK(inFile[p + 1].first == 0x40 + (int)p && inFile[p + 1].second == voice[p], "part %zu's voice is not in the file", p + 1);
            // And it plays them: the engine holds the dump's Int voices.
            for (auto& b : engineOf(f))
                if (b.first >= 0x40 && b.first <= 0x43) CHECK(b.second == voice[(size_t)(b.first - 0x40)], "part %d does not play its file's voice", b.first - 0x40 + 1);
            // The bank lists what its files hold, a voice two performances took along once.
            CHECK(f.until([&] { return f.lines("browse.perf.list") == 2 && f.lines("browse.voice.list") == 5; }), "the bank lists %d performances and %d voices",
                  f.lines("browse.perf.list"), f.lines("browse.voice.list"));

            // Rename: the file takes the new name after its number, and keeps what it said about the patch.
            context("Solo Perf");
            CHECK(f.is("item.file", 1) && f.is("item.readonly", 0), "the row is not a patch file's");
            f.st->setData("item.new_name", "Renamed");
            ask("item.request", "rename");
            CHECK(f.until([&] { return row("perf.user.list", "Renamed") > 0; }) && fs::exists(bank / "001 Renamed.fsvr") && !fs::exists(bank / "001 Solo Perf.fsvr"),
                  "Rename did not rename the file (%s)", f.data("live.message").c_str());

            // Edit Attributes: tags, author and description go into the file, and the row shows the tags.
            const std::vector<std::string> tags = {"Live", "Bass"};
            context("Renamed");
            f.st->setData("item.tags", "Live, Bass ,Live");
            f.st->setData("item.author", "A Tester");
            f.st->setData("item.description", "Hold a chord");
            ask("item.request", "attributes");
            CHECK(f.until([&] { return f.data("browse.perf.list").find("\tLive, Bass\n") != npos; }), "the row does not show the tags (%s)", f.data("live.message").c_str());
            fsvr::PatchFile tagged;
            CHECK(patchFile(bank / "001 Renamed.fsvr", tagged) && tagged.name == "Renamed" && tagged.meta.tags == tags && tagged.meta.author == "A Tester" &&
                  tagged.meta.description == "Hold a chord" && tagged.meta.source == "Unit2.syx", "the file does not hold what Edit Attributes set");

            // What a later version adds to a patch file survives an edit by this one: a member of meta.json it
            // does not know, another file in the zip.
            tagged.members.push_back({"colour", "\"teal\""});
            tagged.others.push_back({"notes/readme.txt", {'h', 'i'}});
            writeBytes(bank / "001 Renamed.fsvr", fsvr::writePatchFile(tagged));
            pause(1500);   // the library looks at its folder about once a second
            context("Renamed", "1");
            f.set("item.category", 5);
            ask("item.request", "attributes");
            CHECK(f.until([&] { return f.data("perf.user.list").find("Renamed\tBass") != npos; }), "Edit Attributes did not set Bass (%s)", f.data("live.message").c_str());
            fsvr::PatchFile kept;
            CHECK(patchFile(bank / "001 Renamed.fsvr", kept) && kept.category == "Bass" && kept.meta.tags == tags && kept.members.size() == 1 && kept.members[0].first == "colour" &&
                  kept.others.size() == 1 && kept.others[0].name == "notes/readme.txt", "an edit lost what the file held beside the patch (%zu members, %zu files)",
                  kept.members.size(), kept.others.size());

            // Save to Bank: over a patch of that name its file is written again and keeps its tags; a new name is a new file.
            auto saveAs = [&](const std::string& name) {
                f.st->setData("save.name", "");
                f.st->setData("save.open", "1");
                CHECK(f.until([&] { return f.data("save.name") == f.data("perf.name"); }), "the Save modal did not open on \"%s\"", f.data("perf.name").c_str());
                f.set("save.bank", rowOf(f, "save.bank.list", "Unit2"));
                f.st->setData("save.name", name);
                ask("save.request", "1");
                CHECK(f.until([&] { return f.data("perf.user.name") == name && f.data("live.message").rfind("Saved", 0) == 0; }), "\"%s\" did not save (%s)", name.c_str(),
                      f.data("live.message").c_str());
            };
            f.set("perf.volume", 71);
            saveAs("Renamed");
            fsvr::PatchFile saved;
            CHECK(patchFile(bank / "001 Renamed.fsvr", saved) && saved.meta.tags == tags && saved.members.size() == 1 && saved.syx != kept.syx, "saving over a patch lost what its file said");
            saveAs("Fresh");
            CHECK(fs::exists(bank / "Fresh.fsvr") && f.lines("browse.perf.list") == 3, "a new name did not save as a new file (%d performances)", f.lines("browse.perf.list"));

            // Delete: the file goes to the library's Deleted folder.
            context("Other Perf");
            ask("item.request", "delete");
            CHECK(f.until([&] { return !row("perf.user.list", "Other Perf"); }) && !fs::exists(bank / "002 Other Perf.fsvr") && fs::exists(lib / "Deleted" / "002 Other Perf.fsvr"),
                  "Delete did not move the file to Deleted (%s)", f.data("live.message").c_str());

            // A folder of bank files comes in as a folder of banks, under the folders they were in, and its row
            // shows what is in all of them. A file nothing reads in is named.
            file(tmp / "Carts" / "A.syx", dx7Bank());
            file(tmp / "Carts" / "More" / "B.syx", dx7Bank());
            file(tmp / "Carts" / "notes.txt", {'h', 'i', '\n'});
            ask("patch.import", (tmp / "Carts").u8string());
            CHECK(f.until([&] { return row("bank.list", "Carts") > 0 && row("bank.list", "  A") > 0 && row("bank.list", "  More") > 0 && row("bank.list", "    B") > 0; }),
                  "the folder did not come in as a tree (%s)", f.data("live.message").c_str());
            CHECK(f.until([&] { return f.is("browse.bank", row("bank.list", "Carts")) && f.lines("browse.perf.list") == 64 && f.lines("browse.voice.list") == 32; }),
                  "the folder's row shows %d performances and %d voices", f.lines("browse.perf.list"), f.lines("browse.voice.list"));
            CHECK(f.data("live.message").find("64 patch files in 2 banks") != npos && f.data("live.message").find("nothing FSVR can read in notes.txt") != npos,
                  "the import said \"%s\"", f.data("live.message").c_str());
            fsvr::PatchFile dx;
            CHECK(patchFile(lib / "Carts" / "A" / "001 TEST01.fsvr", dx) && dx.kind == "voice" && dx.meta.tags == std::vector<std::string>{"DX7"} && dx.meta.source == "A.syx" &&
                  dx.syx.size() == 163 && dx.syx[3] == 0x00, "a DX voice's file is not its VCED (%s, %zu bytes)", dx.kind.c_str(), dx.syx.size());
            CHECK(f.data("browse.perf.list").find("\tDX7\n") != npos, "the rows do not show the DX7 tag");
            f.set("browse.bank", row("bank.list", "    B"));
            CHECK(f.until([&] { return f.lines("browse.perf.list") == 32; }), "one bank of the folder shows %d performances", f.lines("browse.perf.list"));

            // A .syx put into the library by hand is a bank as it always was, and Convert makes a folder of it.
            writeBytes(lib / "Old.syx", dx7Bank());
            CHECK(f.until([&] { return f.data("live.bank.kind").find("Old\t2\n") != npos; }, 4000), "a .syx in the library is not a bank (%s)", f.data("live.bank.kind").c_str());
            f.st->setData("bank.context", std::to_string(row("bank.list", "Old")) + "\tOld\tOld");
            pause();
            ask("bank.request", "convert");
            CHECK(f.until([&] { return f.data("live.bank.kind").find("Old\t1\n") != npos; }) && fs::is_directory(lib / "Old") && fs::exists(lib / "Old" / "032 TEST32.fsvr") &&
                  fs::exists(lib / "Deleted" / "Old.syx") && !fs::exists(lib / "Old.syx"), "Convert did not make a folder of the .syx (%s)", f.data("live.message").c_str());

            // A folder renames and deletes as a bank does, with the folders in it.
            f.st->setData("bank.context", std::to_string(row("bank.list", "Carts")) + "\tCarts\tCarts");
            pause();
            f.st->setData("bank.new_name", "Carts 82");
            ask("bank.request", "rename");
            CHECK(f.until([&] { return row("bank.list", "Carts 82") > 0 && !row("bank.list", "Carts"); }) && fs::exists(lib / "Carts 82" / "More" / "B" / "001 TEST01.fsvr"),
                  "Rename Bank did not rename the folder (%s)", f.data("live.message").c_str());
            f.st->setData("bank.context", std::to_string(row("bank.list", "Carts 82")) + "\tCarts 82\tCarts 82");
            pause();
            ask("bank.request", "delete");
            CHECK(f.until([&] { return !row("bank.list", "Carts 82") && !row("bank.list", "    B"); }) && fs::is_directory(lib / "Deleted" / "Carts 82" / "More" / "B"),
                  "Delete Bank did not move the folder to Deleted (%s)", f.data("live.message").c_str());

            // A version 1 .fsvr, XML with the sysex in base64, still plays and opens Save on its name.
            auto b64 = [](const std::vector<uint8_t>& d) {
                static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                std::string o;
                for (size_t i = 0; i < d.size(); i += 3) {
                    const uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < d.size() ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
                    o += t[v >> 18 & 63];
                    o += t[v >> 12 & 63];
                    o += i + 1 < d.size() ? t[v >> 6 & 63] : '=';
                    o += i + 2 < d.size() ? t[v & 63] : '=';
                }
                return o;
            };
            const std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<fsvr version=\"1\" type=\"performance\">\n  <name>Old Format</name>\n  <category>Bass</category>\n"
                                    "  <sysex encoding=\"base64\">" + b64(saved.syx) + "</sysex>\n</fsvr>\n";
            writeBytes(tmp / "Old Format.fsvr", std::vector<uint8_t>(xml.begin(), xml.end()));
            f.st->setData("hollow.modal", "");
            ask("patch.import", (tmp / "Old Format.fsvr").u8string());
            CHECK(f.until([&] { return f.data("hollow.modal") == "dialog_save" && f.data("save.name") == "Old Format"; }), "a version 1 .fsvr did not open the Save modal (%s)",
                  f.data("live.message").c_str());
            f.st->setData("hollow.modal", "");

            // Another instance reads the same folders.
            Rig g;
            CHECK(rowOf(g, "bank.list", "Unit2") > 0 && rowOf(g, "bank.list", "Old") > 0 && g.lines("perf.user.list") == f.lines("perf.user.list"),
                  "a second instance lists %d performances, the first %d", g.lines("perf.user.list"), f.lines("perf.user.list"));
        }
        env("FSVR_LIBRARY_FORMAT", "syx");
        env("FSVR_LIBRARY", (tmp / "Library").u8string());
    }

    // A library the instance cannot read says so on the status line, rather than every bank just vanishing:
    // macOS refuses ~/Documents to an app it has no grant for, and the import then wrote a file nobody saw.
    {
        const fs::path notFolder = tmp / "Not a folder";
        writeBytes(notFolder, {0});
        auto library = [](const fs::path& p) {
#ifdef _WIN32
            _putenv_s("FSVR_LIBRARY", p.u8string().c_str());
#else
            setenv("FSVR_LIBRARY", p.u8string().c_str(), 1);
#endif
        };
        library(notFolder);
        {
            Rig s;
            CHECK(s.data("live.message").rfind("Cannot read", 0) == 0, "an unreadable library said \"%s\"", s.data("live.message").c_str());
        }
        library(tmp / "Library");
    }

    fs::remove_all(tmp, ec);
    if (!fails) std::printf("check_plugin: factory banks, sessions, Import (files, several, a folder), the bank browser, morph (off), Import Audio, program change, panic, the monitor, Save to Bank, .fsvr presets, the right-click menus, a preset's Fseq after a reopen, a host's performance bulk, the part lamp, the Init and last patches, ratings, and an unreadable library all pass\n");
    return fails ? 1 : 0;
}
