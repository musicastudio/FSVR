// check_plugin: the FSVR processor end to end, as a host drives it but without one: its State (the skin's
// params and text data), its worker and its audio, a block at a time. The factory banks, a sysex param
// round trip through a saved session, Import into the bank manager, a pick from a user bank, the
// morph square, Import Audio, program change, panic and the monitor, Save to Bank, .synp and .fsvr presets, the
// browser's right-click menus and the link to a real FS1R. Exits non-zero on any failure.
//   build/<dir>/Release/check_plugin      (ctest runs it as "plugin")
#include <hollow/hollow.h>
#include "fsvr.h"
#include "midi_ports.h"
#include "patchfile.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <sstream>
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

// The link's check has no cable. These ports are wires to an FS1R made of FSVR's own engine, its MIDI IN on one
// output and its MIDI OUT on one input, an interface each, which hands a long sysex over a kilobyte at a time
// as WinMM does.
struct Studio {
    std::vector<std::string> outs = {"Keyboard", "Interface 1", "Interface 2", "Interface 3"}, ins = {"Keyboard", "Interface 1", "Interface 2"};
    std::string unitIn = "Interface 2", unitOut = "Interface 1";
    std::string busy;                          // a port another program has
    fsvr::Device unit;
    std::mutex lock;
    std::map<std::string, fsvr::MidiPorts::Heard> open;   // the inputs open now
    int outsOpen = 0;
    std::vector<std::vector<uint8_t>> got;     // what reached the unit's MIDI IN
    int strays = 0;                            // what went to another output and was not a search's question
    bool loading = false;                      // an Fseq was picked, and the unit loads it in its own time
    std::chrono::steady_clock::time_point picked;
    bool viaHost = false;                      // the unit's MIDI OUT is on a port only the host has open
    std::vector<std::vector<uint8_t>> host;    // what it sent there, for the check to play in as the host does

    void emit(const std::vector<uint8_t>& m) {   // the unit's MIDI OUT, under lock
        if (viaHost) { host.push_back(m); return; }
        const auto it = open.find(unitOut);
        for (size_t at = 0; it != open.end() && at < m.size(); at += 1024) it->second(m.data() + at, std::min<size_t>(1024, m.size() - at));
    }
    // The Fseq is there after a while (ours: 50 ms), and the performance takes its start, loop, pitch mode and delay
    // from it, zeros here. True once nothing is loading.
    bool loaded() {
        if (loading && std::chrono::steady_clock::now() - picked > std::chrono::milliseconds(50)) {
            for (uint8_t l : {0x1A, 0x1C, 0x1E, 0x20, 0x22, 0x23, 0x26}) put(0x10, 0, l, 0);
            loading = false;
        }
        return !loading;
    }
    bool settled() { std::lock_guard<std::mutex> g(lock); return loaded(); }
    void put(int h, int m, int l, int v) {   // a change the unit makes by itself
        std::vector<uint8_t> d;
        unit.getState(d);
        const uint8_t c[10] = {0xF0, 0x43, (uint8_t)(0x10 | d[9 + 0x49]), 0x5E, (uint8_t)h, (uint8_t)m, (uint8_t)l, (uint8_t)(v >> 7), (uint8_t)(v & 127), 0xF7};
        unit.sendMidi(c, 10);
    }
    // What the firmware does with a message besides storing it and FSVR's engine does not: a value it limits or
    // refuses by what it holds, and others it sets.
    void store(const uint8_t* b, size_t n) {
        const bool bulk = n > 10 && b[0] == 0xF0 && (b[2] & 0xF0) == 0, change = n == 10 && b[0] == 0xF0 && (b[2] & 0xF0) == 0x10;
        const int h = change ? b[4] : 0, m = change ? b[5] : 0, l = change ? b[6] : 0;
        if ((bulk && b[6] == 0x60) || (h == 0x10 && m == 0 && l >= 0x15 && l <= 0x17)) { loading = true; picked = std::chrono::steady_clock::now(); }
        if (h < 0x30 || (h >= 0x40 && h < 0x60)) return unit.sendMidi(b, n);
        std::vector<uint8_t> d;
        unit.getState(d);
        const uint8_t* part = d.data() + 87 + 9 + 192;   // past the system's bulk, in the performance's
        int v = b[7] << 7 | b[8];
        if (h < 0x40) {
            const int p = h - 0x30;
            const auto at = [&](int q, int k) { return (int)part[52 * q + k]; };
            int filters = 0, others = 0;                 // the parts with a filter, and the channels the other parts take
            for (int q = 0; q < 4; ++q) {
                filters += at(q, 7) != 0;
                const int ch = at(q, 4), mx = at(q, 3);
                if (q != p && ch <= 16) others += q < 2 && ch < 16 && mx < 16 ? ((mx - ch) & 15) + 1 : 1;
            }
            const auto shared = [&] { return filters ? 16 : 32; };   // the notes the parts with a filter share, and those without
            if (l == 0) {
                int left = shared();
                for (int q = 0; q < 4; ++q)
                    if (q != p && (at(q, 7) != 0) == (at(p, 7) != 0)) left -= at(q, 0);
                v = std::min(v, std::max(left, 0));
            } else if (l == 4 && others >= 16 && v != 127) {
                return;
            } else if (l == 3 && p < 2) {
                const int lo = at(p, 4), hi = others ? (lo - others + 15) & 15 : 15;
                if (lo >= 16 ? v != 127 : v > 15 || (!others ? false : hi < lo ? v > hi && v < lo : v < lo || v > hi)) return;
            }
            put(h, m, l, v);
            if (l == 4 && v != 16) put(h, m, 3, v);
            if (l == 7) {                                // the reserves are brought within what there is, the largest first
                int r[4];
                for (int q = 0; q < 4; ++q) r[q] = at(q, 0);
                filters += (v != 0) - (at(p, 7) != 0);
                for (bool filter : {true, false})
                    for (;;) {
                        int sum = 0, most = -1;
                        for (int q = 0; q < 4; ++q)
                            if (((q == p ? v : at(q, 7)) != 0) == filter) {
                                sum += r[q];
                                if (most < 0 || r[q] > r[most]) most = q;
                            }
                        if (sum <= shared()) break;
                        --r[most];
                    }
                for (int q = 0; q < 4; ++q)
                    if (r[q] != at(q, 0)) put(0x30 + q, 0, 0, r[q]);
            }
            return;
        }
        const uint8_t* op = d.data() + 87 + 411 + 619 * (h - 0x60) + 9 + 112 + 62 * m;
        const bool fixed = op[5] & 0x40, formant = (v & 7) == 7;
        if (l == 1 && fixed) v = std::min(v, 21);
        if (l == 2 && !fixed && v > 99) {
            if (op[1] < 31) put(h, m, 1, op[1] + 1);
            v = op[1] < 31 ? 0 : 99;
        }
        put(h, m, l, v);
        if (l != 4 || formant == ((op[4] & 7) == 7)) return;
        put(h, m, 5, formant ? op[5] | 0x40 : op[5] & 0x3F);
        if (!formant && op[0x24] >> 5 == 2) put(h, m, 0x24, (op[0x24] & 0x1F) | 0x20);
    }
    void take(const std::string& port, const uint8_t* b, size_t n) {   // a message on an output
        std::lock_guard<std::mutex> g(lock);
        if (port != unitIn) { strays += !(n == 8 && b[0] == 0xF0 && (b[2] & 0xF0) == 0x30); return; }
        got.emplace_back(b, b + n);
        loaded();
        store(b, n);
        float l[64], r[64];
        unit.process(l, r, 64);   // a new effect type's parameters reach the performance as the engine renders
        std::vector<uint8_t> m;
        while (unit.nextMidiOut(m)) emit(m);
    }
    // The unit's panel: a change it makes to itself and sends, as its knobs and keys do, or keeps to itself.
    void panel(std::vector<uint8_t> m, bool sends = true) {
        std::lock_guard<std::mutex> g(lock);
        unit.sendMidi(m.data(), m.size());
        if (sends) emit(m);
    }
    int count(int kind) {   // the sysex of a kind the unit got: 0x00 bulks, 0x10 parameter changes, 0x20 dump requests; -1 everything
        std::lock_guard<std::mutex> g(lock);
        if (kind < 0) return (int)got.size();
        return (int)std::count_if(got.begin(), got.end(), [&](const std::vector<uint8_t>& m) { return m.size() > 3 && m[0] == 0xF0 && (m[2] & 0xF0) == kind; });
    }
    std::string last() {   // the last bulk or parameter change the unit got, its first ten bytes
        std::lock_guard<std::mutex> g(lock);
        for (auto m = got.rbegin(); m != got.rend(); ++m) {
            if (m->size() < 10 || (*m)[0] != 0xF0 || ((*m)[2] & 0xF0) > 0x10) continue;
            char hex[40];
            std::snprintf(hex, sizeof hex, "%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X", (*m)[0], (*m)[1], (*m)[2], (*m)[3], (*m)[4], (*m)[5], (*m)[6], (*m)[7], (*m)[8], (*m)[9]);
            return hex;
        }
        return "nothing";
    }
    bool has(std::initializer_list<uint8_t> m) {
        std::lock_guard<std::mutex> g(lock);
        return std::find(got.begin(), got.end(), std::vector<uint8_t>(m)) != got.end();
    }
    bool ports(int outsWanted, size_t insWanted) {
        std::lock_guard<std::mutex> g(lock);
        return outsOpen == outsWanted && open.size() == insWanted;
    }
};

struct Wires final : fsvr::MidiPorts {
    Studio& s;
    explicit Wires(Studio& studio) : s(studio) {}
    struct In final : fsvr::MidiPorts::In {
        Studio& s;
        std::string name;
        In(Studio& studio, std::string n, Heard h) : s(studio), name(std::move(n)) { s.open[name] = std::move(h); }
        ~In() override { std::lock_guard<std::mutex> g(s.lock); s.open.erase(name); }
    };
    struct Out final : fsvr::MidiPorts::Out {
        Studio& s;
        std::string name;
        Out(Studio& studio, std::string n) : s(studio), name(std::move(n)) { ++s.outsOpen; }
        ~Out() override { std::lock_guard<std::mutex> g(s.lock); --s.outsOpen; }
        void send(const uint8_t* b, size_t n) override { s.take(name, b, n); }
    };
    bool has(const std::vector<std::string>& list, const std::string& name) const { return name != s.busy && std::find(list.begin(), list.end(), name) != list.end(); }
    std::vector<std::string> inputs() override { std::lock_guard<std::mutex> g(s.lock); return s.ins; }
    std::vector<std::string> outputs() override { std::lock_guard<std::mutex> g(s.lock); return s.outs; }
    std::unique_ptr<fsvr::MidiPorts::In> openIn(const std::string& name, Heard heard) override {
        std::lock_guard<std::mutex> g(s.lock);
        return has(s.ins, name) ? std::make_unique<In>(s, name, std::move(heard)) : nullptr;
    }
    std::unique_ptr<fsvr::MidiPorts::Out> openOut(const std::string& name) override {
        std::lock_guard<std::mutex> g(s.lock);
        return has(s.outs, name) ? std::make_unique<Out>(s, name) : nullptr;
    }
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

// The Bank column's names, a line each: a bank's, then its sections', two spaces in.
static std::string bankNames(const Rig& a) {
    std::string names;
    std::istringstream rows(a.data("bank.list"));
    for (std::string row; std::getline(rows, row);) names += row.substr(0, row.find('\t')) + "\n";
    return names;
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

// The number a preset menu ("itemsData" lines) gives the choice `want`, -1 when it has none. Headings ("#"),
// separators ("-") and commands ("Label<TAB>key=text") are no choices, as Hollow counts them.
static int choiceIn(const std::string& menu, const std::string& want) {
    int n = 0;
    for (size_t p = 0; p < menu.size();) {
        const size_t e = std::min(menu.find('\n', p), menu.size());
        const std::string l = menu.substr(p, e - p), leaf = l.substr(l.rfind('>') + 1);   // npos + 1 is 0
        p = e + 1;
        if (leaf == "-" || leaf.rfind('#', 0) == 0 || leaf.find('\t') != std::string::npos) continue;
        if (l == want) return n;
        ++n;
    }
    return -1;
}

static std::string bytes(const fs::path& f) {
    std::ifstream i(f, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>());
}

int main() {
    const fs::path tmp = fs::temp_directory_path() / ("fsvr_check_plugin_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));   // runs side by side
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "Library");
#ifdef _WIN32
    _putenv_s("FSVR_LIBRARY", (tmp / "Library").u8string().c_str());
#else
    setenv("FSVR_LIBRARY", (tmp / "Library").u8string().c_str(), 1);
#endif

    // No instance here opens a port of this machine: the system's MIDI is the Studio's wires.
    Studio studio;
    fsvr::makeMidiPorts = [&studio]() -> std::unique_ptr<fsvr::MidiPorts> { return std::make_unique<Wires>(studio); };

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
    a.run();
    CHECK(a.st->voices() == 0, "panic left %d notes after a block", a.st->voices());
    a.set("gui.panic", 0);
    CHECK(a.until([&] { auto v = levels(); return *std::max_element(v.begin(), v.end()) == 0; }), "a level stayed lit after panic");
    CHECK(a.st->save().find("live.oplevel") == std::string::npos, "the levels were saved");

    // Another factory performance: A002 "Shaman" plays B095 on part 1, a Vocal.
    a.set("perf.program", 1);
    CHECK(a.until([&] { return a.is("part.bank.p1", 3) && a.is("part.program.p1", 95) && a.is("perf.category", 19); }),
          "A002 did not load (bank %g, program %g, category %g)", a.get("part.bank.p1"), a.get("part.program.p1"), a.get("perf.category"));
    CHECK(a.until([&] { return a.data("live.lcd.perf") == "A002 Shaman" && a.data("morph.p1.bl") != zapVoice; }), "part 1 still holds %s", zapVoice.c_str());   // the LCD line comes last in a load

    // Program change: bank select Preset B (LSB 0x42) then program 6 is B006. Part 1's voice is read first: B006's can
    // be in by the time the program is.
    const std::string shaman = a.data("morph.p1.bl");
    a.midi({0xB0, 0, 0x3F});
    a.midi({0xB0, 32, 0x42});
    a.midi({0xC0, 5});
    CHECK(a.until([&] { return a.is("perf.program", 133) && a.is("perf.bank", 0); }), "program change reached performance %g", a.get("perf.program"));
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
    const std::string builtins = "  Preset A\n  Preset B\n  Preset C\nFS1R Bonus\n  Best of DX\n  Popular\n  Cyber\n  WX5\nTemplates\n";
    CHECK(bankNames(a) == builtins && a.data("save.bank.list").empty(), "an empty library lists \"%s\", and Save offers \"%s\"",
          a.data("bank.list").c_str(), a.data("save.bank.list").c_str());
    const int nb = 9, bonusVoices = a.lines("voice.user.list");
    CHECK(a.lines("perf.user.list") == 4 * 128 + 7 && bonusVoices == 4 * 128 + 7, "the built-in banks hold %d performances and %d voices",
          a.lines("perf.user.list"), bonusVoices);
    // A row holds its voices, its number in its bank, the bank and what a host sends for it
    auto shows = [](Rig& r, const char* list, const std::string& row) {
        CHECK(r.until([&] { return ("\n" + r.data(list)).find("\n" + row + "\t") != std::string::npos; }), "%s has no row \"%s\"", list, row.c_str());
    };
    shows(a, "live.browse.perf.list", "A001\tZap !\tSound FX\tReso SE\t001\tFS1R Preset A\tMIDI: bank select MSB 63, LSB 65, program 1");
    CHECK(a.data("live.browse.voice.list").find("\t\t128\tFS1R Preset K\tMIDI: bank select MSB 63, LSB 11, program 128\t") != std::string::npos, "the last factory voice has not its place");
    a.set("browse.bank", 2);
    shows(a, "live.browse.perf.list", "B001\tSweepy Voice");
    CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 128; }), "Preset B lists %d performances", a.lines("live.browse.perf.list"));
    CHECK(rowOf(a, "live.browse.perf.list", "001", 8) == 1 && rowOf(a, "live.browse.perf.list", "Sweepy Voice", 9) == 1, "the grid's first cell is not 001 Sweepy Voice");
    a.set("browse.bank", 4);
    shows(a, "live.browse.perf.list", "U8\tOld Jazz\tPiano\tOLD JAZZ\t008\tFS1R Best of DX\tMIDI: bank select MSB 63, LSB 68, program 8");   // the parts that do not receive are left out
    CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 512; }), "the Bonus bank lists %d performances", a.lines("live.browse.perf.list"));
    {   // a WX5 performance plays its own set's Int voices, not Best of DX's voice of the same number
        const int wx = rowOf(a, "live.browse.perf.list", "Wx BadMoog", 1);
        a.set("browse.perf", wx);
        CHECK(wx && a.until([&] { return a.data("perf.user.name") == "Wx BadMoog" && a.data("morph.p1.bl") == "Syn Bass"; }),
              "Wx BadMoog loaded \"%s\" on part 1", a.data("morph.p1.bl").c_str());
        a.st->setData("bank.context", "6\t  Popular");   // a section's menu is its bank's
        a.run(4);   // the worker describes the row before the request names it
        a.st->setData("live.message", "");
        a.st->setData("bank.request", "delete");
        CHECK(a.until([&] { return a.data("live.message").find("read only") != std::string::npos; }) && a.data("bank.name") == "FS1R Bonus" && bankNames(a) == builtins,
              "deleting the Bonus bank said \"%s\"", a.data("live.message").c_str());
        a.st->setData("item.context", "0\tU" + std::to_string(rowOf(a, "perf.user.list", "Wx BadMoog")) + "\tWx BadMoog");
        CHECK(a.until([&] { return a.data("item.name") == "Wx BadMoog" && a.is("item.readonly", 1); }),
              "a Bonus preset did not describe itself read only");
    }
    a.set("browse.bank", 8);
    CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 128 && rowOf(a, "live.browse.perf.list", "Wx BadMoog", 1); }), "WX5 lists %d performances", a.lines("live.browse.perf.list"));
    a.set("browse.bank", 9);
    CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 7; }), "the Templates bank lists %d performances", a.lines("live.browse.perf.list"));
    a.set("browse.perf", 1);
    CHECK(a.until([&] { return a.data("perf.user.name") == "Init Patch"; }), "the Init Patch template did not load");
    {
        const double hz = pitchOf(a);
        CHECK(hz > 255 && hz < 270, "the Init Patch plays C4 at %.1f Hz", hz);
    }
    {   // a pick made while another performance loads is not lost
        const int first = rowOf(a, "perf.user.list", "Init Patch");
        a.set("browse.perf", 2);
        for (auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8); !a.is("perf.user", first + 1) && std::chrono::steady_clock::now() < end;) std::this_thread::yield();
        a.set("perf.user", first + 3);
        CHECK(a.until([&] { return a.data("perf.name") == "FM Pair"; }), "a pick during a load gave way to \"%s\"", a.data("perf.name").c_str());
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
    CHECK(a.until([&] { return bankNames(a) == builtins + "Test Bank\n" && a.data("bank.list").find("Test Bank\t\t\tSysEx\t") != std::string::npos; }), "the bank list is \"%s\"", a.data("bank.list").c_str());
    CHECK(a.until([&] { return a.lines("voice.user.list") == bonusVoices + 32; }), "%d user voices, not %d", a.lines("voice.user.list"), bonusVoices + 32);
    CHECK(a.is("browse.bank", nb + 1), "the browser is not on the new bank");
    CHECK(a.until([&] { return a.is("part.bank.p1", 1) && a.is("part.user.p1", 1) && a.data("morph.p1.bl") == "TEST01"; }),
          "the first voice did not load (bank %g, user %g, \"%s\")", a.get("part.bank.p1"), a.get("part.user.p1"), a.data("morph.p1.bl").c_str());
    a.st->setData("patch.import", syx.u8string());
    CHECK(a.until([&] { return bankNames(a) == builtins + "Test Bank\nTest Bank 2\n"; }), "a second import did not make \"Test Bank 2\"");
    CHECK(a.until([&] { return a.lines("voice.user.list") == bonusVoices + 64; }), "%d user voices, not %d", a.lines("voice.user.list"), bonusVoices + 64);
    CHECK(a.data("live.message").rfind("Imported", 0) == 0, "no import message (\"%s\")", a.data("live.message").c_str());
    CHECK(a.until([&] { return a.data("live.message").empty(); }), "the import message stayed up");

    // A pick from the browsed user bank: its third voice into part 2.
    a.set("browse.bank", nb + 1);
    CHECK(a.until([&] { return a.lines("live.browse.voice.list") == 32; }), "the browsed bank lists %d voices", a.lines("live.browse.voice.list"));
    a.set("browse.voice.p2", 3);
    CHECK(a.until([&] { return a.is("part.bank.p2", 1) && a.is("part.user.p2", 3) && a.data("morph.p2.bl") == "TEST03"; }), "the pick did not load TEST03");
    // A pick is the processor's own change, made where the host cannot see it, and still marks the instance
    // modified, so the host saves it with the project.
    a.proc->saving();
    a.st->save();
    a.set("browse.voice.p2", 4);
    CHECK(a.until([&] { return a.data("morph.p2.bl") == "TEST04"; }), "the pick did not load TEST04");
    CHECK(a.st->modified(), "a pick from the browser left the instance unmodified");

    // A .syx is read only: what would change a preset in it says so, and how to make a bank of it that can change.
    {
        const std::string ui = a.st->ui();
        a.st->setUi("{\"vars\":{\"browse\":\"voice\"}}");
        a.st->setData("item.context", "1\tU" + std::to_string(rowOf(a, "voice.user.list", "TEST03")) + "\tTEST03");
        CHECK(a.until([&] { return a.data("item.name") == "TEST03" && a.is("item.readonly", 2); }), "a .syx bank's voice did not describe itself read only (\"%s\")", a.data("item.name").c_str());
        for (const char* r : {"rename", "delete"}) {
            a.st->setData("item.new_name", "Revoiced");
            a.st->setData("live.message", "");
            a.st->setData("item.request", r);
            CHECK(a.until([&] { return a.data("live.message") == "The Test Bank bank is read only. Make Editable turns it into a folder you can change, and keeps the file in the library's Deleted folder"; }),
                  "%s on a voice of a .syx said \"%s\"", r, a.data("live.message").c_str());
        }
        std::ifstream f(tmp / "Library" / "Test Bank.syx", std::ios::binary);
        CHECK(std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {}) == dx7Bank() && a.data("save.bank.list").empty(), "the .syx changed, or Save offers it");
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
        // Each of those clocks comes once, one on the edge of two blocks too: every eighth clock at 125 bpm, where a
        // clock is every 960 frames and a block 512, and every sixteenth at 150 bpm, every 800. The host counts
        // samples, and the Fseq counts clocks, a frame each from the one a note starts it at. A block that placed
        // its clocks alone sent 98 for the first run's 96, two of them twice, and 47 for the second's 48.
        const double first = a.get("fseq.start");
        auto clocks = [&](double tempo, int from, int blocks, int count) {   // the host plays `blocks` blocks from its block `from`
            a.proc->transport = {true, false, tempo, 0};
            a.midi({0x90, 60, 100});
            a.run();   // the note starts the Fseq, and a stopped block makes the next one a start
            for (int n = 0; n < blocks; ++n) {
                a.proc->transport = {true, true, tempo, (from + n) * 512 / 48000.0 * tempo / 60};
                a.run();
            }
            a.proc->transport.playing = false;
            a.midi({0x80, 60, 0});
            a.until([] { return false; }, 400);   // past the frames the worker saw it at on its way
            CHECK(a.until([&] { return a.get("fseq.position") == first + count; }), "%d clocks at %g bpm moved an Fseq on MIDI clock %g frames",
                  count, tempo, a.get("fseq.position") - first);
        };
        clocks(125, 0, 180, 96);    // four quarter notes from the song's start
        clocks(150, 525, 75, 48);   // two from its fifteenth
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
    CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 1; }), "the new bank lists %d performances", a.lines("live.browse.perf.list"));
    a.set("save.bank", rowOf(a, "save.bank.list", "Saved"));
    request("save.request", "1");   // the same name again replaces it
    CHECK(a.until([&] { return !a.data("live.message").empty(); }) && a.lines("live.browse.perf.list") == 1, "saving \"My Shaman\" again left %d performances (%s)",
          a.lines("live.browse.perf.list"), a.data("live.message").c_str());
    a.st->setData("save.name", "Second");
    request("save.request", "1");
    // Its message is the save's last word: the lists come first, then the bank and program it plays from, which a
    // program change the moment the lists show would race.
    CHECK(a.until([&] { return a.data("live.message").rfind("Saved \"Second\"", 0) == 0; }) && a.lines("live.browse.perf.list") == 2,
          "a second name did not add a performance (%d, %s)", a.lines("live.browse.perf.list"), a.data("live.message").c_str());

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
    // A .fsvr as FSVR exported it before the .synp: XML whose <sysex> is the stream in base64.
    auto oldPreset = [&](const std::string& name, const std::vector<uint8_t>& syx) {
        const std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<fsvr version=\"1\" type=\"performance\">\n  <name>" + name +
                                "</name>\n  <sysex encoding=\"base64\">" + synp::json::base64(syx) + "</sysex>\n</fsvr>\n";
        return std::vector<uint8_t>(xml.begin(), xml.end());
    };
    auto bytesOf = [](const fs::path& p) { std::ifstream f(p, std::ios::binary); return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {}); };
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
    auto engine = [&] { a.proc->saving(); return bulks(unb64(a.data("fsvr.engine"))); };
    auto saveAs = [&](int bank, const std::string& name) {
        a.st->setData("save.name", "");
        a.st->setData("save.open", "1");
        CHECK(a.until([&] { return a.data("save.name") == a.data("perf.name"); }), "the Save modal did not open on \"%s\"", a.data("perf.name").c_str());
        a.set("save.bank", bank);
        a.st->setData("save.name", name);
        request("save.request", "1");
        CHECK(a.until([&] { return a.data("perf.user.name") == name && a.is("gui.edited", 0); }), "\"%s\" did not save (%s)", name.c_str(), a.data("live.message").c_str());
    };
    auto convert = [&](const std::string& name) {   // a .syx bank to a folder; how many files that has
        const std::string row = std::to_string(lineOf("bank.list", name));
        a.set("browse.bank", std::atoi(row.c_str()));
        a.st->setData("bank.context", row + "\t" + name + "\t\t\tSysEx");
        settle();
        request("bank.request", "editable");
        CHECK(a.until([&] { return a.data("live.message").rfind("\"" + name + "\" is a folder now", 0) == 0; }), "\"%s\" was not converted (\"%s\")", name.c_str(), a.data("live.message").c_str());
        CHECK(fs::exists(tmp / "Library" / "Deleted" / (name + ".syx")) && a.is("browse.bank", lineOf("bank.list", name)), "\"%s\" is not in Deleted, or not browsed", name.c_str());
        CHECK(a.until([&] { return rowOf(a, "save.bank.list", name) > 0; }), "Save does not list the folder \"%s\"", name.c_str());
        return std::distance(fs::directory_iterator(tmp / "Library" / name, ec), fs::directory_iterator());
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
    CHECK(a.until([&] { return a.is("browse.bank", saved) && a.get("browse.perf") == lineOf("live.browse.perf.list", "U" + std::to_string((int)a.get("perf.user"))); }),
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
        convert("Unit");
        saveAs(rowOf(a, "save.bank.list", "Unit"), "Int Perf");
        a.set("browse.bank", lineOf("bank.list", "Unit"));
        CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 1; }), "saving over \"Int Perf\" left %d performances in its bank", a.lines("live.browse.perf.list"));
        sameAfterReload("a unit bank's performance saved over itself", intEdited, intBytes);

        // Another bank opens on All: a category left from the factory bank never hides a bank's presets.
        a.set("browse.bank", 0);
        CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 384; }), "the factory bank did not open");   // the worker has seen the change
        a.set("browse.category", 7);   // Guitar
        a.set("browse.bank", lineOf("bank.list", "Unit"));
        CHECK(a.until([&] { return a.is("browse.category", 0) && a.lines("live.browse.perf.list") == 1; }), "the bank opened on category %g with %d rows",
              a.get("browse.category"), a.lines("live.browse.perf.list"));
        // ... and with the browser's filter box empty, for the same reason: text typed for one bank never hides another's.
        a.set("browse.bank", 0);
        CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 384; }), "the factory bank did not open again");
        a.st->setData("live.browse.filter", "zap");
        a.set("browse.bank", lineOf("bank.list", "Unit"));
        CHECK(a.until([&] { return a.data("live.browse.filter").empty() && a.lines("live.browse.perf.list") == 1; }), "the bank opened with \"%s\" in the filter box",
              a.data("live.browse.filter").c_str());
    }

    // Export Preset writes a .synp, a patch file; importing it loads it and opens the Save modal on its name.
    const fs::path preset = tmp / "Int Perf.synp";
    request("fsvr.export", preset.u8string());
    fsvr::PatchFile exported;
    CHECK(a.until([&] { return fsvr::readPatchFile(bytesOf(preset), exported) && exported.kind == "performance" && exported.name == "Int Perf" &&
                               bulks(exported.syx).size() >= 5; }), "Export Preset wrote no .synp");
    // Its sysex is split by what each file holds, the performance and each part's voice, as its payload list names
    // them, and deflated; exported again as it is, the file is not written again.
    {
        const std::vector<uint8_t> first = bytesOf(preset);
        std::string files;
        for (auto& pl : synp::payloads(exported.file)) files += (files.empty() ? "" : ",") + pl.file + (pl.holds.empty() ? "" : "=" + pl.holds[0]);
        const size_t stored = synp::writeStored(exported.file).size();
        CHECK(files.rfind("data/performance.syx=performance,data/voice-1.syx=voice,", 0) == 0 && !exported.file.entry("patch.syx") && first.size() < stored,
              "the exported .synp holds %s, %zu bytes (stored %zu)", files.c_str(), first.size(), stored);
        const auto when = fs::last_write_time(preset);
        a.st->setData("live.message", "");
        request("fsvr.export", preset.u8string());
        CHECK(a.until([&] { return a.data("live.message").rfind("Exported", 0) == 0; }), "the second Export Preset said \"%s\"", a.data("live.message").c_str());
        CHECK(bytesOf(preset) == first && fs::last_write_time(preset) == when, "Export Preset of the same patch wrote its file again");
    }
    // A .fsvr exported before the .synp imports the same way, on the name its XML gives.
    writeBytes(tmp / "Old Perf.fsvr", oldPreset("Old Perf", exported.syx));
    for (const auto& one : {std::pair<fs::path, std::string>{preset, "Int Perf"}, {tmp / "Old Perf.fsvr", "Old Perf"}}) {
        const fs::path& file = one.first;
        const std::string& name = one.second;
        a.st->setData("hollow.modal", "");
        request("patch.import", file.u8string());
        CHECK(a.until([&] { return a.data("hollow.modal") == "dialog_save" && a.data("save.name") == name; }), "one %s did not open the Save modal (%s)",
              file.extension().u8string().c_str(), a.data("live.message").c_str());
    }
    a.st->setData("hollow.modal", "");

    // The one Import takes anything, picked or dropped: several .synp, a mix, a folder walked through its
    // subfolders. Each becomes one bank named after its folder, its first performance plays, and no Save opens.
    // A file nothing can be read in is named on the status line with the reason.
    {
        auto file = [&](const fs::path& p, const std::vector<uint8_t>& b) { fs::create_directories(p.parent_path(), ec); writeBytes(p, b); };
        const std::vector<uint8_t> presetBytes = bytesOf(preset);
        const std::string junkText = "Not a patch, just words.\n";
        const std::vector<uint8_t> junk(junkText.begin(), junkText.end());
        auto imported = [&](const char* bank, int perfs, int voices) {
            a.set("browse.category", 0);
            return a.until([&] { return lineOf("bank.list", bank) > 0 && a.is("browse.bank", lineOf("bank.list", bank)) && a.lines("live.browse.perf.list") == perfs &&
                                        a.lines("live.browse.voice.list") == voices && a.data("perf.user.name") == "Int Perf"; });
        };

        file(tmp / "Presets" / "One.synp", presetBytes);
        file(tmp / "Presets" / "Two.synp", presetBytes);
        request("patch.import", (tmp / "Presets" / "One.synp").u8string() + "\n" + (tmp / "Presets" / "Two.synp").u8string());
        CHECK(imported("Presets", 2, 8), "two .synp made no bank \"Presets\" of 2 performances (%d, %s)", a.lines("live.browse.perf.list"), a.data("live.message").c_str());
        CHECK(a.data("hollow.modal").empty(), "two .synp opened %s", a.data("hollow.modal").c_str());

        file(tmp / "Mixed" / "One.fsvr", oldPreset("Int Perf", exported.syx));   // an older .fsvr among other files
        file(tmp / "Mixed" / "Bank.syx", dx7Bank());
        file(tmp / "Mixed" / "Junk.txt", junk);
        request("patch.import", (tmp / "Mixed" / "One.fsvr").u8string() + "\n" + (tmp / "Mixed" / "Bank.syx").u8string() + "\n" + (tmp / "Mixed" / "Junk.txt").u8string());
        CHECK(imported("Mixed", 1, 36), "a .fsvr, a .syx and a .txt made no bank \"Mixed\" (%d voices, %s)", a.lines("live.browse.voice.list"), a.data("live.message").c_str());
        // the worker writes the status line just after the lists imported() waits for
        CHECK(a.until([&] { return a.data("live.message").find("nothing FSVR can read in Junk.txt (not a patch file FSVR knows)") != std::string::npos; }),
              "the mixed import said \"%s\"", a.data("live.message").c_str());
        CHECK(a.data("hollow.modal").empty(), "a mixed import opened %s", a.data("hollow.modal").c_str());

        file(tmp / "Deep" / "a" / "One.synp", presetBytes);
        file(tmp / "Deep" / "a" / "b" / "Bank", dx7Bank());   // no extension
        file(tmp / "Deep" / "Junk.txt", junk);
        file(tmp / "Deep" / "Junk2.txt", junk);
        request("patch.import", (tmp / "Deep").u8string());
        CHECK(imported("Deep", 1, 36), "a folder made no bank \"Deep\" (%d voices, %s)", a.lines("live.browse.voice.list"), a.data("live.message").c_str());
        CHECK(a.until([&] { return a.data("live.message").find("nothing FSVR can read in 2 files") != std::string::npos; }), "the folder's import said \"%s\"",
              a.data("live.message").c_str());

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
            CHECK(a.until([&] { return lineOf("bank.list", "DX7II") > 0 && a.lines("live.browse.perf.list") == 32 && a.data("perf.user.name") == "DX7II Dual" &&
                                       a.data("morph.p1.bl") == "TEST02" && a.data("morph.p2.bl") == "TEST03"; }),
                  "a DX7II PMEM did not load its first performance (%d performances, \"%s\", parts \"%s\" \"%s\", %s)", a.lines("live.browse.perf.list"),
                  a.data("perf.user.name").c_str(), a.data("morph.p1.bl").c_str(), a.data("morph.p2.bl").c_str(), a.data("live.message").c_str());

            // Its performances are no FS1R bulks, so it stays a .syx.
            a.st->setData("bank.context", std::to_string(lineOf("bank.list", "DX7II")) + "\tDX7II\t\t\tSysEx");
            settle();
            request("bank.request", "editable");
            CHECK(a.until([&] { return a.data("live.message") == "\"DX7II\" holds DX performances, which only a .syx keeps"; }) && bytesOf(tmp / "Library" / "DX7II.syx") == dump,
                  "converting a DX7II bank said \"%s\"", a.data("live.message").c_str());
            a.st->setData("item.context", "1\tU" + std::to_string(rowOf(a, "perf.user.list", "DX7II Dual")) + "\tDX7II Dual");
            CHECK(a.until([&] { return a.data("item.why") == "The DX7II bank is read only. Its DX performances only fit a .syx: save one to another bank to change it"; }),
                  "a DX performance is read only for \"%s\"", a.data("item.why").c_str());

            // A folder of DX files, the supplements, the bank and the performances apart, is kept as the files
            // were, one after the other, so the bank keeps its own bytes and each voice is there once.
            file(tmp / "DXSet" / "1 AMEM.syx", dx7iiAmem());
            file(tmp / "DXSet" / "2 VMEM.syx", dx7Bank());
            file(tmp / "DXSet" / "3 PMEM.syx", pmem);
            request("patch.import", (tmp / "DXSet").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "DXSet") > 0 && a.is("browse.bank", lineOf("bank.list", "DXSet")) && a.lines("live.browse.perf.list") == 32 &&
                                       a.lines("live.browse.voice.list") == 32; }),
                  "a folder of DX files made no bank of 32 performances and 32 voices (%d, %d, %s)", a.lines("live.browse.perf.list"), a.lines("live.browse.voice.list"),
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
                                                        a.lines("live.browse.perf.list") == 32 && a.lines("live.browse.voice.list") == 32; });
                std::vector<uint8_t> b;
                { std::ifstream f(tmp / "Library" / (std::string(bank) + ".syx"), std::ios::binary); b.assign(std::istreambuf_iterator<char>(f), {}); }
                return bound && b == whole;
            };
            file(tmp / "DXFirst" / "0 PMEM.syx", pmem);
            file(tmp / "DXFirst" / "1 AMEM.syx", dx7iiAmem());
            file(tmp / "DXFirst" / "2 VMEM.syx", dx7Bank());
            request("patch.import", (tmp / "DXFirst").u8string());
            CHECK(boundAndKept("DXFirst"), "a folder whose PMEM sorts first lost its performances (%d, %d, %s)", a.lines("live.browse.perf.list"),
                  a.lines("live.browse.voice.list"), a.data("live.message").c_str());
            file(tmp / "DXDrag" / "A.syx", dx7iiAmem());
            file(tmp / "DXDrag" / "B.syx", dx7Bank());
            file(tmp / "DXDrag" / "P.syx", pmem);
            request("patch.import", (tmp / "DXDrag" / "P.syx").u8string() + "\n" + (tmp / "DXDrag" / "A.syx").u8string() + "\n" + (tmp / "DXDrag" / "B.syx").u8string());
            CHECK(boundAndKept("DXDrag"), "a drag handing the PMEM first lost its performances (%d, %d, %s)", a.lines("live.browse.perf.list"),
                  a.lines("live.browse.voice.list"), a.data("live.message").c_str());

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
            CHECK(a.until([&] { return lineOf("bank.list", "TXPresets") > 0 && a.lines("live.browse.perf.list") == 1; }), "the TX802 presets with a performance did not import (%s)",
                  a.data("live.message").c_str());
            const std::vector<uint8_t> select = {0xF0, 0x43, 0x10, 0x19, 0x4D, 0x00, 0xF7};
            std::vector<uint8_t> own = select, v = dx7Bank();
            own.insert(own.end(), v.begin(), v.end());
            file(tmp / "TXUnit" / "I.syx", own);
            file(tmp / "TXUnit" / "P.syx", tx);
            request("patch.import", (tmp / "TXUnit").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "TXUnit") > 0 && a.is("browse.bank", lineOf("bank.list", "TXUnit")) && a.lines("live.browse.perf.list") == 1 &&
                                       a.lines("live.browse.voice.list") == 96 && a.data("perf.user.name") == "TX Preset" && a.data("morph.p1.bl") == "TEST03"; }),
                  "a TX802 performance did not play the library's presets (%d performances, %d voices, %s)", a.lines("live.browse.perf.list"), a.lines("live.browse.voice.list"),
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

    // The right-click menu on a user performance: Rename, Preset Details, Paste Details, Delete.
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
    request("item.request", "details");
    CHECK(a.until([&] { return a.data("perf.user.list").find("Renamed\tBass") != std::string::npos; }), "Preset Details did not set Bass (%s)", a.data("live.message").c_str());
    a.st->setData("item.context", "0\tA001\tZap !");   // a factory row: read only, but its details copy
    CHECK(a.until([&] { return a.data("item.name") == "Zap !" && a.is("item.readonly", 1) && a.is("item.category", 16); }), "A001 did not describe itself read only");
    request("item.request", "delete");
    CHECK(a.until([&] { return a.data("live.message").find("read only") != std::string::npos; }), "deleting a factory preset said \"%s\"", a.data("live.message").c_str());
    request("item.request", "copy");
    CHECK(a.until([&] { return a.data("live.message").rfind("Copied", 0) == 0; }), "Copy Details said \"%s\"", a.data("live.message").c_str());
    a.st->setData("item.context", renamed);
    CHECK(a.until([&] { return a.data("item.name") == "Renamed"; }), "back on the user row");
    request("item.request", "paste");
    CHECK(a.until([&] { return a.data("perf.user.list").find("Renamed\tSound FX") != std::string::npos; }), "Paste Details did not paste Sound FX");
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
    CHECK(a.until([&] { return !lineOf("bank.list", "Kept"); }) && fs::exists(tmp / "Library" / "Deleted" / "Kept" / "My Shaman.synp"), "Delete Bank did not move \"Kept\" to Deleted");

    // Bank Details are the folder's pack.json, which keeps what else it says; Export Bank as Sound Pack zips it all.
    {
        const fs::path folder = tmp / "Library" / "Shared", png = tmp / "art.png", pack = tmp / "Shared.synpack";
        const std::vector<uint8_t> art = {0x89, 'P', 'N', 'G', 1, 2, 3};
        fs::create_directories(folder, ec);
        writeBytes(folder / "One.synp", fsvr::writePatchFile(exported));
        const std::string was = "{\"title\": \"Old\", \"vendor\": \"Me\", \"owner\": \"third-party\"}";
        writeBytes(folder / "pack.json", {was.begin(), was.end()});
        writeBytes(png, art);
        CHECK(a.until([&] { return lineOf("bank.list", "Shared") > 0; }), "the folder is no bank");
        a.st->setData("bank.context", std::to_string(lineOf("bank.list", "Shared")) + "\tShared\t\tBank");
        CHECK(a.until([&] { return a.data("bank.title") == "Old"; }), "Bank Details opened on \"%s\"", a.data("bank.title").c_str());
        for (auto& [key, text] : std::map<std::string, std::string>{{"title", "Shared Sounds"}, {"author", "Ann, Bo"}, {"licence", "CC0"}, {"cover", png.u8string()}}) a.st->setData("bank." + key, text);
        request("bank.request", "details");
        CHECK(a.until([&] { return a.data("bank.cover") == "cover.png"; }) && bytesOf(folder / "cover.png") == art, "the cover was not copied (\"%s\")", a.data("live.message").c_str());
        request("bank.export", pack.u8string());
        CHECK(a.until([&] { return a.data("live.message") == "Saved Shared.synpack"; }), "Export said \"%s\"", a.data("live.message").c_str());
        std::vector<synp::zip::Entry> entries;
        CHECK(synp::zip::read(bytesOf(pack), entries), "the pack is no zip");
        std::string top, names;
        synp::json::Value v;
        for (auto& e : entries) {
            names += e.name.substr(e.name.find('/') + 1) + " ";
            if (e.name.find("/pack.json") != std::string::npos) synp::json::parse(e.data, v);
        }
        for (const char* n : {"pack.json ", "index.json ", "cover.png ", "One.synp/meta.json "}) CHECK(names.find(n) != std::string::npos, "the pack has no %s(%s)", n, names.c_str());
        auto text = [&](const char* key) { return v.get(key) ? v.get(key)->str() : std::string(); };
        CHECK(text("title") == "Shared Sounds" && text("vendor") == "Me" && text("licence") == "CC0" && v.get("creators") && v.get("creators")->stringList() == std::vector<std::string>({"Ann", "Bo"}),
              "the pack says %s", synp::json::stringify(v, 0).c_str());
        a.st->setData("bank.cover", pack.u8string());
        request("bank.request", "details");
        CHECK(a.until([&] { return a.data("live.message") == "Shared.synpack is not a PNG"; }), "a cover that is no PNG: \"%s\"", a.data("live.message").c_str());
        fs::remove_all(folder, ec);
        CHECK(a.until([&] { return !lineOf("bank.list", "Shared"); }), "the folder is still a bank");
    }

    // A folder of .synp files is a bank, 2 before 10. Save, Rename and Delete each touch one file, and Delete Bank the folder.
    {
        const fs::path folder = tmp / "Library" / "Folder";
        fs::create_directories(folder, ec);
        fs::create_directories(tmp / "Library" / ".hidden", ec);
        for (const std::string n : {"10 Ten", "2 Two"}) {
            fsvr::PatchFile p = exported;
            p.file.meta.set("uid", synp::json::Value::string(synp::newUid()));
            if (n == "10 Ten") p.file.meta.set("creators", synp::json::Value::strings({"Zebedee"}));
            for (size_t k = 0; k < 12; ++k) p.syx[9 + k] = k < n.size() ? n[k] : ' ';
            p.name = n + " in full";
            p.file.put("data/system.syx", {0xF0, 0x43, 0xF7});
            writeBytes(folder / (n + ".synp"), fsvr::writePatchFile(p));
        }
        synp::Patch other;   // another synth's
        other.meta = exported.file.meta;
        other.entries.push_back({"fs1x.json", {'{', '}'}});
        writeBytes(folder / "Other.synp", synp::write(other));
        a.st->setData("live.message", "");
        auto row = [&](const char* name) { return rowOf(a, "live.browse.perf.list", name, 1); };
        auto nameIn = [&](const char* file) {
            fsvr::PatchFile p;
            return fsvr::readPatchFile(bytesOf(folder / file), p) ? p.name : std::string("(none)");
        };
        auto pick = [&](const std::string& name) {
            a.st->setData("item.context", "0\tU" + std::to_string(lineOf("perf.user.list", name)) + "\t" + name);
            settle();
        };
        CHECK(a.until([&] { return lineOf("bank.list", "Folder") > 0; }), "the folder is no bank");
        CHECK(!lineOf("bank.list", ".hidden") && !lineOf("bank.list", "Deleted"), "a hidden folder or Deleted is a bank");
        a.set("browse.bank", lineOf("bank.list", "Folder"));
        CHECK(a.until([&] { return row("2 Two") == 1 && row("10 Ten") == 2; }), "the folder lists \"%s\"", a.data("live.browse.perf.list").c_str());
        settle();
        CHECK(a.lines("live.browse.perf.list") == 2 && a.data("live.message").empty(), "another synth's patch: %d performances, \"%s\"", a.lines("live.browse.perf.list"), a.data("live.message").c_str());
        // The search box finds what a row does not show, here its author, and All looks in every bank.
        auto found = [&] {   // the rows marked with the text: the one of 10 Ten alone
            const std::string d = a.data("live.browse.perf.list");
            const size_t at = d.find("\tzebedee\t");
            return at != std::string::npos && d.find("\tzebedee\t", at + 1) == std::string::npos && d.rfind("\t10 Ten", at) > d.rfind('\n', at);
        };
        a.st->setData("live.browse.filter", "zebedee");
        CHECK(a.until(found, 5000), "the author found \"%s\"", a.data("live.browse.perf.list").c_str());
        a.st->setData("live.browse.filter", "");
        a.set("browse.all", 1);
        CHECK(a.until([&] { return a.lines("live.browse.perf.list") == a.lines("perf.user.list") + 384; }), "every bank lists %d performances", a.lines("live.browse.perf.list"));
        a.st->setData("live.browse.filter", "zebedee");
        CHECK(a.until(found, 5000), "the author was not found in every bank");
        a.st->setData("live.browse.filter", "");
        a.set("browse.all", 0);
        CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 2; }), "back in its bank: \"%s\"", a.data("live.browse.perf.list").c_str());
        saveAs(rowOf(a, "save.bank.list", "Folder"), "Third");
        CHECK(a.until([&] { return row("Third") == 3; }) && nameIn("Third.synp") == "Third", "Save wrote no Third.synp (\"%s\")", a.data("live.message").c_str());
        pick("2 Two");
        a.st->setData("item.new_name", "Deux");
        request("item.request", "rename");
        CHECK(a.until([&] { return row("Deux") == 1; }) && nameIn("2 Two.synp") == "Deux", "Rename left \"%s\" in 2 Two.synp", nameIn("2 Two.synp").c_str());
        CHECK(nameIn("10 Ten.synp") == "10 Ten in full", "Rename changed another file");
        fsvr::PatchFile two;
        CHECK(fsvr::readPatchFile(bytesOf(folder / "2 Two.synp"), two) && two.file.entry("data/system.syx"), "Rename dropped the system settings");
        pick("10 Ten");
        request("item.request", "delete");
        CHECK(a.until([&] { return row("Third") == 2; }) && fs::exists(tmp / "Library" / "Deleted" / "10 Ten.synp"), "Delete did not move 10 Ten.synp to Deleted");
        a.st->setData("bank.context", std::to_string(lineOf("bank.list", "Folder")) + "\tFolder");
        settle();
        request("bank.request", "delete");
        CHECK(a.until([&] { return !lineOf("bank.list", "Folder"); }) && fs::exists(tmp / "Library" / "Deleted" / "Folder" / "2 Two.synp"), "Delete Bank did not move the folder to Deleted");
    }

    // A sound pack is a read-only bank ahead of the user's. Make Editable makes a folder of it, with the same presets.
    {
        auto patch = [&](std::string name) {
            fsvr::PatchFile p = exported;
            p.name = name;
            name.resize(12, ' ');
            std::copy(name.begin(), name.end(), p.syx.begin() + 9);
            return fsvr::writePatchFile(p);
        };
        const std::string named = "{\"title\": \"Mine\"}";
        const std::vector<uint8_t> text = {'{', '}'}, title(named.begin(), named.end());
        std::vector<synp::zip::Entry> two, zip = {{"mine/pack.json", title}, {"mine/index.json", text}, {"mine/cover.png", text}, {"mine/b/10 Ten.synp", patch("Pack 10")}};
        CHECK(synp::zip::read(patch("Pack 2"), two), "a written patch is no zip");
        for (auto& e : two) zip.push_back({"mine/a/2 Two.synp/" + e.name, e.data});   // a patch in a pack is a file or a folder
        writeBytes(tmp / "my-pack.synpack", synp::zip::write(zip));
        const fs::path lib = tmp / "Library";
        auto context = [&](const std::string& name) {
            a.st->setData("bank.context", std::to_string(lineOf("bank.list", name)) + "\t" + name + "\tPack");
            settle();
        };
        request("patch.import", (tmp / "my-pack.synpack").u8string());
        CHECK(a.until([&] { return a.data("perf.name") == "Pack 2"; }) && fs::exists(lib / "Mine.synpack"), "importing a pack loaded \"%s\" (\"%s\")",
              a.data("perf.name").c_str(), a.data("live.message").c_str());
        CHECK(lineOf("bank.list", "Mine") == nb + 1 && !rowOf(a, "save.bank.list", "Mine"), "the pack is bank %d, not the first after the built-in ones", lineOf("bank.list", "Mine"));
        const int n = lineOf("perf.user.list", "Pack 2");
        CHECK(n && lineOf("perf.user.list", "Pack 10") == n + 1, "the pack's presets are U%d and U%d", n, lineOf("perf.user.list", "Pack 10"));
        a.st->setData("item.context", "0\tU" + std::to_string(n) + "\tPack 2");
        settle();
        a.st->setData("item.new_name", "Deux");
        request("item.request", "rename");
        CHECK(a.until([&] { return a.data("live.message").find("read only") != std::string::npos; }), "a pack's preset took a new name");
        context("Mine");
        a.st->setData("bank.new_name", "Ours");
        request("bank.request", "rename");
        CHECK(a.until([&] { return lineOf("bank.list", "Ours") == nb + 1; }) && fs::exists(lib / "Ours.synpack"), "the pack was not renamed (\"%s\")", a.data("live.message").c_str());
        context("Ours");
        request("bank.request", "editable");
        CHECK(a.until([&] { return rowOf(a, "save.bank.list", "Ours") > 0; }), "Make Editable made no bank to save in (\"%s\")", a.data("live.message").c_str());
        for (const char* file : {"2 Two.synp", "10 Ten.synp", "pack.json", "cover.png"}) CHECK(fs::exists(lib / "Ours" / file), "Make Editable left out %s", file);
        CHECK(!fs::exists(lib / "Ours" / "index.json") && fs::exists(lib / "Deleted" / "Ours.synpack") && !fs::exists(lib / "Ours.synpack"), "Make Editable kept the index, or the pack");
        CHECK(lineOf("perf.user.list", "Pack 2") > 0 && lineOf("perf.user.list", "Pack 10") > 0, "the folder does not have the pack's presets");
        context("Ours");
        request("bank.request", "delete");
        CHECK(a.until([&] { return !lineOf("bank.list", "Ours"); }), "the folder did not go");

        // A category dropped on a pack's presets opens the dialog that offers to make it editable, and that goes on about the
        // same presets in the folder: OK gives both the category, and both are still picked.
        request("patch.import", (tmp / "my-pack.synpack").u8string());
        CHECK(a.until([&] { return lineOf("bank.list", "Mine") == nb + 1; }), "the pack did not import again");
        auto code = [&](const char* name) { return "U" + std::to_string(lineOf("perf.user.list", name)); };
        a.set("browse.bank", lineOf("bank.list", "Mine"));
        a.set("browse.starred", 1);
        settle();
        request("category.drop", "Category Bass\tcopy\t1\t" + code("Pack 2") + "," + code("Pack 10") + "\t6");
        CHECK(a.until([&] { return a.data("hollow.modal") == "dialog_preset_details" && a.is("item.readonly", 2) && a.data("item.title") == "2 performances" && a.is("item.category", 5); }),
              "a drop on a pack's presets opened \"%s\" about \"%s\", category %g", a.data("hollow.modal").c_str(), a.data("item.title").c_str(), a.get("item.category"));
        a.st->setData("hollow.modal", "");
        request("item.request", "editable");
        CHECK(a.until([&] { return a.is("item.readonly", 0) && rowOf(a, "save.bank.list", "Mine") > 0; }) && a.data("item.title") == "2 performances" && a.is("item.category", 5),
              "Make Editable left the dialog about \"%s\", category %g (\"%s\")", a.data("item.title").c_str(), a.get("item.category"), a.data("live.message").c_str());
        CHECK(a.is("browse.bank", lineOf("bank.list", "Mine")) && a.is("browse.starred", 1) && !fs::exists(lib / "Mine.synpack"), "the folder is not the bank browsed, or the star was let go");
        a.set("browse.starred", 0);
        request("item.request", "details");
        CHECK(a.until([&] { return a.data("live.message") == "Saved the details of 2 presets"; }) && rowOf(a, "live.browse.perf.list", "Bass", 2) == 1, "Preset Details on two said \"%s\"",
              a.data("live.message").c_str());
        CHECK(a.data("live.browse.perf.picked") == code("Pack 2") + "\n" + code("Pack 10") + "\n", "after it the picks are \"%s\"", a.data("live.browse.perf.picked").c_str());

        // What the files say besides: a field set on both, then on one, which shows as various on both, and what is left alone
        // stays; tags come and go; and Copy Details brings the author, tags and license, not the description.
        auto meta = [&](const char* file) {
            std::ifstream in(lib / "Mine" / file, std::ios::binary);
            const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            synp::Patch p;
            std::string err;
            CHECK(synp::read(bytes, p, err), "%s does not read: %s", file, err.c_str());
            return p;
        };
        const char *two2 = "2 Two.synp", *ten = "10 Ten.synp";   // of one uid, as a file and its copy are
        auto on = [&](const char* name, bool both) {
            a.st->setData("live.browse.perf.picked", both ? code("Pack 2") + "\n" + code("Pack 10") + "\n" : "");
            a.st->setData("item.context", "0\t" + code(name));
            request("item.request", "open");
            settle();
        };
        auto ok = [&](const char* said) {
            request("item.request", "details");
            CHECK(a.until([&] { return a.data("live.message") == said; }), "OK in Preset Details said \"%s\", not \"%s\"", a.data("live.message").c_str(), said);
            settle();
        };
        on("Pack 2", true);
        CHECK(a.is("item.several", 1) && a.is("item.category", 5) && a.data("item.author").empty() && a.data("item.author.hint").empty(), "two alike open as various");
        a.st->setData("item.author", " Ann ,Bob, Ann");
        a.st->setData("item.file_tags", "warm, wide");
        ok("Saved the details of 2 presets");
        for (const char* f : {two2, ten})
            CHECK(meta(f).list("creators") == std::vector<std::string>({"Ann", "Bob"}) && meta(f).list("tags") == std::vector<std::string>({"warm", "wide"}) && !meta(f).meta.get("licence"),
                  "%s does not say what both were given", f);
        on("Pack 2", false);
        CHECK(a.until([&] { return a.data("item.author") == "Ann, Bob" && a.data("item.file_tags") == "warm, wide"; }) && a.is("item.several", 0), "one opens with the author \"%s\"", a.data("item.author").c_str());
        a.st->setData("item.new_name", "Pack Two");
        a.set("item.category", 1);
        a.st->setData("item.author", "Ann");
        a.st->setData("item.description", "Two lines\nof notes");
        a.st->setData("item.licence", "CC0");
        a.st->setData("item.file_tags", "wide, soft");
        ok("Saved the details of \"Pack 2\"");
        {
            const synp::Patch p = meta(two2);
            CHECK(p.text("name") == "Pack Two" && p.text("categoryNative") == "Pf" && p.list("creators") == std::vector<std::string>({"Ann"}) && p.text("description") == "Two lines\nof notes" &&
                      p.text("licence") == "CC0" && p.list("tags") == std::vector<std::string>({"wide", "soft"}), "the file says name \"%s\", category %s, license \"%s\"",
                  p.text("name").c_str(), p.text("categoryNative").c_str(), p.text("licence").c_str());
        }
        CHECK(rowOf(a, "live.browse.perf.list", "Pack Two", 1) == 1 || rowOf(a, "live.browse.perf.list", "Pack Two", 1) == 2, "the list does not have the new name");
        a.st->setData("live.browse.perf.picked", code("Pack Two") + "\n" + code("Pack 10") + "\n");
        a.st->setData("item.context", "0\t" + code("Pack Two"));
        request("item.request", "open");
        CHECK(a.until([&] { return a.data("item.author.hint") == "(various)" && a.data("item.licence.hint") == "(various)"; }) && a.data("item.author").empty() && a.data("item.file_tags") == "wide" &&
                  a.is("item.category", 23), "two that differ open with the author \"%s\", tags \"%s\", category %g", a.data("item.author").c_str(), a.data("item.file_tags").c_str(), a.get("item.category"));
        a.st->setData("item.licence", "CC BY 4.0");
        ok("Saved the details of 2 presets");
        CHECK(meta(two2).list("creators").size() == 1 && meta(ten).list("creators").size() == 2 && meta(two2).text("categoryNative") == "Pf" && meta(ten).text("categoryNative") == "Ba" &&
                  meta(two2).list("tags").size() == 2 && meta(ten).list("tags").size() == 2 && meta(ten).text("licence") == "CC BY 4.0" && meta(ten).text("description").empty(), "a field left alone was written");
        on("Pack Two", false);
        CHECK(a.until([&] { return a.data("item.licence") == "CC BY 4.0"; }), "one opens with the license \"%s\"", a.data("item.licence").c_str());
        a.st->setData("item.licence", "");
        ok("Saved the details of \"Pack Two\"");
        CHECK(!meta(two2).meta.get("licence"), "an emptied field is still in the file");
        request("item.request", "copy");
        CHECK(a.until([&] { return a.data("live.message") == "Copied the details of \"Pack Two\""; }), "Copy Details said \"%s\"", a.data("live.message").c_str());
        on("Pack 10", false);
        request("item.request", "paste");
        CHECK(a.until([&] { return a.data("live.message") == "Pasted the details of \"Pack Two\" onto \"Pack 10\""; }), "Paste Details said \"%s\"", a.data("live.message").c_str());
        CHECK(meta(ten).list("creators").size() == 1 && meta(ten).list("tags") == std::vector<std::string>({"warm", "wide", "soft"}) && meta(ten).text("categoryNative") == "Pf" &&
                  meta(ten).text("licence") == "CC BY 4.0" && !meta(ten).meta.get("description"), "Paste Details did not add what \"Pack Two\" says");
        a.st->setData("live.browse.perf.picked", "");
        context("Mine");
        request("bank.request", "delete");
        CHECK(a.until([&] { return !lineOf("bank.list", "Mine"); }), "the second folder did not go");
    }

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
        convert("Unit Two");
        saveAs(rowOf(a, "save.bank.list", "Unit Two"), "Tines Copy");
        a.proc->saving();
        const std::string session = a.st->save();
        Rig b;
        b.st->load(session);
        b.proc->saving();
        CHECK(b.data("fsvr.engine") == a.data("fsvr.engine"), "the engine did not come back with the session");
        b.set("browse.category", 0);
        b.set("browse.bank", rowOf(b, "bank.list", "Unit Two"));
        CHECK(b.until([&] { return b.lines("live.browse.perf.list") == 2; }), "the reopened instance lists %d performances in Unit Two", b.lines("live.browse.perf.list"));
        // The session came back with the saved row lit, so the original first: the copy is then a pick, not
        // the engine the session restored.
        b.set("browse.perf", rowOf(b, "live.browse.perf.list", "Tines Int", 1));
        CHECK(b.until([&] { return b.data("perf.user.name") == "Tines Int"; }), "the reopened instance did not load \"Tines Int\" (\"%s\")", b.data("perf.name").c_str());
        b.set("browse.perf", rowOf(b, "live.browse.perf.list", "Tines Copy", 1));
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

    // A picked Fseq plays as its header says: from its start, with the header's loop, loop mode, speed velocity, pitch mode and delay. So does one the host picks or sends. A performance's own load keeps what the performance has.
    {
        using Settings = std::array<int, 7>;
        static const char* const ids[] = {"fseq.start", "fseq.loop_start", "fseq.loop_end", "fseq.loop_mode", "fseq.speed_vel", "fseq.pitch_mode", "fseq.delay"};
        auto params = [&] {
            Settings s;
            for (size_t k = 0; k < s.size(); ++k) s[k] = (int)std::lround(a.get(ids[k]));
            return s;
        };
        auto bytes = [&](int ah) {
            for (auto& b : engine())
                if (b.first == ah) return b.second;
            return std::vector<uint8_t>(400);
        };
        auto check = [&](const char* what, const Settings& want) {
            a.until([&] { return params() == want; }, 2000);
            const Settings shown = params();
            const std::vector<uint8_t> d = bytes(0x10);
            const Settings held = {d[0x1A] << 7 | d[0x1B], d[0x1C] << 7 | d[0x1D], d[0x1E] << 7 | d[0x1F], d[0x20], d[0x22], d[0x23], d[0x26]};
            for (size_t k = 0; k < want.size(); ++k)
                CHECK(shown[k] == want[k] && held[k] == want[k], "%s: %s shows %d and the engine has %d, not %d", what, ids[k], shown[k], held[k], want[k]);
        };
        auto edit = [&](const Settings& to) {
            for (size_t k = 0; k < to.size(); ++k) a.set(ids[k], to[k]);
            a.run(4);
        };
        auto host = [&](const std::vector<uint8_t>& m) { a.proc->midi(0, m.data(), (int)m.size()); };
        auto hostSets = [&](uint8_t at, int v, uint8_t device) { host({0xF0, 0x43, (uint8_t)(0x10 | device), 0x5E, 0x10, 0x00, at, 0x00, (uint8_t)v, 0xF7}); };
        auto hostPicks = [&](int number, uint8_t device) { hostSets(0x17, number, device); };
        const Settings theVocoder = {59, 57, 0, 1, 0, 1, 0}, dirtVocoder = {4, 0, 72, 1, 0, 1, 0};   // nothing like their Fseqs' headers
        const Settings janOn = {0, 60, 113, 1, 0, 1, 0}, vocalArp = {0, 0, 114, 0, 0, 0, 2};         // the headers of factory Fseqs 45 and 38

        a.set("perf.bank", 0);
        a.set("perf.program", 22);
        CHECK(a.until([&] { return a.data("perf.name") == "The Vocoder" && a.is("gui.edited", 0); }), "A023 did not load (\"%s\")", a.data("perf.name").c_str());
        check("A023 The Vocoder", theVocoder);
        const std::vector<uint8_t> vocoder = bytes(0x10);

        edit({9, 3, 8, 0, 3, 0, 5});
        a.set("fseq.number", 44);
        check("picking Jan-On", janOn);
        CHECK(a.is("gui.edited", 1), "picking an Fseq did not mark the performance edited");
        edit({9, 3, 8, 1, 3, 1, 5});
        a.set("fseq.number", 37);
        check("picking VocalArp", vocalArp);
        std::vector<uint8_t> internal;   // the bank's Fseq 1, which is the host's Int 1
        addBulk(internal, 0x60, 0, bytes(0x60));
        writeBytes(tmp / "Library" / "Internal.syx", internal);
        CHECK(a.until([&] { return rowOf(a, "bank.list", "Internal") > 0; }), "the Internal bank was not read");
        a.set("perf.program", 12);
        CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.is("gui.edited", 0); }), "A013 did not load (\"%s\")", a.data("perf.name").c_str());
        check("A013 Dirt Vocoder", dirtVocoder);

        const std::string was = a.data("fseq.display");
        a.set("sys.device", 2);
        a.run(4);
        hostPicks(44, 5);
        a.until([] { return false; }, 400);
        check("the host picking for another device number", dirtVocoder);
        hostPicks(44, 2);
        check("the host picking Jan-On", janOn);
        CHECK(a.data("fseq.display") != was, "the host's pick did not load Jan-On");

        const std::string jan = a.data("fseq.display");
        hostSets(0x16, 0, 2);
        hostPicks(0, 2);
        check("the host picking Int 1", vocalArp);
        CHECK(a.data("fseq.display") != jan, "the host's Int 1 did not load");
        hostSets(0x16, 1, 2);
        hostPicks(44, 2);
        check("the host picking Jan-On again", janOn);

        std::vector<uint8_t> fseq = bytes(0x60), m;   // Jan-On with a header no factory Fseq has
        for (auto [at, v] : {std::pair{0x11, 10}, {0x13, 20}, {0x16, 5}, {0x1A, 7}}) fseq[(size_t)at] = (uint8_t)v;
        addBulk(m, 0x60, 0, fseq);
        host(m);
        check("the host's Fseq bulk", {0, 10, 20, 1, 5, 1, 7});
        m.clear();
        addBulk(m, 0x10, 0, vocoder);
        hostPicks(37, 2);
        host(m);
        a.until([] { return false; }, 400);
        check("the host's performance bulk after a pick", theVocoder);

        // The Fseq part going from Off to a part picks the Fseq the performance names. Moving it to another part does not.
        auto name = [&] { const std::vector<uint8_t> d = bytes(0x60); return std::string(d.begin(), d.begin() + 8); };
        auto settled = [&](const char* what, const Settings& want) { a.until([] { return false; }, 400); check(what, want); };
        const Settings theSeeker = {0, 0, 401, 0, 0, 1, 0}, shoobyDo = {0, 0, 498, 0, 0, 0, 0}, edits = {9, 3, 8, 1, 3, 1, 5};
        a.set("perf.program", 17);
        CHECK(a.until([&] { return a.data("perf.name") == "The Seeker" && a.is("gui.edited", 0); }), "A018 did not load (\"%s\")", a.data("perf.name").c_str());
        CHECK(a.is("fseq.part", 0), "A018 loaded with Fseq part %g", a.get("fseq.part"));
        check("A018 The Seeker", theSeeker);
        a.set("fseq.part", 1);
        check("turning the Fseq part on", shoobyDo);
        CHECK(name() == "ShoobyDo" && a.is("fseq.part", 1), "turning the Fseq part on plays \"%s\" on part %g", name().c_str(), a.get("fseq.part"));
        edit(edits);
        a.set("fseq.part", 2);
        settled("moving the Fseq part", edits);
        a.set("fseq.part", 0);
        settled("turning the Fseq part off", edits);
        hostSets(0x15, 1, 2);
        check("the host turning the Fseq part on", shoobyDo);
        edit(edits);
        hostSets(0x15, 2, 2);
        settled("the host moving the Fseq part", edits);
        CHECK(a.is("fseq.part", 2), "the host's Fseq part shows %g", a.get("fseq.part"));

        // A saved preset's own Fseq stays when its part goes on: this one is Int 1, which is also the Internal bank's first.
        std::memcpy(fseq.data(), "OwnFseq ", 8);
        m.clear();
        addBulk(m, 0x60, 0, fseq);
        hostSets(0x16, 0, 2);
        hostSets(0x17, 0, 2);
        CHECK(a.until([&] { return name() != "ShoobyDo"; }), "the host's Int 1 did not load");
        host(m);
        check("the preset's Fseq", {0, 10, 20, 1, 5, 1, 7});
        a.set("fseq.part", 0);
        edit(edits);
        saveAs(rowOf(a, "save.bank.list", "Unit Two"), "Own Fseq");
        a.set("perf.bank", 0);
        a.set("perf.program", 22);
        CHECK(a.until([&] { return a.data("perf.name") == "The Vocoder"; }) && name() != "OwnFseq ", "A023 did not load after the save");
        a.set("browse.category", 0);
        a.set("browse.bank", rowOf(a, "bank.list", "Unit Two"));
        CHECK(a.until([&] { return rowOf(a, "live.browse.perf.list", "Own Fseq", 1) > 0; }), "Unit Two does not list \"Own Fseq\"");
        a.set("browse.perf", rowOf(a, "live.browse.perf.list", "Own Fseq", 1));
        CHECK(a.until([&] { return a.data("perf.user.name") == "Own Fseq" && a.is("gui.edited", 0); }), "\"Own Fseq\" did not load (\"%s\")", a.data("perf.name").c_str());
        check("the preset", edits);
        a.set("fseq.part", 1);
        check("turning the preset's Fseq part on", {0, 10, 20, 1, 5, 1, 7});
        CHECK(name() == "OwnFseq ", "turning the preset's Fseq part on plays \"%s\"", name().c_str());
        a.set("sys.device", 0);
        a.run(4);
    }

    // The Parts page's lamp brings back the voice its part held, edits and all. It once reloaded the factory
    // voice the part's bank and number name, so an edited part came back as the stock voice.
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 4);   // away first: the bulk above left the param on A013 and the engine on A002
        CHECK(a.until([&] { return a.data("perf.name") == "Snow Decay"; }), "A005 did not load before the lamp");
        a.set("perf.program", 12);   // A013 Dirt Vocoder, parts 1 and 2 on; the LCD line is the last a load writes, and an edit before it is lost
        CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.data("live.lcd.perf") == "A013 Dirt Vocoder" && a.is("gui.edited", 0); }), "A013 did not load for the lamp (\"%s\", edited %g)",
              a.data("perf.name").c_str(), a.get("gui.edited"));
        a.set("op.1.v.level.p1", 42);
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

    // Bank select and program change go where the FS1R's firmware takes them.
    {
        Rig m;
        auto settle = [&] { m.until([] { return false; }, 200); };
        auto play = [&](uint8_t ch, uint8_t lsb, uint8_t prog) {
            settle();   // a system param set just before is in
            m.midi({(uint8_t)(0xB0 | ch), 0, 0x3F});
            m.midi({(uint8_t)(0xB0 | ch), 32, lsb});
            m.midi({(uint8_t)(0xC0 | ch), prog});
            settle();
        };
        auto part1 = [&](int bank, int program) { return m.is("part.bank.p1", bank) && m.is("part.program.p1", program); };
        m.set("sys.pgm_mode", 1);   // Multi
        play(0, 0x42, 5);
        CHECK(m.until([&] { return m.data("perf.name") == "Spacy Aaah"; }), "in Multi mode the performance channel left \"%s\"", m.data("perf.name").c_str());
        m.set("part.rcv_ch.p1", 1);
        play(1, 1, 9);
        CHECK(part1(2, 10), "in Multi mode part 1's channel chose bank %g program %g, not PrA 010", m.get("part.bank.p1"), m.get("part.program.p1"));
        m.set("sys.pgm_mode", 0);
        play(1, 2, 4);
        CHECK(part1(2, 10), "in Performance mode part 1's channel chose a voice");
        m.set("sys.perf_channel", 17);   // off
        play(1, 2, 4);
        CHECK(part1(3, 5), "with no performance channel part 1's chose bank %g program %g, not PrB 005", m.get("part.bank.p1"), m.get("part.program.p1"));
        m.set("sys.rx_program", 0);
        play(1, 3, 6);
        CHECK(part1(3, 5), "Receive Program Change off took a bank select or a program change");
    }

    // A library bank answers to the number its name starts with, and the one named Internal is Int.
    {
        const auto held = engine();
        auto add = [&](std::vector<uint8_t>& to, std::string name, int from) {   // a performance and part 1's voice, or from 0x40 the voice alone
            name.resize(12, ' ');
            for (auto& b : held) {
                if ((b.first != 0x10 && b.first != 0x40) || b.first < from) continue;
                std::vector<uint8_t> d = b.second;
                std::copy_n(name.begin(), b.first == 0x10 ? 12 : 10, d.begin());
                addBulk(to, b.first, 0, d);
            }
        };
        for (const bool live : {false, true}) {
            std::vector<uint8_t> file;
            for (int program = 1; program <= (live ? 129 : 2); ++program) add(file, (live ? "Live " : "Int ") + std::to_string(program), 0x10);
            writeBytes(tmp / "Library" / (live ? "5 Live.syx" : "Internal.syx"), file);
        }
        Rig m;
        auto play = [&](uint8_t ch, uint8_t msb, uint8_t lsb, uint8_t prog) {
            m.midi({(uint8_t)(0xB0 | ch), 0, msb});
            m.midi({(uint8_t)(0xB0 | ch), 32, lsb});
            m.midi({(uint8_t)(0xC0 | ch), prog});
        };
        auto loads = [&](const std::string& perf) { return m.until([&] { return m.data("perf.name") == perf; }); };
        CHECK(m.until([&] { return rowOf(m, "bank.list", "5 Live") > 0; }), "the bank was not read");
        play(0, 5, 0, 1);
        CHECK(loads("Live 2"), "MSB 5 program 2 loaded \"%s\"", m.data("perf.name").c_str());
        play(0, 5, 1, 0);
        CHECK(loads("Live 129"), "MSB 5 LSB 1 program 1 loaded \"%s\"", m.data("perf.name").c_str());
        const int wx = rowOf(m, "perf.user.list", "Wx BadMoog") - rowOf(m, "perf.user.list", "HARDPNO PF") - 3 * 128;   // in the Bonus bank's last set
        play(0, 63, 71, (uint8_t)wx);
        CHECK(loads("Wx BadMoog"), "WX5 program %d loaded \"%s\"", wx + 1, m.data("perf.name").c_str());
        m.midi({0xC0, 0});   // the set stays selected
        CHECK(m.until([&] { return rowOf(m, "perf.user.list", "HARDPNO PF") + 3 * 128 == (int)m.get("perf.user"); }), "program 1 after it loaded \"%s\"", m.data("perf.name").c_str());
        play(0, 63, 65, 1);
        CHECK(loads("Shaman"), "Preset A program 2 after a Bonus set loaded \"%s\"", m.data("perf.name").c_str());
        play(0, 63, 64, 0);
        CHECK(loads("Int 1"), "Int program 1 loaded \"%s\"", m.data("perf.name").c_str());
        for (const auto& [bank, midi] : {std::pair<const char*, const char*>{"5 Live", "\t129\t\tMIDI: bank select MSB 5, LSB 1, program 1\t"},
                                         {"Internal", "\t001\t\tMIDI: bank select MSB 63, LSB 64, program 1\t"}}) {
            m.set("browse.bank", rowOf(m, "bank.list", bank));
            CHECK(m.until([&] { return m.data("live.browse.perf.list").find(midi) != std::string::npos; }), "%s has no row with \"%s\"", bank, midi);
        }
        const int live = rowOf(m, "bank.list", "5 Live");   // and its sections, 128 programs each
        CHECK(rowOf(m, "bank.list", "  1-128") == live + 1 && rowOf(m, "bank.list", "  129") == live + 2, "5 Live has not its two sections");
        m.set("browse.bank", live + 2);
        CHECK(m.until([&] { return m.lines("live.browse.perf.list") == 1 && rowOf(m, "live.browse.perf.list", "Live 129", 1); }), "its second lists %d performances", m.lines("live.browse.perf.list"));
        play(0, 5, 1, 1);   // past its 129
        play(0, 6, 0, 0);   // no such bank
        m.until([] { return false; }, 200);
        CHECK(m.data("perf.name") == "Int 1", "a program no bank has loaded \"%s\"", m.data("perf.name").c_str());
        m.set("sys.pgm_mode", 1);   // Multi
        m.set("part.rcv_ch.p1", 1);
        m.until([] { return false; }, 200);
        play(1, 5, 0, 1);
        CHECK(m.until([&] { return m.data("part.voice.p1") == "Live 2"; }), "MSB 5 program 2 on part 1's channel loaded \"%s\"", m.data("part.voice.p1").c_str());
        play(1, 63, 0, 0);
        CHECK(m.until([&] { return m.data("part.voice.p1") == "Int 1"; }), "Int voice 1 on part 1's channel loaded \"%s\"", m.data("part.voice.p1").c_str());
        play(1, 63, 12, 7);
        CHECK(m.until([&] { return m.data("part.voice.p1") == "OLD JAZZ"; }), "Best of DX voice 8 on part 1's channel loaded \"%s\"", m.data("part.voice.p1").c_str());
        CHECK(m.data("perf.name") == "Int 1", "a part's channel loaded a performance");

        // In a folder a program is the number that starts its file's name, performances and voices each on their own.
        auto patch = [&](const fs::path& file, const std::string& name, int from) {
            std::vector<uint8_t> syx;
            add(syx, name, from);
            fsvr::PatchFile p;
            fsvr::setSysex(p, syx);
            fs::create_directories((tmp / "Library" / file).parent_path(), ec);
            writeBytes(tmp / "Library" / file, fsvr::writePatchFile(p));
        };
        patch("6 Names/002 B.synp", "Names 2", 0x10);
        patch("6 Names/010 A.synp", "Names 10", 0x10);
        patch("6 Names/C.synp", "Names none", 0x10);
        patch("6 Names/003 V.synp", "Vox 3", 0x40);
        patch("7 Places/B.synp", "Places 2", 0x10);
        synp::Patch other;   // another synth's, which has a place all the same
        other.meta = exported.file.meta;
        other.entries.push_back({"fs1x.json", {'{', '}'}});
        writeBytes(tmp / "Library" / "7 Places" / "A.synp", synp::write(other));
        CHECK(m.until([&] { return rowOf(m, "bank.list", "6 Names") > 0 && rowOf(m, "bank.list", "7 Places") > 0; }), "the folders were not read");
        play(1, 6, 0, 2);
        CHECK(m.until([&] { return m.data("part.voice.p1") == "Vox 3"; }), "voice 3 of a folder loaded \"%s\"", m.data("part.voice.p1").c_str());
        play(0, 6, 0, 9);
        CHECK(loads("Names 10"), "program 10 of a folder loaded \"%s\"", m.data("perf.name").c_str());
        play(0, 6, 0, 0);
        m.until([] { return false; }, 200);
        CHECK(m.data("perf.name") == "Names 10", "a number no file has loaded \"%s\"", m.data("perf.name").c_str());
        play(0, 7, 0, 1);
        CHECK(loads("Places 2"), "program 2 of a folder without numbers loaded \"%s\"", m.data("perf.name").c_str());
        CHECK(a.until([&] { return rowOf(a, "save.bank.list", "6 Names") > 0; }), "Save does not list the folder");
        saveAs(rowOf(a, "save.bank.list", "6 Names"), "New One");
        saveAs(rowOf(a, "save.bank.list", "6 Names"), "New Three");
        CHECK(fs::exists(tmp / "Library" / "6 Names" / "001 New One.synp") && fs::exists(tmp / "Library" / "6 Names" / "003 New Three.synp"), "Save did not take the first free numbers");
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

    // Make SysEx Editable: the presets keep their order, a performance its voices, and the .syx goes to Deleted.
    {
        std::vector<uint8_t> dump = exported.syx;
        const std::vector<uint8_t> dx = dx7Bank();
        std::string second = "A Second One";
        std::vector<uint8_t> other(dump.begin(), dump.begin() + (long)bulks(dump)[0].second.size() + 11);
        std::copy(second.begin(), second.end(), other.begin() + 9);
        dump.insert(dump.end(), other.begin(), other.end());
        writeBytes(tmp / "Library" / "Old.syx", dump);
        writeBytes(tmp / "Library" / "Old DX.syx", dx);
        CHECK(a.until([&] { return lineOf("bank.list", "Old") > 0 && lineOf("bank.list", "Old DX") > 0; }), "the .syx files are no banks");
        CHECK(convert("Old") == 2, "the folder has not a file for each performance");
        fsvr::PatchFile p;
        CHECK(fsvr::readPatchFile(bytesOf(tmp / "Library" / "Old" / "001 Int Perf.synp"), p) && bulks(p.syx).size() == bulks(exported.syx).size(), "the first performance lost its voices");
        CHECK(fs::exists(tmp / "Library" / "Old" / "002 A Second One.synp"), "the second performance is not the second file");
        CHECK(convert("Old DX") == 32, "the DX7 bank's folder has not a file for each voice");
        for (const char* name : {"Old", "Old DX"}) fs::remove_all(tmp / "Library" / name, ec);
        CHECK(a.until([&] { return !lineOf("bank.list", "Old") && !lineOf("bank.list", "Old DX"); }), "the folders are still banks");
    }

    // A preset dropped on a bank is copied there, a performance with the voices and the Fseq it plays, factory ones too.
    {
        std::vector<uint8_t> unit, set;
        int voices = 0, fseqs = 0;   // what the two dropped performances play
        for (auto& b : engine()) {
            std::vector<uint8_t> d = b.second;
            if (b.first == 0x10) {
                std::memcpy(d.data(), "Set Perf    ", 12);
                addBulk(set, 0x10, 0, d);
                std::memcpy(d.data(), "Unit Perf   ", 12);
                d[192 + 1] = 1;   // part 1 plays Int voice 21
                d[192 + 2] = 20;
                addBulk(unit, 0x11, 0, d);
                for (int part = 0; part < 4; ++part) voices += d[(size_t)(192 + 52 * part + 1)] != 0;
                fseqs += d[0x15] != 0;
            } else if (b.first == 0x40) {
                std::memcpy(d.data(), "SETVOX    ", 10);
                addBulk(set, 0x40, 0, d);
                std::memcpy(d.data(), "UNITVOX   ", 10);
                addBulk(unit, 0x51, 20, d);
            }
        }
        writeBytes(tmp / "Library" / "Drag From.syx", unit);
        fsvr::PatchFile to1;
        fsvr::setSysex(to1, set);
        fs::create_directories(tmp / "Library" / "Drag To", ec);
        writeBytes(tmp / "Library" / "Drag To" / "Set Perf.synp", fsvr::writePatchFile(to1));
        CHECK(a.until([&] { return lineOf("bank.list", "Drag From") && lineOf("bank.list", "Drag To"); }), "the two banks were not read");
        a.set("browse.bank", lineOf("bank.list", "Drag To"));
        auto drop = [&](const std::string& code, int row) {
            a.st->setData("live.message", "");
            request("bank.drop", "bank\tcopy\t1\t" + code + "\t" + std::to_string(row));
            CHECK(a.until([&] { return !a.data("live.message").empty(); }), "dropping %s on bank %d did nothing", code.c_str(), row);
        };
        const int to = lineOf("bank.list", "Drag To");
        drop("U" + std::to_string(lineOf("perf.user.list", "Unit Perf")), to);
        drop("A001", to);
        voices += 2;   // A001's, on part 1, and Set Perf's
        fseqs += 1;
        CHECK(a.lines("live.browse.perf.list") == 3 && a.lines("live.browse.voice.list") == voices && a.lines("live.browse.fseq.list") == fseqs, "the bank holds %d performances, %d voices and %d Fseqs, not 3, %d and %d (%s)",
              a.lines("live.browse.perf.list"), a.lines("live.browse.voice.list"), a.lines("live.browse.fseq.list"), voices, fseqs, a.data("live.message").c_str());
        const std::string ui = a.st->ui();
        a.st->setUi("{\"vars\":{\"browse\":\"voice\"}}");
        CHECK(a.until([&] { return lineOf("bank.list", "Drag To") == to + 8; }), "the Voices tab has not the factory's eleven sections");
        drop("A001", to + 8);
        a.st->setUi(ui);
        CHECK(a.until([&] { return lineOf("bank.list", "Drag To") == to; }), "the Performances tab has not its three sections back");
        CHECK(a.lines("live.browse.voice.list") == voices + 1, "the bank holds %d voices, not %d", a.lines("live.browse.voice.list"), voices + 1);
        for (const char* perf : {"Set Perf", "Unit Perf"}) {
            a.set("browse.perf", rowOf(a, "live.browse.perf.list", perf, 1));
            const std::string vox = perf[0] == 'S' ? "SETVOX" : "UNITVOX";
            CHECK(a.until([&] { return a.data("perf.name") == perf && a.data("part.voice.p1") == vox; }), "\"%s\" plays \"%s\"", perf, a.data("part.voice.p1").c_str());
        }
        // several at once: dropped, then starred and deleted, as picked
        drop("A003,A004", to);
        CHECK(a.lines("live.browse.perf.list") == 5 && a.data("live.message") == "Copied 2 presets to Drag To", "two dropped left %d performances (%s)", a.lines("live.browse.perf.list"), a.data("live.message").c_str());
        std::string codes[2];
        for (int k = 0; k < 2; ++k) codes[k] = "U" + std::to_string(lineOf("perf.user.list", k ? "Nightmare" : "Acid King"));
        a.st->setData("live.browse.perf.picked", codes[0] + "\n" + codes[1]);
        a.st->setData("item.context", "4\t" + codes[1] + "\tNightmare");
        CHECK(a.until([&] { return a.data("item.what") == "2 performances"; }), "two picked are \"%s\"", a.data("item.what").c_str());
        request("item.request", "star");
        CHECK(a.until([&] { return a.data("live.star.perf") == codes[0] + "\t1\n" + codes[1] + "\t1\n"; }), "the stars of two picked are \"%s\"", a.data("live.star.perf").c_str());
        request("item.request", "star");
        CHECK(a.until([&] { return a.data("live.star.perf").empty(); }), "starred again, the stars are \"%s\"", a.data("live.star.perf").c_str());
        request("item.request", "delete");
        CHECK(a.until([&] { return a.lines("live.browse.perf.list") == 3 && a.data("live.message") == "Deleted 2 presets"; }), "deleting two picked left %d performances (%s)",
              a.lines("live.browse.perf.list"), a.data("live.message").c_str());
        CHECK(a.data("live.browse.perf.picked").empty(), "the picks stayed when the numbers moved");
        drop("A001", 0);
        CHECK(a.data("live.message").rfind("The Yamaha FS1R bank is read only. Drag", 0) == 0, "a drop on the factory bank said \"%s\"", a.data("live.message").c_str());
        drop("A001", lineOf("bank.list", "Drag From"));
        CHECK(a.data("live.message").rfind("The Drag From bank is read only. Make Editable", 0) == 0, "a drop on a .syx said \"%s\"", a.data("live.message").c_str());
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
        CHECK(a.until([&] { return a.lines("live.browse.voice.list") == 520 * 32; }, 30000), "the big bank lists %d voices", a.lines("live.browse.voice.list"));
        a.set("browse.voice.p1", 16500);
        CHECK(a.is("browse.voice.p1", 16500), "row 16500 became %g", a.get("browse.voice.p1"));
        CHECK(a.until([&] { return a.data("morph.p1.bl") == "B515V20"; }), "row 16500 loaded \"%s\"", a.data("morph.p1.bl").c_str());
    }

    a.proc.reset();
    // The Browser page's right column: what a folder's pack.json says and its cover, and what the preset loaded says of itself.
    {
        Rig s;
        CHECK(s.until([&] { return s.data("live.info.bank") == "Yamaha FS1R" && s.data("live.info.preset") == "Zap !" && s.data("live.info.preset_text") == "Sound FX\nA001 in Yamaha FS1R"; }),
              "the column shows \"%s\" and \"%s\"", s.data("live.info.bank").c_str(), s.data("live.info.preset_text").c_str());
        // The built-in banks say who made them, and a set of the Bonus bank has a cover of its own.
        CHECK(s.until([&] { return s.data("live.info.bank_text").rfind("by Yamaha\n384 performances\n", 0) == 0 && !s.data("live.info.cover").empty(); }, 30000), "the factory bank says \"%s\"",
              s.data("live.info.bank_text").c_str());
        const std::string unit = s.data("live.info.cover");
        s.set("browse.bank", rowOf(s, "bank.list", "  Preset B"));
        CHECK(s.until([&] { return s.data("live.info.cover") != unit && !s.data("live.info.cover").empty(); }), "Preset B has the FS1R's cover");
        s.st->setUi("{\"vars\":{\"browse\":\"voice\"}}");   // a bank of the same letter, and no more
        CHECK(s.until([&] { return s.data("live.info.cover") == unit; }), "voice bank B has the performances' cover");
        s.st->setUi("{\"vars\":{\"browse\":\"perf\"}}");
        CHECK(s.until([&] { return s.data("bank.list").find("Preset K") == std::string::npos; }), "the banks stayed the voices'");
        s.set("browse.bank", rowOf(s, "bank.list", "FS1R Bonus"));
        CHECK(s.until([&] { return s.data("live.info.bank_text").rfind("by Yamaha, Jan Beiling\n512 performances\n", 0) == 0; }), "the Bonus bank says \"%s\"", s.data("live.info.bank_text").c_str());
        const std::string cover = s.data("live.info.cover");
        s.set("browse.bank", rowOf(s, "bank.list", "  WX5"));
        CHECK(s.until([&] { return s.data("live.info.cover") != cover && !s.data("live.info.cover").empty(); }), "WX5 has the Bonus bank's cover");
        s.set("browse.perf", rowOf(s, "live.browse.perf.list", "Wx BadMoog", 1));
        CHECK(s.until([&] { return s.data("live.info.preset_text").find("\nby Jan Beiling") != std::string::npos; }, 5000), "Wx BadMoog says \"%s\"", s.data("live.info.preset_text").c_str());
        const fs::path folder = tmp / "Library" / "Shown";
        fsvr::PatchFile p = exported;
        p.file.meta.set("uid", synp::json::Value::string(synp::newUid()));   // another bank may hold the same sysex
        p.file.meta.set("creators", synp::json::Value::strings({"Ada", "Bob"}));
        p.file.meta.set("tags", synp::json::Value::strings({"warm"}));
        p.file.meta.set("description", synp::json::Value::string("Play it low."));
        const std::string pack = "{\"title\": \"Shown Here\", \"creators\": [\"Cleo\"], \"description\": \"For the column.\", \"image\": \"cover.png\"}";
        fs::create_directories(folder, ec);
        writeBytes(folder / "pack.json", std::vector<uint8_t>(pack.begin(), pack.end()));
        writeBytes(folder / "cover.png", {0x89, 'P', 'N', 'G'});
        writeBytes(folder / "One.synp", fsvr::writePatchFile(p));
        CHECK(s.until([&] { return rowOf(s, "bank.list", "Shown") > 0; }), "the folder is no bank");
        s.set("browse.bank", rowOf(s, "bank.list", "Shown"));
        CHECK(s.until([&] { return s.data("live.info.bank") == "Shown Here" && s.data("live.info.bank_text").rfind("by Cleo\n1 performance\n", 0) == 0 &&
                                   bytesOf(fs::u8path(s.data("live.info.cover"))) == bytesOf(folder / "cover.png"); }),
              "the bank's column says \"%s\", its cover \"%s\"", s.data("live.info.bank_text").c_str(), s.data("live.info.cover").c_str());
        s.set("browse.perf", 1);
        CHECK(s.until([&] { return s.data("live.info.preset_text").find("\nby Ada, Bob\n\nwarm\n\nPlay it low.") != std::string::npos; }, 5000), "the preset's column says \"%s\"",
              s.data("live.info.preset_text").c_str());
        fs::remove_all(folder, ec);

        // A pack may hold .syx files: a folder of them is a section of 128 programs with a cover of its own.
        auto raw = [&](std::string name) {
            fsvr::PatchFile r = exported;
            name.resize(12, ' ');
            std::copy(name.begin(), name.end(), r.syx.begin() + 9);
            return r.syx;
        };
        const std::string about = "{\"title\": \"Raw\"}";
        const std::vector<uint8_t> picture = {0x89, 'P', 'N', 'G', 1};
        const fs::path packed = tmp / "Library" / "Raw.synpack";
        writeBytes(packed, synp::zip::write({{"pack.json", std::vector<uint8_t>(about.begin(), about.end())}, {"1 Zeta/A.syx", raw("Raw Z1")}, {"1 Zeta/B.syx", raw("Raw Z2")},
                                             {"2 Alpha/A.syx", raw("Raw A1")}, {"2 Alpha/cover.png", picture}}));
        CHECK(s.until([&] { return bankNames(s).find("Raw\n  Zeta\n  Alpha\n") != std::string::npos; }), "the raw pack's banks are \"%s\"", s.data("bank.list").c_str());
        s.set("browse.bank", rowOf(s, "bank.list", "  Alpha"));
        CHECK(s.until([&] { return s.lines("live.browse.perf.list") == 1 && s.data("live.browse.perf.list").find("\tRaw A1\t") != std::string::npos; }), "Alpha lists \"%s\"",
              s.data("live.browse.perf.list").c_str());
        CHECK(s.data("live.browse.perf.list").find("\t129\t") != std::string::npos, "Alpha's first is \"%s\"", s.data("live.browse.perf.list").c_str());
        CHECK(s.until([&] { return bytesOf(fs::u8path(s.data("live.info.cover"))) == picture; }), "Alpha does not show its cover");
        fs::remove(packed);
    }

    // Options: a new instance plays the Init Patch. The standalone's app brings back the state it closed with, as a
    // session, as it starts: Load Last Patch keeps it, and otherwise the Init Patch plays over it. A host's session stays.
    {
        std::string closed;   // a standalone's state as its app saves it at the close
        {
            Rig s(true);
            s.set("perf.program", 4);
            CHECK(s.until([&] { return s.data("perf.name") == "Snow Decay"; }), "A005 did not load in the standalone");
            s.st->setData("opt.request", "init_set");
            CHECK(s.until([&] { return fs::exists(tmp / "Init.synp") && s.data("opt.init_name") == "Snow Decay"; }), "Use Current wrote no Init.synp");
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
        {   // an Init.fsvr as FSVR wrote it before the .synp, XML, is the Init Patch while there is no Init.synp; Use Current then
            // writes an Init.synp and the older one goes, and Use Factory takes both away
            const std::vector<uint8_t> kept = bytesOf(tmp / "Init.synp");
            fsvr::PatchFile init;
            CHECK(fsvr::readPatchFile(kept, init), "Init.synp does not read as a patch file");
            const std::vector<uint8_t> xml = oldPreset("Old Init", init.syx);
            fs::remove(tmp / "Init.synp", ec);
            writeBytes(tmp / "Init.fsvr", xml);
            {
                Rig s;
                CHECK(s.until([&] { return s.data("perf.user.name") == "Old Init" && s.data("opt.init_name") == "Old Init"; }),
                      "an XML Init.fsvr did not play as the Init Patch (\"%s\", \"%s\")", s.data("perf.user.name").c_str(), s.data("opt.init_name").c_str());
                s.set("perf.bank", 0);   // the Init Patch plays in the user's bank
                s.set("perf.program", 4);
                CHECK(s.until([&] { return s.is("perf.bank", 0) && s.data("perf.name") == "Snow Decay"; }), "A005 did not load over the older Init Patch");
                s.st->setData("opt.request", "init_set");
                // with ec: on Windows exists() throws for a file while it is being removed
                CHECK(s.until([&] { return fs::exists(tmp / "Init.synp", ec) && !fs::exists(tmp / "Init.fsvr", ec) && s.data("opt.init_name") == "Snow Decay"; }),
                      "Use Current over an Init.fsvr left %s and %s, the Init Patch \"%s\"", fs::exists(tmp / "Init.synp") ? "Init.synp" : "no Init.synp",
                      fs::exists(tmp / "Init.fsvr") ? "Init.fsvr" : "no Init.fsvr", s.data("opt.init_name").c_str());
                writeBytes(tmp / "Init.fsvr", xml);
                s.st->setData("opt.request", "init_clear");
                CHECK(s.until([&] { return !fs::exists(tmp / "Init.synp", ec) && !fs::exists(tmp / "Init.fsvr", ec) && s.data("opt.init_name") == "A001 Zap ! (factory)"; }),
                      "Use Factory left an Init Patch (\"%s\")", s.data("opt.init_name").c_str());
            }
            writeBytes(tmp / "Init.synp", kept);   // the rest goes on with Snow Decay's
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

    // Play: a riff on the preset loaded last, once: its patch file's own, else its category's. Another press stops it, and
    // so does another preset; either way its notes are let go.
    {
        using synp::json::Value;
        fsvr::PatchFile p = exported;
        const std::string name = "Riff Own    ";
        std::copy(name.begin(), name.end(), p.syx.begin() + 9);
        p.file.put("riff.mid", {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96, 'M', 'T', 'r', 'k', 0, 0, 0, 12, 0, 0x90, 72, 100, 96, 0x80, 72, 0, 0, 0xFF, 0x2F, 0});
        Value riff = Value::object(), riffs = Value::array();
        riff.set("file", Value::string("riff.mid"));
        riffs.items.push_back(riff);
        p.file.meta.set("riffs", riffs);
        fs::create_directories(tmp / "Library" / "Riffs", ec);
        writeBytes(tmp / "Library" / "Riffs" / "Own.synp", fsvr::writePatchFile(p));
        Rig s;
        auto press = [&] { s.st->setData("live.riff.play", "1"); };
        auto playing = [&](bool on, int note) {   // and holds its note: the sound follows the button a block later
            return s.until([&] { return (s.data("live.riff") == "Stop") == on && s.st->noteHeld(note) == on; });
        };
        s.set("perf.program", 2);
        CHECK(s.until([&] { return s.data("perf.name") == "Nightmare"; }), "A003 did not load for Play");
        s.peak = 0;
        press();
        CHECK(playing(true, 48) && s.until([&] { return s.peak > 0; }), "Nightmare, an Fx, did not play its category's riff");
        press();
        CHECK(playing(false, 48), "a second press left the riff playing");
        press();
        CHECK(playing(true, 48), "a third press did not play it again");
        s.set("perf.program", 3);
        CHECK(playing(false, 48), "another preset left the riff playing");
        s.set("perf.bank", 1);
        s.set("perf.user", rowOf(s, "perf.user.list", "Riff Own"));
        CHECK(s.until([&] { return s.data("perf.name") == "Riff Own"; }), "the preset with a riff loaded as \"%s\"", s.data("perf.name").c_str());
        press();
        CHECK(playing(true, 72), "a preset did not play its own riff");
        s.run(60);
        CHECK(playing(false, 72), "the riff did not end");
        fs::remove_all(tmp / "Library" / "Riffs", ec);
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

    // Stars: a click ("code<TAB>1<TAB>count") puts one on the row's preset, for every instance and the next one, and the next
    // click takes it off. The presets an older FSVR rated 4 or 5 get theirs the first time.
    {
        int count = 0;
        auto click = [&](Rig& s, const char* kind, const std::string& code) {
            s.st->setData(std::string("live.star.click.") + kind, code + "\t1\t" + std::to_string(++count));
        };
        auto stars = [](Rig& s, const char* perf, const char* voice) {
            CHECK(s.until([&] { return s.data("live.star.perf") == perf && s.data("live.star.voice") == voice; }, 5000), "the stars are \"%s\" and \"%s\", not \"%s\" and \"%s\"",
                  s.data("live.star.perf").c_str(), s.data("live.star.voice").c_str(), perf, voice);
        };
        fs::remove(tmp / "library-state.json", ec);
        std::ofstream(tmp / "Ratings.json") << "{\"pda21e2e4230a2b61\": 4, \"p7469583f8085b269\": 3}";   // A002 and A004
        {
            Rig s;
            stars(s, "A002\t1\n", "");
            click(s, "perf", "A003");
            click(s, "voice", "A001");
            stars(s, "A002\t1\nA003\t1\n", "A001\t1\n");
            click(s, "perf", "A002");
            stars(s, "A003\t1\n", "A001\t1\n");
        }
        {
            Rig s;
            stars(s, "A003\t1\n", "A001\t1\n");
            click(s, "perf", "A003");
            click(s, "voice", "A001");
            stars(s, "", "");
        }
    }

    // Own tags: added, listed in the menu, shown alone, and taken off again
    {
        Rig s;
        auto tag = [&](const char* code, const std::string& was, const std::string& now) {
            s.st->setData("item.context", std::string("0\t") + code + "\t");
            s.st->setData("item.tags", "?");
            s.st->setData("tags.request", "open");
            CHECK(s.until([&] { return s.data("item.tags") == was; }), "%s has the tags \"%s\", not \"%s\"", code, s.data("item.tags").c_str(), was.c_str());
            s.st->setData("item.tags", now);
            s.st->setData("tags.request", "ok");
            s.until([&] { return s.data("tags.request").empty(); });
        };
        tag("A002", "", "warm,  for the gig ,warm");
        tag("A004", "", "warm");
        CHECK(s.until([&] { return s.data("live.tag.menu") == "Any Tag\tbrowse.tag=\nfor the gig\tbrowse.tag=for the gig\nwarm\tbrowse.tag=warm\n"; }), "the menu is \"%s\"", s.data("live.tag.menu").c_str());
        s.st->setData("browse.tag", "warm");
        CHECK(s.until([&] { return s.lines("live.browse.perf.list") == 2; }), "\"warm\" lists %d performances", s.lines("live.browse.perf.list"));
        tag("A002", "warm, for the gig", "");
        CHECK(s.until([&] { return s.lines("live.browse.perf.list") == 1 && s.data("live.tag.menu") == "Any Tag\tbrowse.tag=\nwarm\tbrowse.tag=warm\n"; }), "with A002's tags off \"warm\" lists %d",
              s.lines("live.browse.perf.list"));
        tag("A004", "warm", "");
        s.st->setData("browse.tag", "");
        CHECK(s.until([&] { return s.lines("live.browse.perf.list") == 384; }), "with no tag the list holds %d performances", s.lines("live.browse.perf.list"));
        // a preset of a .syx keeps them, its star and its colour when the bank becomes a folder, and then under another name
        std::vector<uint8_t> named = exported.syx;
        const std::string one = "Tagged One  ";
        std::copy(one.begin(), one.end(), named.begin() + 9);
        writeBytes(tmp / "Library" / "Tagged.syx", named);
        auto code = [&](const char* name) { return "U" + std::to_string(rowOf(s, "perf.user.list", name)); };
        CHECK(s.until([&] { return rowOf(s, "bank.list", "Tagged") > 0; }), "Tagged.syx is not in the list");
        const std::string row = std::to_string(rowOf(s, "bank.list", "Tagged"));
        s.set("browse.bank", std::atoi(row.c_str()));
        tag(code("Tagged One").c_str(), "", "mine");
        s.st->setData("item.request", "star");
        s.st->setData("mark.request", "3");
        auto marked = [&](const char* name) {
            return s.until([&] { return s.data("live.star.perf") == code(name) + "\t1\n" && s.data("live.mark.perf") == code(name) + "\t3\n" && s.data("live.tag.menu").find("mine") != std::string::npos; });
        };
        CHECK(marked("Tagged One"), "the star is \"%s\", the colour \"%s\"", s.data("live.star.perf").c_str(), s.data("live.mark.perf").c_str());
        s.st->setData("bank.context", row + "\tTagged\t\t\tSysEx");
        s.until([] { return false; }, 200);
        s.st->setData("bank.request", "editable");
        CHECK(s.until([&] { return fs::exists(tmp / "Library" / "Tagged" / "001 Tagged One.synp"); }) && marked("Tagged One"), "in the folder the star is \"%s\", the colour \"%s\"",
              s.data("live.star.perf").c_str(), s.data("live.mark.perf").c_str());
        s.st->setData("item.context", "0\t" + code("Tagged One") + "\tTagged One");
        CHECK(s.until([&] { return s.data("item.name") == "Tagged One" && s.is("item.readonly", 0); }), "the folder's preset is read only");
        s.st->setData("item.new_name", "Tagged Two");
        s.st->setData("item.request", "rename");
        CHECK(s.until([&] { return rowOf(s, "perf.user.list", "Tagged Two") > 0; }) && marked("Tagged Two"), "Rename said \"%s\"", s.data("live.message").c_str());
        s.st->setData("item.tags", "?");
        CHECK(s.until([&] { s.st->setData("tags.request", "open"); return s.data("item.tags") == "mine"; }), "renamed, its tags are \"%s\"", s.data("item.tags").c_str());
        fs::remove_all(tmp / "Library" / "Tagged", ec);
    }

    // The feature filter, on the factory's performances
    {
        Rig s;
        const std::pair<int, int> features[] = {{1, 32}, {2, 203}, {3, 129}, {4, 16}};   // FSEQ, Formant, Unvoiced, Mono
        for (auto& f : features) {
            s.set("browse.find.feature", f.first);
            CHECK(s.until([&] { return s.lines("live.browse.perf.list") == f.second; }), "feature %d shows %d performances, not %d", f.first, s.lines("live.browse.perf.list"), f.second);
        }
        s.set("browse.find.feature", 0);

        // Similar: other presets of every bank, and its list again when it is off
        CHECK(s.until([&] { return s.lines("live.browse.perf.list") == 384; }), "with no feature the list holds %d performances", s.lines("live.browse.perf.list"));
        s.set("browse.perf", 2);
        CHECK(s.until([&] { return s.data("live.lcd.perf") == "A002 Shaman"; }), "the second row loaded \"%s\"", s.data("live.lcd.perf").c_str());
        s.set("browse.similar.perf", 1);
        CHECK(s.until([&] { return s.data("live.message").find(" presets like \"Shaman\"") != std::string::npos; }), "Similar said \"%s\"", s.data("live.message").c_str());
        const int alike = std::atoi(s.data("live.message").c_str());   // of synp's 200, a sysex that two banks hold counts once
        CHECK(alike > 100 && s.until([&] { return s.lines("live.browse.perf.list") == alike; }) && s.data("live.browse.perf.list").find("\tShaman\t") == std::string::npos, "Similar lists %d performances, not %d", s.lines("live.browse.perf.list"), alike);
        s.set("browse.similar.perf", 0);
        CHECK(s.until([&] { return s.lines("live.browse.perf.list") == 384; }), "with no feature the list holds %d performances", s.lines("live.browse.perf.list"));
    }

    // Colours and junk: a dot in the list, one colour alone, and junk only where it is asked for
    {
        Rig s;
        auto mark = [&](const char* code, const char* m, const std::string& now, int rows) {
            s.st->setData("item.context", std::string("0\t") + code + "\t");
            s.st->setData("mark.request", m);
            CHECK(s.until([&] { return s.data("live.mark.perf") == now && s.lines("live.browse.perf.list") == rows; }), "mark %s on %s: \"%s\", %d performances", m, code,
                  s.data("live.mark.perf").c_str(), s.lines("live.browse.perf.list"));
        };
        mark("A002", "3", "A002\t3\n", 384);
        mark("A002", "5", "A002\t5\n", 384);
        mark("A004", "1", "A002\t5\nA004\t1\n", 384);
        mark("A003", "8", "A002\t5\nA004\t1\n", 383);
        auto shows = [&](int choice, const char* name) {
            s.set("browse.mark", choice);
            CHECK(s.until([&] { return s.lines("live.browse.perf.list") == 1 && rowOf(s, "live.browse.perf.list", name, 1) == 1; }), "colour %d lists %d performances", choice, s.lines("live.browse.perf.list"));
        };
        shows(5, "Shaman");
        shows(8, "Nightmare");
        mark("A003", "8", "", 0);
        s.set("browse.mark", 0);
        mark("A002", "0", "A004\t1\n", 384);
        mark("A004", "0", "", 384);
        // several picked take it together, and so do those dropped on a colour; All takes it off
        s.st->setData("live.browse.perf.picked", "A005\nA006\nA007");
        mark("A006", "2", "A005\t2\nA006\t2\nA007\t2\n", 384);
        auto drop = [&](const char* key, const char* what) { s.st->setData(key, what); };
        drop("mark.drop", "4\tcopy\t1\tA005,A008\t4");
        CHECK(s.until([&] { return s.data("live.mark.perf") == "A005\t4\nA006\t2\nA007\t2\nA008\t4\n"; }), "two dropped on green: \"%s\"", s.data("live.mark.perf").c_str());
        drop("mark.drop", "\tcopy\t2\tA005,A006,A007,A008\t0");
        CHECK(s.until([&] { return s.data("live.mark.perf").empty(); }), "four dropped on All: \"%s\"", s.data("live.mark.perf").c_str());
        // their tags: those added in the dialog go to each, which keeps its own
        s.st->setData("live.browse.perf.picked", "");
        auto tags = [&](const char* code, const char* was, const char* now) {
            s.st->setData("item.context", std::string("0\t") + code + "\t");
            s.st->setData("item.tags", "?");
            s.st->setData("tags.request", "open");
            CHECK(s.until([&] { return s.data("item.tags") == was; }), "%s has the tags \"%s\", not \"%s\"", code, s.data("item.tags").c_str(), was);
            s.st->setData("item.tags", now);
            s.st->setData("tags.request", "ok");
            s.until([&] { return s.data("tags.request").empty(); });
        };
        tags("A005", "", "one");
        s.st->setData("live.browse.perf.picked", "A005\nA006");
        tags("A006", "", "both");
        s.st->setData("live.browse.perf.picked", "");
        tags("A005", "one, both", "");
        tags("A006", "both", "");
        // dropped on a category: a folder's presets take it, a read-only bank's say why not
        fsvr::PatchFile p;
        fsvr::setSysex(p, exported.syx);
        fs::create_directories(tmp / "Library" / "Cats", ec);
        for (const char* name : {"One.synp", "Two.synp"}) writeBytes(tmp / "Library" / "Cats" / name, fsvr::writePatchFile(p));
        CHECK(s.until([&] { return rowOf(s, "bank.list", "Cats") > 0; }), "the folder is not in the list");
        s.set("browse.bank", rowOf(s, "bank.list", "Cats"));
        CHECK(s.until([&] { return s.lines("live.browse.perf.list") == 2; }), "the folder lists %d performances", s.lines("live.browse.perf.list"));
        const std::string rows = s.data("live.browse.perf.list");
        const std::string first = rows.substr(0, rows.find('\t')), second = rows.substr(rows.find('\n') + 1, rows.find('\t', rows.find('\n')) - rows.find('\n') - 1);
        drop("category.drop", ("Category Drums\tcopy\t3\t" + first + "," + second + "\t18").c_str());
        CHECK(s.until([&] { return s.data("live.message") == "2 presets are now Drums"; }) && rowOf(s, "live.browse.perf.list", "Drums", 2) == 1, "a drop on Drums said \"%s\"", s.data("live.message").c_str());
        // the Bank column has nothing to say of one bank, and does of the factory's sections
        CHECK(s.data("live.browse.perf.bank").empty() && s.data("live.browse.perf.list").find("\tCats\t") == std::string::npos, "one bank's rows name it");
        s.set("browse.bank", 0);
        CHECK(s.until([&] { return s.data("live.browse.perf.bank") == "Bank" && s.data("live.browse.perf.list").find("\tFS1R Preset B\t") != std::string::npos; }), "the factory's rows do not name their sections");
        // Clear Filters lets go of all that narrows a list
        s.set("browse.category", 3);
        s.set("browse.mark", 2);
        s.st->setData("browse.tag", "mine");
        s.st->setData("live.browse.filter", "xyzzy");
        CHECK(s.until([&] { return s.is("browse.filtered", 1) && s.lines("live.browse.perf.list") == 0 && s.data("live.browse.empty").find("Clear Filters") != std::string::npos; }), "an empty list says \"%s\"",
              s.data("live.browse.empty").c_str());
        s.st->setData("browse.clear", "1");
        CHECK(s.until([&] { return s.is("browse.filtered", 0) && s.lines("live.browse.perf.list") == 384; }) && s.is("browse.category", 0) && s.is("browse.mark", 0) && s.data("browse.tag").empty() &&
                  s.data("live.browse.filter").empty(), "Clear Filters left %d performances", s.lines("live.browse.perf.list"));
        drop("category.drop", "Category Drums\tcopy\t4\tA002\t18");
        CHECK(s.until([&] { return s.data("live.message").find("read only") != std::string::npos; }), "a factory preset dropped on Drums said \"%s\"", s.data("live.message").c_str());
        fs::remove_all(tmp / "Library" / "Cats", ec);
        // a colour's name reaches another instance, and one too long is refused
        s.st->setData("live.mark.name.3", " For the gig ");
        CHECK(s.until([&] { return s.data("live.mark.name.3") == "For the gig"; }), "the third colour is \"%s\"", s.data("live.mark.name.3").c_str());
        s.st->setData("live.mark.name.3", std::string(33, 'x'));
        CHECK(s.until([&] { return s.data("live.mark.name.3") == "For the gig"; }), "a long name left \"%s\"", s.data("live.mark.name.3").c_str());
        Rig other;
        CHECK(other.until([&] { return other.data("live.mark.name.3") == "For the gig"; }), "another instance names it \"%s\"", other.data("live.mark.name.3").c_str());
        s.st->setData("live.mark.name.3", "");
        s.until([] { return false; }, 200);
    }

    // The link to a real FS1R, the FS1R being FSVR's own engine at the far end of the Studio's wires: Detect finds
    // its two ports and its device number, edits and loads reach it, Receive brings its memory back, and what it
    // sends of its own accord is taken without going back to it.
    {
        Studio& s = studio;
        const auto status = [](Rig& x) { return x.data("live.midi.status"); };
        const auto sent = [&] { return s.count(0x00) + s.count(0x10); };
        const auto idle = [&](Rig& x) {   // until the cable has been quiet for half a second: the link sends at MIDI's pace
            for (int was = -1, now = s.count(-1); now != was; was = now, now = s.count(-1)) x.until([] { return false; }, 500);
        };
        s.panel({0xF0, 0x43, 0x10, 0x5E, 0x00, 0x00, 0x49, 0x00, 0x05, 0xF7}, false);   // the unit answers to device number 6

        Rig x;
        // An engine's performance and four voices, which is all the link keeps in step: FSVR's, and the unit's.
        const auto memoryOf = [&](const std::vector<uint8_t>& dump) {
            auto m = bulks(dump);
            m.erase(std::remove_if(m.begin(), m.end(), [](const auto& b) { return b.first == 0x60; }), m.end());
            return m;
        };
        const auto memory = [&] { x.run(2); x.proc->saving(); return memoryOf(unb64(x.data("fsvr.engine"))); };
        const auto unitMemory = [&] {
            std::vector<uint8_t> d;
            if (s.settled()) s.unit.getState(d);
            return memoryOf(d);
        };
        const auto agree = [&] { return x.until([&] { return memory() == unitMemory(); }); };
        const auto follows = [&](const std::function<void()>& act) {   // what act changes here reaches the unit
            const auto was = memory();
            act();
            return x.until([&] { return memory() != was; }) && agree();
        };
        const auto nudge = [&](const char* id) {
            const double v = x.get(id);
            x.set(id, v < x.st->def((size_t)x.at(id)).max ? v + 1 : v - 1);
        };
        CHECK(x.until([&] { return x.data("live.midi.out.items") == "Off" && x.data("live.midi.in.items") == "Off"; }),
              "a link that is off lists \"%s\" and \"%s\"", x.data("live.midi.out.items").c_str(), x.data("live.midi.in.items").c_str());
        CHECK(s.ports(0, 0), "a link that is off opened a port");

        x.st->setData("midi.request", "detect");
        CHECK(x.until([&] { return x.data("midi.out.name") == "Interface 2" && x.data("midi.in.name") == "Interface 1"; }),
              "Detect found \"%s\" and \"%s\" (%s)", x.data("midi.out.name").c_str(), x.data("midi.in.name").c_str(), status(x).c_str());
        CHECK(x.is("midi.device", 6) && x.is("midi.link", 1), "Detect left device number %g and the switch at %g", x.get("midi.device"), x.get("midi.link"));
        CHECK(status(x) == "FS1R found, device number 6", "Detect said \"%s\"", status(x).c_str());
        CHECK(x.until([&] { return x.is("midi.out", 3) && x.is("midi.in", 2) && s.ports(1, 1); }), "the link did not open the ports it found (rows %g and %g)",
              x.get("midi.out"), x.get("midi.in"));
        CHECK(x.data("live.midi.out.items") == "Off\nKeyboard\nInterface 1\nInterface 2\nInterface 3", "the outputs list \"%s\"", x.data("live.midi.out.items").c_str());
        CHECK(s.strays == 0, "the search sent %d messages that were not its question", s.strays);
        idle(x);
        CHECK(sent() == 0, "connecting sent the FS1R %d bulks and %d parameter changes", s.count(0x00), s.count(0x10));

        // an edit made while connected goes as it is made; Send takes the rest
        x.set("part.volume.p1", 77);
        CHECK(x.until([&] { return s.has({0xF0, 0x43, 0x15, 0x5E, 0x30, 0x00, 0x0B, 0x00, 77, 0xF7}); }), "part 1's volume did not go as a parameter change under device number 6");
        CHECK(memory() != unitMemory(), "one edit made the FS1R's performance FSVR's");
        x.st->setData("midi.request", "send.perf");
        CHECK(agree(), "Send Performance left the FS1R with another performance or voice (%s)", status(x).c_str());

        // edits go as parameter changes, a two-byte one whole, and a new effect type ahead of the parameters it resets
        const int bulksThen = s.count(0x00);
        CHECK(follows([&] { nudge("part.pan.p2"); nudge("fx.rev.p1"); nudge("op.2.v.eg_l3.p1"); }), "a part's, an effect's and a voice's edit did not reach the FS1R");
        CHECK(follows([&] { nudge("fx.ins.type"); }), "a new insertion type left the FS1R with other parameters");
        // Effects From, over another insertion type that already has the preset's values: only the type differs, and
        // the FS1R resets the parameters with it
        const auto effectsFrom = [&](const char* name) { x.set("fx.section.preset", choiceIn(x.data("live.fx.section.presets"), name)); };
        CHECK(follows([&] { effectsFrom("3-Band EQ>HM Enhncer / Echo>Shaman"); }), "Effects From did not reach the FS1R");
        const auto slots = [&](const std::function<void(const char*, int)>& each) {
            for (int k = 0; k < 16; ++k) each(("fx.ins.p" + std::to_string(k + 1)).c_str(), k);
        };
        double shaman[16];
        slots([&](const char* id, int k) { shaman[k] = x.get(id); });
        CHECK(follows([&] { nudge("fx.ins.type"); }), "another insertion type after Effects From left the FS1R with other parameters");
        CHECK(follows([&] { slots([&](const char* id, int k) { x.set(id, shaman[k]); }); }), "the insertion's parameters did not reach the FS1R");
        CHECK(follows([&] { effectsFrom("3-Band EQ>HM Enhncer / Echo>Shaman"); }), "Effects From left the FS1R with the insertion type's own values");
        // what has the FS1R set or limit others of its own leaves it with FSVR's all the same
        const auto put = [&](std::initializer_list<std::pair<const char*, double>> v) { for (auto& [id, n] : v) x.set(id, n); };
        const auto held = [&](int bulk, int at) {   // a byte of the unit's performance (0x10) or a part's voice (0x40)
            for (auto& [h, d] : unitMemory()) if (h == bulk) return (int)d[(size_t)at];
            return -1;
        };
        put({{"op.1.v.form.p1", 7}, {"op.1.v.mode.p1", 1}, {"op.1.u.mode.p1", 2}, {"op.2.v.form.p1", 0}, {"op.2.v.mode.p1", 0}, {"op.2.v.coarse.p1", 1},
             {"op.2.v.fine.p1", 0}, {"op.3.v.form.p1", 0}, {"op.3.v.mode.p1", 1}, {"op.3.v.coarse.p1", 12}, {"op.3.v.fine.p1", 110}, {"part.rcv_ch.p1", 0},
             {"part.rcv_max.p1", 5}, {"fseq.bank", 1}, {"fseq.number", 3}, {"fseq.part", 1}, {"fseq.start", 40}, {"fseq.delay", 20}, {"fseq.pitch_mode", 1},
             {"part.filter_sw.p1", 0}, {"part.filter_sw.p2", 0}, {"part.filter_sw.p3", 0}, {"part.filter_sw.p4", 0}, {"part.note_reserve.p1", 4},
             {"part.note_reserve.p2", 20}, {"part.note_reserve.p3", 0}, {"part.note_reserve.p4", 0}});
        idle(x);
        CHECK(agree(), "a set of edits left the FS1R with others");
        CHECK(follows([&] { put({{"op.1.v.form.p1", 0}}); }), "Form off Formant left the FS1R with another Mode");
        CHECK(follows([&] { put({{"op.2.v.mode.p1", 1}, {"op.2.v.coarse.p1", 12}, {"op.2.v.fine.p1", 110}}); }), "Fixed with its Coarse and Fine did not reach the FS1R");
        CHECK(follows([&] { put({{"op.3.v.mode.p1", 0}, {"op.3.v.coarse.p1", 31}, {"op.3.v.fine.p1", 0}}); }), "Ratio with its Coarse did not reach the FS1R");
        CHECK(follows([&] { put({{"op.3.v.coarse.p1", 3}}); }), "Coarse did not reach the FS1R");
        for (int fine : {100, 101, 110}) {   // the FS1R turns these into the next Coarse at Fine 0, which plays the same
            put({{"op.3.v.fine.p1", (double)fine}});
            idle(x);
            CHECK(held(0x40, 112 + 124 + 1) == 4 && held(0x40, 112 + 124 + 2) == 0, "Fine %d over Coarse 3 left the FS1R at Coarse %d Fine %d", fine,
                  held(0x40, 112 + 124 + 1), held(0x40, 112 + 124 + 2));
        }
        CHECK(follows([&] { put({{"op.3.v.fine.p1", 40}}); }), "Fine back under 100 left the FS1R with another Coarse");
        CHECK(follows([&] { put({{"part.rcv_ch.p1", 1}}); }), "a Receive Channel left the FS1R with another Receive Max");
        put({{"part.rcv_max.p1", 16}});
        CHECK(x.until([&] { return held(0x10, 192 + 3) == 1; }), "Receive Max Off left the FS1R's part 1 hearing channels 2 to %d", held(0x10, 192 + 3) + 1);
        CHECK(follows([&] { put({{"part.rcv_max.p1", 5}}); }), "Receive Max did not reach the FS1R");
        CHECK(follows([&] { put({{"fseq.number", 4}}); }), "another Fseq left the FS1R with its own start, pitch mode or delay");
        CHECK(follows([&] { put({{"part.note_reserve.p1", 20}, {"part.note_reserve.p2", 4}}); }), "note reserves that trade places did not reach the FS1R");
        put({{"part.note_reserve.p2", 30}});   // more than there is, until part 1 gives
        idle(x);
        CHECK(held(0x10, 192 + 52) == 12, "the FS1R reserved part 2 %d notes of the 12 left", held(0x10, 192 + 52));
        CHECK(follows([&] { put({{"part.note_reserve.p1", 2}}); }), "a note reserve that had to wait did not reach the FS1R");
        put({{"part.filter_sw.p2", 1}});       // a filter leaves fewer notes
        idle(x);
        CHECK(held(0x10, 192 + 52) == 16, "the FS1R reserved part 2 %d notes of a filter's 16", held(0x10, 192 + 52));
        CHECK(follows([&] { put({{"part.filter_sw.p2", 0}}); }), "the filter off left the FS1R with fewer notes reserved");
        CHECK(s.count(0x00) == bulksThen, "%d edits went as bulks", s.count(0x00) - bulksThen);
        CHECK(follows([&] { put({{"fseq.bank", 0}, {"fseq.user", 1}}); }), "a user Fseq did not reach the FS1R");
        const int bulksNow = s.count(0x00);
        x.st->setData("midi.request", "send.fseq");
        CHECK(x.until([&] { return s.count(0x00) > bulksNow; }) && agree(), "Send Fseq left the FS1R with that Fseq's start, pitch mode or delay (%s)", status(x).c_str());
        // Receive Fseq brings the FS1R's into the performance as it is, which the FS1R's own stays too
        {
            memory();
            std::vector<uint8_t> fseq, dump;
            for (auto& [h, d] : bulks(unb64(x.data("fsvr.engine"))))
                if (h == 0x60) fseq = d;
            fseq[32] ^= 1;   // the first frame's pitch, to know it by
            addBulk(dump, 0x60, 0, fseq);
            std::lock_guard<std::mutex> g(s.lock);
            s.unit.loadSyx(dump.data(), dump.size(), 0, 0);
        }
        CHECK(follows([&] { put({{"fseq.part", 0}, {"fseq.start", 40}}); }), "the Fseq's part and start did not reach the FS1R");
        idle(x);
        const std::string shown = x.data("fseq.display");
        const int sentBefore = sent();
        x.st->setData("midi.request", "get.fseq");
        CHECK(x.until([&] { return x.data("fseq.display") != shown; }), "Receive Fseq brought none (%s)", status(x).c_str());
        idle(x);
        CHECK(x.is("fseq.start", 40) && x.is("fseq.part", 0) && agree(), "Receive Fseq changed the performance: start %g, part %g", x.get("fseq.start"), x.get("fseq.part"));
        CHECK(sent() == sentBefore, "Receive Fseq sent the FS1R %d messages, the last %s", sent() - sentBefore, s.last().c_str());
        // a load goes as bulks: a performance, a part's voice, and a program change the FS1R never hears
        CHECK(follows([&] { put({{"perf.bank", 0}, {"perf.program", 2}}); }), "a performance loaded here did not reach the FS1R");
        CHECK(follows([&] { nudge("part.program.p1"); }), "a part's new voice did not reach the FS1R");
        CHECK(follows([&] { x.midi({0xC0, 7}); }), "a program change's performance did not reach the FS1R");
        CHECK(!s.has({0xC0, 7}), "the FS1R heard the program change, and would load a performance of its own");
        x.set("browse.bank", 0);
        CHECK(x.until([&] { return x.lines("live.browse.perf.list") == 384; }), "the browser does not list the factory's performances");
        CHECK(follows([&] { x.set("browse.perf", 12); }) && x.is("perf.bank", 0) && x.is("perf.program", 11), "a performance clicked in the browser did not reach the FS1R (program %g)", x.get("perf.program"));
        CHECK(follows([&] { x.midi({0xB0, 0, 5}); x.midi({0xC0, 1}); }) && x.data("perf.name") == "Live 2", "a library bank's performance did not reach the FS1R (\"%s\")",
              x.data("perf.name").c_str());
        CHECK(!s.has({0xB0, 0, 5}) && !s.has({0xC0, 1}), "the FS1R heard the library's bank select or program change");
        CHECK(follows([&] { x.midi({0xF0, 0x43, 0x10, 0x5E, 0x31, 0x00, 0x02, 0x00, 0x09, 0xF7}); }), "a part's voice number from the host's sysex did not reach the FS1R");
        CHECK(s.count(0x00) > bulksThen, "three loads sent no bulk");
        // an Fseq the host picks is FSVR's to load, and the FS1R has FSVR's settings after it, the second time too
        x.midi({0xF0, 0x43, 0x10, 0x5E, 0x10, 0x00, 0x16, 0x00, 0x01, 0xF7});
        for (int k = 0; k < 2; ++k) {
            x.midi({0xF0, 0x43, 0x10, 0x5E, 0x10, 0x00, 0x17, 0x00, 0x05, 0xF7});
            idle(x);
            CHECK(x.is("fseq.number", 5 + x.st->def((size_t)x.at("fseq.number")).min) && agree(), "an Fseq the host picked left the FS1R with other settings (number %g)", x.get("fseq.number"));
        }

        // a knob goes as its controller, and one a save takes to the engine before any block does too
        const auto knobGoes = [&](int v) { return x.until([&] { return s.has({0xB0, (uint8_t)x.get("sys.cc_kn1"), (uint8_t)v}); }); };
        x.set("knob.1", 21);
        CHECK(knobGoes(21), "KN1 did not reach the FS1R");
        x.set("knob.1", 22);
        x.proc->saving();
        CHECK(knobGoes(22), "KN1 just before a save did not reach the FS1R");

        // what FSVR is played with goes on, while Thru is on
        x.midi({0x90, 60, 100});
        x.midi({0x80, 60, 0});
        CHECK(x.until([&] { return s.has({0x90, 60, 100}) && s.has({0x80, 60, 0}); }), "a note did not reach the FS1R");
        x.set("midi.thru", 0);
        x.run(2);
        x.midi({0x90, 62, 100});
        x.midi({0x80, 62, 0});
        idle(x);
        CHECK(!s.has({0x90, 62, 100}), "a note reached the FS1R with Thru off");
        x.set("midi.thru", 1);

        // Receive brings the FS1R's memory, and none of it goes back
        s.panel({0xF0, 0x43, 0x15, 0x5E, 0x31, 0x00, 0x0B, 0x00, 33, 0xF7}, false);   // part 2's volume, set at the unit and not sent
        idle(x);
        int sentThen = sent();
        x.st->setData("midi.request", "get.perf");
        CHECK(x.until([&] { return x.is("part.volume.p2", 33); }) && agree(), "Receive Performance left part 2's volume at %g", x.get("part.volume.p2"));
        idle(x);
        CHECK(sent() == sentThen, "Receive sent the FS1R %d messages of its own memory back, the last %s", sent() - sentThen, s.last().c_str());

        // the unit's own panel: FSVR follows, and says nothing back
        s.panel({0xF0, 0x43, 0x15, 0x5E, 0x32, 0x00, 0x0B, 0x00, 44, 0xF7});
        CHECK(x.until([&] { return x.is("part.volume.p3", 44); }) && agree(), "an edit at the FS1R left part 3's volume at %g", x.get("part.volume.p3"));
        idle(x);
        CHECK(sent() == sentThen, "an edit at the FS1R went back to it (%s)", s.last().c_str());

        // the unit moved to device number 9: whatever it sends says so, and FSVR addresses it by that
        s.panel({0xF0, 0x43, 0x15, 0x5E, 0x00, 0x00, 0x49, 0x00, 0x08, 0xF7}, false);
        s.panel({0xF0, 0x43, 0x18, 0x5E, 0x33, 0x00, 0x0B, 0x00, 55, 0xF7});
        CHECK(x.until([&] { return x.is("midi.device", 9) && x.is("part.volume.p4", 55); }), "the FS1R's new device number left ours at %g", x.get("midi.device"));
        CHECK(follows([&] { nudge("part.pan.p1"); }), "an edit did not reach the FS1R under its new device number");

        // the system goes when sent, and keeps the unit's own device number
        nudge("sys.tune");
        x.st->setData("midi.request", "send.system");
        const auto systemOf = [](const std::vector<uint8_t>& dump) { return std::vector<uint8_t>(dump.begin() + 9, dump.begin() + 9 + 76); };
        const auto sameSystem = [&] {   // but for the device number, which stays each one's own
            return x.until([&] {
                std::vector<uint8_t> d;
                s.unit.getState(d);
                x.proc->saving();
                std::vector<uint8_t> ours = systemOf(unb64(x.data("fsvr.engine"))), theirs = systemOf(d);
                const bool number = theirs[0x49] == 8 && ours[0x49] != 8;
                ours[0x49] = theirs[0x49] = 0;
                return number && ours == theirs;
            });
        };
        CHECK(sameSystem(), "Send System left the FS1R with other system settings, or another device number");
        {
            std::vector<uint8_t> d;
            s.unit.getState(d);
            s.panel({0xF0, 0x43, 0x18, 0x5E, 0x00, 0x00, 0x12, 0x00, (uint8_t)!d[9 + 0x12], 0xF7}, false);   // bank select receive, set at the unit
        }
        x.st->setData("midi.request", "get.system");
        CHECK(sameSystem(), "Receive System left FSVR with other system settings, or the FS1R's device number");

        // muted, FSVR plays the FS1R and is silent itself
        x.set("midi.mute", 1);
        x.run(4);
        x.peak = 0;
        x.midi({0x90, 60, 100});
        x.run(20);
        CHECK(x.peak == 0, "Mute left FSVR sounding (%g)", x.peak);
        x.set("midi.mute", 0);
        x.run(20);
        CHECK(x.peak > 0, "FSVR stayed silent with Mute off");
        x.midi({0x80, 60, 0});
        x.run(4);

        // a port that goes and comes back
        {
            std::lock_guard<std::mutex> g(s.lock);
            s.outs.erase(s.outs.begin() + 2);
        }
        CHECK(x.until([&] { return status(x) == "Interface 2 is not connected"; }), "an unplugged output reads \"%s\"", status(x).c_str());
        CHECK(x.data("live.midi.out.items") == "Off\nKeyboard\nInterface 1\nInterface 3\nInterface 2 (not connected)" && x.is("midi.out", 4),
              "an unplugged output lists as \"%s\", row %g", x.data("live.midi.out.items").c_str(), x.get("midi.out"));
        CHECK(s.ports(0, 1), "the unplugged output is still open");
        {
            std::lock_guard<std::mutex> g(s.lock);
            s.outs.insert(s.outs.begin() + 2, "Interface 2");
        }
        CHECK(x.until([&] { return status(x) == "Connected both ways" && s.ports(1, 1) && x.is("midi.out", 3); }), "the output came back as \"%s\"", status(x).c_str());

        // a port another program has, and has no more
        x.set("midi.link", 0);
        CHECK(x.until([&] { return s.ports(0, 0) && status(x) == "Not connected"; }), "the switch off left a port open (\"%s\")", status(x).c_str());
        s.busy = "Interface 1";
        x.set("midi.link", 1);
        CHECK(x.until([&] { return status(x) == "Cannot open Interface 1: another program has it"; }), "a port in use reads \"%s\"", status(x).c_str());
        CHECK(s.ports(1, 0), "the output did not open beside an input in use");
        s.busy.clear();
        CHECK(x.until([&] { return status(x) == "Connected both ways" && s.ports(1, 1); }), "the freed port reads \"%s\"", status(x).c_str());

        // a session brings the link back, and sends the FS1R nothing
        x.proc->saving();
        const std::string session = x.st->save();
        x.set("midi.link", 0);
        CHECK(x.until([&] { return s.ports(0, 0); }), "the switch off left a port open");
        sentThen = sent();
        {
            Rig y;
            y.st->load(session);
            CHECK(y.until([&] { return status(y) == "Connected both ways" && s.ports(1, 1); }), "the session's link came back as \"%s\"", status(y).c_str());
            CHECK(y.is("midi.out", 3) && y.is("midi.in", 2) && y.is("midi.device", 9), "the session's ports came back as rows %g and %g, device number %g",
                  y.get("midi.out"), y.get("midi.in"), y.get("midi.device"));
            idle(y);
            CHECK(sent() == sentThen, "a session coming back sent the FS1R %d messages", sent() - sentThen);
        }
        CHECK(s.ports(0, 0), "an instance that went left a port open");

        // the FS1R answers on a port only the host has open: the search hears it with the host's MIDI
        {
            Rig z;
            const auto cable = [&](bool viaHost, const char* unitIn) {
                std::lock_guard<std::mutex> g(s.lock);
                s.viaHost = viaHost;
                s.unitIn = unitIn;
            };
            cable(true, "Interface 2");
            z.st->setData("midi.request", "detect");
            CHECK(z.until([&] {
                std::vector<std::vector<uint8_t>> in;
                {
                    std::lock_guard<std::mutex> g(s.lock);
                    in.swap(s.host);
                }
                for (auto& m : in) z.proc->midi(0, m.data(), (int)m.size());
                return z.data("midi.out.name") == "Interface 2";
            }), "an answer through the host's MIDI found \"%s\" (%s)", z.data("midi.out.name").c_str(), status(z).c_str());
            CHECK(z.data("midi.in.name").empty() && status(z) == "FS1R found, but the port from it is open as FSVR's own MIDI input",
                  "an answer through the host's MIDI said \"%s\"", status(z).c_str());
            cable(false, "nowhere");   // and no FS1R at all
            z.st->setData("midi.request", "detect");
            CHECK(z.until([&] { return status(z) == "No FS1R answered on 4 outputs"; }), "a search with no FS1R said \"%s\"", status(z).c_str());
            cable(false, "Interface 2");
        }
    }

    // The Effects page's preset menus. A type's menu follows its type, its presets in one list, or in submenus when there are many;
    // a pick writes its words and the caption names it; a setting no entry has reads "Custom"; the user's own
    // save, recall and delete through FxPresets.json; and Effects From writes a performance's whole section, types
    // and all.
    {
        Rig s;
        auto menu = [&](const char* blk) { return s.data(("live.fx." + std::string(blk) + ".presets").c_str()); };
        auto caption = [&](const char* blk) { return s.data(("live.fx." + std::string(blk) + ".preset_name").c_str()); };
        auto pick = [&](const char* blk, int n) { s.set(("fx." + std::string(blk) + ".preset").c_str(), n); };
        auto words = [&](const char* blk) {
            std::vector<double> v;
            for (int k = 1; k <= 16; ++k) v.push_back(s.get(("fx." + std::string(blk) + ".p" + std::to_string(k)).c_str()));
            return v;
        };
        auto line = [](const std::string& l, const std::string& sub) { return l.find(sub) != std::string::npos; };
        CHECK(s.until([&] { return !menu("rev").empty() && !s.data("live.fx.section.presets").empty(); }), "the effect preset menus were never written");
        s.set("perf.bank", 0);      // the factory's, not the Init Patch an earlier case left
        s.set("perf.program", 4);   // A005 Snow Decay: Chorus, Delay LCR, Hall1
        CHECK(s.until([&] { return s.is("fx.rev.type", 1) && s.is("fx.ins.type", 1); }), "A005 did not load (reverb %g, insertion %g)", s.get("fx.rev.type"), s.get("fx.ins.type"));
        CHECK(s.until([&] { return line(menu("rev"), "\nBasic 1\nBasic 2\n") && !line(menu("rev"), ">Basic") && !caption("rev").empty(); }),
              "Snow Decay's Hall1 menu has no Basic 1 and Basic 2, or no caption:\n%s", menu("rev").c_str());
        const std::vector<double> snow = words("rev");
        const std::string init = "Init (the FS1R's own)";
        // the firmware's own values
        pick("rev", choiceIn(menu("rev"), init));
        CHECK(s.until([&] { return caption("rev") == "Init" && words("rev") != snow; }), "Init left the reverb at \"%s\"", caption("rev").c_str());
        // a preset of the type, under its own name
        const std::string first = "Basic 2";
        pick("rev", choiceIn(menu("rev"), first));
        CHECK(s.until([&] { return caption("rev") == first && words("rev") != snow; }), "\"%s\" left the reverb at \"%s\"", first.c_str(), caption("rev").c_str());
        // a type with more than one column of them has submenus
        s.set("fx.ins.type", 5);   // Phaser1
        CHECK(s.until([&] { return line(menu("ins"), "\nStages>4-Stage 1\n") && line(menu("ins"), "\nGuitar>"); }),
              "Phaser1's menu has no submenus:\n%s", menu("ins").c_str());
        // a knob turned is no preset
        s.set("fx.rev.p1", s.get("fx.rev.p1") == 0 ? 1 : 0);
        CHECK(s.until([&] { return caption("rev") == "Custom"; }), "a turned Reverb Time left the caption at \"%s\"", caption("rev").c_str());
        // the user's own: Save as... opens the name dialog, its Save writes FxPresets.json and the menu lists it
        auto command = [&](const char* blk, const std::string& label) {   // a command line, run as its menu item runs it
            const std::string m = menu(blk);
            const size_t at = m.find(label + "\t");
            if (at == std::string::npos) return false;
            const size_t eq = m.find('=', at), end = m.find('\n', at);
            s.st->setData(m.substr(at + label.size() + 1, eq - at - label.size() - 1).c_str(), m.substr(eq + 1, end - eq - 1));
            return true;
        };
        CHECK(command("rev", "Save as..."), "Hall1's menu has no Save as...");
        CHECK(s.until([&] { return s.data("hollow.modal") == "dialog_fx_save"; }), "Save as... opened \"%s\"", s.data("hollow.modal").c_str());
        s.st->setData("hollow.modal", "");
        s.st->setData("fxp.new_name", "My Hall");
        s.st->setData("fxp.request", "save");
        CHECK(s.until([&] { return fs::exists(tmp / "FxPresets.json") && line(menu("rev"), "#Mine\nMy Hall\n") && caption("rev") == "My Hall"; }),
              "Save wrote no user preset (caption \"%s\")", caption("rev").c_str());
        const std::vector<double> mine = words("rev");
        pick("rev", choiceIn(menu("rev"), init));
        CHECK(s.until([&] { return caption("rev") == "Init"; }), "Init after the save left \"%s\"", caption("rev").c_str());
        pick("rev", choiceIn(menu("rev"), "My Hall"));
        CHECK(s.until([&] { return words("rev") == mine && caption("rev") == "My Hall"; }), "My Hall came back as \"%s\"", caption("rev").c_str());
        CHECK(command("rev", "Delete>My Hall"), "the menu has no Delete for My Hall");
        CHECK(s.until([&] { return !line(menu("rev"), "My Hall"); }), "Delete left My Hall in the menu");
        CHECK(fs::exists(tmp / "FxPresets.json") && bytes(tmp / "FxPresets.json").find("My Hall") == std::string::npos, "FxPresets.json is gone, or still has My Hall");
        // another type: its own menu, and the firmware's values for it
        s.set("fx.rev.type", 3);   // Room1
        CHECK(s.until([&] { return caption("rev") == "Init" && line(menu("rev"), "\nGarage\n"); }), "Room1 shows \"%s\"", caption("rev").c_str());
        CHECK(s.until([&] { return s.is("fx.rev.preset", 0); }), "Room1's menu marks choice %g, not its Init", s.get("fx.rev.preset"));
        // Effects From: Shaman's section onto Snow Decay, its three types and the rest
        const int shaman = choiceIn(s.data("live.fx.section.presets"), "3-Band EQ>HM Enhncer / Echo>Shaman");
        CHECK(shaman >= 0, "Effects From has no Shaman under 3-Band EQ, HM Enhncer / Echo");
        for (const char* pan : {"fx.ins.pan", "fx.var.pan", "fx.rev.pan"}) s.set(pan, s.get(pan) + (s.get(pan) > 20 ? -10 : 10));   // the section's pans, not Snow Decay's
        pick("section", shaman);
        CHECK(s.until([&] { return s.is("fx.ins.type", 21) && s.is("fx.var.type", 14) && s.is("fx.rev.type", 15) && !caption("rev").empty() && !caption("var").empty() && !caption("ins").empty() && caption("section") == "Shaman"; }),
              "Shaman's section left the types at %g, %g, %g and the captions \"%s\", \"%s\", \"%s\", \"%s\"", s.get("fx.ins.type"), s.get("fx.var.type"), s.get("fx.rev.type"),
              caption("ins").c_str(), caption("var").c_str(), caption("rev").c_str(), caption("section").c_str());
        // and it is Shaman's: loading Shaman itself moves no type, send, pan, return or EQ, and names the same three settings
        auto section = [&] {
            std::vector<double> v;
            for (int k = 0; k < (int)s.st->size(); ++k) {
                const std::string& id = s.st->def((size_t)k).id;
                const size_t p = id.rfind(".p");   // a slot word, fx.ins.p3, which the new types' own values may move; fx.ins.pan is not one
                if (id.rfind("fx.", 0) == 0 && id.find(".preset") == std::string::npos && !(p != std::string::npos && p + 2 < id.size() && std::isdigit((unsigned char)id[p + 2])))
                    v.push_back(s.st->get((size_t)k));
            }
            return v;
        };
        s.until([] { return false; }, 600);   // the engine's own values for the new types, read back, then the section's over them
        const std::vector<double> applied = section();
        const std::string names[3] = {caption("ins"), caption("var"), caption("rev")};
        s.set("perf.program", 1);   // A002 Shaman
        CHECK(s.until([&] { return s.data("perf.name") == "Shaman" && s.is("fx.rev.type", 15); }), "A002 did not load: \"%s\", program %g, types %g %g %g", s.data("perf.name").c_str(), s.get("perf.program"), s.get("fx.ins.type"), s.get("fx.var.type"), s.get("fx.rev.type"));
        CHECK(s.until([&] { return section() == applied && caption("ins") == names[0] && caption("var") == names[1] && caption("rev") == names[2] && caption("section") == "Shaman"; }),
              "Shaman's section and Shaman differ: captions \"%s\", \"%s\", \"%s\", \"%s\" were \"%s\", \"%s\", \"%s\", Shaman", caption("ins").c_str(), caption("var").c_str(),
              caption("rev").c_str(), caption("section").c_str(), names[0].c_str(), names[1].c_str(), names[2].c_str());
        // a knob turned: the section is no longer Shaman's
        s.set("fx.rev.return", s.get("fx.rev.return") > 50 ? 20 : 100);
        CHECK(s.until([&] { return caption("section") == "Custom"; }), "a turned Return left Effects From at \"%s\"", caption("section").c_str());
        // Random: another section, named, and the menu's mark on it
        for (int round = 0; round < 2; ++round) {
            const double before = s.get("fx.section.preset");
            s.st->setData("fxp.request", "random:section");
            CHECK(s.until([&] { return s.get("fx.section.preset") != before && !caption("section").empty() && caption("section") != "Custom"; }),
                  "Random left choice %g and the caption \"%s\"", s.get("fx.section.preset"), caption("section").c_str());
        }
        // saved as it is, the section has two names: the one saved, then the one picked again; the mark goes with it
        const int random = (int)s.get("fx.section.preset");
        const std::string was = caption("section");
        s.st->setData("fxp.block", "section");
        s.st->setData("fxp.new_name", "Twin");
        s.st->setData("fxp.request", "save");
        CHECK(s.until([&] { return caption("section") == "Twin" && s.is("fx.section.preset", 0); }), "the section saved reads \"%s\", choice %g",
              caption("section").c_str(), s.get("fx.section.preset"));
        pick("section", random + 1);   // Mine stands above it now
        CHECK(s.until([&] { return caption("section") == was && s.is("fx.section.preset", random + 1); }), "\"%s\" picked over its twin reads \"%s\", choice %g",
              was.c_str(), caption("section").c_str(), s.get("fx.section.preset"));
        // a session brought back clears what the processor shows: the menus and the names are written again
        const std::string rev = caption("rev");
        s.st->load(s.st->save());
        CHECK(s.until([&] { return caption("section") == was && caption("rev") == rev && !menu("section").empty() && !menu("rev").empty(); }),
              "the session came back with the captions \"%s\" and \"%s\", not \"%s\" and \"%s\"", caption("section").c_str(), caption("rev").c_str(), was.c_str(), rev.c_str());
        // two instances share FxPresets.json: a save or a delete in one keeps what the other saved since it read the file
        const fs::path file = tmp / "FxPresets.json";
        auto save = [](Rig& r, const char* name) {
            r.st->setData("fxp.block", "section");
            r.st->setData("fxp.new_name", name);
            r.st->setData("fxp.request", "save");
        };
        auto has = [&](const char* name) { return line(bytes(file), "\"" + std::string(name) + "\""); };
        Rig other;
        CHECK(other.until([&] { return line(other.data("live.fx.section.presets"), "\nTwin\n"); }), "a second instance does not list Twin");
        save(s, "From One");
        CHECK(s.until([&] { return has("From One"); }), "the first instance saved nothing");
        save(other, "From Two");
        CHECK(other.until([&] { return has("From Two"); }), "the second instance saved nothing");
        CHECK(has("Twin") && has("From One"), "the second instance's save lost the first's:\n%s", bytes(file).c_str());
        CHECK(other.until([&] { return line(other.data("live.fx.section.presets"), "\nFrom One\n"); }), "the second instance's menu has no From One after its save");
        s.st->setData("fxp.request", "delete:section:0");   // Twin, in the menu that has no From Two yet
        CHECK(s.until([&] { return !has("Twin"); }), "Delete left Twin in the file");
        CHECK(has("From One") && has("From Two"), "Delete took more than Twin:\n%s", bytes(file).c_str());
        // a file that does not parse is not written over
        const std::string good = bytes(file), broken = good.substr(0, good.size() / 2);
        writeBytes(file, std::vector<uint8_t>(broken.begin(), broken.end()));
        save(s, "From Three");
        CHECK(s.until([&] { return line(s.data("live.message"), "Cannot read"); }), "a save over a broken FxPresets.json says \"%s\"", s.data("live.message").c_str());
        CHECK(bytes(file) == broken, "a save wrote over a broken FxPresets.json");
        writeBytes(file, std::vector<uint8_t>(good.begin(), good.end()));
    }

    // Measure Sounds gives the presets listed their character, for the filter to find
    {
        Rig s;
        s.set("browse.bank", rowOf(s, "bank.list", "Templates"));
        CHECK(s.until([&] { return s.lines("live.browse.perf.list") == 7; }), "the Templates bank lists %d performances", s.lines("live.browse.perf.list"));
        s.st->setData("live.measure.request", "1");
        CHECK(s.until([&] { return s.data("live.message") == "Measured 7 sounds, 0 to go"; }, 30000), "measuring said \"%s\"", s.data("live.message").c_str());
        s.set("browse.find.character", 2);
        CHECK(s.until([&] { return s.lines("live.browse.perf.list") > 0 && s.lines("live.browse.perf.list") < 7; }, 10000), "%d of the Templates are dark", s.lines("live.browse.perf.list"));
        s.set("browse.find.character", 0);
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
    // FX Bypass, a host param of ours: the instance plays as it would with No Effects, the session keeps it,
    // Settings.json does not, and the performance's bytes are the same with it on. The two instances run block for
    // block, so their LFOs and noise stay in step.
    {
        Rig a, b;
        auto both = [&](auto done) { return a.until([&] { b.run(); return done(); }); };
        a.set("perf.program", 4);
        b.set("perf.program", 4);
        CHECK(both([&] { return a.data("perf.name") == "Snow Decay" && b.data("perf.name") == "Snow Decay"; }), "A005 did not load for the bypass");
        a.st->setData("sysex.export", (tmp / "fx_on.syx").u8string());
        CHECK(both([&] { return fs::exists(tmp / "fx_on.syx") && fs::file_size(tmp / "fx_on.syx") > 3000; }), "no export before the bypass");
        a.set("fx.bypass", 1);
        for (const char* id : {"fx.rev.type", "fx.var.type", "fx.ins.type", "fx.eq.low_gain", "fx.eq.mid_gain", "fx.eq.high_gain"}) b.set(id, 0);
        for (int k = 0; k < 20; ++k) { a.run(); b.run(); }
        a.midi({0x90, 60, 100});
        b.midi({0x90, 60, 100});
        double diff = 0, sig = 0;
        for (int k = 0; k < 60; ++k) {
            if (k == 30) { a.midi({0x80, 60, 0}); b.midi({0x80, 60, 0}); }
            a.run();
            b.run();
            for (int i = 0; i < 512; ++i) { diff = std::max(diff, (double)std::fabs(a.l[i] - b.l[i])); sig = std::max(sig, (double)std::fabs(b.l[i])); }
        }
        CHECK(sig > 1e-3 && diff == 0, "bypassed, A005 differed from itself with no effects by %g of %g", diff, sig);
        a.st->setData("sysex.export", (tmp / "fx_bypassed.syx").u8string());
        CHECK(a.until([&] { return fs::exists(tmp / "fx_bypassed.syx") && fs::file_size(tmp / "fx_bypassed.syx") > 3000; }), "no export while bypassed");
        CHECK(bytes(tmp / "fx_on.syx") == bytes(tmp / "fx_bypassed.syx"), "the bypass changed the exported dump");
        a.proc->saving();
        const std::string session = a.st->save();
        Rig c;
        c.st->load(session);
        c.run(4);
        CHECK(c.is("fx.bypass", 1), "the session brought FX Bypass back as %g", c.get("fx.bypass"));
        a.until([] { return false; }, 300);   // the worker writes Settings.json when an option moves
        CHECK(bytes(tmp / "Settings.json").find("ypass") == std::string::npos, "FX Bypass went into Settings.json");
    }

    if (!fails) std::printf("check_plugin: factory banks, sessions, Import (files, several, a folder), the bank browser, morph (off), Import Audio, program change, panic, the monitor, Save to Bank, .fsvr presets, the right-click menus, a preset's Fseq after a reopen, a host's performance bulk, a picked Fseq's settings, the part lamp, the Init and last patches, ratings, the link to a real FS1R, the effect presets, an unreadable library and FX Bypass all pass\n");
    return fails ? 1 : 0;
}
