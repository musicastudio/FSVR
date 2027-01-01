// FSVR on Hollow: the FS1R engine (fsvrLib) behind the FSVR skin. The processor is a controller for fsvr::Device and nothing more (AGENTS.md): every param is a sysex parameter change into the engine, as the skin's data/fs1r_sysex.json addresses it, and what the engine holds comes back out of its own bulk dumps. Around that sit the parts of the GUI the FS1R never had: the bank manager (factory banks and a user library of .syx files, library.h, and its Save, Import and right-click menus), the morph square (four corner voices per part, blended into the one voice the engine plays), Import Audio (audio_fseq.h) and the output monitor.
//
// Threads: the audio thread sends param changes and MIDI and renders; a worker loads patches, files and
// libraries and brings what the engine did back into the params. ctl guards what both touch (the model of
// the engine's bytes, the morph corners); the audio thread only ever try-locks it.
#include <hollow/hollow.h>
#include "core/core.h"
#include "embedded_skin.h"
#include "audio_fseq.h"
#include "bank_info.h"
#include "fsvr.h"
#include "riff_player.h"
#include "display/egview.h"
#include "engine/tuning.h"
#include "fx_presets.h"
#include "library.h"
#include "library_search.h"
#include "midi_link.h"
#include "patchfile.h"
#include "synp/synp.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>
#include <tuple>

namespace hollow {   // the factory banks, embedded by plugin/CMakeLists.txt
extern const EmbeddedFile kFactoryFiles[];
extern const size_t kFactoryFileCount;
}

namespace fsvr {

using hollow::Json;
using hollow::State;

// ---- small helpers ---------------------------------------------------------------------------------

static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static std::string b64(const uint8_t* d, size_t n) {
    std::string s;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < n ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        for (int k = 0; k < 4; ++k) s += k <= (int)std::min<size_t>(n - i, 3) ? kB64[v >> (18 - 6 * k) & 63] : '=';
    }
    return s;
}

static std::vector<uint8_t> unb64(const std::string& s) {
    std::vector<uint8_t> out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : s) {
        const char* p = std::strchr(kB64, c);
        if (!p || !c) continue;
        v = v << 6 | (uint32_t)(p - kB64);
        if ((bits += 6) >= 8) out.push_back((uint8_t)(v >> (bits -= 8)));
    }
    return out;
}

static const hollow::EmbeddedFile* factoryFile(const char* name) {
    for (size_t i = 0; i < hollow::kFactoryFileCount; ++i)
        if (!std::strcmp(hollow::kFactoryFiles[i].path, name)) return &hollow::kFactoryFiles[i];
    return nullptr;
}

static std::vector<uint8_t> factoryBytes(const char* name) {
    const hollow::EmbeddedFile* f = factoryFile(name);
    return f ? std::vector<uint8_t>(f->data, f->data + f->size) : std::vector<uint8_t>();
}

// The skin's own copy of a data file: HOLLOW_SKIN_DIR's when set (live editing), else the embedded one.
static std::string skinFile(const std::string& path) {
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)
#endif
    const char* dir = std::getenv("HOLLOW_SKIN_DIR");
    if (dir && *dir) {
        std::vector<uint8_t> b;
        if (readFile(std::string(dir) + "/" + path, b)) return std::string(b.begin(), b.end());
    }
    for (size_t i = 0; i < hollow::kSkinFileCount; ++i)
        if (path == hollow::kSkinFiles[i].path) return std::string((const char*)hollow::kSkinFiles[i].data, hollow::kSkinFiles[i].size);
    return {};
}

// The factory voice number (the EPROM's order: PrA, PrB native, PrC..PrK DX) of a part's bank and
// program bytes; -1 for off and Int (engine: bank_voice_index).
static int factoryVoice(int bank, int program) {
    program = std::clamp(program, 0, 127);
    if (bank == 2 || bank == 3) return (bank - 2) * 128 + program;
    if (bank >= 4 && bank <= 12) return 256 + (bank - 4) * 128 + program;
    return -1;
}

// ---- the engine's bytes, and where each param lives in them ----------------------------------------

enum Area { System, Performance, Voice };

struct Model {
    uint8_t sys[76] = {}, perf[400] = {}, voice[4][608] = {};
    uint8_t* area(int a, int part) { return a == System ? sys : a == Performance ? perf : voice[part]; }
    // The engine's bulk dumps (Device::getState) into these; false if one was missing.
    bool parse(const std::vector<uint8_t>& s, std::vector<uint8_t>* fseq = nullptr) {
        int seen = 0;
        for (size_t i = 0; i + 11 < s.size();) {
            if (s[i] != 0xF0) { ++i; continue; }
            size_t j = i + 1;
            while (j < s.size() && s[j] != 0xF7) ++j;
            if (j >= s.size()) break;
            const int ah = s[i + 6];
            const uint8_t* d = s.data() + i + 9;
            const size_t n = j - 1 - (i + 9);
            if (ah == 0x00 && n >= 76) { std::memcpy(sys, d, 76); seen |= 1; }
            if (ah == 0x10 && n >= 400) { std::memcpy(perf, d, 400); seen |= 2; }
            if (ah >= 0x40 && ah <= 0x43 && n >= 608) { std::memcpy(voice[ah - 0x40], d, 608); seen |= 4 << (ah - 0x40); }
            if (ah == 0x60 && fseq) fseq->assign(d, d + n);
            i = j + 1;
        }
        return seen == 63;
    }
};

struct Field {
    int h = 0, m = 0, l = 0, shift = 0, width = 0, k = 0;
    bool wide = false;
    double x = 0;                  // "x": the byte is the plain value times x
    std::vector<int> raw;          // "raw": the byte of each label
    int area = -1, part = 0, off = 0;
    bool morph = false;            // a voice field that blends between the morph corners
    double min = 0;                // the param's minimum (labels index from it)

    int word(const uint8_t* b) const {
        int v = wide ? b[off] << 7 | b[off + 1] : b[off];
        return width ? v >> shift & ((1 << width) - 1) : v;
    }
    void set(uint8_t* b, int raw7) const {
        int v = wide ? b[off] << 7 | b[off + 1] : b[off];
        if (width) {
            const int mask = ((1 << width) - 1) << shift;
            v = (v & ~mask) | (raw7 << shift & mask);
        } else {
            v = raw7;
        }
        if (wide) { b[off] = (uint8_t)(v >> 7 & 0x7F); b[off + 1] = (uint8_t)(v & 0x7F); }
        else b[off] = (uint8_t)(v & 0x7F);
    }
    int toRaw(double plain) const {
        if (!raw.empty()) return raw[(size_t)std::clamp((int)std::lround(plain - min), 0, (int)raw.size() - 1)];
        if (x) return (int)std::lround(plain * x);
        return (int)std::lround(plain) + k;
    }
    double toPlain(int r) const {
        if (!raw.empty()) {
            for (size_t i = 0; i < raw.size(); ++i)
                if (raw[i] == r) return min + (double)i;
            return min;
        }
        if (x) return r / x;
        return r - k;
    }
    bool locate() {   // area and offset from the address
        if (h == 0 && m == 0 && l < 76) { area = System; off = l; }
        else if (h == 0x10 && m == 0) { area = Performance; off = l < 0x50 ? l : 80 + l - 0x50; }
        else if (h == 0x10 && m == 1) { area = Performance; off = 128 + l; }
        else if (h >= 0x30 && h <= 0x33 && m == 0) { area = Performance; off = 192 + 52 * (h - 0x30) + l; }
        else if (h >= 0x40 && h <= 0x43 && m == 0) { area = Voice; part = h - 0x40; off = l; }
        else if (h >= 0x60 && h <= 0x63 && m < 8) { area = Voice; part = h - 0x60; off = 112 + 62 * m + l; }
        else return false;
        return off + (wide ? 1 : 0) < (area == System ? 76 : area == Performance ? 400 : 608);
    }
    static Field at(int area, int part, int off) {   // locate() backwards: the one-byte field at an offset
        Field f;
        f.area = area; f.part = part; f.off = off;
        if (area == System) f.l = off;
        else if (area == Performance && off < 192) { f.h = 0x10; f.m = off / 128; f.l = off % 128; }
        else if (area == Performance) { f.h = 0x30 + (off - 192) / 52; f.l = (off - 192) % 52; }
        else if (off < 112) { f.h = 0x40 + part; f.l = off; }
        else { f.h = 0x60 + part; f.m = (off - 112) / 62; f.l = (off - 112) % 62; }
        return f;
    }
};

// A param's entry in data/fs1r_sysex.json; false when its address is in none of the areas.
static bool readField(const Json& j, double min, Field& f) {
    f.h = j["a"][0].integer();
    f.m = j["a"][1].integer();
    f.l = j["a"][2].integer();
    f.shift = j["s"].integer();
    f.width = j["w"].integer();
    f.wide = j["wide"].flag();
    f.k = j["k"].integer();
    f.x = j["x"].num();
    for (auto& r : j["raw"].items) f.raw.push_back(r.integer());
    f.min = min;
    return f.locate();
}

static const char* const kCorner[4] = {"tl", "tr", "bl", "br"};   // A to D, the morph_edit values 0..3

// ---- the EG plots' curves ---------------------------------------------------------------------------

// The models behind the envelope plots, see "The envelopes" in docs/editor.md.
// display/egview.h calculates the curves; nothing is rendered.
// Inputs are param values: amp levels 0..99, pitch, filter and frequency levels -50..50, part offsets -64..63.
static const bool kEgModels = [] {
    auto model = [](int kind) {
        return [kind](const std::map<std::string, double>& in) {
            auto get = [&](const std::string& k, double zero) { return (in.count(k) ? in.at(k) : 0) + zero; };
            egview::Input e;
            e.egKind = kind;
            for (int i = 0; i < 4; i++) {
                e.L[i] = get("L" + std::to_string(i + 1), kind == egview::AMP ? 0 : 50);
                e.T[i] = get("T" + std::to_string(i + 1), 0);
            }
            e.init = get("init", 50);
            e.hold = get("hold", 0);
            e.timeScale = (int)get("timeScale", 0), e.velSens = (int)get("velocity", 0), e.range = (int)get("range", 0);
            static const char* const kAmp[4] = {"attack", "decay", "release", ""};
            static const char* const kPitch[4] = {"initOffset", "attackOffset", "releaseLevelOffset", "releaseOffset"};
            for (int i = 0; i < 4; i++) e.part[i] = (int)get(kind == egview::PITCH ? kPitch[i] : kAmp[i], 64);
            egview::EgCurve c = egview::curve(e);
            hollow::StageCurve out;
            out.t = std::move(c.t), out.v = std::move(c.v), out.keyOff = c.keyOff, out.corner = std::move(c.corner);
            out.lo = c.lo, out.hi = c.hi, out.db = kind == egview::AMP;
            return out;
        };
    };
    hollow::registerStageModel("fsvr.aeg", model(egview::AMP));
    hollow::registerStageModel("fsvr.peg", model(egview::PITCH));
    hollow::registerStageModel("fsvr.feg", model(egview::FILTER));
    hollow::registerStageModel("fsvr.freq", model(egview::FREQ));   // an operator's frequency EG: init, L1 its attack level, T1 and T2
    return true;
}();

// The effects' plots, see "Effects" in docs/editor.md: the params as the performance's common bytes, and fsvr::Device
// runs the effect itself on them (effectClick, effectTail, effectSweep, effectDrive, effectDynamics), or reads a filter as the engine
// designs it (effectFilter). Each block keeps its last answer, and so does each filter; the ones that can take longer than a
// frame or two, up to a second for the longest reverb, are worked out beside the editor (SlowPlots).

// The effect params, each with its place in the common bytes
static const std::vector<std::pair<int, Field>>& effectFields(const hollow::State& st) {
    static const std::vector<std::pair<int, Field>> common = [&] {   // the same params in every instance
        std::vector<std::pair<int, Field>> all;
        Json table;
        if (!hollow::parseJson(skinFile("data/fs1r_sysex.json"), table)) return all;
        for (auto& m : table.members) {
            const int i = st.indexOf(m.first);
            Field f;
            if (i >= 0 && m.first.rfind("fx.", 0) == 0 && readField(m.second, st.def((size_t)i).min, f) && f.area == Performance &&
                f.off + (f.wide ? 1 : 0) < 192)
                all.push_back({i, f});
        }
        return all;
    }();
    return common;
}

// The params whose ids start so as common bytes, the others' left 0 so that their edits cost nothing
static void effectBytes(const hollow::State& st, const std::string& own, std::array<uint8_t, 192>& bytes) {
    bytes.fill(0);
    for (auto& [i, f] : effectFields(st))
        if (st.def((size_t)i).id.rfind(own, 0) == 0) f.set(bytes.data(), f.toRaw(st.get((size_t)i)));
}

// The bytes of the block that has this type param: 0 reverb, 1 variation, 2 insertion, -1 for none.
static int blockBytes(const hollow::State& st, int type, std::array<uint8_t, 192>& bytes) {
    int block = -1;
    for (int b = 0; b < 3; b++)
        if (type >= 0 && type == st.indexOf(std::array{"fx.rev.type", "fx.var.type", "fx.ins.type"}[(size_t)b])) block = b;
    if (block < 0) return block;
    effectBytes(st, std::array{"fx.rev.", "fx.var.", "fx.ins."}[(size_t)block], bytes);
    return block;
}

// What a slow plot asks: a block's type, the numbers its axes hang on, where the pointer is, and the block's bytes.
struct PlotAsk {
    double type = 0, at = 0;
    std::vector<double> axes;
    std::array<uint8_t, 192> bytes{};
    bool fits(const PlotAsk& o) const { return type == o.type && axes == o.axes; }   // an answer to the one can stand in for the other's
    bool operator==(const PlotAsk& o) const { return fits(o) && at == o.at && bytes == o.bytes; }
};

// The plots that take up to a second, each block's worked out on a thread of its own: a drag shows the last answer until the
// next is there. An instance forgets its own before it goes, so no thread outlives the library it runs in.
template <class Got> class SlowPlots {
public:
    // work(ask, had, got) fills got and says whether there is anything; had is the last answer if only the pointer moved since
    template <class Work> hollow::Answer get(const hollow::State& st, int block, const PlotAsk& ask, Got& out, Work work) {
        const int SOON = 4, OPENING = 150;       // ms to wait: so as not to hold up a drag, and where the plot would stand empty
        std::lock_guard<std::mutex> g(lock);
        Slot& s = all[{&st, block}];
        s.take(0);
        if (!(s.has && s.ask == ask) && !s.job.valid()) {
            const bool fits = s.has && s.ask.fits(ask);
            const bool same = fits && s.ok && s.ask.bytes == ask.bytes;
            std::packaged_task<std::pair<bool, Got>()> task([ask, work, same, had = same ? s.got : Got{}] {
                std::pair<bool, Got> r;
                r.first = work(ask, same ? &had : nullptr, r.second);
                return r;
            });
            s.asked = ask;
            s.job = task.get_future();
            s.thread = std::thread(std::move(task));
            s.take(fits ? SOON : OPENING);
        }
        const bool now = s.has && s.ask == ask;
        if (now && !s.ok) return hollow::Answer::None;
        out = s.has && s.ok && s.ask.fits(ask) ? s.got : Got{};
        return now ? hollow::Answer::Ready : hollow::Answer::Late;
    }
    void forget(const hollow::State& st) {
        std::lock_guard<std::mutex> g(lock);
        for (int block = 0; block < 3; ++block) all.erase({&st, block});
    }

private:
    struct Slot {
        PlotAsk ask, asked;                      // what got answers, and what the thread is on
        Got got;
        bool has = false, ok = false;
        std::future<std::pair<bool, Got>> job;
        std::thread thread;
        void take(int ms) {
            if (!job.valid() || job.wait_for(std::chrono::milliseconds(ms)) != std::future_status::ready) return;
            std::tie(ok, got) = job.get();
            thread.join();
            ask = asked, has = true;
        }
        ~Slot() { if (thread.joinable()) thread.join(); }
    };
    std::mutex lock;
    std::map<std::pair<const hollow::State*, int>, Slot> all;
};
struct Sweep { double lo = 0, hi = 0; std::vector<float> levels; };
struct Tail { double ms = 1; std::vector<double> db; };
static SlowPlots<Sweep> sweepPlots;
static SlowPlots<Tail> tailPlots;
static SlowPlots<hollow::DriveView> drivePlots;
static SlowPlots<std::vector<float>> clickPlots;

static const bool kEffectModels = [] {
    hollow::registerEqModel("fsvr.fx_filter", [](const hollow::State& st, int param, const double* hz, int n, double* db) {
        const Field* at = nullptr;
        for (auto& [i, f] : effectFields(st))
            if (i == param) at = &f;
        if (!at) return false;
        const std::string& id = st.def((size_t)param).id;
        std::array<uint8_t, 192> bytes;
        effectBytes(st, id.substr(0, id.rfind('.') + 1), bytes);
        struct Last { std::array<uint8_t, 192> bytes{}; std::vector<double> hz, db; bool ok = false; };
        static thread_local std::map<int, Last> last;
        Last& l = last[param];
        if (l.bytes != bytes || !std::equal(hz, hz + n, l.hz.begin(), l.hz.end())) {
            l.bytes = bytes, l.hz.assign(hz, hz + n), l.db.resize((size_t)n);
            l.ok = fsvr::Device::effectFilter(bytes.data(), at->off, at->wide, hz, n, l.db.data());
        }
        std::copy(l.db.begin(), l.db.end(), db);
        return l.ok;
    });
    hollow::registerClickModel("fsvr.fx_click", [](const hollow::State& st, int type, double ms, int n, std::vector<float>& out) {
        PlotAsk ask;
        const int block = blockBytes(st, type, ask.bytes);
        if (block < 0) return hollow::Answer::None;
        if (n == 0) {
            static thread_local std::pair<std::array<uint8_t, 192>, double> last;
            if (block != 2) return hollow::Answer::None;
            if (last.first != ask.bytes) last = {ask.bytes, fsvr::Device::effectLast(ask.bytes.data())};
            out.assign(1, (float)last.second);
            return last.second > 0 ? hollow::Answer::Ready : hollow::Answer::None;
        }
        ask.type = st.get((size_t)type);
        ask.axes = {ms, (double)n};
        return clickPlots.get(st, block, ask, out, [=](const PlotAsk& a, const std::vector<float>*, std::vector<float>& peaks) {
            peaks.resize(6 * (size_t)n);
            return fsvr::Device::effectClick(a.bytes.data(), block, ms, n, peaks.data());
        });
    });
    hollow::registerSweepModel("fsvr.fx_sweep", [](const hollow::State& st, int type, hollow::SweepView& view, std::vector<float>& out) {
        PlotAsk ask;
        const int block = blockBytes(st, type, ask.bytes);
        if (block < 1) return hollow::Answer::None;
        const int show = view.show == "delay" ? 0 : view.show == "tone" ? 1 : view.show == "level" ? 2 : 3;
        ask.type = st.get((size_t)type);
        ask.axes = {(double)show, view.ms, (double)view.columns, (double)view.rows, view.lo, view.hi, view.at};
        Sweep sweep;
        const hollow::Answer answer = sweepPlots.get(st, block, ask, sweep, [=, v = view](const PlotAsk& a, const Sweep*, Sweep& s) {
            s.lo = v.lo, s.hi = v.hi;
            s.levels.resize(6 * (size_t)v.rows * (size_t)v.columns);
            if (show == 3) return fsvr::Device::effectTouch(a.bytes.data(), block, v.at, v.ms, v.columns, v.rows, v.lo, v.hi, s.levels.data());
            return fsvr::Device::effectSweep(a.bytes.data(), block, show, v.ms, v.columns, v.rows, s.lo, s.hi, s.levels.data());
        });
        if (!sweep.levels.empty()) view.lo = sweep.lo, view.hi = sweep.hi;
        out = std::move(sweep.levels);
        return answer;
    });
    hollow::registerDecayModel("fsvr.fx_tail", [](const hollow::State& st, int type, double ms, int n, const std::vector<double>& hz, std::vector<double>& left) {
        PlotAsk ask;
        const int block = blockBytes(st, type, ask.bytes);
        if (block < 0) return hollow::Answer::None;
        ask.type = st.get((size_t)type);
        ask.axes = hz;                           // and not the time: the whole of it is kept
        const size_t moments = 4096;
        Tail tail;
        const hollow::Answer answer = tailPlots.get(st, block, ask, tail, [=](const PlotAsk& a, const Tail*, Tail& t) {
            t.db.resize(hz.size() * moments);
            return fsvr::Device::effectTail(a.bytes.data(), block, (int)moments, hz.data(), (int)hz.size(), t.db.data(), t.ms);
        });
        left.assign(tail.db.empty() ? 0 : hz.size() * (size_t)n, -120);   // silence where it is over
        for (size_t i = 0; i < left.size(); ++i) {
            const double at = (double)(i % (size_t)n) / n * ms / tail.ms * moments;
            const size_t k = (size_t)at;
            const double* db = tail.db.data() + i / (size_t)n * moments;
            if (k + 1 < moments) left[i] = db[k] + (at - k) * (db[k + 1] - db[k]);
        }
        return answer;
    });
    hollow::registerDriveModel("fsvr.fx_drive", [](const hollow::State& st, int type, hollow::DriveView& view) {
        PlotAsk ask;
        const int block = blockBytes(st, type, ask.bytes);
        if (block < 1) return hollow::Answer::None;
        ask.type = st.get((size_t)type);
        ask.axes = view.in;
        ask.axes.insert(ask.axes.end(), {(double)view.time, (double)view.n});
        ask.at = view.time ? 0 : view.at;
        hollow::DriveView got;
        const hollow::Answer answer = drivePlots.get(st, block, ask, got, [block, v = view](const PlotAsk& a, const hollow::DriveView* had, hollow::DriveView& d) {
            d = had ? *had : v;                  // the curve holds while only the pointer moved: the wave alone is new
            d.at = v.at;
            d.out.resize(d.in.size());
            d.wave.resize(d.time ? 0 : 2 * 192);
            std::future<bool> gain;              // the two beside each other
            if (d.time && !had) {
                d.gain.resize(2 * (size_t)d.n);
                gain = std::async(std::launch::async, [&] { return fsvr::Device::effectDynamics(a.bytes.data(), block, d.n, d.ms, d.gain.data()); });
            }
            const bool ok = fsvr::Device::effectDrive(a.bytes.data(), block, d.in.data(), had ? 0 : (int)d.in.size(), d.out.data(), d.at, d.time ? nullptr : d.wave.data());
            return (!gain.valid() || gain.get()) && ok;
        });
        if (!got.out.empty()) view = std::move(got);
        return answer;
    });
    return true;
}();

// ---- the processor ---------------------------------------------------------------------------------

class Fsvr final : public hollow::Processor {
public:
    explicit Fsvr(State& s) : st(s), base(s.size(), 0), sel(s.size(), 0), fields(s.size()) {
        buildFields();
        factory = packs()[0].bank;
        for (size_t k = 1; k < packs().size(); ++k) lib.builtin.push_back(packs()[k].bank);
        dev.setSampleRate(fsvr::ENGINE_RATE);
        // A fresh instance is what its params say (FSVR's init performance and voice): the engine takes
        // them as whole bulks, over its own init images for the bytes no param names.
        std::vector<uint8_t> dump;
        dev.getState(dump);
        model.parse(dump);
        for (size_t i = 0; i < st.size(); ++i) {
            base[i] = sel[i] = st.get(i);
            if (fields[i].area >= 0) fields[i].set(model.area(fields[i].area, fields[i].part), fields[i].toRaw(base[i]));
        }
        for (int p = 0; p < 4; ++p)
            for (auto& c : corners[p]) std::memcpy(c.data(), model.voice[p], 608);
        pushModel();
        loadsSeen = st.loads();
        lib.rescan(true);
        libraryError();
        readOptions();
        fxLoad();
        // What the LCD and the browser name is what plays: the worker's first look loads the Init Patch (Options), else
        // that factory performance (A001), unless a session arrives first. The standalone's app brings back the state
        // it closed with as a session: Load Last Patch keeps it, and otherwise the Init Patch plays over it (restore).
        if (const std::string init = initFile(); !init.empty()) startup = init;
        else sel[(size_t)perfProgram] = std::nan("");
        st.setData("library.dir", (std::filesystem::u8path(lib.dir) / "").u8string());
        st.setData("fsvr.version", FSVR_VERSION);   // the About box's header
        st.setData("fsvr.contributors", contributors());
        followParams();
        writeLists();
        names();
        worker = std::thread([this] { run(); });
    }

    ~Fsvr() override {
        sweepPlots.forget(st), tailPlots.forget(st), drivePlots.forget(st), clickPlots.forget(st);
        {
            std::lock_guard<std::mutex> g(wakeLock);
            quit = true;
        }
        wake.notify_all();
        worker.join();
    }

    void prepare(double rate, int) override {
        dev.setSampleRate(rate);
        hostRate = rate;
    }

    void midi(int frame, const uint8_t* b, int n) override {
        if (n == 1 && b[0] == 0xF8) hostClock = true;   // a host that sends clock keeps it, and the transport makes none
        queue(frame, b, n);
    }

    // A host hands a plug-in its tempo and song position, not MIDI clock (VST3, CLAP, AU), so the transport
    // makes the clock a Formant Sequence on MIDI clock steps by: 24 a quarter note at the song position's own
    // quarter notes while the host plays, and a Start where it starts (#108).
    // Each clock goes once. One on the edge of two blocks is the end of the first and the start of the second, two
    // roundings of one number, and blocks that each placed their own clocks sent it twice or not at all. So the
    // next clock's number is kept from block to block, and a clock within a thousandth of a frame of a frame is on
    // that frame; one the position is already past, by that thousandth or by a host's wander, goes on the block's
    // first. The song position gives the number anew where playing starts and where it is more than half a clock
    // from where the last block ended: a loop, or another place in the song. A tempo of a clock a frame or more, a
    // position of 2^52 clocks or more, where a double stops counting single clocks, and a NaN for either are a host
    // that is not playing.
    void transportClock(int frames) {
        const double perFrame = transport.tempo / 60.0 * 24.0 / hostRate, c0 = transport.beats * 24.0;
        const bool on = !hostClock && transport.valid && transport.playing && perFrame > 0 && perFrame < 1 && std::fabs(c0) < 0x1p52, was = playing;
        if (on && !playing) { const uint8_t s = 0xFA; queue(0, &s, 1); }
        playing = on;
        if (!on) return;
        if (!was || std::fabs(c0 - clockEnd) > 0.5) nextClock = std::ceil(c0 - 1e-3 * perFrame);
        clockEnd = c0 + perFrame * frames;
        const uint8_t c = 0xF8;
        for (double f; (f = std::floor((nextClock - c0) / perFrame + 1e-3)) < frames; nextClock += 1) queue((int)std::max(f, 0.0), &c, 1);
    }

    void queue(int frame, const uint8_t* b, int n) {   // by time, after those of the same frame
        if (n <= 0 || events >= kEvents || used + (size_t)n > arena.size()) return;
        std::memcpy(arena.data() + used, b, (size_t)n);
        int at = events++;
        for (; at > 0 && ev[at - 1].frame > frame; --at) ev[at] = ev[at - 1];
        ev[at] = {frame, used, n};
        used += (size_t)n;
    }

    void process(const float* const*, float* const* out, int frames) override {
        const tuning::NoDenormals flush;
        if (const int s = (int)std::lround(get(speed)); s != speedSent) dev.setSpeed(speedSent = s);
        if (const int f = (int)std::lround(get(filter32)); f != filter32Sent) dev.setFilterPoly32((filter32Sent = f) != 0);
        if (const int n = (int)std::lround(get(polyOpt)); n != polySent) dev.setPolyphony(kPoly[polySent = std::clamp(n, 0, 3)]);
        // FX Bypass, ours: a host param kept with the project, never in a patch or a dump.
        if (const int b = (int)std::lround(get(fxBypass)); b != fxBypassSent) dev.setFxBypass((fxBypassSent = b) != 0);
        // Panic goes here and not from the worker, which can be late and would silence a note played after it.
        if (const int p = (int)std::lround(get(panic)); p != panicSent && (panicSent = p) != 0) riff.stop(), dev.allNotesOff();
        // Master Volume, ours: a level on FSVR's output, 64 unity and 24 dB down at 0 and up at 128 (#67).
        if (const double g = get(masterVol); g != gainSent) dev.setGain(std::pow(10.0, ((gainSent = g) - 64.0) * 24.0 / 64.0 / 20.0));
        std::unique_lock<std::mutex> lk(ctl, std::try_to_lock);
        const unsigned loads = st.loads();
        const bool live = lk.owns_lock() && !(loads & 1) && loads == loadsSeen;
        if (live) syncParams();
        transportClock(frames);
        riff.run(frames, hostRate, [&](int frame, const uint8_t* b, int n) {
            st.midiIn(b, n);
            queue(frame, b, n);
        });
        int at = 0;
        for (int e = 0; e < events; ++e) {
            const int t = std::clamp(ev[e].frame, at, frames);
            if (t > at) dev.process(out[0] + at, out[1] + at, t - at);
            at = t;
            handle(arena.data() + ev[e].at, ev[e].n, live);
        }
        events = 0;
        used = 0;
        if (at < frames) dev.process(out[0] + at, out[1] + at, frames - at);
        lk = {};
        if (link.sends() && get(midiMute) != 0)   // the FS1R is what sounds
            for (int c = 0; c < 2; ++c) std::fill(out[c], out[c] + frames, 0.0f);
        const size_t r = ringAt;
        for (int i = 0; i < frames; ++i) ring[(r + (size_t)i) % ring.size()] = 0.5f * (out[0][i] + out[1][i]);
        ringAt = (r + (size_t)frames) % ring.size();
        st.setVoices(dev.activeVoices());
        while (dev.nextMidiOut(outMsg))
            if (sendMidi) sendMidi(std::max(frames - 1, 0), outMsg.data(), (int)outMsg.size());
    }

    // The engine and the morph corners go into the saved instance as text data.
    void saving() override {
        std::lock_guard<std::mutex> g(ctl);
        step();   // a session or a program change the worker has not reached yet is part of what is saved
        if (st.loads() == loadsSeen) syncParams(false);   // and so is an edit no block has taken to the engine yet
        std::vector<uint8_t> dump;
        dev.getState(dump);
        st.setData("fsvr.engine", b64(dump.data(), dump.size()));
        std::vector<uint8_t> c;
        for (auto& part : corners)
            for (auto& v : part) c.insert(c.end(), v.begin(), v.end());
        st.setData("fsvr.morph", b64(c.data(), c.size()));
    }

private:
    State& st;
    fsvr::Device dev;
    std::vector<double> base;          // each param's value as the engine last had it (the audio thread's)
    std::vector<double> sel;           // and as the worker last acted on it (loads, pages, requests)
    std::vector<Field> fields;
    std::vector<int> fieldParams;      // params with a field, in skin order
    // The operators' amplitude envelopes, for the Envelopes page's links: [part][voiced, unvoiced][operator].
    // The bias stays each operator's own.
    static constexpr const char* kEgNames[] = {"l1", "l2", "l3", "l4", "t1", "t2", "t3", "t4", "hold", "time_scale"};
    using Envelope = std::array<int, std::size(kEgNames)>;
    Envelope envelopes[4][2][8];
    struct EnvelopeOf { int part, layer, op; };
    std::map<int, EnvelopeOf> envelopeOf;   // and which one a param belongs to
    int egLink[8];
    std::vector<int> voiceParams[4];   // a part's voice params
    Model model;
    std::array<std::array<uint8_t, 608>, 4> corners[4];
    int lastCorner[4] = {0, 0, 0, 0};  // the corner the pages show with Edit All
    Bank factory;
    Library lib;
    std::mutex ctl;
    unsigned loadsSeen = 0;
    double hostRate = fsvr::ENGINE_RATE;
    bool hostClock = false, playing = false;   // transportClock
    double nextClock = 0, clockEnd = 0;        // and its next clock's number, and where its last block ended, in clocks

    // params by id
    int P(const std::string& id) const { return st.indexOf(id); }
    int perfProgram = -1, perfBank = -1, perfUser = -1, perfStep = -1, fseqBank = -1, fseqNumber = -1, fseqUser = -1, fseqPart = -1, fseqPos = -1, panic = -1;
    // The Effects page's preset menus (fx_presets.h), in FxPresets' order: insertion, variation, reverb, then the
    // Effects From menu. A menu choice sets its preset param to the choice's number.
    FxPresets fxp;
    int fxPreset[FxPresets::kBlocks + 1] = {-1, -1, -1, -1};
    int fxType[FxPresets::kBlocks + 1] = {-1, -1, -1, -1}, fxSlot[FxPresets::kBlocks][16];   // a section has no type
    std::vector<int> fxSectionParams;                 // fxp.sectionParams() as param indices
    int fxShownType[FxPresets::kBlocks] = {-1, -1, -1};
    std::vector<int> fxShown[FxPresets::kBlocks];
    std::string fxApplied[FxPresets::kBlocks + 1];   // the name of what a menu last wrote, for the caption; the section's last
    std::vector<int> fxSectionShown;                  // the section the caption names
    std::mt19937 fxRandom{std::random_device{}()};    // Random's pick
    bool fxMenusStale = true, fxStale = true;         // the menus, and the captions and marks, are to be written again
    int partBank[4], partProgram[4], partUser[4], morphX[4], morphY[4], jitterX[4], jitterY[4], morphSeed[4], morphEdit[4];
    int browseBank = -1, browseAll = -1, browseCategory = -1, browsePerf = -1, browseFseq = -1, browseVoice[4], knob[4];
    int browseSimilar[2] = {-1, -1}, browseStarred = -1, browseFiltered = -1;
    int browseFocus = -1, partOn[4];   // the Parts page's voice field (the part, from 1) and its lamps
    int perfCategory = -1, edited = -1, saveBank = -1, itemCategory = -1, itemReadonly = -1, itemKind = -1, itemSeveral = -1, bankReadonly = -1;
    // The user performance, each part's user voice and the user Fseq loaded, by U number: what the browser lights.
    // The params hold the same numbers up to their 16,384, a host's range; the library has no such limit.
    int userPerf = 0, userVoice[4] = {0, 0, 0, 0}, userFseq = 0;
    std::string voiceShown[4];         // each part's voice name as last published (part.voice.pN)
    std::string lcdShown;              // the LCD's performance line as last published (live.lcd.perf)
    // Options (page_options): kept for every instance, not with a session, in <Documents>/FSVR/Settings.json under
    // these keys, then "scale", the GUI scale a new window opens at
    static constexpr std::pair<const char*, const char*> kOptions[] = {
        {"keysTop", "gui.keys_top"}, {"egModern", "gui.eg_modern"}, {"loadLast", "opt.load_last"}, {"speed", "opt.speed"}, {"filter32", "opt.filter32"},
        {"poly", "opt.poly"}};
    static constexpr size_t kScale = sizeof kOptions / sizeof kOptions[0];
    static constexpr int kPoly[4] = {32, 64, 96, 128};   // opt.poly's steps, the voices Device::setPolyphony gets
    double options[kScale + 1] = {};   // as Settings.json has them
    int loadLast = -1, speed = -1, filter32 = -1, polyOpt = -1, masterVol = -1, fxBypass = -1;
    int speedSent = -1, filter32Sent = -1, polySent = -1, fxBypassSent = 0, panicSent = 0;   // the audio thread's: the speed, filter voices, polyphony, bypass and panic the engine has
    double gainSent = -1;                                    // and the Master Volume it has
    bool standalone = st.data("live.standalone") == "1";   // the format layer says so before we start
    std::string startup;               // the patch file a fresh instance plays first, if not A001
    bool restoredOnce = false;         // a session has come back since we started
    const std::chrono::steady_clock::time_point created = std::chrono::steady_clock::now();

    // MIDI waiting for its place in the block
    static constexpr int kEvents = 1024;
    struct Event { int frame; size_t at; int n; };
    Event ev[kEvents];
    int events = 0;
    std::vector<uint8_t> arena = std::vector<uint8_t>(1 << 17);
    size_t used = 0;
    std::vector<uint8_t> outMsg = std::vector<uint8_t>(64);
    std::array<uint8_t, 619> voiceBulk;
    int bankMsb[16], bankLsb[16];
    uint32_t noise[4] = {1, 1, 1, 1};  // per part, the morph jitter's generator
    int seedSeen[4] = {-1, -1, -1, -1};
    std::atomic<int> lastNote{-1};
    std::atomic<bool> adoptWanted{false};
    std::atomic<int> hostVoices{0};    // parts whose voice the host sent since the worker last adopted, a bit each
    enum { NoFseq, FseqPart, FseqPick };
    std::atomic<int> hostFseq{NoFseq}; // the host wrote the Fseq part, or picked an Fseq by its bank or number, for the worker to load

    // the output, for the harmonic display
    std::vector<float> ring = std::vector<float>(8192);
    std::atomic<size_t> ringAt{0};

    std::thread worker;
    std::mutex wakeLock;
    std::condition_variable wake;
    bool quit = false;
    std::atomic<bool> notify{false};   // we changed params; the host re-reads them
    // A preset in the browser: U number user of the library, else place factory of the factory's performances (kind 0),
    // voices (1) or Fseqs (2).
    struct Target {
        int kind = -1, user = 0, factory = -1;
        bool operator==(const Target& o) const { return kind == o.kind && user == o.user && factory == o.factory; }
    };
    std::vector<Target> browsed[3];    // the browser's rows: performances, voices, Fseqs
    LibrarySearch search;              // the worker's
    std::string searched;              // the text it was last asked for
    std::vector<uint8_t> fseqShown;    // the Fseq the page's display last had
    int messageTicks = 0;              // worker ticks until the status line clears
    std::string libError;              // the library's read error the status line last showed
    uint8_t waveVoice[4][608] = {};    // each part's voice as the operator panel's waves were last drawn from it
    bool waveDrawn[4] = {};
    float scopeShown[32] = {};         // the harmonics the monitor last published
    bool scopeDrawn = false;
    int levelShown[4][17] = {};        // each part's levels as last published, in hundredths: 16 operators, then the part
    std::atomic<int> perfProgrammed{-1}, voiceProgrammed[4] = {-1, -1, -1, -1};   // a program change's pick from the library, for the worker: bank << 14 | program

    fsvr::MidiLink link;               // to a real FS1R, on two ports of its own
    Model unit;                        // what that FS1R holds, as far as the link has told it
    std::atomic<bool> apart{false};    // the engine took a message the FS1R did not, and the worker has yet to read it back
    std::atomic<bool> linkStale{true}; // the switch or a port choice changed: the worker looks at the ports again
    int midiLink = -1, midiOut = -1, midiIn = -1, midiDevice = -1, midiThru = -1, midiSync = -1, midiMute = -1;
    int fxAt[3] = {-1, -1, -1};        // the three effect types' bytes in the performance
    bool widePerf[400] = {};           // the performance's bytes that start a two-byte parameter
    std::vector<std::string> outPorts, inPorts;   // the two port menus' rows after Off
    int linkTicks = 0, noteTicks = 0, sentLamp = 0, heardLamp = 0;
    unsigned sentSeen = 0, heardSeen = 0;
    std::string linkStands, linkNote;  // the status line: how the link stands, and what it last did

    // ---- setup -----------------------------------------------------------------------------------

    void buildFields() {
        Json table;
        std::string err;
        if (!hollow::parseJson(skinFile("data/fs1r_sysex.json"), table, &err)) std::fprintf(stderr, "FSVR: fs1r_sysex.json: %s\n", err.c_str());
        for (auto& m : table.members) {
            const int i = st.indexOf(m.first);
            if (i < 0) continue;
            Field f;
            if (!readField(m.second, st.def((size_t)i).min, f)) continue;
            if (f.area == Voice) {
                // Switches and choices come from the nearest corner, amounts blend (docs/editor.md, The morph square).
                const std::string& id = m.first;
                const auto& labels = st.def((size_t)i).labels;
                const bool choice = (!labels.empty() && labels.size() <= 24) || id.find(".alg.") != std::string::npos ||
                                    id.find(".fseq_track.") != std::string::npos || id.find("_ctrl.") != std::string::npos && id.find(".op.") != std::string::npos;
                f.morph = !choice;
                voiceParams[f.part].push_back(i);
            }
            if (f.area == Performance && f.wide) widePerf[f.off] = true;
            fields[(size_t)i] = f;
            fieldParams.push_back(i);
        }
        perfProgram = P("perf.program"); perfBank = P("perf.bank"); perfUser = P("perf.user"); perfStep = P("perf.step");
        fseqBank = P("fseq.bank"); fseqNumber = P("fseq.number"); fseqUser = P("fseq.user"); fseqPart = P("fseq.part"); fseqPos = P("fseq.position");
        panic = P("gui.panic");
        for (int b = 0; b <= FxPresets::kSection; ++b) fxPreset[b] = P(std::string("fx.") + FxPresets::kBlock[b] + ".preset");
        for (int b = 0; b < FxPresets::kBlocks; ++b) {
            const std::string blk = std::string("fx.") + FxPresets::kBlock[b];
            fxType[b] = P(blk + ".type");
            for (int k = 0; k < 16; ++k) fxSlot[b][k] = P(blk + ".p" + std::to_string(k + 1));
        }
        perfCategory = P("perf.category"); edited = P("gui.edited"); saveBank = P("save.bank");
        loadLast = P("opt.load_last"); speed = P("opt.speed"); filter32 = P("opt.filter32"); polyOpt = P("opt.poly"); masterVol = P("master.volume"); fxBypass = P("fx.bypass");
        itemCategory = P("item.category"); itemReadonly = P("item.readonly"); itemKind = P("item.kind"); itemSeveral = P("item.several"); bankReadonly = P("bank.readonly");
        browseMark = P("browse.mark");
        browseBank = P("browse.bank"); browseAll = P("browse.all"); browseCategory = P("browse.category"); browsePerf = P("browse.perf"); browseFseq = P("browse.fseq");
        browseFocus = P("browse.focus");
        browseStarred = P("browse.starred"); browseFiltered = P("browse.filtered");
        browseSimilar[0] = P("browse.similar.perf");
        browseSimilar[1] = P("browse.similar.voice");
        for (size_t i = 0; i < st.size(); ++i)
            if (st.def(i).id.rfind("browse.find.", 0) == 0) browseFind.push_back((int)i);
        for (int p = 0; p < 4; ++p) {
            const std::string s = "p" + std::to_string(p + 1);
            partBank[p] = P("part.bank." + s); partProgram[p] = P("part.program." + s); partUser[p] = P("part.user." + s);
            morphX[p] = P("part.morph_x." + s); morphY[p] = P("part.morph_y." + s);
            jitterX[p] = P("part.morph_jitter_x." + s); jitterY[p] = P("part.morph_jitter_y." + s);
            morphSeed[p] = P("part.morph_seed." + s); morphEdit[p] = P("part.morph_edit." + s);
            browseVoice[p] = P("browse.voice." + s);
            partOn[p] = P("part.on." + s);
            knob[p] = P("knob." + std::to_string(p + 1));
        }
        for (int op = 0; op < 8; ++op) {
            const std::string o = std::to_string(op + 1);
            egLink[op] = P("gui.eg_link." + o);
            for (int p = 0; p < 4; ++p)
                for (int layer = 0; layer < 2; ++layer)
                    for (size_t k = 0; k < std::size(kEgNames); ++k) {
                        const int i = P("op." + o + (layer ? ".u.eg_" : ".v.eg_") + kEgNames[k] + ".p" + std::to_string(p + 1));
                        envelopes[p][layer][op][k] = i;
                        envelopeOf[i] = {p, layer, op};
                    }
        }
        for (int c = 0; c < 16; ++c) bankMsb[c] = bankLsb[c] = -1;
        midiLink = P("midi.link"); midiOut = P("midi.out"); midiIn = P("midi.in"); midiDevice = P("midi.device");
        midiThru = P("midi.thru"); midiSync = P("midi.sync"); midiMute = P("midi.mute");
        for (int k = 0; k < 3; ++k)
            if (fxType[k] >= 0) fxAt[k] = fields[(size_t)fxType[k]].off;
    }

    double get(int i) const { return i >= 0 ? st.get((size_t)i) : 0; }
    void putUser(int param, int& loaded, int n) { loaded = n; put(param, n); }   // a U number, past the param's range too
    void put(int i, double v) {   // a value read back from the engine: it has it already, and no action follows
        if (i < 0 || st.loads() != loadsSeen) return;   // a session that came in meanwhile keeps its own values
        st.set((size_t)i, v);
        base[(size_t)i] = sel[(size_t)i] = st.get((size_t)i);
        notify = true;
    }
    void choose(int i, double v) {   // a value the processor picks as a user would: the engine hears it like any edit
        if (i < 0) return;
        st.set((size_t)i, v);
        sel[(size_t)i] = st.get((size_t)i);
        notify = true;
    }
    // The morph square is off until it works: every edit reaches all four corners (Edit All), so they stay
    // one voice and the blend is that voice wherever the position params sit.
    // int edit(int p) const { return std::clamp((int)std::lround(get(morphEdit[p])), 0, 4); }
    int edit(int) const { return 4; }

    // ---- to the engine ------------------------------------------------------------------------------

    // dev_ is the FS1R's device number, its own or 16 for all: the one the engine has, which for a change of the device number itself is the old one, since the engine refuses a message addressed to the new.
    void send(const Field& f, const uint8_t* bytes) { send(f, bytes, model.sys[0x49]); }
    void send(const Field& f, const uint8_t* bytes, int dev_) { dev.sendMidi(change(f, bytes, dev_ < 16 ? dev_ : 0).data(), 10); }
    // The parameter change that writes the field's value in these bytes, under a device number.
    static std::array<uint8_t, 10> change(const Field& f, const uint8_t* bytes, int number) {
        const int v = f.wide ? bytes[f.off] << 7 | bytes[f.off + 1] : bytes[f.off];
        return {{0xF0, 0x43, (uint8_t)(0x10 | number), 0x5E, (uint8_t)f.h, (uint8_t)f.m, (uint8_t)f.l, (uint8_t)(v >> 7 & 0x7F), (uint8_t)(v & 0x7F), 0xF7}};
    }

    void sendVoice(int p, const uint8_t* v) {   // one bulk to the part's voice: the engine decodes it once
        voiceBulk = {0xF0, 0x43, 0x00, 0x5E, 0x04, 0x60, (uint8_t)(0x40 + p), 0x00, 0x00};
        std::memcpy(voiceBulk.data() + 9, v, 608);
        int sum = 0;
        for (size_t i = 4; i < 617; ++i) sum += voiceBulk[i];
        voiceBulk[617] = (uint8_t)(-sum & 0x7F);
        voiceBulk[618] = 0xF7;
        dev.sendMidi(voiceBulk.data(), voiceBulk.size());
    }

    void pushModel() {   // the whole model as bulks
        for (auto& m : {bulk(0x00, 0, 0, model.sys, 76), bulk(0x10, 0, 0, model.perf, 400)}) dev.sendMidi(m.data(), m.size());
        for (int p = 0; p < 4; ++p) sendVoice(p, model.voice[p]);
    }

    // The morph corners of part p blended at (x, y) in 0..1, y up: amounts weighted by nearness to each
    // corner, everything else from the nearest.
    void blend(int p, double x, double y, uint8_t* out) const {
        x = std::clamp(x, 0.0, 1.0);
        y = std::clamp(y, 0.0, 1.0);
        const double w[4] = {(1 - x) * y, x * y, (1 - x) * (1 - y), x * (1 - y)};
        const int near = (int)(std::max_element(w, w + 4) - w);
        std::memcpy(out, corners[p][near].data(), 608);
        for (int i : voiceParams[p]) {
            const Field& f = fields[(size_t)i];
            if (!f.morph) continue;
            double v = 0;
            for (int c = 0; c < 4; ++c) v += w[c] * f.word(corners[p][c].data());
            f.set(out, (int)std::lround(v));
        }
    }
    void position(int p, double& x, double& y) const { x = get(morphX[p]) / 100; y = get(morphY[p]) / 100; }
    bool cornersDiffer(int p) const {
        for (int c = 1; c < 4; ++c)
            if (corners[p][c] != corners[p][0]) return true;
        return false;
    }

    // The part's blended voice to the engine, when it differs from what the engine has.
    void remorph(int p) {
        uint8_t v[608];
        double x, y;
        position(p, x, y);
        blend(p, x, y, v);
        if (std::memcmp(v, model.voice[p], 608) == 0) return;
        std::memcpy(model.voice[p], v, 608);
        sendVoice(p, v);
    }

    // An edit to a linked operator's envelope gives the other linked operators the whole envelope, same part and layer.
    template <class Changed> void copyToLinked(int i, Changed&& changed) {
        const auto it = envelopeOf.find(i);
        if (it == envelopeOf.end()) return;
        const auto [part, layer, op] = it->second;
        if (get(egLink[op]) == 0) return;
        const Envelope& from = envelopes[part][layer][op];
        for (int o = 0; o < 8; ++o) {
            if (o == op || get(egLink[o]) == 0) continue;
            const Envelope& to = envelopes[part][layer][o];
            for (size_t k = 0; k < from.size(); ++k) {
                const double v = base[(size_t)from[k]];
                if (base[(size_t)to[k]] == v) continue;
                st.set((size_t)to[k], v);
                changed(to[k], v);
                notify = true;
            }
        }
    }

    // Audio thread, or saving(): every param that moved since the engine last heard of it.
    void syncParams(bool audio = true) {
        bool morphed[4] = {false, false, false, false};
        auto changed = [&](int i, double v) {
            base[(size_t)i] = v;
            if (edited >= 0) st.set((size_t)edited, 1);   // the performance differs from what was loaded or saved
            const Field& f = fields[(size_t)i];
            const int raw = f.toRaw(v);
            if (f.area != Voice) {
                uint8_t* b = model.area(f.area, 0);
                const int heard = model.sys[0x49];
                f.set(b, raw);
                send(f, b, heard);
                // A new effect type brings its own parameters, which the engine puts into the performance
                // when it renders, before the worker's next step reads them back. An FS1R on the link sets
                // them itself when the type reaches it, so its copy follows them as it does a host's change.
                if (i == fxType[0] || i == fxType[1] || i == fxType[2]) adoptWanted = true;
                return;
            }
            const int p = f.part, e = edit(p);
            for (int c = 0; c < 4; ++c)
                if (e == 4 || e == c) f.set(corners[p][c].data(), raw);
            if (!f.morph) {   // a choice: the nearest corner's, the rest by the blend
                morphed[p] = true;
                return;
            }
            double x, y;
            position(p, x, y);
            const double w[4] = {(1 - x) * y, x * y, (1 - x) * (1 - y), x * (1 - y)};
            double b = 0;
            for (int c = 0; c < 4; ++c) b += w[c] * f.word(corners[p][c].data());
            if ((int)std::lround(b) == f.word(model.voice[p])) return;
            f.set(model.voice[p], (int)std::lround(b));
            send(f, model.voice[p]);
        };
        for (int i : fieldParams) {
            const double v = st.get((size_t)i);
            if (v == base[(size_t)i]) continue;
            const bool first = std::isnan(base[(size_t)i]);   // a session's params going out, not an edit
            changed(i, v);
            if (!first) copyToLinked(i, changed);
        }
        for (int p = 0; p < 4; ++p) {
            // the morph square is off: a position change moves nothing
            // for (int i : {morphX[p], morphY[p]})
            //     if (i >= 0 && st.get((size_t)i) != base[(size_t)i]) {
            //         base[(size_t)i] = st.get((size_t)i);
            //         morphed[p] = true;
            //     }
            if (morphed[p]) remorph(p);
            if (knob[p] >= 0 && st.get((size_t)knob[p]) != base[(size_t)knob[p]]) {   // KN1..KN4 on their control numbers
                base[(size_t)knob[p]] = st.get((size_t)knob[p]);
                const int cc = model.sys[0x16 + p], v = std::clamp((int)std::lround(base[(size_t)knob[p]]), 0, 127);
                for (int ch : listeningChannels()) {
                    const uint8_t m[3] = {(uint8_t)(0xB0 | ch), (uint8_t)cc, (uint8_t)v};
                    dev.sendMidi(m, 3);
                    if (get(midiSync) == 0) continue;
                    if (audio) link.play(m, 3);   // only ever one thread's, so a save's goes the way edits do
                    else link.send(std::vector<uint8_t>(m, m + 3));
                }
            }
        }
    }

    // ---- MIDI --------------------------------------------------------------------------------------

    int perfChannel() const { return model.sys[0x09]; }   // 0..15, 16 all, 127 off
    bool listens(int p, int ch) const {                    // Synth::part_listens
        const int rc = model.perf[192 + 52 * p + 4], mx = model.perf[192 + 52 * p + 3], pc = perfChannel();
        if (rc == 0x7F) return false;
        if (rc == 0x10) return pc == 0x10 || (pc != 0x7F && ch == pc);
        if (p < 2 && rc <= 0x0F && mx <= 0x0F && mx > rc) return ch >= rc && ch <= mx;   // Rcv Max, parts 1 and 2 (Part::rcvMax)
        return rc == ch;
    }
    std::vector<int> listeningChannels() const {
        std::vector<int> out;
        for (int ch = 0; ch < 16; ++ch)
            for (int p = 0; p < 4; ++p)
                if (listens(p, ch)) { out.push_back(ch); break; }
        return out;
    }

    void handle(const uint8_t* b, int n, bool live) {
        if (link.probe(b, (size_t)n)) return;   // a search for the FS1R, overheard
        const bool passed = pass(b, n);
        const int st8 = b[0] & 0xF0, ch = b[0] & 0x0F;
        if (b[0] == 0xF0) {                       // a patch or parameter change from an editor
            const bool native = n >= 9 && b[1] == 0x43 && b[3] == 0x5E, change = native && (b[2] & 0xF0) == 0x10, dump = native && (b[2] & 0xF0) == 0;
            const int ah = change ? b[4] : native ? b[6] : -1;
            if (ah >= 0x40 && ah <= 0x43) hostVoices.fetch_or(1 << (ah - 0x40));   // a part's voice
            dev.sendMidi(b, (size_t)n);
            const int own = model.sys[0x49];   // the device number, 16 for all
            if (change && (own == 16 || own == (b[2] & 0x0F)) && ah == 0x10 && b[5] == 0) {
                int none = NoFseq;
                if (b[6] == 0x16 || b[6] == 0x17) hostFseq = FseqPick;
                else if (b[6] == 0x15) hostFseq.compare_exchange_strong(none, FseqPart);   // a pick loads it anyway
            }
            if (dump && (ah == 0x10 || ah == 0x60)) hostFseq = NoFseq;   // a whole performance or Fseq after the pick replaces it
            reread(passed);
            return;
        }
        if (st8 == 0x90 && n >= 3 && b[2]) {
            lastNote = b[1];
            // for (int p = 0; p < 4 && live; ++p) jitter(p, ch);   // the morph square is off
        }
        if (st8 == 0xB0 && n >= 3) {
            const int cc = b[1], v = b[2];
            if (cc == 0 || cc == 32) {             // kept for the next program change, as on the unit
                (cc ? bankLsb : bankMsb)[ch] = v;
                if (!cc && v != 0x3F) bankLsb[ch] = -1;
                return;
            }
            if (cc != 64 && cc != 11) reread(passed);   // most write a part byte; the wheel moves the bytes its sets edit
        }
        // A controller source moves the part bytes its sets edit (destinations 17 to 33, Synth::ctrl_write), which
        // the editor then shows: the wheel above, and the bend and aftertouch here.
        if (st8 == 0xE0 || st8 == 0xD0 || st8 == 0xA0) reread(passed);
        if (st8 == 0xC0 && n >= 2) {
            programChange(ch, b[1]);
            return;                               // the engine loads programs only out of an EPROM
        }
        dev.sendMidi(b, (size_t)n);
    }

    // Program change as the FS1R's firmware takes it (v1.20, 0x159A8), out of the factory banks and the library's
    // Internal bank: on the performance channel a performance, on another a voice for each part there, in Multi mode or
    // with the performance channel off. Bank select MSB 1 to 127, other than the unit's 63, is the library bank of that
    // number, and LSB its next 128 programs. The Bonus bank's four sets follow the unit's own banks at MSB 63: LSB 44 to 47
    // hex their performances, 0C to 0F their voices.
    void programChange(int ch, int prog) {
        if (!model.sys[0x13]) return;              // program change receive off
        int lsb = -1;                              // the bank selected since the last one, -1 for the current bank
        const int pc = perfChannel(), msb = model.sys[0x12] ? bankMsb[ch] : -1;
        const bool perf = pc == 0x10 || pc == ch;
        const int set = msb == 0x3F ? bankLsb[ch] - (perf ? 0x44 : 0x0C) : -1;
        const bool bonus = set >= 0 && set < 4;
        const int user = bonus || (msb > 0 && msb != 0x3F) ? msb : 0;
        if (msb == 0x3F && !bonus) std::swap(lsb, bankLsb[ch]);
        const int programmed = user << 14 | (bonus ? set : user ? std::max(0, bankLsb[ch]) : 0) << 7 | prog;
        if (perf) {
            const int bank = lsb >= 0x40 && lsb <= 0x43 ? lsb : get(perfBank) == 1 ? 0x40 : 0x41 + (int)get(perfProgram) / 128;
            const bool library = user || bank == 0x40;
            perfProgrammed = library ? programmed : -1;
            if (library) return;
            st.set((size_t)perfProgram, (bank - 0x41) * 128 + prog);
            st.set((size_t)perfBank, 0);
            return;
        }
        if (pc != 0x7F && !model.sys[0x08]) return;
        for (int p = 0; p < 4; ++p) {
            if (!listens(p, ch) || get(partBank[p]) == 0) continue;
            const int bank = lsb >= 0 && lsb <= 0x0B ? lsb + 1 : (int)get(partBank[p]);
            const bool library = user || bank == 1;
            voiceProgrammed[p] = library ? programmed : -1;
            if (library) continue;
            st.set((size_t)partProgram[p], prog + 1);
            st.set((size_t)partBank[p], bank);
        }
    }

    // Morph random: each note nudges the part's position by up to the random amounts, from its seed.
    void jitter(int p, int ch) {
        const double jx = get(jitterX[p]) / 100, jy = get(jitterY[p]) / 100;
        if ((jx <= 0 && jy <= 0) || !listens(p, ch) || !cornersDiffer(p)) return;
        const int seed = (int)get(morphSeed[p]);
        if (seed != seedSeen[p]) { seedSeen[p] = seed; noise[p] = 2654435761u * (uint32_t)(seed + 1); }
        auto rnd = [&] { noise[p] = noise[p] * 1664525u + 1013904223u; return (noise[p] >> 8) / double(1 << 24) * 2 - 1; };
        double x, y;
        position(p, x, y);
        const double dx = rnd() * jx, dy = rnd() * jy;
        uint8_t v[608];
        blend(p, x + dx, y + dy, v);
        if (std::memcmp(v, model.voice[p], 608) == 0) return;
        std::memcpy(model.voice[p], v, 608);
        sendVoice(p, v);
    }

    // ---- the worker --------------------------------------------------------------------------------

    void run() {
        auto tick = std::chrono::steady_clock::now();
        int n = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> w(wakeLock);
                if (wake.wait_until(w, tick += std::chrono::milliseconds(33), [this] { return quit; })) return;
            }
            {
                std::lock_guard<std::mutex> g(ctl);
                step();
                if (std::exchange(infoDue, false)) showInfo();
            }
            if (!n) openSearch();   // here, so that a host which only looks at the plug-in opens nothing, and a request finds it open
            requests();
            linkPorts();
            if (fseqPos >= 0) st.set((size_t)fseqPos, dev.fseqPosition());   // the Fseq page's playback line
            if (++n % 30 == 0) {   // under ctl: a rescan rebuilds the banks a host's save reads
                std::lock_guard<std::mutex> g(ctl);
                if (lib.rescan()) writeLists();
                libraryError();
            }
            if (n % 10 == 0) watchOptions();
            {
                std::lock_guard<std::mutex> g(ctl);
                starClicks();
                if (search.poll()) writeRows();
                if (tagsLook != search.changes()) tagsLook = search.changes(), listTags();
            }
            if (n % 2 == 0) harmonics();
            if (n % 3 == 1) waves();
            levels();
            if (messageTicks && --messageTicks == 0) st.setData("live.message", "");
            if (notify && n % 8 == 0) {   // at most four times a second: a rescan of 3,000 params is not free for a host
                notify = false;
                if (paramsChanged) paramsChanged();
            }
        }
    }

    void step() {   // under ctl: a session that arrived, what the engine did, what the params ask for
        const unsigned loads = st.loads();
        if (loads & 1) return;   // a session is still coming in: what it has set so far is not a choice to act on
        if (loads != loadsSeen) restore(loads);
        if (!startup.empty()) {
            // A performance the host chose before this first tick is what the instance plays; the Init Patch
            // would put the user bank under it, and the selectors below would then look for the host's
            // number among the user's performances.
            bool chosen = false;
            for (int i : {perfProgram, perfBank, perfUser}) chosen |= i >= 0 && st.get((size_t)i) != sel[(size_t)i];
            if (!chosen) playInit(startup);
            startup.clear();
        }
        if (adoptWanted.exchange(false)) {
            const int host = hostFseq.exchange(NoFseq);
            const bool off = (model.perf[0x15] & 7) == 0;
            adopt(Host);
            if (host == FseqPick) loadNamedFseq();
            else if (host == FseqPart && off && (model.perf[0x15] & 7) != 0) fseqOn();
        }
        hearUnit();
        selectors();
        play(0, numbered(0, perfProgrammed.exchange(-1)), 0);
        for (int p = 0; p < 4; ++p) play(1, numbered(1, voiceProgrammed[p].exchange(-1)), p);
        if (moved(midiLink)) linkStale = true;
        picked(midiOut, "midi.out", outPorts);
        picked(midiIn, "midi.in", inPorts);
        syncUnit();
        voiceNames();
        lcdPerf();
        fxFollow();
    }

    // The LCD's performance line: the preset it was loaded as while the engine still holds that name, else the
    // engine's own name, so a performance bulk from the host or a rename shows what plays.
    void lcdPerf() {
        const std::string n = perfName(), user = st.data("perf.user.name");
        std::string s = n;
        if (get(perfBank) == 1) {
            if (trimmed(user.substr(0, 12)) == n) s = user;   // a .fsvr name can run past the 12 bytes
        } else {
            const std::string label = st.text((size_t)perfProgram, get(perfProgram));   // "A001 Zap !"
            if (label.size() > 5 && trimmed(label.substr(5)) == n) s = label;
        }
        if (s != lcdShown) st.setData("live.lcd.perf", lcdShown = s);
    }

    // The user items a session or a fresh instance names, from its params (which stop at 16,384).
    void followParams() {
        userPerf = (int)get(perfUser);
        userFseq = (int)get(fseqUser);
        for (int p = 0; p < 4; ++p) userVoice[p] = (int)get(partUser[p]);
    }

    // Each part's voice by its name, "off" for a part with no voice bank, its bank and number for one whose voice
    // has no name (an empty internal slot reads "Int 14"): the Parts page's Voice and the LCD
    // show the voice itself, whatever bank or number it came from.
    void voiceNames() {
        for (int p = 0; p < 4; ++p) {
            std::string n = "off";
            if (get(partBank[p]) != 0) {
                n.clear();
                for (int k = 0; k < 10; ++k) n += model.voice[p][k] >= 32 && model.voice[p][k] < 127 ? (char)model.voice[p][k] : ' ';
                while (!n.empty() && n.back() == ' ') n.pop_back();
                if (n.empty()) {   // no voice came back named (an empty internal slot): the bank and number, as the browser writes them
                    const int b = (int)get(partBank[p]), num = (int)get(partProgram[p]);
                    char code[16];
                    if (b == 1) std::snprintf(code, sizeof code, "Int %d", num);
                    else std::snprintf(code, sizeof code, "%c%03d", 'A' + b - 2, num);
                    n = code;
                }
            }
            if (n != voiceShown[p]) st.setData("part.voice.p" + std::to_string(p + 1), voiceShown[p] = n);
        }
    }

    // The About box's credit line for the repository's other contributors (plugin/generated/contributors.txt).
    static std::string contributors() {
        const std::vector<uint8_t> b = factoryBytes("contributors.txt");
        std::string s(b.begin(), b.end());
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
        return s;
    }

    // A session came back: the engine as it was saved, the corners too, and every param as the host holds it.
    void restore(unsigned loads) {
        loadsSeen = loads;
        startup.clear();
        // clap-wrapper's standalone loads the state it saved when it last closed, as it starts (entry.cpp); a later
        // restore is a Load State the user chose, and in a host the session is the session.
        // ponytail: "as it starts" is the first restore within 3 s of our construction
        const bool reopened = standalone && !restoredOnce && std::chrono::steady_clock::now() - created < std::chrono::seconds(3);
        restoredOnce = true;
        linkStale = true;   // the session's own ports, and the live. text the load cleared
        for (auto& v : voiceShown) v.assign(1, '\0');   // the session brought back the names it saved, maybe stale: publish ours again
        lcdShown.assign(1, '\0');                       // State::load cleared live.lcd.perf: publish it again
        fxMenusStale = fxStale = true;                  // and the effect presets' menus and captions
        const std::vector<uint8_t> eng = unb64(st.data("fsvr.engine"));
        // const std::vector<uint8_t> mor = unb64(st.data("fsvr.morph"));
        for (size_t i = 0; i < st.size(); ++i) sel[i] = st.get(i);
        if (!eng.empty()) {
            dev.allNotesOff();
            dev.setState(eng.data(), eng.size());
            std::vector<uint8_t> fseq;
            model.parse(eng, &fseq);
            showFseq(fseq);
            for (size_t i = 0; i < st.size(); ++i) base[i] = st.get(i);
        } else {
            for (double& b : base) b = std::nan("");   // an older session: send every param again
        }
        for (int p = 0; p < 4; ++p)
            for (int c = 0; c < 4; ++c)
                // the morph square is off: a session's saved corners give way to the voice it plays
                // if (mor.size() == 4 * 4 * 608) std::memcpy(corners[p][c].data(), mor.data() + (size_t)(p * 4 + c) * 608, 608);
                // else
                std::memcpy(corners[p][c].data(), model.voice[p], 608);
        st.setData("live.message", "");
        st.setData("fsvr.version", FSVR_VERSION);   // a session saved by another version carries its number
        st.setData("fsvr.contributors", contributors());
        followParams();
        riff.stop();
        riffFile = nullptr;
        riffCategory = (int)get(perfCategory);
        writeLists();
        names();
        applyOptions();
        if (reopened && get(loadLast) == 0) playInitPatch();   // Load Last Patch off: the standalone opens on the Init Patch
    }

    // What the engine holds, back into the params: every field whose bytes changed under us (a load, a
    // bulk from the host, a controller that writes a part byte). A changed voice goes into the morph
    // corners the part edits (all four with Edit All) and the part plays the blend again.
    // Whose change it reads: FSVR's own, the host's MIDI or the FS1R's (hearUnit). The last two the FS1R has
    // too, having heard the same MIDI or made the change itself, unless something reached only the engine.
    enum From { Own, Host, Unit };
    void adopt(From from = Own) {
        std::vector<uint8_t> dump, fseq;
        dev.getState(dump);
        Model now;
        if (!now.parse(dump, &fseq)) return;
        showFseq(fseq);
        // A part whose bank or number the host changed with no voice behind it: a performance bulk or parameter change, or a bank select. The FS1R loads that voice from its memory, and the engine only from an EPROM, which the plug-in has not got. The plug-in's own loads bring their voices themselves.
        const int sent = from == Host ? hostVoices.exchange(0) : ~0;
        const bool same = from == Host ? !apart.exchange(false) : from == Unit && !apart.load();
        bool bare[4] = {};
        for (int p = 0; p < 4; ++p) {
            const int at = 192 + 52 * p;
            bare[p] = !(sent & 1 << p) && (now.perf[at + 1] != model.perf[at + 1] || now.perf[at + 2] != model.perf[at + 2]) &&
                      std::memcmp(now.voice[p], model.voice[p], 608) == 0;
        }
        for (int i : fieldParams) {
            const Field& f = fields[(size_t)i];
            if (f.area == Voice) continue;
            const int was = f.word(model.area(f.area, 0)), is = f.word(now.area(f.area, 0));
            if (was != is) put(i, f.toPlain(is));
        }
        if (same) track(unit.perf, model.perf, now.perf, 400);
        std::memcpy(model.sys, now.sys, 76);
        std::memcpy(model.perf, now.perf, 400);
        bool loaded = false;
        for (int p = 0; p < 4; ++p) {
            if (!bare[p]) continue;
            const int vb = now.perf[192 + 52 * p + 1], prog = now.perf[192 + 52 * p + 2], fv = factoryVoice(vb, prog);
            if (fv >= 0 && fv < (int)factory.voices.size()) {
                loadVoiceItem(factory.voices[(size_t)fv], p);
                loaded = true;
            } else if (const int n = vb == 1 ? numbered(1, prog) : 0) {
                loadVoiceItem(*lib.voice(n), p);
                putUser(partUser[p], userVoice[p], n);
                loaded = true;
            }
        }
        if (loaded) {   // the voices just loaded, read back as any other change is
            adopt();
            return;
        }
        st.setData("perf.name", perfName());
        for (int p = 0; p < 4; ++p) {
            if (std::memcmp(now.voice[p], model.voice[p], 608) == 0) continue;
            const int e = edit(p);
            for (int c = 0; c < 4; ++c)
                if (e == 4 || e == c) std::memcpy(corners[p][c].data(), now.voice[p], 608);
            if (same) track(unit.voice[p], model.voice[p], now.voice[p], 608);
            std::memcpy(model.voice[p], now.voice[p], 608);
            remorph(p);
            show(p);
        }
    }

    // The Fseq page's display draws the loaded Fseq from text data fseq.display, an entry in the form of
    // the skin's data/fseqs.json: per frame the pitch and each track's frequency (the word's high byte) and
    // level, as hex strings of one byte a frame.
    void showFseq(const std::vector<uint8_t>& d) {
        if (d == fseqShown) return;
        fseqShown = d;
        if (d.size() < 32 + 50) { st.setData("fseq.display", ""); return; }
        const int total = (int)(d.size() - 32) / 50, end = d[0x1E] << 7 | d[0x1F];
        const int n = end ? std::min(total, end + 1) : total;
        auto hex = [&](int at) {
            std::string h;
            char b[3];
            for (int k = 0; k < n; ++k) { std::snprintf(b, sizeof b, "%02x", d[32 + (size_t)k * 50 + (size_t)at]); h += b; }
            return "\"" + h + "\"";
        };
        auto tracks = [&](int at) {
            std::string t = "[";
            for (int i = 0; i < 8; ++i) t += (i ? "," : "") + hex(at + i);
            return t + "]";
        };
        st.setData("fseq.display", "{\"frames\":" + std::to_string(n) + ",\"pitch\":" + hex(0) + ",\"vfreq\":" + tracks(2) + ",\"vlevel\":" + tracks(0x12) +
                                        ",\"ufreq\":" + tracks(0x1A) + ",\"ulevel\":" + tracks(0x2A) + "}");
    }

    // The pages show the corner a part edits: the picked one, or with Edit All the last one picked.
    void show(int p) {
        const int e = edit(p), c = e < 4 ? e : lastCorner[p];
        for (int i : voiceParams[p]) put(i, fields[(size_t)i].toPlain(fields[(size_t)i].word(corners[p][c].data())));
        names();
    }

    void names() {
        for (int p = 0; p < 4; ++p)
            for (int c = 0; c < 4; ++c) {
                std::string n;
                for (int k = 0; k < 10; ++k) n += corners[p][c][(size_t)k] >= 32 && corners[p][c][(size_t)k] < 127 ? (char)corners[p][c][(size_t)k] : ' ';
                while (!n.empty() && n.back() == ' ') n.pop_back();
                st.setData("morph.p" + std::to_string(p + 1) + "." + kCorner[c], n);
            }
    }

    bool moved(int i) {   // a param the worker acts on changed since it last looked
        if (i < 0 || st.get((size_t)i) == sel[(size_t)i]) return false;
        sel[(size_t)i] = st.get((size_t)i);
        return true;
    }

    void selectors() {
        bool perf = false, fseq = false;
        for (int i : {perfProgram, perfBank, perfUser}) perf |= moved(i);
        const int was = perfStep >= 0 ? (int)sel[(size_t)perfStep] : 0;
        const int steps = moved(perfStep) ? (int)sel[(size_t)perfStep] - was : 0;   // the LCD arrows' since the last look, on and back
        for (int i : {fseqBank, fseqNumber, fseqUser}) fseq |= moved(i);
        const bool off = fseqPart >= 0 && sel[(size_t)fseqPart] == 0, on = moved(fseqPart) && off;
        if (perf) userPerf = (int)get(perfUser);
        if (steps && get(perfBank) == 1) {   // round the ends of the bank that plays
            int n = 1;
            if (lib.perf(userPerf)) {
                const Library::Ref& r = lib.perfs[(size_t)userPerf - 1];
                const int size = (int)lib.banks[(size_t)r.bank].perfs.size();
                n = lib.number(lib.perfs, r.bank, ((r.index + steps) % size + size) % size);
            }
            putUser(perfUser, userPerf, n);
            perf = true;
        }
        if (perf) {
            if (get(perfBank) == 1) loadUserPerf(userPerf);
            else loadFactoryPerf((int)get(perfProgram));
        }
        for (int p = 0; p < 4; ++p) {
            if (moved(partOn[p])) lamp(p);
            bool voice = false;
            for (int i : {partBank[p], partProgram[p], partUser[p]}) voice |= moved(i);
            if (voice && !perf) {
                if (get(partBank[p]) == 1) userVoice[p] = (int)get(partUser[p]);
                loadPartVoice(p);
            }
            // the lamp follows the bank, whatever set it: a performance, the browser, the host
            if (partOn[p] >= 0 && st.get((size_t)partOn[p]) == sel[(size_t)partOn[p]] && (get(partOn[p]) != 0) != (get(partBank[p]) != 0))
                put(partOn[p], get(partBank[p]) != 0 ? 1 : 0);
            if (moved(morphEdit[p])) {
                if (edit(p) < 4) lastCorner[p] = edit(p);
                show(p);
            }
        }
        if (fseq && !perf) {
            if (get(fseqBank) == 1) loadFactoryFseq((int)get(fseqNumber));
            else loadUserFseq(userFseq = (int)get(fseqUser));
        } else if (on && !perf) {
            fseqOn();
        }
        for (int b = 0; b <= FxPresets::kSection; ++b)
            if (moved(fxPreset[b])) fxApply(b, (size_t)std::lround(get(fxPreset[b])));
        if (moved(browseFocus) && get(browseFocus) >= 1) {
            focus((int)get(browseFocus) - 1);
            put(browseFocus, 0);
        }
        const bool bank = moved(browseBank);
        if (bank && get(browseCategory) != 0) put(browseCategory, 0);   // another bank opens on All, never on an empty filter
        if (bank && !st.data("live.browse.filter").empty()) st.setData("live.browse.filter", "");   // nor with the last bank's text in the filter box
        const int section = chosenBank().section;
        if (std::string ui = st.ui(); ui != uiSeen) {   // another tab may have come up, with sections of its own
            uiSeen = std::move(ui);
            tabShown = browseKind();
            writeBanks(chosenBank());
            infoDue = true;   // a section's cover can be its performances' alone
        }
        if (bank | (chosenBank().section != section) | moved(browseCategory) | moved(browseAll)) writeRows();
        if (const std::string t = st.data("browse.tag"); t != ownTag) {
            ownTag = t;
            search.find("own tag", t.empty() ? Value() : valueOf({{"userTags", Value::strings({t})}}));
        }
        if (const std::string text = st.data("live.browse.filter"); text != searched) {
            searched = text;
            search.find("text", text.empty() ? Value() : valueOf({{"text", Value::string(text)}}));
        }
        if (moved(browseMark)) writeRows();
        nameColours();
        findTags();
        for (int kind : {0, 1})
            if (moved(browseSimilar[kind])) findSimilar(kind);
        if (moved(browsePerf) && get(browsePerf) >= 1) pick(0, (int)get(browsePerf), 0);
        if (moved(browseFseq) && get(browseFseq) >= 1) pick(2, (int)get(browseFseq), 0);
        for (int p = 0; p < 4; ++p)
            if (moved(browseVoice[p]) && get(browseVoice[p]) >= 1) pick(1, (int)get(browseVoice[p]), p);
        showFiltered();
    }

    // Whether anything but the bank narrows the list shown, for Clear Filters, and what an empty list says.
    void showFiltered() {
        const bool sound = std::any_of(browseFind.begin(), browseFind.end(), [&](int i) { return get(i) != 0; });
        const bool on = sound || get(browseMark) != 0 || get(browseStarred) != 0 || !searched.empty() || !ownTag.empty() ||
                        (tabShown < 2 && (get(browseCategory) != 0 || get(browseSimilar[tabShown]) != 0));
        if ((get(browseFiltered) != 0) != on) put(browseFiltered, on);
        const char* kinds[3] = {"performances", "voices", "Fseqs"};
        const std::string says = on ? "Nothing matches. Clear Filters shows every preset again" : std::string("No ") + kinds[tabShown] + " in this bank";
        if (st.data("live.browse.empty") != says) st.setData("live.browse.empty", says);
        if (const std::string shown = "by " + std::to_string(get(browseStarred) != 0) + searched; shown != counted) counted = shown, countRows();
    }

    // How many presets each list shows, over its grid: of its rows, those the star and the search box leave, as the editor does.
    std::string counted;   // what the counts are of, "" once the rows are others
    void countRows() {
        static const char* lists[3][3] = {{"live.browse.perf.list", "live.browse.perf.count", "performance"}, {"live.browse.voice.list", "live.browse.voice.count", "voice"},
                                          {"live.browse.fseq.list", "live.browse.fseq.count", "Fseq"}};
        auto lower = [](std::string s) {
            for (char& c : s)
                if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            return s;
        };
        const std::string text = lower(searched);
        const bool starred = get(browseStarred) != 0;
        for (int kind = 0; kind < 3; ++kind) {
            size_t n = browsed[kind].size();
            if (starred || !text.empty()) {
                std::istringstream rows(lower(st.data(lists[kind][0])));
                std::string row;
                n = 0;
                for (size_t i = 0; i < browsed[kind].size() && std::getline(rows, row); ++i)
                    n += row.find(text) != std::string::npos && (!starred || search.found("stars", keyOf(browsed[kind][i])));
            }
            st.setData(lists[kind][1], std::to_string(n) + " " + lists[kind][2] + (n == 1 ? "" : "s"));
        }
    }

    void clearFilters() {
        for (int i : {browseCategory, browseMark, browseStarred, browseSimilar[0], browseSimilar[1]}) st.set((size_t)i, 0);
        for (int i : browseFind) st.set((size_t)i, 0);
        st.setData("live.browse.filter", "");
        st.setData("browse.tag", "");
    }

    // The Parts page's lamp turns a part off and on: off is voice bank off, as the FS1R has it, and the bank is kept with the session for on to bring back, with the voice it held. Bank off changes only the part's bank byte, so the engine still holds that voice, edits and all: on puts the byte back and nothing else. A part the lamp did not turn off (a performance or the host did) has no record, and on loads the bank's voice.
    void lamp(int p) {
        const std::string key = "part.bank_was.p" + std::to_string(p + 1);
        const int b = (int)get(partBank[p]);
        if (get(partOn[p]) == 0) {
            if (b == 0) return;
            st.setData(key, std::to_string(b));
            choose(partBank[p], 0);
        } else if (b == 0) {
            const int was = std::atoi(st.data(key).c_str());
            const bool kept = was >= 1 && was <= 12;
            choose(partBank[p], kept ? was : 2);
            if (!kept) loadPartVoice(p);
        }
    }

    // The Parts page's voice field opens the browser on what the part plays: the bank holding its voice, and the
    // category the browser had while the voice is in it, else All. Nothing moves for a part that is off, or whose
    // internal voice no bank holds.
    void focus(int p) {
        const Target t = nowPlaying(1, p);
        const Item* v = itemOf(t);
        if (!v) return;
        const int bank = t.user ? refOf(t)->bank : -1, cat = std::clamp(v->category, 0, 22) + 2;   // as browse.category has it
        const int c = (int)get(browseCategory);
        if (chosenBank().holds(bank, *v) && get(browseAll) == 0 && (c == 0 || c == cat)) return;
        openBank(bank);
        if (c != 0 && c != cat) put(browseCategory, 0);
        writeRows();
    }

    // The sound packs built into the plug-in (tools/make_packs.py), read once for every instance: the factory's presets,
    // then the banks the library lists first, Yamaha's Bonus Tool Pack and the Templates.
    struct BuiltinPack {
        Bank bank;
        fsvr::Files files;
    };
    static const std::array<BuiltinPack, 3>& packs() {
        static const std::array<BuiltinPack, 3> all = [] {
            std::array<BuiltinPack, 3> out;
            const char* const names[] = {"Yamaha FS1R", "FS1R Bonus", "Templates"};
            for (size_t k = 0; k < out.size(); ++k) out[k].bank = fsvr::readPack(factoryBytes((names[k] + std::string(".synpack")).c_str()), names[k], out[k].files);
            return out;
        }();
        return all;
    }

    // ---- Play --------------------------------------------------------------------------------------

    RiffPlayer riff;
    std::shared_ptr<const std::vector<uint8_t>> riffFile;   // the riff of the patch loaded last, if its file holds one
    int riffCategory = 0;                                   // else its category's

    void cue(const Item& it) {
        riff.stop();
        riffFile = it.riff;
        riffCategory = it.address ? it.category : 0;   // a DX voice has none
    }

    void playRiff() {   // or stops it
        static const char* const files[23] = {"keys", "keys", "bells", "organ", "keys", "bass", "strings", "strings", "brass", "slow-lead", "slow-lead", "lead",
                                              "pad", "held", "bells", "hit", "held", "hit", "keys", "pad", "keys", "held", "held"};   // by kCategories
        if (riff.playing()) return riff.stop();
        synp::Riff r;
        std::string err;
        if (!riffFile || !synp::readRiff(*riffFile, r, err))
            synp::readRiff(factoryBytes((std::string(files[std::clamp(riffCategory, 0, 22)]) + ".mid").c_str()), r, err);
        riff.play(std::move(r));
    }

    // ---- loading -----------------------------------------------------------------------------------

    void loadVoiceItem(const Item& it, int p) {
        const std::vector<uint8_t> m = it.address ? readdress(it.syx, 0x40 + p, 0, 0) : it.syx;   // a DX voice takes the part it is given
        dev.loadSyx(m.data(), m.size(), 0, p);
    }

    // Neither loader writes the selectors: one the user moved while it worked is the next load.
    void loadFactoryPerf(int index) {
        if (index < 0 || index >= (int)factory.perfs.size()) return;
        const Item& it = factory.perfs[(size_t)index];
        dev.allNotesOff();
        dev.loadSyx(it.syx.data(), it.syx.size(), 0, 0);
        followPerf(it, nullptr);
        st.setData("perf.user.name", "");
        adopt();
        put(edited, 0);
        syncBrowse();
    }

    void loadUserPerf(int n) {
        const Item* it = lib.perf(n);
        if (!it) return;
        const Bank& b = lib.banks[(size_t)lib.perfs[(size_t)n - 1].bank];
        dev.allNotesOff();
        dev.loadSyx(it->syx.data(), it->syx.size(), 0, 0);
        followPerf(*it, &b);
        st.setData("perf.user.name", it->name);
        adopt();
        put(edited, 0);
        syncBrowse();
    }

    // A performance names its voices and its Fseq by bank and number: the factory's, or Int for the
    // user's own, which in a bank that holds its own internal voices means those.
    //
    // A part playing a library voice gets that voice's U number, so the part shows the voice it plays and an
    // edit of its bank or number starts from it, rather than from a U number left by an earlier load.
    void followPerf(const Item& perf, const Bank* bank) {
        cue(perf);
        const uint8_t* d = perf.data();
        const int k = bank && bank >= lib.banks.data() && bank < lib.banks.data() + lib.banks.size() ? (int)(bank - lib.banks.data()) : -1;
        for (int p = 0; p < 4; ++p) {
            st.setData("part.bank_was.p" + std::to_string(p + 1), "");   // the lamp's record is of the voice this load replaces
            const int vb = d[192 + 52 * p + 1], prog = d[192 + 52 * p + 2];
            auto from = [&](const Item* v) {   // a voice of the performance's own bank
                loadVoiceItem(*v, p);
                if (k >= 0) putUser(partUser[p], userVoice[p], lib.number(lib.voices, k, (int)(v - bank->voices.data())));
            };
            const int fv = factoryVoice(vb, prog);   // -1 for bank bytes past PrK, which a hand-made performance may carry
            if (bank && perf.partVoice[p] >= 0) from(&bank->voices[(size_t)perf.partVoice[p]]);
            else if (fv >= 0 && fv < (int)factory.voices.size()) loadVoiceItem(factory.voices[(size_t)fv], p);
            else if (vb == 1) {
                if (const Item* v = internal(bank, &Bank::voices, prog)) from(v);
                else if (const int n = numbered(1, prog)) { loadVoiceItem(*lib.voice(n), p); putUser(partUser[p], userVoice[p], n); }
            }
        }
        if (bank && perf.fseq >= 0) {
            const Item& f = bank->fseqs[(size_t)perf.fseq];
            dev.loadSyx(f.syx.data(), f.syx.size(), 0, 0);
        } else {   // with the part off too, for when it goes on (fseqOn)
            const int num = d[0x17];
            if (d[0x16] & 1) {
                if (num < (int)factory.fseqs.size()) dev.loadSyx(factory.fseqs[(size_t)num].syx.data(), factory.fseqs[(size_t)num].syx.size(), 0, 0);
            } else if (const Item* f = internal(bank, &Bank::fseqs, num)) {
                dev.loadSyx(f->syx.data(), f->syx.size(), 0, 0);
            } else if (const int n = numbered(2, num)) {
                dev.loadSyx(lib.fseq(n)->syx.data(), lib.fseq(n)->syx.size(), 0, 0);
                putUser(fseqUser, userFseq, n);
            }
        }
        // The engine's Fseq loader hands a performance with no Fseq part the first part, as a load from the Fseq page wants (chooseFseq). So the performance's own part byte goes in again over it: with the part off, the Fseq's frame pitch was shifting every note on part 1.
        if (fseqPart >= 0) send(fields[(size_t)fseqPart], d);
    }

    void loadPartVoice(int p) {
        const int vb = (int)get(partBank[p]);
        const Item* it = vb == 1 ? lib.voice(userVoice[p])
                       : factoryVoice(vb, (int)get(partProgram[p]) - 1) >= 0 ? &factory.voices[(size_t)factoryVoice(vb, (int)get(partProgram[p]) - 1)] : nullptr;
        if (!it) return;
        cue(*it);
        dev.allNotesOff();
        loadVoiceItem(*it, p);
        adopt();
        syncBrowse();
    }

    // Choosing an Fseq, as the FS1R's panel does, copies its header's settings into the performance (Synth::fseq_pick, which an Fseq sent as the current one runs): the player reads the performance's and nothing else, so without the copy a new Fseq plays the loop the performance had, one frame when that was 0 to 0.
    // A performance's own load keeps its settings (followPerf loads its Fseq without this).
    void chooseFseq(const std::vector<uint8_t>& syx) {
        const std::vector<uint8_t> m = readdress(syx, 0x60, 0, 0);
        dev.sendMidi(m.data(), m.size());
        adopt();
        put(edited, 1);
        syncBrowse();
    }

    void loadFactoryFseq(int n) {
        if (n >= 0 && n < (int)factory.fseqs.size()) chooseFseq(factory.fseqs[(size_t)n].syx);
    }

    void loadUserFseq(int n) {
        if (const Item* it = lib.fseq(n)) chooseFseq(it->syx);
    }

    // The Fseq part went from Off to a part, which picks the performance's Fseq, as on the FS1R. An Int one is the one the engine holds: a saved preset's own, or the user's.
    void fseqOn() {
        if (get(fseqBank) == 1) loadFactoryFseq((int)get(fseqNumber));
        else if (!fseqShown.empty()) chooseFseq(bulk(0x60, 0, 0, fseqShown.data(), fseqShown.size()));
    }

    // The Fseq the performance's bank and number name, which the host just picked.
    void loadNamedFseq() {
        if (model.perf[0x16] & 1) return loadFactoryFseq(model.perf[0x17]);
        const int n = numbered(2, model.perf[0x17]);
        if (!n) return;
        putUser(fseqUser, userFseq, n);
        loadUserFseq(n);
    }

    // The U number of a program, bank << 14 | its number less 1, in list 0 performances, 1 voices, 2 Fseqs; 0 if there is none.
    // Bank 63, the unit's own MSB, is the Bonus bank, the library's first.
    int numbered(int list, int program) const {
        for (int k = 0; program >= 0 && k < (int)lib.banks.size(); ++k) {
            const Bank& b = lib.banks[(size_t)k];
            if ((k ? synp::bankNumber(b.name) : 0x3F) != program >> 14) continue;
            const std::vector<Item>& items = list == 0 ? b.perfs : list == 1 ? b.voices : b.fseqs;
            const auto it = std::find_if(items.begin(), items.end(), [&](const Item& i) { return i.program == (program & 0x3FFF) + 1; });
            return lib.number(list == 0 ? lib.perfs : list == 1 ? lib.voices : lib.fseqs, k, (int)(it - items.begin()));
        }
        return 0;
    }

    // A row of the browser, a voice into part p.
    void pick(int list, int row, int p) {
        if (row < 1 || row > (int)browsed[list].size()) return;
        const Target& t = browsed[list][(size_t)row - 1];
        if (t.user) return play(list, t.user, p);
        if (list == 0) {
            put(perfProgram, t.factory);
            put(perfBank, 0);
            loadFactoryPerf(t.factory);
        } else if (list == 1) {
            choose(partBank[p], t.factory / 128 + 2);
            choose(partProgram[p], t.factory % 128 + 1);
            loadPartVoice(p);
        } else {
            choose(fseqNumber, t.factory);
            choose(fseqBank, 1);
            loadFactoryFseq(t.factory);
        }
    }

    // U number n of list 0 performances, 1 voices (into part p), 2 Fseqs.
    void play(int list, int n, int p) {
        if (!n) return;
        if (list == 0) {
            putUser(perfUser, userPerf, n);
            put(perfBank, 1);
            loadUserPerf(n);
        } else if (list == 1) {
            putUser(partUser[p], userVoice[p], n);
            choose(partBank[p], 1);
            loadPartVoice(p);
        } else {
            putUser(fseqUser, userFseq, n);
            choose(fseqBank, 0);
            loadUserFseq(n);
        }
    }

    // ---- lists -------------------------------------------------------------------------------------

    std::string perfRow(const Item& it, const Bank* bank) const {   // its voices are those of the parts that receive
        std::string voices;
        std::set<std::string> seen;
        for (int p = 0; p < 4; ++p) {
            const uint8_t* q = it.data() + 192 + 52 * p;
            const Item* v = q[1] && q[4] != 127 ? voiceOf(it, bank, p) : nullptr;
            if (v && seen.insert(trimmed(v->name)).second) voices += (voices.empty() ? "" : ", ") + trimmed(v->name);
        }
        return it.name + "\t" + kCategories[std::clamp(it.category, 0, 22)] + "\t" + voices;
    }

    std::string numberOf(const Target& t) const {   // in its bank, or in its section where the bank has them
        const Library::Ref* ref = refOf(t);
        const int program = itemOf(t)->program;
        const Bank& bank = ref ? lib.banks[(size_t)ref->bank] : factory;
        const bool named = bank.path.empty() && t.kind < 2 && program > 0 && (program - 1) / 128 < (int)bank.sections.size();   // the built-in ones only
        char number[16] = "";
        if (program > 0) std::snprintf(number, sizeof number, "%03d", named ? (program - 1) % 128 + 1 : program);
        return number;
    }

    // A preset's bank, its number there and what a host sends to load it, as the browser's rows have them.
    std::string placeOf(const Target& t, bool banks) const {
        const Library::Ref* ref = refOf(t);
        const Bank& bank = ref ? lib.banks[(size_t)ref->bank] : factory;
        const int program = itemOf(t)->program, page = (program - 1) / 128;
        const bool named = bank.path.empty() && t.kind < 2 && program > 0 && page < (int)bank.sections.size();   // a bank of its own on MIDI, as on the unit
        int msb = synp::bankNumber(bank.name), lsb = page;
        if (named) msb = 0x3F, lsb += ref ? (t.kind ? 0x0C : 0x44) : t.kind ? 1 : 0x41;
        else if (!msb) msb = page ? -1 : 0x3F, lsb = t.kind ? 0 : 0x40;   // Internal
        else if (msb == 0x3F) msb = -1;                                   // the unit's own
        char midi[80] = "";
        if (program > 0 && msb > 0 && t.kind < 2) std::snprintf(midi, sizeof midi, "MIDI: bank select MSB %d, LSB %d, program %d", msb, lsb, (program - 1) % 128 + 1);
        return numberOf(t) + "\t" + (!banks ? "" : named ? "FS1R " + bank.sections[(size_t)page] : bank.name) + "\t" + midi;
    }

    // The Bank column's rows: the factory's bank (-1) and the library's, each with its sections under it.
    struct BankRow {
        int bank = -1, section = -1;   // section -1: all of the bank
        bool holds(int k, const Item& it) const { return k == bank && (section < 0 || (it.program > 0 && (it.program - 1) / 128 == section)); }
    };
    std::vector<BankRow> bankRows;
    std::string uiSeen;
    int tabShown = 0;   // the browser's tab: performances, voices or Fseqs

    BankRow bankAt(int row) const { return row >= 0 && row < (int)bankRows.size() ? bankRows[(size_t)row] : BankRow{}; }
    BankRow chosenBank() const { return bankAt((int)sel[(size_t)browseBank]); }   // as selectors() saw it

    void writeBanks(BankRow chosen) {   // the sections are the tab's: the factory has three of performances and eleven of voices
        static constexpr std::vector<Item> Bank::*lists[3] = {&Bank::perfs, &Bank::voices, &Bank::fseqs};
        const auto list = lists[browseKind()];
        std::string rows;
        int row = 0;
        bankRows.clear();
        for (int k = -1; k < (int)lib.banks.size(); ++k) {
            const Bank& b = k < 0 ? factory : lib.banks[(size_t)k];
            const std::vector<std::string> names = sections(b, list);
            for (int s = -1; s < (int)names.size(); ++s) {
                if (k == chosen.bank && (s < 0 || s == chosen.section)) row = (int)bankRows.size();
                if (!bankRows.empty()) rows += bankRow(b, s < 0 ? "" : names[(size_t)s]);   // the first is the skin's own
                bankRows.push_back({k, s});
            }
        }
        st.setData("bank.list", rows);
        if (row != (int)sel[(size_t)browseBank]) put(browseBank, row);
    }

    void openBank(int k) {   // the processor opens a bank (an import, a save): all of it, unfiltered
        if (chosenBank().bank != k) st.setData("live.browse.filter", "");
        put(browseAll, 0);
        writeBanks({k, -1});
    }

    void writeLists() {   // after every change to the library
        for (const char* tab : {"perf", "voice", "fseq"}) st.setData(pickedKey(tab), "");   // the numbers have moved
        std::string perfs, voices, fseqs;
        for (auto& r : lib.perfs) perfs += perfRow(lib.banks[(size_t)r.bank].perfs[(size_t)r.index], &lib.banks[(size_t)r.bank]) + "\n";
        for (auto& r : lib.voices) {
            const Item& v = lib.banks[(size_t)r.bank].voices[(size_t)r.index];
            voices += v.name + "\t" + kCategories[v.address ? std::clamp(v.category, 0, 22) : 0] + "\n";
        }
        for (auto& r : lib.fseqs) {
            const Item& f = lib.banks[(size_t)r.bank].fseqs[(size_t)r.index];
            fseqs += f.name + "\t" + std::to_string(f.frames) + " frames\n";
        }
        std::string writable;
        for (auto& b : lib.banks) {
            if (!b.readonly()) writable += b.name + "\n";
        }
        st.setData("save.bank.list", writable);
        st.setData("perf.user.list", perfs);
        st.setData("voice.user.list", voices);
        st.setData("fseq.user.list", fseqs);
        writeBanks(chosenBank());
        search.call(valueOf({{"op", Value::string("refresh")}}), [](const Value&) {});
        writeRows();
    }

    // The browser's rows: the chosen bank's, or every bank's, in the chosen category (0 All, 2 none, then the categories),
    // and the starred ones' stars. The editor shows the rows that hold the search box's text, so one the library found
    // for it by more than it shows (its tags, author) ends in that text, a cell with no column.
    void writeRows() {
        static const char* lists[3] = {"live.browse.perf.list", "live.browse.voice.list", "live.browse.fseq.list"};
        static const char* heads[3] = {"live.browse.perf.bank", "live.browse.voice.bank", "live.browse.fseq.bank"};
        static const char* starLists[3] = {"live.star.perf", "live.star.voice", "live.star.fseq"};
        static const char* markLists[3] = {"live.mark.perf", "live.mark.voice", "live.mark.fseq"};
        const BankRow chosen = chosenBank();
        const int cat = (int)sel[(size_t)browseCategory] - 2;   // as selectors() saw it
        const bool all = sel[(size_t)browseAll] != 0;
        const bool several = chosen.section < 0 && !(chosen.bank < 0 ? factory : lib.banks[(size_t)chosen.bank]).sections.empty();
        for (int kind = 0; kind < 3; ++kind) {
            std::string out, stars, marks;
            browsed[kind].clear();
            const bool similar = kind < 2 && get(browseSimilar[kind]) != 0 && !alike[kind].empty();   // from every bank, in their own order
            const bool banks = all || similar || several;   // the Bank column is empty where every row would say the same
            auto add = [&](const Target& t) {
                const Item& it = *itemOf(t);
                const Library::Ref* ref = refOf(t);
                const int c = std::clamp(it.category, 0, 22);
                if (kind < 2 && cat >= 0 && c != cat) return;
                const std::string code = codeOf(t), &key = keyOf(t);
                if (!ownTag.empty() && !search.found("own tag", key)) return;
                if (!tagged.empty() && !search.found("tags", key)) return;
                const int mark = markOf(key), only = (int)sel[(size_t)browseMark];
                if (only ? mark != only : mark == kJunk) return;
                browsed[kind].push_back(t);
                out += code + "\t" + (kind == 0 ? perfRow(it, ref ? &lib.banks[(size_t)ref->bank] : nullptr) : it.name + "\t" + (kind == 1 ? kCategories[c] : std::to_string(it.frames) + " frames") + "\t");
                out += "\t" + placeOf(t, banks) + "\t" + (search.found("text", key) ? searched : "");
                // the grid's cell: the number and the name after it, or the name alone where the numbers are of many banks
                if (const std::string number = numberOf(t); all || similar || number.empty()) out += "\t\t\t" + it.name + "\n";
                else out += "\t" + number + "\t" + it.name + "\t\n";
                if (search.found("stars", key)) stars += code + "\t1\n";
                if (mark) marks += code + "\t" + std::to_string(mark) + "\n";
            };
            std::map<size_t, Target> alikes;
            auto list = [&](const Target& t) {
                if (!similar) return add(t);
                if (const auto a = alike[kind].find(keyOf(t)); a != alike[kind].end()) alikes.emplace(a->second, t);
            };
            for (int i = 0; const Item* it = itemOf({kind, 0, i}); ++i)
                if (all || similar || chosen.holds(-1, *it)) list({kind, 0, i});
            for (int n = 1; const Library::Ref* ref = refOf({kind, n, -1}); ++n)
                if (all || similar || chosen.holds(ref->bank, *itemOf({kind, n, -1}))) list({kind, n, -1});
            for (auto& a : alikes) add(a.second);
            st.setData(lists[kind], out);
            st.setData(heads[kind], banks ? "Bank" : "");
            st.setData(starLists[kind], stars);
            st.setData(markLists[kind], marks);
        }
        counted.clear();
        syncBrowse();
        st.setData("live.browse.view", (all ? "all" : std::to_string(chosen.bank) + (chosen.section < 0 ? "" : "." + std::to_string(chosen.section))) + " " + std::to_string(cat) + " " + std::to_string(alike[0].size() + alike[1].size()));   // last: another view opens on its lit row or its top
    }

    // The dropdowns under the lists: each asks for a tag, its param's name after browse.find. and its item's label.
    std::vector<int> browseFind;
    std::string tagged;
    void findTags() {
        std::string text;
        for (int i : browseFind)
            if (const auto& d = st.def((size_t)i); get(i) != 0) text += d.id.substr(12) + ":" + d.labels[(size_t)get(i)] + " ";
        if (text == tagged) return;
        tagged = text;
        search.find("tags", text.empty() ? Value() : valueOf({{"text", Value::string(text)}}));
    }

    // Similar lists the presets that share the most of its tags with the performance loaded, or the part's voice (synp's
    // similar), the most alike first. It stays that preset's while others are loaded from the list.
    std::map<std::string, size_t> alike[2];   // a performance's or a voice's place, by its key
    void findSimilar(int kind) {
        alike[kind].clear();
        const Target t = nowPlaying(kind, selectedPart());
        const Item* it = itemOf(t);
        if (get(browseSimilar[kind]) != 0 && !it) message("Load a preset first");
        else if (get(browseSimilar[kind]) != 0) {
            const Value query = valueOf({{"kind", Value::string(kind ? "voice" : "performance")}, {"entries", Value::boolean(true)}});
            search.call(valueOf({{"op", Value::string("similar")}, {"key", Value::string(keyOf(t))}, {"query", query}, {"limit", Value::number(200)}}),
                        [this, kind, name = it->name](const Value& answer) {
                            const Value* ok = answer.get("ok");
                            if (!ok) return;
                            for (auto& row : ok->get("rows")->items) alike[kind].emplace(row.get("key")->str(), alike[kind].size());
                            message(std::to_string(alike[kind].size()) + " presets like \"" + name + "\"");
                            writeRows();
                        });
        }
        writeRows();
    }

    // The browser lights what is loaded (nothing when the list does not have it), so a click on any other row loads it,
    // and a lit row is never a stale one.
    void syncBrowse() {
        auto row = [&](const Target& t) {
            const auto it = std::find(browsed[t.kind].begin(), browsed[t.kind].end(), t);
            return it == browsed[t.kind].end() ? 0 : (int)(it - browsed[t.kind].begin()) + 1;
        };
        auto set = [&](int i, int v) {   // a click the worker has not acted on yet stays
            if (i >= 0 && st.get((size_t)i) == sel[(size_t)i] && get(i) != v) put(i, v);
        };
        set(browsePerf, row(nowPlaying(0)));
        for (int p = 0; p < 4; ++p) set(browseVoice[p], row(nowPlaying(1, p)));
        set(browseFseq, row(nowPlaying(2)));
        infoDue = true;
    }

    // ---- the Browser page's right column: the bank chosen, and the preset loaded last

    std::array<Target, 6> wasLoaded;
    Target shown;
    bool infoDue = true;                // something it shows may have changed
    std::string infoBank, infoPreset;   // what it shows, to do each once

    void showInfo() {   // at a tick's end: a performance and the voices it brings load in one
        const std::array<Target, 6> now = {nowPlaying(2), nowPlaying(1, 0), nowPlaying(1, 1), nowPlaying(1, 2), nowPlaying(1, 3), nowPlaying(0)};
        for (size_t i = 0; i < now.size(); ++i)   // a performance after the voices it brought
            if (!(now[i] == wasLoaded[i])) shown = now[i];
        wasLoaded = now;
        const Item* it = shown.kind < 0 ? nullptr : itemOf(shown);
        const Library::Ref* ref = it ? refOf(shown) : nullptr;
        const int k = get(browseAll) == 0 ? chosenBank().bank : ref ? ref->bank : -1;
        const Bank& b = k < 0 || k >= (int)lib.banks.size() ? factory : lib.banks[(size_t)k];
        const int page = get(browseAll) == 0 ? chosenBank().section : it ? (it->program - 1) / 128 : -1;
        const auto& covers = b.covers[get(browseAll) == 0 ? browseKind() : std::max(shown.kind, 0)];
        const std::shared_ptr<const std::vector<uint8_t>> own = page >= 0 && page < (int)covers.size() ? covers[(size_t)page] : nullptr;   // a section's cover

        const std::string at = b.name + "\t" + b.path + "\t", bank = at + (own ? std::to_string(page) : "") + "\t" + std::to_string(search.changes()) + "\t" + std::to_string(b.perfs.size() + b.voices.size());
        if (bank != infoBank) {
            if (infoBank.rfind(at, 0) != 0) {   // another bank: what is known at once, for the library may be busy
                st.setData("live.info.bank", b.name);
                st.setData("live.info.bank_text", countsOf(b));
                st.setData("live.info.cover", "");
            }
            infoBank = bank;
            search.pack(b, [this, bank, own, name = b.name, counts = countsOf(b)](const Value& pack) {
                if (bank != infoBank) return;
                const BankInfo info = bankInfo(pack);
                std::string text = (info.author.empty() ? "" : "by " + info.author + "\n") + counts;
                for (auto& more : {info.description, info.licence})
                    if (!more.empty()) text += "\n" + more + "\n";
                while (!text.empty() && text.back() == '\n') text.pop_back();   // an empty last line would bring the scroll bar
                st.setData("live.info.bank", info.title.empty() ? name : info.title);
                st.setData("live.info.bank_text", text);
                const Value* cover = pack.get("cover");
                st.setData("live.info.cover", coverPath(own ? *own : cover ? cover->get("bytes")->bytes : std::vector<uint8_t>()));
            });
        }

        const std::string preset = it ? it->name + "\t" + codeOf(shown) + "\t" + keyOf(shown) : "";
        std::string where = it ? codeOf(shown) + " in " + (ref ? lib.banks[(size_t)ref->bank].name : "Yamaha FS1R") : "";
        if (it && shown.kind < 2 && it->category > 0) where = kCategories[std::clamp(it->category, 0, 22)] + ("\n" + where);
        if (preset != infoPreset) {
            infoPreset = preset;
            st.setData("live.info.preset", it ? it->name : "");
            st.setData("live.info.preset_text", where);
        }
        if (!it) return;
        // The library adds what the preset's file says: its author, its tags and its notes.
        search.call(valueOf({{"op", Value::string("get")}, {"key", Value::string(keyOf(shown))}}), [this, preset, where](const Value& answer) {
            const Value *ok = answer.get("ok"), *row = ok ? ok->get("row") : nullptr, *meta = ok ? ok->get("meta") : nullptr;
            const Value *creators = row ? row->get("creators") : nullptr, *tags = meta ? meta->get("tags") : nullptr, *notes = meta ? meta->get("description") : nullptr;
            if (preset != infoPreset) return;
            std::string text = where;
            if (const std::string by = joined(creators); !by.empty()) text += "\nby " + by;
            if (const std::string t = joined(tags); !t.empty()) text += "\n\n" + t;
            if (notes) text += "\n\n" + notes->str();
            st.setData("live.info.preset_text", text);
        });
    }

    // ---- the link to a real FS1R -------------------------------------------------------------------
    // docs/editor.md, The link to a real FS1R. The audio thread only plays into it (pass); the rest is the
    // worker's, and nothing here renders or waits for the cable.

    static constexpr int kDeviceByte = 0x49;    // the system's device number, which stays each one's own
    static constexpr size_t kChangeBytes = 10;  // a parameter change, and what a bulk carries around its data
    static constexpr size_t kBulkFrame = 11;
    // The bytes the FS1R ties to others of its own (syncUnit): the performance's, a part's in its 52 and an
    // operator's in its 62.
    static constexpr int kFseqPart = 0x15, kFseqBank = 0x16, kFseqNumber = 0x17;
    static constexpr int kFseqOwn[] = {0x1A, 0x1C, 0x1E, 0x20, 0x22, 0x23, 0x26};   // start, loop start and end, loop mode, speed velocity, pitch mode, start delay
    static constexpr int kReserve = 0, kRcvMax = 3, kRcvCh = 4, kFilterSw = 7, kMaxOff = 127;
    static constexpr int kCoarse = 1, kFine = 2, kForm = 4, kMode = 5, kNoiseMode = 0x24;
    static constexpr int kListTicks = 30;       // worker ticks between two looks at the system's ports: a second
    static constexpr int kLampTicks = 4;        // and an activity lamp's, an eighth of a second
    static constexpr int kNoteTicks = 180;      // and a note on the status line's, six seconds

    // A field's parameter change for the FS1R, whose device number the link puts on it.
    void toUnit(const Field& f, const uint8_t* bytes) {
        const auto m = change(f, bytes, 0);
        link.send(std::vector<uint8_t>(m.begin(), m.end()));
    }
    static std::vector<uint8_t> dumpRequest(int h, int m, int l) { return {0xF0, 0x43, 0x20, 0x5E, (uint8_t)h, (uint8_t)m, (uint8_t)l, 0xF7}; }
    // A parameter change of a part's voice bank or number, which has an FS1R load that voice from its own memory.
    static bool picksVoice(const uint8_t* b) { return b[4] >= 0x30 && b[4] <= 0x33 && b[5] == 0 && (b[6] == 1 || b[6] == 2); }

    // Audio thread: what FSVR hears goes on to the FS1R, but for what asks for an answer, which the engine
    // gives, and, while the FS1R follows FSVR, what picks a patch: a program change, a bank select, a part's
    // voice bank or number, an Fseq, a whole performance. The FS1R would load voices of its own memory where
    // FSVR loads its library's, and it gets FSVR's instead. True when it went.
    bool pass(const uint8_t* b, int n) {
        const int kind = b[0] & 0xF0, sysex = fs1rKind(b, (size_t)n);
        const bool asks = sysex >= 0x20;
        const bool picks = kind == 0xC0 || (kind == 0xB0 && n >= 3 && (b[1] == 0 || b[1] == 32)) || (sysex == 0x00 && n > (int)kBulkFrame && b[6] == 0x10) ||
                           (sysex == 0x10 && n == (int)kChangeBytes && picksVoice(b)) || fsvr::picksFseq(b, (size_t)n);
        const bool goes = link.sends() && get(midiThru) != 0 && !asks && !(picks && get(midiSync) != 0);
        if (goes) link.play(b, (size_t)n);
        return goes;
    }

    // Audio thread: a message may have moved the engine's memory, and the worker reads it back (adopt). Unless
    // the FS1R got the message too, the change is one only the engine has.
    void reread(bool passed) {
        if (!passed) apart.store(true, std::memory_order_relaxed);
        adoptWanted = true;
    }

    // The FS1R made this change itself: its copy moves with it, and nothing is sent.
    static void track(uint8_t* held, const uint8_t* was, const uint8_t* is, size_t n) {
        for (size_t i = 0; i < n; ++i)
            if (was[i] != is[i]) held[i] = is[i];
    }

    // Under ctl: what the FS1R sent goes into the engine as an editor's would: its bulks and parameter changes,
    // and the controllers its knobs send. It picks no program here and plays no note.
    void hearUnit() {
        std::vector<uint8_t> m;
        bool any = false;
        while (link.heard(m)) {
            const int kind = m.size() >= kChangeBytes ? fs1rKind(m.data(), m.size()) : -1;
            if (kind == 0x00 || kind == 0x10) {   // it spoke under its device number: that is the one to address it by
                if (const int said = (m[2] & 15) + 1; said != (int)get(midiDevice)) {
                    put(midiDevice, said);
                    link.setDevice(said - 1);
                }
            }
            if (kind == 0x00 && m[6] == 0x00) {
                // the engine takes no system bulk: a byte at a time
                for (int l = 0; l < 76 && m.size() == 76 + kBulkFrame; ++l)
                    if (l != kDeviceByte) send(Field::at(System, 0, l), m.data() + 9);
            } else if (kind == 0x00 && (m[6] == 0x60 || m[6] == 0x61)) {   // an Fseq for the performance as it is, which stays (followPerf)
                if (any) adopt(Unit);
                dev.loadSyx(m.data(), m.size(), 0, 0);
                if (fseqPart >= 0) send(fields[(size_t)fseqPart], model.perf);
            } else if (kind == 0x00) {
                dev.sendMidi(m.data(), m.size());
            } else if (kind == 0x10) {
                if (m[4] == 0 && m[5] == 0 && m[6] == kDeviceByte) continue;
                m[2] = (uint8_t)(0x10 | (model.sys[kDeviceByte] < 16 ? model.sys[kDeviceByte] : 0));   // the engine refuses a change under another's number
                dev.sendMidi(m.data(), m.size());
                if (picksVoice(m.data())) link.send(dumpRequest(0x40 + m[4] - 0x30, 0, 0));   // and FSVR asks for the voice it loaded
            } else if ((m[0] & 0xF0) == 0xB0 && m.size() == 3 && m[1] != 0 && m[1] != 32) {
                dev.sendMidi(m.data(), m.size());
            } else {
                continue;
            }
            any = true;
        }
        if (any) adopt(Unit);
    }

    // Of the performance's bytes that go as parameter changes, some have the FS1R set others of its own, or limit
    // them. Those go along, the ones it had right too (docs/editor.md, The link to a real FS1R).
    void addTied(bool* goes) const {
        for (int b = 0; b < FxPresets::kBlocks; ++b)
            for (int slot : fxSlot[b])
                if (fxAt[b] >= 0 && goes[fxAt[b]] && slot >= 0) goes[fields[(size_t)slot].off] = true;
        goes[kFseqNumber] |= goes[kFseqBank];
        for (int o : kFseqOwn) goes[o] |= goes[kFseqPart] || goes[kFseqNumber];
        bool notes = false, channels = false;
        for (int b = 192; b < 400; b += 52) {
            goes[b + kRcvCh] |= goes[b + kRcvMax] && model.perf[b + kRcvMax] == kMaxOff;   // Off is refused beside a channel, and the channel sets it
            notes |= goes[b + kReserve] || goes[b + kFilterSw];
            channels |= goes[b + kRcvCh] || goes[b + kRcvMax];
        }
        for (int b = 192; b < 400; b += 52) {   // a part gets what the other three leave of the notes and of the channels
            goes[b + kReserve] |= notes;
            goes[b + kRcvMax] |= channels;
        }
    }
    // The order they go in: what sets others first, and of what the parts share, what goes down before what goes up.
    int rank(int o) const {
        const int l = o < 192 ? -1 : (o - 192) % 52;
        if (o == fxAt[0] || o == fxAt[1] || o == fxAt[2] || (o >= kFseqPart && o <= kFseqNumber) || l == kRcvCh || l == kFilterSw) return -128;
        return l == kReserve || l == kRcvMax ? model.perf[o] - unit.perf[o] : 0;
    }

    // Under ctl: the FS1R's performance and voices follow FSVR's. What differs from what the FS1R was last told
    // goes out, as parameter changes while those are fewer bytes than the bulk. A performance bulk has the FS1R
    // load its own four voices, and a part's new voice bank or number that part's: FSVR's voice goes after it.
    // The system and the Fseq move when asked to (linkRequest).
    void syncUnit() {
        if (!link.sends() || get(midiSync) == 0) {   // nothing was told: only what changes while the link is up goes out
            unit = model;
            return;
        }
        bool whole[4] = {}, goes[608] = {};   // goes: a two-byte parameter by its first
        size_t n = 0;
        for (int o = 0; o < 400; o += widePerf[o] ? 2 : 1)
            n += goes[o] = unit.perf[o] != model.perf[o] || (widePerf[o] && unit.perf[o + 1] != model.perf[o + 1]);
        if (n * kChangeBytes >= 400 + kBulkFrame) {
            link.send(bulk(0x10, 0, 0, model.perf, 400));
            std::fill(whole, whole + 4, true);
        } else if (n) {
            addTied(goes);
            std::vector<int> at;
            for (int o = 0; o < 400; ++o)
                if (goes[o]) at.push_back(o);
            std::stable_sort(at.begin(), at.end(), [&](int a, int b) { return rank(a) < rank(b); });
            for (int o : at) {
                Field f = Field::at(Performance, 0, o);
                f.wide = widePerf[o];
                toUnit(f, model.perf);
                if (f.h >= 0x30 && (f.l == 1 || f.l == 2)) whole[f.h - 0x30] = true;
            }
        }
        std::memcpy(unit.perf, model.perf, 400);
        for (int p = 0; p < 4; ++p) {
            const uint8_t *was = unit.voice[p], *is = model.voice[p];
            n = 0;
            for (int o = 0; o < 608; ++o) n += goes[o] = was[o] != is[o];
            if (whole[p] || n * kChangeBytes >= 608 + kBulkFrame) {
                link.send(bulk(0x40 + p, 0, 0, is, 608));
            } else if (n) {
                for (int b = 112; b < 608; b += 62) {   // Form sets the two modes, and Mode limits Coarse and Fine, a Fine over 99 stepping Coarse
                    goes[b + kMode] |= goes[b + kForm];
                    goes[b + kNoiseMode] |= goes[b + kForm];
                    goes[b + kCoarse] |= goes[b + kMode] || goes[b + kFine];
                    goes[b + kFine] |= goes[b + kCoarse];
                }
                for (bool first : {true, false})
                    for (int o = 0; o < 608; ++o) {
                        const int l = o < 112 ? -1 : (o - 112) % 62;
                        if (goes[o] && first == (l == kForm || l == kMode)) toUnit(Field::at(Voice, p, o), is);
                    }
            }
            std::memcpy(unit.voice[p], is, 608);
        }
    }

    // Under ctl: a port chosen in its menu becomes the name the session keeps.
    void picked(int param, const std::string& key, const std::vector<std::string>& shown) {
        if (!moved(param)) return;
        const int at = (int)get(param);
        st.setData(key + ".name", at >= 1 && at <= (int)shown.size() ? shown[(size_t)at - 1] : "");
        linkStale = true;
    }

    // Under ctl: one of the two port menus, which is Off, the system's ports and the chosen one though it is
    // not there. The chosen port's name when the system has it.
    std::string portMenu(int param, const std::string& key, std::vector<std::string> ports, std::vector<std::string>& shown, bool on) {
        picked(param, key, shown);
        const std::string chosen = st.data(key + ".name");
        const bool there = std::find(ports.begin(), ports.end(), chosen) != ports.end();
        std::string items = "Off";
        for (auto& p : ports) items += "\n" + p;
        if (!chosen.empty() && !there) {
            items += "\n" + chosen + (on ? " (not connected)" : "");
            ports.push_back(chosen);
        }
        shown = std::move(ports);
        st.setData("live." + key + ".items", items);
        const int at = chosen.empty() ? 0 : 1 + (int)(std::find(shown.begin(), shown.end(), chosen) - shown.begin());
        if (at != (int)get(param)) put(param, at);
        return there ? chosen : std::string();
    }

    // The status line: what the link last did for a few seconds, then how it stands.
    void say(const std::string& s) {
        linkNote = s;
        noteTicks = kNoteTicks;
        showStatus();
    }
    void showStatus() { st.setData("live.midi.status", noteTicks > 0 ? linkNote : linkStands); }

    void flash(const char* key, unsigned count, unsigned& seen, int& lit) {
        if (count != seen) {
            seen = count;
            if (lit == 0) st.setData(key, "1");
            lit = kLampTicks;
        } else if (lit > 0 && --lit == 0) {
            st.setData(key, "0");
        }
    }

    // Under ctl: a search's answer into the two ports and the device number.
    void linkFound(const fsvr::MidiLink::Search& f) {
        linkStale = true;
        if (f.out.empty()) return say(f.outputs ? "No FS1R answered on " + std::to_string(f.outputs) + (f.outputs == 1 ? " output" : " outputs") : "No MIDI output to ask");
        st.setData("midi.out.name", f.out);
        if (!f.in.empty()) st.setData("midi.in.name", f.in);
        put(midiDevice, f.device + 1);
        say(f.in.empty() ? "FS1R found, but the port from it is open as FSVR's own MIDI input"
                         : "FS1R found, device number " + std::to_string(f.device + 1));
    }

    // Worker, every tick, outside ctl since a port can take its time to open or close: the switch and the two
    // port choices into open ports, the status line and the lamps.
    void linkPorts() {
        flash("live.midi.tx", link.sent(), sentSeen, sentLamp);
        flash("live.midi.rx", link.received(), heardSeen, heardLamp);
        if (noteTicks > 0 && --noteTicks == 0) showStatus();
        if (fsvr::MidiLink::Search found; link.searched(found)) {
            std::lock_guard<std::mutex> g(ctl);
            linkFound(found);
        }
        link.setDevice((int)get(midiDevice) - 1);
        if (link.searching()) return;
        const bool on = get(midiLink) != 0;
        if (on && ++linkTicks >= kListTicks) linkStale = true;
        if (!linkStale.exchange(false)) return;
        linkTicks = 0;
        if (!on) {
            link.close();
            noteTicks = 0;
        }
        std::vector<std::string> outs = on ? link.outputs() : std::vector<std::string>(), ins = on ? link.inputs() : std::vector<std::string>();
        std::string out, in;
        {
            std::lock_guard<std::mutex> g(ctl);
            out = portMenu(midiOut, "midi.out", std::move(outs), outPorts, on);
            in = portMenu(midiIn, "midi.in", std::move(ins), inPorts, on);
        }
        const std::string failed = on ? link.open(out, in) : std::string();
        const std::string wantOut = st.data("midi.out.name"), wantIn = st.data("midi.in.name");
        if (!on) linkStands = "Not connected";
        else if (wantOut.empty() && wantIn.empty()) linkStands = "Choose the FS1R's two ports, or press Detect";
        else if (!failed.empty()) linkStands = "Cannot open " + failed + (standalone && failed == in ? ": untick it under Audio and MIDI" : ": another program has it");
        else if (out != wantOut || in != wantIn) linkStands = (out != wantOut ? wantOut : wantIn) + " is not connected";
        else linkStands = link.sends() && link.hears() ? "Connected both ways" : link.sends() ? "Connected to the FS1R, with no port from it" : "Hearing the FS1R, with no port to it";
        showStatus();
    }

    // The Options page's buttons, as text data midi.request.
    void linkRequest(const std::string& r) {
        if (r == "detect") {
            {
                std::lock_guard<std::mutex> g(ctl);
                put(midiLink, 1);
            }
            link.search();
            linkStands = "Looking for an FS1R on every port";
            noteTicks = 0;
            return showStatus();
        }
        std::lock_guard<std::mutex> g(ctl);
        if (!link.sends()) return say("No port to the FS1R is open");
        if (r.rfind("get.", 0) == 0 && !link.hears()) return say("No port from the FS1R is open");
        const int p = selectedPart(), fseq = model.perf[0x17];
        const std::string part = "part " + std::to_string(p + 1), slot = "internal Fseq " + std::to_string(fseq + 1);
        const bool preset = model.perf[0x16] & 1;   // the performance's Fseq bank
        if (r == "send.perf") {
            link.send(bulk(0x10, 0, 0, model.perf, 400));
            for (int k = 0; k < 4; ++k) link.send(bulk(0x40 + k, 0, 0, model.voice[k], 608));
            std::memcpy(unit.perf, model.perf, 400);
            std::memcpy(unit.voice, model.voice, sizeof unit.voice);
            say("Sent the performance and its four voices");
        } else if (r == "send.voice") {
            link.send(bulk(0x40 + p, 0, 0, model.voice[p], 608));
            std::memcpy(unit.voice[p], model.voice[p], 608);
            say("Sent the voice of " + part);
        } else if (r == "send.fseq") {
            std::vector<uint8_t> dump, held;
            dev.getState(dump);
            Model().parse(dump, &held);
            if (held.empty()) return say("No Fseq is loaded");
            if (preset) return say("The performance plays a preset Fseq, which the FS1R has");
            link.send(bulk(0x60, 0, fseq, held.data(), held.size()));
            for (int o : kFseqOwn) unit.perf[o] = 0xFF;   // the FS1R loads it, and takes these from it: syncUnit sends FSVR's
            say("Sent the Fseq to the FS1R's " + slot);
        } else if (r == "send.system") {   // a byte at a time, as the engine takes them: the FS1R's loader takes no system bulk
            for (int l = 0; l < 76; ++l)
                if (l != kDeviceByte) toUnit(Field::at(System, 0, l), model.sys);
            say("Sent the system settings");
        } else if (r == "get.perf") {
            link.send(dumpRequest(0x10, 0, 0));
            for (int k = 0; k < 4; ++k) link.send(dumpRequest(0x40 + k, 0, 0));
            say("Asked the FS1R for its performance and voices");
        } else if (r == "get.voice") {
            link.send(dumpRequest(0x40 + p, 0, 0));
            say("Asked the FS1R for the voice of " + part);
        } else if (r == "get.fseq") {
            link.send(dumpRequest(0x60 | (preset ? 1 : 0), 0, fseq));
            say(preset ? "Asked the FS1R for preset Fseq " + std::to_string(fseq + 1) : "Asked the FS1R for its " + slot);
        } else if (r == "get.system") {
            link.send(dumpRequest(0x00, 0, 0));
            say("Asked the FS1R for its system settings");
        }
    }

    // ---- requests from the GUI ---------------------------------------------------------------------

    std::string take(const std::string& key) {
        std::string v = st.data(key);
        if (!v.empty()) st.setData(key, "");
        return v;
    }

    // A status line for the library page: it clears itself after five seconds, and a session never brings one back.
    void message(const std::string& s) {
        st.setData("live.message", s);
        messageTicks = 150;
    }

    // The library's read error on the status line, once each time it changes.
    void libraryError() {
        if (lib.error == libError) return;
        libError = lib.error;
        if (!libError.empty()) message(libError);
    }

    int selectedPart() const {   // the GUI's {part} var, out of its saved state
        Json ui;
        if (!hollow::parseJson(st.ui(), ui)) return 0;
        const std::string p = ui["vars"]["part"].str("p1");
        return p.size() == 2 && p[1] >= '1' && p[1] <= '4' ? p[1] - '1' : 0;
    }

    void requests() {
        if (take("live.riff.play") == "1") {
            std::lock_guard<std::mutex> g(ctl);
            playRiff();
        }
        st.setData("live.riff", riff.playing() ? "Stop" : "");
        if (std::string path = take("patch.import"); !path.empty()) importFiles(path, false);
        if (std::string path = take("fseq.import"); !path.empty()) importFiles(path, true);
        if (std::string path = take("sysex.export"); !path.empty()) exportSyx(path);
        if (std::string path = take("fsvr.export"); !path.empty()) exportPreset(path);
        if (std::string path = take("bank.export"); !path.empty()) exportBank(path);
        if (take("save.open") == "1") openSave();
        if (take("save.request") == "1") saveToBank();
        if (take("browse.clear") == "1") clearFilters();
        if (std::string d = take("bank.drop"); !d.empty()) dropOnBank(d);
        if (std::string c = itemContext(); c != itemSeen) {
            std::lock_guard<std::mutex> g(ctl);
            describeItem(itemSeen = c);
        }
        if (std::string c = st.data("bank.context"); c != bankSeen) describeBank(bankSeen = c);
        if (std::string r = take("item.request"); !r.empty()) itemRequest(r);
        if (std::string r = take("bank.request"); !r.empty()) bankRequest(r);
        if (std::string r = take("tags.request"); !r.empty()) tagsRequest(r);
        if (std::string path = take("fseq.export"); !path.empty()) exportFseq(path);
        if (std::string path = take("fseq.import_audio"); !path.empty()) importAudio(path);
        if (std::string r = take("mark.request"); !r.empty()) {
            std::lock_guard<std::mutex> g(ctl);
            if (itemOf(target)) mark(keysOf(targets), std::atoi(r.c_str()));
        }
        for (const char* key : {"mark.drop", "category.drop"})
            if (std::string d = take(key); !d.empty()) dropOnFilter(d, key[0] == 'm');
        if (std::string r = take("opt.request"); !r.empty()) optionRequest(r);
        if (take("live.measure.request") == "1") {
            std::lock_guard<std::mutex> g(ctl);
            toggleMeasuring();
        }
        if (std::string r = take("fxp.request"); !r.empty()) fxRequest(r);
        if (std::string r = take("clip.request"); !r.empty()) clipRequest(r);
        if (std::string r = take("midi.request"); !r.empty()) linkRequest(r);
        for (int p = 0; p < 4; ++p)
            if (take("morph.request.p" + std::to_string(p + 1)) == "normalize") {
                std::lock_guard<std::mutex> g(ctl);
                const int e = edit(p), c = e < 4 ? e : lastCorner[p];
                for (auto& corner : corners[p]) corner = corners[p][c];
                remorph(p);
                show(p);
            }
    }

    // Import, a pick or a drop of any patch files: one .synp or .fsvr alone plays and opens Save (importPreset). Else a
    // file becomes a bank of the library, named after it, and what it holds first loads (its first performance,
    // else its first voice into the selected part, else its first Fseq). Several files, one path a line, or a
    // folder walked through its subfolders, share one bank, named after the folder.
    void importFiles(const std::string& list, bool fseqFirst) {
        std::vector<std::string> paths, files;
        for (size_t a = 0; a < list.size();) {
            const size_t e = std::min(list.find('\n', a), list.size());
            if (e > a) paths.push_back(list.substr(a, e - a));
            a = e + 1;
        }
        std::string err, name;
        std::error_code ec;
        const bool folder = std::any_of(paths.begin(), paths.end(), [&](const std::string& p) { return std::filesystem::is_directory(std::filesystem::u8path(p), ec); });
        if (folder && paths.size() == 1) name = std::filesystem::u8path(paths[0]).filename().u8string();
        if (!importPaths(paths, files, err)) { message(err); return; }
        if (files.empty()) { message("Nothing FSVR can read in " + name + ": no files in it"); return; }
        if (files.size() == 1 && !folder && !fseqFirst && isPreset(files[0])) return importPreset(files[0]);
        Report report;
        std::lock_guard<std::mutex> g(ctl);
        const std::vector<int> made = files.size() == 1 && !folder ? std::vector<int>{lib.import(files[0], err, &report)} : lib.importAll(files, err, &report, name);
        const std::string notes = report.summary();
        if (made.empty() || made[0] < 0) {
            if (!err.empty()) err[0] = (char)std::toupper((unsigned char)err[0]);
            message(err + (notes.empty() ? "" : " (" + notes + ")"));
            return;
        }
        const int k = made[0];
        const Bank& b = lib.banks[(size_t)k];
        openBank(k);
        writeLists();
        std::string more;
        if (made.size() > 1) more = ", and " + std::to_string(made.size() - 1) + " more as banks of their own";   // FS1R dumps
        if (!err.empty()) more += "; " + err;
        if (!notes.empty()) more += "; " + notes;
        message("Imported \"" + b.name + "\": " + std::to_string(b.perfs.size()) + " performances, " + std::to_string(b.voices.size()) +
                " voices, " + std::to_string(b.fseqs.size()) + " Fseqs" + more);
        if (!b.fseqs.empty() && (fseqFirst || (b.perfs.empty() && b.voices.empty()))) {
            const int n = lib.number(lib.fseqs, k, 0);
            putUser(fseqUser, userFseq, n);
            choose(fseqBank, 0);
            loadUserFseq(n);
        } else if (!b.perfs.empty() && !b.perfs[0].ofVoice) {
            const int n = lib.number(lib.perfs, k, 0);
            putUser(perfUser, userPerf, n);
            put(perfBank, 1);
            loadUserPerf(n);
        } else if (!b.voices.empty()) {   // a bank of voices, whose performances only play them, loads its first into the part
            const int p = selectedPart(), n = lib.number(lib.voices, k, 0);
            putUser(partUser[p], userVoice[p], n);
            choose(partBank[p], 1);
            loadPartVoice(p);
        }
    }

    // Export SysEx writes the whole FS1R: system, performance, its four voices and its Fseq.
    void exportSyx(const std::string& path) {
        std::vector<uint8_t> dump;
        {
            std::lock_guard<std::mutex> g(ctl);
            dev.getState(dump);
        }
        if (!writeFile(path, dump)) message("Cannot write " + path);
        else message("Saved " + std::filesystem::u8path(path).filename().u8string());
    }

    // ---- presets: the performance with its four voices and its Fseq -------------------------------

    std::string perfName() const {
        std::string n;
        for (int k = 0; k < 12; ++k) n += model.perf[k] >= 32 && model.perf[k] < 127 ? (char)model.perf[k] : ' ';
        while (!n.empty() && n.back() == ' ') n.pop_back();
        return n;
    }

    // Under ctl: the engine's performance, voices and Fseq as the FS1R dumps them, the performance named.
    std::vector<uint8_t> presetBytes(const std::string& name) {
        std::vector<uint8_t> dump, out;
        dev.getState(dump);
        for (size_t i = 0; i + 6 < dump.size();) {
            size_t j = i + 1;
            while (j < dump.size() && dump[j] != 0xF7) ++j;
            std::vector<uint8_t> m(dump.begin() + (long)i, dump.begin() + (long)std::min(j + 1, dump.size()));
            i = j + 1;
            if (m[6] == 0x00) continue;   // the system is the FS1R's, not the preset's
            if (m[6] == 0x10) {
                Item perf;
                perf.address = 0x10;
                perf.syx = m;
                m = renamed(perf, name);
            }
            out.insert(out.end(), m.begin(), m.end());
        }
        return out;
    }

    // Under ctl: the engine's performance name and category, as the FS1R's parameter changes.
    void setPerf(const std::string* name, int category) {
        for (int k = 0; name && k < 12; ++k) {
            const char c = k < (int)name->size() ? (*name)[(size_t)k] : ' ';
            model.perf[k] = (uint8_t)(c >= 32 && c < 127 ? c : ' ');
            Field f;
            f.h = 0x10;
            f.l = k;
            f.off = k;
            send(f, model.perf);
        }
        if (name) st.setData("perf.name", perfName());
        if (category >= 0 && perfCategory >= 0) {
            const Field& f = fields[(size_t)perfCategory];
            f.set(model.perf, f.toRaw(category));
            send(f, model.perf);
            put(perfCategory, category);
        }
    }

    static std::string trimmed(std::string s) {
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\n' || s.back() == '\r')) s.pop_back();
        size_t a = 0;
        while (a < s.size() && s[a] == ' ') ++a;
        return s.substr(a);
    }

    // The Save modal opens on the performance's name, and on its own bank when it came from one, else the
    // bank the browser shows, else a new bank.
    void openSave() {
        std::lock_guard<std::mutex> g(ctl);
        st.setData("save.name", perfName());
        const int bank = get(perfBank) == 1 && lib.perf(userPerf) ? lib.perfs[(size_t)userPerf - 1].bank + 1 : chosenBank().bank + 1;
        put(saveBank, saveRow(bank));
        // A new bank's name starts on one no bank has, so the name shown is the name the file gets.
        std::string fresh = "My Presets";
        auto taken = [&](const std::string& n) {
            return std::any_of(lib.banks.begin(), lib.banks.end(), [&](const Bank& b) { return b.name == n; });
        };
        for (int k = 2; taken(fresh); ++k) fresh = "My Presets " + std::to_string(k);
        st.setData("save.bank_name", fresh);
    }

    // The Save modal's row for a browser bank row: its list leaves out the read-only banks, so <New Bank> for one.
    int saveRow(int bank) const {
        if (bank < 1 || bank > (int)lib.banks.size() || lib.banks[(size_t)bank - 1].readonly()) return 0;
        return (int)std::count_if(lib.banks.begin(), lib.banks.begin() + bank, [](const Bank& b) { return !b.readonly(); });
    }

    // Save to Bank: the performance with its voices and Fseq into the bank the modal chose, or a new one.
    // A performance of the same name there is replaced, with the voices and Fseq that came with it.
    void saveToBank() {
        std::string name = trimmed(st.data("save.name")).substr(0, 12), err;
        if (name.empty()) name = "Untitled";
        std::lock_guard<std::mutex> g(ctl);
        setPerf(&name, -1);
        const std::vector<uint8_t> bytes = presetBytes(name);
        const int row = (int)get(saveBank), banks = (int)lib.banks.size();
        int k = row < 1 ? banks : 0;
        while (k < banks && saveRow(k + 1) != row) ++k;
        if (k == banks) {
            const std::string bankName = trimmed(st.data("save.bank_name"));
            k = lib.addFolder(bankName.empty() ? name : bankName, {{name, bytes}}, err);
        } else {
            const Bank& b = lib.banks[(size_t)k];
            std::vector<Library::Splice> e;
            for (auto& perf : b.perfs)
                if (trimmed(perf.name) == name && !perf.fromDx) {   // a DX performance stays, and the FS1R one goes after it
                    e = presetRanges(b, perf);
                    e[0].bytes = bytes;
                    break;
                }
            if (e.empty()) e.push_back({SIZE_MAX, 0, bytes});
            if (!lib.splice(k, e, err)) k = -1;
        }
        if (k < 0) { message(err); return; }
        const Bank& b = lib.banks[(size_t)k];
        for (int i = (int)b.perfs.size() - 1; i >= 0; --i)
            if (trimmed(b.perfs[(size_t)i].name) == name && !b.perfs[(size_t)i].fromDx) {
                putUser(perfUser, userPerf, lib.number(lib.perfs, k, i));
                break;
            }
        put(perfBank, 1);
        openBank(k);
        put(edited, 0);
        st.setData("perf.user.name", name);
        writeLists();
        message("Saved \"" + name + "\" to " + b.name);
        if (take("save.then_close") == "1") st.setData("hollow.close", "1");   // the standalone was closing
    }

    // A performance's bytes in its bank: its own first, then the voices and Fseq that came with it.
    static std::vector<Library::Splice> presetRanges(const Bank& b, const Item& perf) {
        std::vector<Library::Splice> e{{perf.at, perf.len, {}}};
        for (int v : perf.partVoice)
            if (v >= 0) e.push_back({b.voices[(size_t)v].at, b.voices[(size_t)v].len, {}});
        if (perf.fseq >= 0) e.push_back({b.fseqs[(size_t)perf.fseq].at, b.fseqs[(size_t)perf.fseq].len, {}});
        return e;
    }

    // Export Preset: a patch file, .synp (patchfile.h): the sysex a performance and its voices and Fseq load from, and
    // meta.json with its name and category. FSVR's older .fsvr presets, XML, still import.
    void exportPreset(const std::string& path) {
        bool ok;
        {
            std::lock_guard<std::mutex> g(ctl);
            ok = writePreset(path);
        }
        if (!ok) message("Cannot write " + path);
        else message("Exported " + std::filesystem::u8path(path).filename().u8string());
    }

    bool writePreset(const std::string& path) {   // under ctl
        PatchFile f;
        f.kind = "performance";
        f.name = perfName();
        f.category = std::clamp((int)model.perf[14], 0, 22);
        f.syx = presetBytes(f.name);
        // Over a file of the same patch, the same sysex, it stays that patch: its uid and what its file says are
        // kept, and a save that would not change its content writes nothing.
        std::vector<uint8_t> was;
        PatchFile old;
        const bool same = readFile(path, was) && readPatchFile(was, old) && old.kind == f.kind && old.syx == f.syx;
        if (same) f.file = std::move(old.file);
        const std::vector<uint8_t> bytes = writePatchFile(f, same ? was : std::vector<uint8_t>{});
        return bytes.empty() || writeFile(path, bytes);
    }

    // ---- options: the Options page, kept for every instance ---------------------------------------

    // <Documents>/FSVR (the library's folder's parent), where Settings.json and Init.synp live.
    std::string optionsFile(const char* name) const { return (std::filesystem::u8path(lib.dir).parent_path() / name).u8string(); }

    static const char* optionKey(size_t k) { return k < kScale ? kOptions[k].first : "scale"; }

    void readOptions() {
        for (size_t k = 0; k < kScale; ++k) options[k] = P(kOptions[k].second) >= 0 ? st.def((size_t)P(kOptions[k].second)).def : 0;
        options[kScale] = 1;
        std::vector<uint8_t> raw;
        Json j;
        if (readFile(optionsFile("Settings.json"), raw) && hollow::parseJson(std::string(raw.begin(), raw.end()), j))
            for (size_t k = 0; k <= kScale; ++k) options[k] = j[optionKey(k)].num(options[k]);
        if (options[kScale] != 1 && st.ui().empty())   // a new window opens at the last scale
            st.setUi("{\"scale\":" + hollow::formatNumber("%g", options[kScale]) + "}");
        applyOptions();
    }

    // The options as Settings.json has them: at the start, and over what a session brought back.
    void applyOptions() {
        for (size_t k = 0; k < kScale; ++k) put(P(kOptions[k].second), options[k]);
        st.setData("opt.init_name", initName());
    }

    // Worker, a few times a second: an option or the window's scale changed here, so Settings.json follows.
    void watchOptions() {
        double now[kScale + 1];
        for (size_t k = 0; k < kScale; ++k) now[k] = P(kOptions[k].second) >= 0 ? get(P(kOptions[k].second)) : options[k];
        Json ui;
        now[kScale] = hollow::parseJson(st.ui(), ui) ? ui["scale"].num(options[kScale]) : options[kScale];
        if (std::equal(now, now + kScale + 1, options)) return;
        std::copy(now, now + kScale + 1, options);
        std::string j = "{";
        for (size_t k = 0; k <= kScale; ++k) j += std::string(k ? ", " : "") + "\"" + optionKey(k) + "\": " + hollow::formatNumber("%g", options[k]);
        j += "}\n";
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(optionsFile("")), ec);
        writeFile(optionsFile("Settings.json"), std::vector<uint8_t>(j.begin(), j.end()));
    }

    // ---- stars: on any preset, kept for every instance ------------------------------------------------

    // synp's key for a preset, which its star is kept under: the same sysex in two banks shares one, and a built-in
    // preset takes a star without its bank changing. A performance made for a voice has the voice's.
    const std::string& keyOf(const Target& t) const {
        const Item& it = *itemOf(t);
        return keyOf(it.ofVoice ? lib.banks[(size_t)refOf(t)->bank].voices[(size_t)it.partVoice[0]] : it);
    }
    static const std::string& keyOf(const Item& it) {
        if (it.key.empty()) it.key = synp::hashKey(it.syx);
        return it.key;
    }
    std::vector<std::string> keysOf(const std::vector<Target>& presets) const {
        std::vector<std::string> keys;
        for (auto& t : presets) keys.push_back(keyOf(t));
        return keys;
    }

    void openSearch() {
        std::vector<std::string> files;
        for (auto& p : packs())
            for (auto& f : p.files)
                if (fsvr::isRaw(f.first)) files.push_back(p.bank.name + "/" + f.first);
        auto read = [](const std::string& file, std::vector<uint8_t>& out) {   // "Templates/pack.json", and the presets' own
            const size_t slash = file.find('/');
            for (auto& p : packs())
                if (const auto f = p.files.find(file.substr(slash + 1)); p.bank.name == file.substr(0, slash) && f != p.files.end()) {
                    out = f->second;
                    return true;
                }
            return false;
        };
        std::error_code ec;
        const bool first = !std::filesystem::exists(std::filesystem::u8path(optionsFile("library-state.json")), ec);
        std::string err;
        Value colours = Value::array();
        for (int m = 1; m < kJunk; ++m) colours.items.push_back(Value::number(m));
        search.find("colours", valueOf({{"marks", colours}}));
        search.find("junk", valueOf({{"junk", Value::string("only")}}));
        search.find("stars", valueOf({{"starred", Value::boolean(true)}}));
        const bool open = search.open(optionsFile(""), lib.dir, std::move(files), read, factory, err);
        std::lock_guard<std::mutex> g(ctl);
        readNames();
        if (!open) message("No search and no stars: " + err);
        else if (first) starRatings();
    }

    using Value = synp::json::Value;

    // Ratings.json, which FSVR kept before the stars: its presets rated 4 or 5 get one, once. It names a preset by its
    // kind and its sysex's FNV-1a hash.
    void starRatings() {
        std::vector<uint8_t> raw;
        Json ratings;
        if (!readFile(optionsFile("Ratings.json"), raw) || !hollow::parseJson(std::string(raw.begin(), raw.end()), ratings)) return;
        std::vector<std::string> keys;
        auto rated = [&](const Target& t) {
            uint64_t h = 1469598103934665603ull;
            for (uint8_t b : itemOf(t)->syx) h = (h ^ b) * 1099511628211ull;
            char name[20];
            std::snprintf(name, sizeof name, "%c%016llx", "pvf"[t.kind], (unsigned long long)h);
            if (ratings[name].integer() >= 4) keys.push_back(keyOf(t));
        };
        for (int kind = 0; kind < 3; ++kind) {
            for (int i = 0; itemOf({kind, 0, i}); ++i) rated({kind, 0, i});
            for (int n = 1; itemOf({kind, n, -1}); ++n) rated({kind, n, -1});
        }
        star(keys, true);
    }

    // A star clicked: "code<TAB>1<TAB>count". The count is new with each click, so a click is taken once by its value and the
    // key is never cleared, which would race the editor writing the next one.
    std::string clickSeen[3];
    void starClicks() {
        static const char* keys[3] = {"live.star.click.perf", "live.star.click.voice", "live.star.click.fseq"};
        for (int kind = 0; kind < 3; ++kind) {
            const std::string click = st.data(keys[kind]);
            if (click.empty() || click == clickSeen[kind]) continue;
            clickSeen[kind] = click;
            toggleStar(targetOf(kind, click.substr(0, click.find('\t'))));
        }
    }

    void star(const std::vector<std::string>& keys, bool on) {
        search.change(valueOf({{"op", Value::string("star")}, {"keys", Value::strings(keys)}, {"on", Value::boolean(on)}}), "stars", on);
    }

    // A preset's colour, 1 to 7, or kJunk: listed only when browse.mark asks for junk. synp keeps both, as it does the stars.
    static constexpr int kJunk = 8;
    int browseMark = -1;
    int markOf(const std::string& key) const { return search.found("junk", key) ? kJunk : search.found("colours", key); }

    // The names the user gives the colours, which dialog_colours edits: each is its text data key's, until synp has it.
    std::string markNames[kJunk];
    int namesAsked = 0;
    void readNames() {
        search.call(valueOf({{"op", Value::string("tags")}, {"limit", Value::number(0)}}), [this, asked = ++namesAsked](const Value& answer) {
            const Value *ok = answer.get("ok"), *names = ok ? ok->get("markNames") : nullptr;
            if (!names || asked != namesAsked) return;
            for (int m = 1; m < kJunk; ++m) {
                const Value* name = names->get(std::to_string(m));
                st.setData("live.mark.name." + std::to_string(m), markNames[m] = name ? name->str() : "");
            }
        });
    }
    void nameColours() {
        for (int m = 1; m < kJunk; ++m) {
            const std::string name = st.data("live.mark.name." + std::to_string(m));
            if (name == markNames[m]) continue;
            markNames[m] = name;
            search.call(valueOf({{"op", Value::string("markName")}, {"color", Value::number(m)}, {"name", Value::string(name)}}), nullptr);
            readNames();   // as synp has it: trimmed, or the old one when it is too long
        }
    }

    void mark(const std::string& key, int m) { mark(std::vector<std::string>{key}, m); }
    void mark(const std::vector<std::string>& presets, int m) {   // 0 takes the colour off, kJunk junks them or, when they all are junk, takes them out
        const Value keys = Value::strings(presets);
        const bool junk = std::any_of(presets.begin(), presets.end(), [this](const std::string& key) { return markOf(key) != kJunk; });
        if (m == kJunk) search.change(valueOf({{"op", Value::string("junk")}, {"keys", keys}, {"on", Value::boolean(junk)}}), "junk", junk);
        else search.change(valueOf({{"op", Value::string("mark")}, {"keys", keys}, {"color", Value::number(m)}}), "colours", m);
    }

    // A preset whose file had no uid has another key once it is written: what the user said of it goes along. The old key
    // keeps it too, for a copy elsewhere has the same one.
    void rekeyed(const std::string& was, const std::string& now) {
        if (was == now) return;
        search.call(valueOf({{"op", Value::string("get")}, {"key", Value::string(was)}}), [this, now](const Value& answer) { setTags(now, {}, tagsIn(answer)); });
        if (search.found("stars", was)) star({now}, true);
        if (const int m = markOf(was)) mark(now, m);
    }

    void toggleStar(const Target& t) {
        if (itemOf(t)) star({keyOf(t)}, !search.found("stars", keyOf(t)));
    }

    // The user's own tags (synp's), edited in dialog_tags as one line with a comma between them, and the menu under the lists
    // that shows one of them, by its name in the text data browse.tag.
    std::string ownTag;                      // the tag shown
    std::vector<std::string> tagsKeys;       // the presets the dialog is on
    std::vector<std::string> tagsWere;       // and the right-clicked one's tags when it opened

    static std::vector<std::string> tagsIn(const Value& answer) {
        const Value *ok = answer.get("ok"), *row = ok ? ok->get("row") : nullptr;
        return row ? row->get("userTags")->stringList() : std::vector<std::string>();
    }

    void setTags(const std::string& key, const std::vector<std::string>& were, const std::vector<std::string>& now) { setTags(std::vector<std::string>{key}, were, now); }
    void setTags(const std::vector<std::string>& keys, const std::vector<std::string>& were, const std::vector<std::string>& now) {
        if (were == now) return;
        search.change(valueOf({{"op", Value::string("tag")}, {"keys", Value::strings(keys)}, {"remove", Value::strings(were)}, {"add", Value::strings(now)}}), "own tag",
                      std::find(now.begin(), now.end(), ownTag) != now.end());
    }

    void tagsRequest(const std::string& r) {
        std::lock_guard<std::mutex> g(ctl);
        if (r == "open") {
            if (!itemOf(target)) return;
            tagsKeys = keysOf(targets);
            search.call(valueOf({{"op", Value::string("get")}, {"key", Value::string(keyOf(target))}}), [this](const Value& answer) {
                std::string line;
                for (auto& t : tagsWere = tagsIn(answer)) line += (line.empty() ? "" : ", ") + t;
                st.setData("item.tags", line);
            });
            return;
        }
        std::vector<std::string> gone, added;   // several presets each keep the tags that stood there and the dialog did not show
        tagsTyped("item.tags", tagsWere, gone, added);
        setTags(tagsKeys, gone, added);
    }

    void tagsTyped(const char* key, const std::vector<std::string>& were, std::vector<std::string>& gone, std::vector<std::string>& added) const {
        const std::vector<std::string> now = splitAtCommas(st.data(key));
        for (auto& t : were)
            if (std::find(now.begin(), now.end(), t) == now.end()) gone.push_back(t);
        for (auto& t : now)
            if (std::find(were.begin(), were.end(), t) == were.end()) added.push_back(t);
    }

    int tagsLook = -1;   // the library's changes() when they were listed
    void listTags() {
        const Value query = valueOf({{"entries", Value::boolean(true)}, {"junk", Value::string("show")}});
        search.call(valueOf({{"op", Value::string("tags")}, {"query", query}, {"limit", Value::number(10000)}}), [this](const Value& answer) {
            const Value *ok = answer.get("ok"), *tags = ok ? ok->get("tags") : nullptr;
            if (!tags) return;
            std::set<std::string> own;
            for (auto& t : tags->items)
                if (t.get("source")->str() == "user") own.insert(synp::tagOf(t.get("key")->str(), t.get("value")->str()));
            std::string menu = "Any Tag\tbrowse.tag=\n";
            for (auto& t : own) menu += hollow::menuLine(t) + "\tbrowse.tag=" + t + "\n";
            st.setData("live.tag.menu", menu);
        });
    }

    // The Init Patch's file: Init.synp, else an Init.fsvr as FSVR wrote it before patch files (XML); "" for none.
    static constexpr const char* kInit = "Init.synp";
    static constexpr const char* kInitOld = "Init.fsvr";
    std::string initFile() const {
        std::error_code ec;
        for (const char* name : {kInit, kInitOld})
            if (std::filesystem::exists(std::filesystem::u8path(optionsFile(name)), ec)) return optionsFile(name);
        return {};
    }

    std::string initName() {
        std::vector<uint8_t> raw;
        const std::string init = initFile();
        if (init.empty() || !readFile(init, raw)) return "A001 Zap ! (factory)";
        PatchFile f;
        const std::string name = readPatchFile(raw, f) ? trimmed(f.name) : std::string();
        return name.empty() ? "Untitled" : name;
    }

    // A patch file as the Init Patch, under ctl: it plays under its own name, in no bank.
    void playInit(const std::string& path) {
        const std::string name = playPreset(path);
        if (name.empty()) return;
        userPerf = 0;
        put(perfBank, 1);
        st.setData("perf.user.name", name);
        put(edited, 0);
        syncBrowse();
    }

    // The Init Patch, or the factory's A001 when none is set: under ctl.
    void playInitPatch() {
        if (const std::string init = initFile(); !init.empty()) return playInit(init);
        put(perfProgram, 0);
        put(perfBank, 0);
        loadFactoryPerf(0);
    }

    // ---- effect presets ------------------------------------------------------------------------------

    // The menus' lists, built in, and the user's own from FxPresets.json beside the options.
    void fxLoad() {
        const std::vector<uint8_t> b = factoryBytes("fs1r_fx_presets.json");
        if (!fxp.load(std::string(b.begin(), b.end()))) std::fprintf(stderr, "FSVR: fs1r_fx_presets.json does not parse\n");
        for (const std::string& id : fxp.sectionParams()) fxSectionParams.push_back(P(id));
        fxReadUser();
    }

    // The user's presets as the file has them now. Read again before each save and delete, so that one instance
    // keeps what another saved; a file that is there but cannot be read is left as it is.
    bool fxReadUser() {
        const std::string path = optionsFile("FxPresets.json");
        std::vector<uint8_t> raw;
        std::error_code ec;
        const bool there = std::filesystem::exists(std::filesystem::u8path(path), ec);
        if ((there && !readFile(path, raw)) || !fxp.loadUser(std::string(raw.begin(), raw.end()))) {
            message("Cannot read " + path);
            return false;
        }
        fxMenusStale = fxStale = true;
        return true;
    }

    static constexpr size_t kFxName = 18;   // what the Preset dropdown's caption holds

    void fxWrite() {
        const std::string j = fxp.userJson();
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(optionsFile("")), ec);
        if (!writeFile(optionsFile("FxPresets.json"), std::vector<uint8_t>(j.begin(), j.end()))) message("Cannot write " + optionsFile("FxPresets.json"));
        fxMenusStale = fxStale = true;
    }

    int fxRaw(int i) const { return i >= 0 ? fields[(size_t)i].toRaw(get(i)) : 0; }
    int fxTypeNow(int b) const { return (int)std::lround(get(fxType[b])); }
    std::vector<int> fxWords(int b) const {   // the block's sixteen, raw
        std::vector<int> v;
        for (int k = 0; k < 16; ++k) v.push_back(fxRaw(fxSlot[b][k]));
        return v;
    }
    std::vector<int> fxSection() const {   // one per fxp.sectionParams(), raw
        std::vector<int> v;
        for (int i : fxSectionParams) v.push_back(fxRaw(i));
        return v;
    }
    void fxChoose(int i, int raw) { if (i >= 0) choose(i, fields[(size_t)i].toPlain(raw)); }

    static constexpr int kFxNoChoice = 65535;   // a preset param's value while its menu has nothing to mark

    // The caption and the menu's mark: choice n, or none. A pick selectors() has not seen yet keeps its number.
    void fxShow(int b, int n, const char* none) {
        const FxPresets::Entry* e = fxp.choice(b, (size_t)n);
        st.setData(std::string("live.fx.") + FxPresets::kBlock[b] + ".preset_name", e ? e->name : none);
        const double mark = e ? n : kFxNoChoice;
        const int i = fxPreset[b];
        if (i >= 0 && st.get((size_t)i) == sel[(size_t)i] && get(i) != mark) put(i, mark);
    }

    // Under ctl: each block's menu follows its type, and its caption and mark the setting it holds, whoever set it
    // (a menu, a knob, a performance, the host): "Custom" when no entry has those values. Effects From's follow
    // the section the same way, and it shows its own name while every effect is off.
    void fxFollow() {
        for (int b = 0; b < FxPresets::kBlocks; ++b) {
            const int t = fxTypeNow(b);
            std::vector<int> w = fxWords(b);
            if (t != fxShownType[b] || fxMenusStale) st.setData(std::string("live.fx.") + FxPresets::kBlock[b] + ".presets", fxp.menu(b, t));
            if (t != fxShownType[b] || w != fxShown[b] || fxStale) fxShow(b, fxp.find(b, t, w, fxApplied[b]), t == 0 ? "" : "Custom");
            fxShownType[b] = t;
            fxShown[b] = std::move(w);
        }
        if (fxMenusStale) st.setData("live.fx.section.presets", fxp.menu(FxPresets::kSection, 0));
        if (std::vector<int> v = fxSection(); v != fxSectionShown || fxStale) {
            bool off = true;
            for (int b = 0; b < FxPresets::kBlocks; ++b) off &= fxTypeNow(b) == 0;
            fxShow(FxPresets::kSection, fxp.findSection(v, fxApplied[FxPresets::kSection]), off ? "" : "Custom");
            fxSectionShown = std::move(v);
        }
        fxMenusStale = fxStale = false;
    }

    // A menu's n-th choice, picked or drawn: its values into the params. Under ctl.
    void fxApply(int b, size_t n) {
        const FxPresets::Entry* c = fxp.choice(b, n);
        if (!c) return;
        if (b == FxPresets::kSection) {
            fxApplySection(c->values);
            message("Effects from \"" + c->name + "\"");
        } else {
            for (int k = 0; k < 16; ++k)
                if (fxp.written(b, fxTypeNow(b), k)) fxChoose(fxSlot[b][k], c->values[(size_t)k]);
        }
        fxApplied[b] = c->name;
        fxStale = true;   // also when the choice moved no value
    }

    // A preset menu's command: "ask:<menu>", its Save as..., which opens the name dialog; "save", the dialog's
    // Save; "delete:<menu>:<n>", the user's n-th; "random:<menu>", any choice but the one it has.
    void fxRequest(const std::string& r) {
        std::lock_guard<std::mutex> g(ctl);
        if (r == "save") return fxSave();
        const size_t c1 = r.find(':'), c2 = r.find(':', c1 == std::string::npos ? r.size() : c1 + 1);
        if (c1 == std::string::npos) return;
        const std::string verb = r.substr(0, c1), menu = r.substr(c1 + 1, c2 - c1 - 1);
        const int b = FxPresets::blockOf(menu);
        if (b < 0) return;
        const int t = fxTypeNow(b);
        if (verb == "ask") {
            static const char* const what[] = {"insertion effect", "variation effect", "reverb"};
            st.setData("fxp.block", menu);
            st.setData("fxp.what", b == FxPresets::kSection ? "the effects, types and all" : std::string("the ") + what[b] + " (" + fxp.typeName(b, t) + ")");
            st.setData("fxp.new_name", (b == FxPresets::kSection || fxApplied[b].empty() ? perfName() : fxApplied[b]).substr(0, kFxName));
            st.setData("hollow.modal", "dialog_fx_save");
        } else if (verb == "delete") {
            const std::string name = fxp.userName(b, t, std::atoi(r.c_str() + c2 + 1));   // by name: the file's list may be another
            if (name.empty() || !fxReadUser() || !fxp.deleteUser(b, t, name)) return;
            fxWrite();
            message("Deleted the effect preset \"" + name + "\"");
        } else if (verb == "random") {
            const size_t now = (size_t)std::lround(get(fxPreset[b])), count = fxp.choices(b), others = count - (now < count);
            if (others == 0) return;
            const size_t k = std::uniform_int_distribution<size_t>(0, others - 1)(fxRandom);
            fxApply(b, k + (k >= now));
        }
    }

    // A whole effect section: the three types first, so that the engine loads each type's own values before
    // the ones after it overwrite them, as a hardware editor sends them; then every other effect byte, less
    // the slots the new types do not have.
    void fxApplySection(const std::vector<int>& values) {
        if (values.size() != fxSectionParams.size()) return;
        int type[FxPresets::kBlocks];
        for (int b = 0; b < FxPresets::kBlocks; ++b) {
            type[b] = values[(size_t)fxp.sectionType(b)];
            if (fxRaw(fxType[b]) != type[b])   // the engine loads the new type's own values: every slot is sent again, the ones that stay too
                for (int k = 0; k < 16; ++k)
                    if (fxSlot[b][k] >= 0) base[(size_t)fxSlot[b][k]] = std::nan("");
            fxChoose(fxType[b], type[b]);
            fxApplied[b].clear();
        }
        for (size_t i = 0; i < values.size(); ++i) {
            const std::array<int, 2> s = fxp.sectionSlot(i);
            if (s[0] < 0 || fxp.written(s[0], type[s[0]], s[1])) fxChoose(fxSectionParams[i], values[i]);
        }
    }

    // The name dialog's Save: the block's sixteen words, or the whole section, as a preset of the user's.
    void fxSave() {
        const std::string r = take("fxp.block"), name = trimmed(take("fxp.new_name").substr(0, kFxName));
        if (name.empty()) { message("An effect preset needs a name"); return; }
        const int b = FxPresets::blockOf(r);
        if (b < 0 || !fxReadUser()) return;
        fxp.addUser(b, fxTypeNow(b), name, b == FxPresets::kSection ? fxSection() : fxWords(b));
        fxApplied[b] = name;
        fxWrite();
        message("Saved the effect preset \"" + name + "\"");
    }

    void optionRequest(const std::string& r) {
        std::lock_guard<std::mutex> g(ctl);
        if (r == "fx_off") {   // insertion, variation and reverb to no effect, the EQ flat
            for (const char* id : {"fx.ins.type", "fx.var.type", "fx.rev.type", "fx.eq.low_gain", "fx.eq.mid_gain", "fx.eq.high_gain"}) choose(P(id), 0);
            message("All effects off");
        } else if (r == "init_set") {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::u8path(optionsFile("")), ec);
            if (!writePreset(optionsFile(kInit))) { message("Cannot write " + optionsFile(kInit)); return; }
            std::filesystem::remove(std::filesystem::u8path(optionsFile(kInitOld)), ec);   // an older one would play again when this one goes
            const std::string name = initName();
            st.setData("opt.init_name", name);
            message("The Init Patch is now \"" + name + "\"");
        } else if (r == "init_clear") {
            std::error_code ec;
            for (const char* name : {kInit, kInitOld}) std::filesystem::remove(std::filesystem::u8path(optionsFile(name)), ec);
            st.setData("opt.init_name", initName());
            message("The Init Patch is the factory's A001 Zap ! again");
        } else if (r == "init_patch") {   // the Init Patch, the system settings left alone
            playInitPatch();
            message("The Init Patch loaded");
        } else if (r == "init_all") {   // the system settings to their defaults, then the Init Patch
            for (int i : fieldParams)
                if (fields[(size_t)i].area == System) choose(i, st.def((size_t)i).def);
            playInitPatch();
            message("Init All: the system settings reset and the Init Patch loaded");
        }
    }

    // A patch file's performance (a .synp, or an older XML .fsvr), its voices and its Fseq into the engine, under
    // ctl. Its name, or "" with a message when it is not one.
    std::string playPreset(const std::string& path) {
        std::vector<uint8_t> raw;
        if (!readFile(path, raw)) { message("Cannot read " + path); return {}; }
        PatchFile file;
        if (!readPatchFile(raw, file)) { message(std::filesystem::u8path(path).filename().u8string() + " is not an FSVR preset"); return {}; }
        Bank b = readPatches(file.syx, "");
        if (b.perfs.empty()) { message("No performance in " + std::filesystem::u8path(path).filename().u8string()); return {}; }
        std::string name = trimmed(file.name).substr(0, 12);
        if (name.empty()) name = b.perfs[0].name;
        b.perfs[0].riff = riffOf(file.file);
        dev.allNotesOff();
        dev.loadSyx(b.perfs[0].syx.data(), b.perfs[0].syx.size(), 0, 0);
        followPerf(b.perfs[0], &b);
        adopt();
        return name;
    }

    static bool isPreset(const std::string& path) {   // a .synp or an XML .fsvr holding a performance, by its content
        std::vector<uint8_t> raw;
        PatchFile f;
        return readFile(path, raw) && readPatchFile(raw, f) && !readPatches(f.syx, "").perfs.empty();   // a voice or an Fseq alone is a bank of one
    }

    // One patch file imported: the preset plays at once, and the Save modal opens on its name.
    void importPreset(const std::string& path) {
        std::lock_guard<std::mutex> g(ctl);
        const std::string name = playPreset(path);
        if (name.empty()) return;
        put(edited, 1);   // in no bank yet
        st.setData("save.name", name);
        put(saveBank, saveRow(chosenBank().bank + 1));
        st.setData("save.then_close", "");
        st.setData("hollow.modal", "dialog_save");
    }

    // ---- copy and paste ------------------------------------------------------------------------------

    // The pages' right-click menus send "copy <clip> <prefix> <suffix>" and "paste <clip> <prefix> <suffix>" as
    // text data clip.request. A copy keeps every param whose id is the prefix, a name and the suffix, by that name
    // ("op.3.v." and ".p1" keep operator 3's voiced params as coarse, eg_l1 and so on); a paste sets the params
    // the names make with its own prefix and suffix, as edits the engine hears. A voiced and an unvoiced
    // operator's envelope params share their names, so an envelope pastes across the two.
    std::map<std::string, std::vector<std::pair<std::string, double>>> clips;
    struct PartClip { bool held = false; uint8_t perf[52] = {}; uint8_t voice[608] = {}; int user = 0; } partClip;

    void clipRequest(const std::string& r) {
        std::vector<std::string> w;
        for (size_t a = 0; a < r.size();) {
            const size_t e = std::min(r.find(' ', a), r.size());
            w.push_back(r.substr(a, e - a));
            a = e + 1;
        }
        w.resize(4);
        std::lock_guard<std::mutex> g(ctl);
        if (w[1] == "part") { partRequest(w[0] == "copy", w[2]); return; }
        const std::string &pre = w[2], &suf = w[3];
        if (w[0] == "copy") {
            auto& c = clips[w[1]];
            c.clear();
            for (size_t i = 0; i < st.size(); ++i) {
                const std::string& id = st.def(i).id;
                if (id.size() > pre.size() + suf.size() && id.compare(0, pre.size(), pre) == 0 && id.compare(id.size() - suf.size(), suf.size(), suf) == 0)
                    c.emplace_back(id.substr(pre.size(), id.size() - pre.size() - suf.size()), st.get(i));
            }
        } else if (w[0] == "paste") {
            for (auto& [name, v] : clips[w[1]]) choose(st.indexOf(pre + name + suf), v);
        }
    }

    // "copy part pN" and "paste part pN": the part's 52 performance bytes and its voice. A paste keeps the channels
    // the part receives on (Rcv Max and Rcv Ch), so it answers where it did, and goes in as a load does: the bytes
    // as parameter changes, the voice as one bulk, and adopt reads what the engine took back into the params.
    void partRequest(bool copy, const std::string& part) {   // under ctl
        const int p = part.size() == 2 && part[0] == 'p' && part[1] >= '1' && part[1] <= '4' ? part[1] - '1' : -1;
        if (p < 0) return;
        const int at = 192 + 52 * p;
        if (copy) {
            std::memcpy(partClip.perf, model.perf + at, 52);
            std::memcpy(partClip.voice, model.voice[p], 608);
            partClip.user = userVoice[p];
            partClip.held = true;
            return;
        }
        if (!partClip.held) return;
        uint8_t perf[400];
        std::memcpy(perf, model.perf, 400);
        for (int k = 0; k < 52; ++k)
            if (k != 3 && k != 4) perf[at + k] = partClip.perf[k];
        dev.allNotesOff();
        for (int i : fieldParams) {
            const Field& f = fields[(size_t)i];
            if (f.area == Performance && f.off >= at && f.off < at + 52) send(f, perf);
        }
        sendVoice(p, partClip.voice);
        adopt();
        putUser(partUser[p], userVoice[p], partClip.user);
        put(edited, 1);
        syncBrowse();
    }

    // ---- right-click on a browser row ---------------------------------------------------------------

    // The row the right-click was on: the browser's tab says what it lists, and its code which one.
    Target target;
    std::vector<Target> targets;   // it, or every pick when it is one
    std::string itemSeen, bankSeen;
    static constexpr const char* kDetails[3] = {"item.author", "item.description", "item.licence"};   // PresetInfo's fields
    static constexpr int kVarious = 23;       // the category field when the presets' differ
    PresetInfo saidWas;                       // what Preset Details opened with
    std::vector<Target> detailsOf;            // and the presets it asked after
    struct { std::string name; int category = -1; Library::Details details; } clip;   // Copy Details: whose, and what they say
    int bankTarget = -2;               // the bank row: -1 the factory's, else a library bank
    BankInfo bankPack;                 // what the library says of it

    std::string browseTab() const {
        Json ui;
        return hollow::parseJson(st.ui(), ui) ? ui["vars"]["browse"].str("perf") : "perf";
    }
    int browseKind() const {
        const std::string tab = browseTab();
        return tab == "voice" ? 1 : tab == "fseq" ? 2 : 0;
    }

    // A browser row's item by its code: U and a number for the library's, A001 (a performance or voice) or 01
    // (an Fseq) for the factory's.
    static std::string codeOf(const Target& t) {
        char code[16];
        if (t.user) std::snprintf(code, sizeof code, "U%d", t.user);
        else if (t.kind == 2) std::snprintf(code, sizeof code, "%02d", t.factory + 1);
        else std::snprintf(code, sizeof code, "%c%03d", 'A' + t.factory / 128, t.factory % 128 + 1);
        return code;
    }

    static Target targetOf(int kind, const std::string& code) {
        Target t;
        t.kind = kind;
        if (!code.empty() && code[0] == 'U') t.user = std::atoi(code.c_str() + 1);
        else if (kind == 2) t.factory = std::atoi(code.c_str()) - 1;
        else if (code.size() >= 2 && code[0] >= 'A' && code[0] <= 'K') {
            const int num = std::atoi(code.c_str() + 1) - 1;
            t.factory = kind == 0 ? (code[0] - 'A') * 128 + num : factoryVoice(code[0] - 'A' + 2, num);
        }
        return t;
    }

    const Item* itemOf(const Target& t) const {
        const std::vector<Item>* f = t.kind == 0 ? &factory.perfs : t.kind == 1 ? &factory.voices : &factory.fseqs;
        if (t.user) return t.kind == 0 ? lib.perf(t.user) : t.kind == 1 ? lib.voice(t.user) : lib.fseq(t.user);
        return t.factory >= 0 && t.factory < (int)f->size() ? &(*f)[(size_t)t.factory] : nullptr;
    }

    const Library::Ref* refOf(const Target& t) const {
        const std::vector<Library::Ref>& l = t.kind == 0 ? lib.perfs : t.kind == 1 ? lib.voices : lib.fseqs;
        return t.user >= 1 && t.user <= (int)l.size() ? &l[(size_t)t.user - 1] : nullptr;
    }

    Target nowPlaying(int kind, int p = 0) const {   // the performance, part p's voice or the Fseq
        if (kind == 0) return get(perfBank) == 1 ? Target{0, userPerf, -1} : Target{0, 0, (int)get(perfProgram)};
        if (kind == 2) return get(fseqBank) == 0 ? Target{2, userFseq, -1} : Target{2, 0, (int)get(fseqNumber)};
        const int bank = (int)get(partBank[p]);
        return bank == 1 ? Target{1, userVoice[p], -1} : Target{1, 0, factoryVoice(bank, (int)get(partProgram[p]) - 1)};
    }

    static bool isSysex(const Bank& b) { return bankRow(b).find("\tSysEx") != std::string::npos; }

    // A sound pack or a .syx, which Make Editable makes a folder of.
    bool convertible(int bank) const {
        if (bank < 0) return false;
        const Bank& b = lib.banks[(size_t)bank];
        return b.readonly() && !b.path.empty() && !(isSysex(b) && holdsDx(b));
    }

    // Why the presets of a library bank, or of the factory's (-1), cannot change; "" when they can.
    std::string readOnly(int bank) const {
        const Bank& b = bank < 0 ? factory : lib.banks[(size_t)bank];
        if (!b.readonly()) return "";
        return "The " + (bank < 0 ? "Yamaha FS1R" : b.name) + " bank is read only. " +
               (convertible(bank) ? std::string("Make Editable turns it into a folder you can change, and keeps the ") + (isSysex(b) ? "file" : "pack") + " in the library's Deleted folder"
                : b.path.empty()  ? "Drag its presets onto a bank of your own to change the copies"
                                  : "Its DX performances only fit a .syx: save one to another bank to change it");
    }
    int bankOf(const Target& t) const {
        const Library::Ref* ref = refOf(t);
        return ref ? ref->bank : -1;
    }

    // The preset a row's menu and dialogs are about, and the picks.
    std::string itemContext() const { return st.data("item.context") + "\n" + st.data(pickedKey("perf")) + st.data(pickedKey("voice")) + st.data(pickedKey("fseq")); }

    void pickRows(const std::vector<Target>& rows) {   // the picks of the tab shown: rows, when there are several
        std::string codes;
        for (auto& t : rows) codes += codeOf(t) + "\n";
        st.setData(pickedKey(browseTab()), rows.size() > 1 ? codes : "");
    }

    void describe(const Target& t, const std::vector<Target>& rows) {   // as a right-click on t, one of rows, would
        pickRows(rows);
        st.setData("item.context", "0\t" + codeOf(t));
        describeItem(itemSeen = itemContext());
    }

    void describeItem(const std::string& ctx) {   // under ctl
        std::vector<std::string> f;
        for (size_t a = 0; a <= ctx.size();) {
            size_t e = std::min(ctx.find('\t', a), ctx.size());
            f.push_back(ctx.substr(a, e - a));
            a = e + 1;
        }
        const std::string tab = browseTab(), code = f.size() > 1 ? f[1] : "";
        target = targetOf(tab == "voice" ? 1 : tab == "fseq" ? 2 : 0, code);
        const Item* it = itemOf(target);
        targets.clear();   // every pick when it is one of them, else it alone
        std::istringstream picks(st.data(pickedKey(tab)));
        for (std::string c; std::getline(picks, c);)
            if (const Target pick = targetOf(target.kind, c); itemOf(pick)) targets.push_back(pick);
        if (std::find(targets.begin(), targets.end(), target) == targets.end()) targets = {target};
        const char* kinds[3] = {"performance", "voice", "Fseq"};
        st.setData("item.name", it ? it->name : "");
        st.setData("item.what", targets.size() > 1 ? std::to_string(targets.size()) + " " + kinds[target.kind] + "s" : std::string(kinds[target.kind]) + " \"" + (it ? it->name : "") + "\"");
        st.setData("item.new_name", it ? it->name : "");
        st.setData("item.max", it ? std::to_string(nameLength(*it)) + " characters at most" : "");
        st.setData("item.title", targets.size() > 1 ? std::to_string(targets.size()) + " " + kinds[target.kind] + "s" : it ? it->name : "");
        const auto fixed = std::find_if(targets.begin(), targets.end(), [&](const Target& t) { return !readOnly(bankOf(t)).empty(); });
        st.setData("item.why", fixed == targets.end() ? "" : readOnly(bankOf(*fixed)));
        put(itemReadonly, fixed == targets.end() ? 0 : convertible(bankOf(*fixed)) ? 2 : 1);   // 2: Make Editable helps
        put(itemKind, std::any_of(targets.begin(), targets.end(), [&](const Target& t) { return hasCategory(t, itemOf(t)); }) ? target.kind : 2);   // 2: no category
        put(itemCategory, categoryShown());
        put(itemSeveral, targets.size() > 1);
        st.setData("item.note", targets.size() > 1 ? "(various): the presets differ there, and each keeps its own unless you fill it in. Of the tags, those they all have are shown." : "");
        showPresetInfo({});
        detailsOf.clear();
    }

    static bool hasCategory(const Target& t, const Item* it) { return t.kind < 2 && it && it->address; }   // an Fseq and a DX voice have none
    int categoryShown() const {   // the presets', or that they differ
        int c = -1;
        for (auto& t : targets)
            if (const Item* it = itemOf(t); hasCategory(t, it)) {
                const int own = std::clamp(it->category, 0, 22);
                c = c < 0 || c == own ? own : kVarious;
            }
        return std::max(c, 0);
    }

    // Preset Details shows what the presets' files say, once the library has read them.
    void showPresetInfo(const PresetInfo& d) {
        saidWas = d;
        const Value tags = Value::strings(d.tags);
        for (int f = 0; f < 3; ++f) {
            st.setData(kDetails[f], d.text[f]);
            st.setData(std::string(kDetails[f]) + ".hint", d.various[f] ? "(various)" : "");
        }
        st.setData("item.file_tags", joined(&tags));
        st.setData("item.file_tags.hint", d.variousTags ? "(various)" : "");
    }
    // A folder's presets by their own files, since a copied file has the key of the one it was copied from; any other by its key.
    void readDetails(const std::vector<Target>& presets, std::function<void(const PresetInfo&)> done) {
        std::vector<Value> own;
        std::vector<std::string> keys;
        for (auto& t : presets)
            if (const int bank = bankOf(t); readOnly(bank).empty()) own.push_back(lib.meta(bank, itemOf(t)->at));
            else keys.push_back(keyOf(t));
        auto finish = [own = std::move(own), done](const Value* items) {
            std::vector<const Value*> metas;
            for (auto& one : own) metas.push_back(&one);
            if (items)
                for (auto& one : items->items) metas.push_back(one.get("meta"));
            done(presetInfo(metas));
        };
        if (keys.empty()) return finish(nullptr);
        search.call(valueOf({{"op", Value::string("get")}, {"keys", Value::strings(keys)}}), [finish](const Value& answer) {
            const Value* ok = answer.get("ok");
            finish(ok ? ok->get("items") : nullptr);
        });
    }
    void openDetails() {
        detailsOf = targets;
        readDetails(targets, [this, presets = targets](const PresetInfo& d) {
            if (presets == detailsOf) showPresetInfo(d);
        });
    }
    Library::Details detailsTyped() const {   // the fields that no longer say what they opened with
        Library::Details d;
        for (int f = 0; f < 3; ++f)
            if (const std::string now = trimmed(st.data(kDetails[f])); now != trimmed(saidWas.text[f])) d.set.set(PresetInfo::kMembers[f], memberOf(f, now));
        tagsTyped("item.file_tags", saidWas.tags, d.gone, d.added);
        return d;
    }
    // Copy Details takes what is alike among presets, so not the name or the description, and only what this one says.
    void copyDetails(const Item& it) {
        clip = {};
        const int category = hasCategory(target, &it) && it.category > 0 ? std::clamp(it.category, 0, 22) : -1;
        readDetails({target}, [this, name = it.name, category](const PresetInfo& d) {
            clip = {name, category, {}};
            for (int f : {0, 2})
                if (!d.text[f].empty()) clip.details.set.set(PresetInfo::kMembers[f], memberOf(f, d.text[f]));
            clip.details.added = d.tags;
            message(category < 0 && clip.details.empty() ? "\"" + name + "\" has no details to copy" : "Copied the details of \"" + name + "\"");
        });
    }

    // A tab's list keeps the rows Ctrl and Shift clicks picked here, a code a line.
    static std::string pickedKey(const std::string& tab) { return "live.browse." + tab + ".picked"; }

    // The performance the engine holds, if it is a user one: its bank's file and place, to find it again
    // by after the library changes under it.
    struct Loaded { std::string path, name; int index = -1; };
    Loaded loaded() const {
        const int n = userPerf;
        if (get(perfBank) != 1 || !lib.perf(n)) return {};
        const Library::Ref& r = lib.perfs[(size_t)n - 1];
        return {lib.banks[(size_t)r.bank].path, lib.banks[(size_t)r.bank].perfs[(size_t)r.index].name, r.index};
    }
    void relocate(const Loaded& was, const std::string& path) {
        const int k = was.index < 0 ? -1 : lib.bankOf(path);
        if (k < 0) return;
        const Bank& b = lib.banks[(size_t)k];
        int best = -1;
        for (int i = 0; i < (int)b.perfs.size(); ++i)
            if (b.perfs[(size_t)i].name == was.name && (best < 0 || i == was.index)) best = i;
        if (best >= 0) putUser(perfUser, userPerf, lib.number(lib.perfs, k, best));
    }

    // A sound pack or a .syx as the folder it becomes, its own file moved to Deleted: the new bank, or -1 (err says why).
    // The bank browsed stays the one browsed, by its path, with what narrows its list.
    int makeEditable(int k, std::string& err) {
        const BankRow chosen = chosenBank();
        const std::string old = lib.banks[(size_t)k].path, open = chosen.bank < 0 ? "" : lib.banks[(size_t)chosen.bank].path;
        Loaded was = loaded();
        std::string folder;
        int made = -1;
        if (isSysex(lib.banks[(size_t)k])) made = convertBank(k, err);
        else if (lib.unpack(k, err, folder)) made = lib.bankOf(folder);
        if (made < 0) return -1;
        if (was.path == old) was.path = lib.banks[(size_t)made].path;
        relocate(was, was.path);
        writeBanks({open.empty() ? chosen.bank : open == old ? made : lib.bankOf(open), chosen.section});
        writeLists();
        return made;
    }

    // Make Editable in a preset's dialog, which goes on about the same presets in the folder.
    void makeItemsEditable() {
        const auto fixed = std::find_if(targets.begin(), targets.end(), [&](const Target& t) { return convertible(bankOf(t)); });
        if (fixed == targets.end()) return;
        const int k = bankOf(*fixed), kind = target.kind;
        const std::string old = lib.banks[(size_t)k].path, name = lib.banks[(size_t)k].name, what = isSysex(lib.banks[(size_t)k]) ? "file" : "pack";
        struct Place { std::string path, name; std::vector<uint8_t> syx; int bank, index; };   // a built-in bank has no path, and stays where it is
        std::vector<Place> places;
        std::vector<Target> rows = targets;
        for (auto& t : rows) {
            const Library::Ref* ref = refOf(t);
            places.push_back(ref ? Place{lib.banks[(size_t)ref->bank].path, itemOf(t)->name, itemOf(t)->syx, ref->bank, ref->index} : Place{"", "", {}, -1, -1});
        }
        const size_t at = (size_t)(std::find(rows.begin(), rows.end(), target) - rows.begin());
        const double category = get(itemCategory);
        std::string err;
        const int made = makeEditable(k, err);
        if (made < 0) return message(err);
        static constexpr std::vector<Item> Bank::*items[3] = {&Bank::perfs, &Bank::voices, &Bank::fseqs};
        const std::vector<Library::Ref>* refs[3] = {&lib.perfs, &lib.voices, &lib.fseqs};
        for (size_t i = 0; i < rows.size(); ++i) {
            const Place& p = places[i];
            if (p.index < 0) continue;
            const int bank = p.path.empty() ? p.bank : p.path == old ? made : lib.bankOf(p.path);
            if (bank < 0) return;
            const std::vector<Item>& list = lib.banks[(size_t)bank].*items[kind];
            int best = -1, most = 0;   // the one of its name: of several, the one with its bytes (past a bulk's address, up to its checksum), then the one in its place
            for (int n = 0; n < (int)list.size(); ++n) {
                const std::vector<uint8_t>& syx = list[(size_t)n].syx;
                const bool same = syx.size() == p.syx.size() && syx.size() > 11 && std::equal(syx.begin() + 9, syx.end() - 2, p.syx.begin() + 9);
                const int like = list[(size_t)n].name != p.name ? 0 : 1 + 2 * same + (n == p.index);
                if (like > most) best = n, most = like;
            }
            if (best < 0) return;
            rows[i].user = lib.number(*refs[kind], bank, best);
        }
        describe(rows[at], rows);
        put(itemCategory, category);
        openDetails();
        message("\"" + name + "\" is a folder now; the " + what + " is in the library's Deleted folder");
    }

    // Rename and Copy Details on the row, and Star, Delete, Preset Details (open, and details for its OK), Paste Details and a
    // category (cat) on every pick; the presets of a read-only bank can be read and copied from, not changed.
    void itemRequest(const std::string& r, int cat = -1) {
        std::lock_guard<std::mutex> g(ctl);
        const Item* it = itemOf(target);
        if (!it) return;
        if (r == "editable") return makeItemsEditable();
        if (r == "star") return star(keysOf(targets), !search.found("stars", keyOf(target)));   // any preset, the read-only banks' too
        if (r == "open") return openDetails();
        if (r == "copy") return copyDetails(*it);
        const bool several = targets.size() > 1 && r != "rename";
        const Loaded was = loaded();
        std::map<int, std::vector<Library::Splice>> edits;   // by bank
        std::map<int, std::vector<Library::Note>> notes;
        std::vector<std::pair<Target, std::string>> keys;
        bool isLoaded = false;
        size_t changed = 0;
        std::string done, name;
        Library::Details details;
        if (r == "details") {
            details = detailsTyped();
            if (cat = (int)get(itemCategory); cat == categoryShown()) cat = -1;
            if (!several && st.data("item.new_name") != it->name) name = trimmed(st.data("item.new_name")).substr(0, (size_t)nameLength(*it));
            if (details.empty() && cat < 0 && name.empty()) return;
        } else if (r == "paste") {
            details = clip.details;
            cat = clip.category;
            if (details.empty() && cat < 0) return message("Copy the details of a preset first");
        }
        for (const Target& t : several ? targets : std::vector<Target>{target}) {
            if (!(it = itemOf(t))) return;
            const Library::Ref* ref = refOf(t);
            if (const std::string why = readOnly(ref ? ref->bank : -1); !why.empty()) return message(why);
            // Its bytes in the file are the whole DX performance bank, so there is no bulk of its own to change.
            if (it->fromDx && !(it->ofVoice && !details.empty() && cat < 0 && name.empty())) {   // the details are the voice's file's
                message("\"" + it->name + "\" is a DX performance: edit it and Save to keep it as an FS1R performance");
                return;
            }
            const Bank& b = lib.banks[(size_t)ref->bank];
            const std::string old = it->name;
            isLoaded |= t.kind == 0 && was.index == ref->index && was.path == b.path;
            std::vector<Library::Splice>& e = edits[ref->bank];
            keys.push_back({t, keyOf(t)});
            if (r == "delete") {
                // A voice in a VMEM goes back to INIT VOICE, and its AMEM slot to a DX7 voice's, so the bank keeps 32
                // voices and its numbering, and the slot loads as a plain INIT VOICE.
                if (t.kind == 0) {
                    for (auto& s : presetRanges(b, *it)) e.push_back(s);
                } else if (it->slot < 0) {
                    e.push_back({it->at, it->len, {}});
                } else {
                    e.push_back({it->at, it->len, vmemBlanked(*it)});
                    if (it->amem) e.push_back({it->amemAt, it->amem->size(), amemBlanked(*it)});
                }
                done = "Deleted \"" + old + "\"";
            } else if (r == "rename") {
                name = trimmed(st.data("item.new_name")).substr(0, (size_t)nameLength(*it));
                if (name.empty() || name == old) return;
                e.push_back({it->at, it->len, renamed(*it, name)});
                done = "Renamed \"" + old + "\" to \"" + name + "\"";
            } else {
                Item now = *it;
                if (cat >= 0 && hasCategory(t, it)) now.syx = recategorized(now, cat);
                else if (details.empty() && name.empty()) continue;
                if (!name.empty()) now.syx = renamed(now, name);
                if (now.syx != it->syx) e.push_back({it->at, it->len, now.syx});
                if (!details.empty()) notes[ref->bank].push_back({it->at, details});
                ++changed;
            }
        }
        const std::string presets = std::to_string(r == "delete" ? keys.size() : changed) + (changed == 1 ? " preset" : " presets"), one = "\"" + it->name + "\"";
        if (r == "delete") {
            if (several) done = "Deleted " + presets;
        } else if (r != "rename") {
            if (!changed) return message("An Fseq or a DX voice has no category");
            done = r == "details" ? "Saved the details of " + (several ? presets : one)
                   : r == "paste" ? "Pasted the details of \"" + clip.name + "\" onto " + (several ? presets : one)
                   : several        ? presets + (changed == 1 ? " is now " : " are now ") + kCategories[cat]
                                    : one + " is now " + kCategories[cat];
        }
        std::string err;
        for (auto& [bank, e] : edits)
            if (!lib.splice(bank, e, err, false, notes[bank])) { done = err; isLoaded = false; break; }
        lib.rescan(true);
        if (r != "delete")
            for (auto& [t, key] : keys) rekeyed(key, keyOf(t));
        if (isLoaded && r != "delete") setPerf(name.empty() ? nullptr : &name, cat);   // the engine's copy follows its bank
        if (isLoaded && !name.empty()) st.setData("perf.user.name", name);
        relocate(was, was.path);
        writeLists();
        if (several && r != "delete") pickRows(std::vector<Target>(targets));   // still picked, for the next thing to do with them
        describeItem(itemSeen = itemContext());
        message(done);
    }

    void exportBank(const std::string& file) {
        if (bankPack.slug.empty()) return message("The library is still being read");
        search.call(valueOf({{"op", Value::string("export")}, {"pack", Value::string(bankPack.slug)}, {"to", Value::string("synpack")}}), [this, file](const Value& answer) {
            std::string err = failure(answer);
            if (err.empty() && !writeFile(file, answer.get("ok")->get("bytes")->bytes)) err = "Cannot write " + file;
            message(err.empty() ? "Saved " + std::filesystem::u8path(file).filename().u8string() : err);
        });
    }

    void showDetails(const BankInfo& d) {
        bankPack = d;
        st.setData("bank.title", d.title);
        st.setData("bank.author", d.author);
        st.setData("bank.description", d.description);
        st.setData("bank.licence", d.licence);
        st.setData("bank.cover", d.cover);
    }

    // The bank row: 0 the factory bank, then the library's banks in order.
    void describeBank(const std::string& ctx) {
        const int row = bankAt(std::atoi(ctx.c_str())).bank + 1;
        const std::string name = row > 0 ? lib.banks[(size_t)row - 1].name : factory.name;
        bankTarget = row - 1;
        showDetails({});
        if (row > 0 && row <= (int)lib.banks.size())
            search.pack(lib.banks[(size_t)row - 1], [this, ctx](const Value& pack) {
                if (ctx == bankSeen) showDetails(bankInfo(pack));
            });
        st.setData("bank.name", name);
        st.setData("bank.new_name", name);
        put(bankReadonly, row == 0 || (row <= (int)lib.banks.size() && lib.banks[(size_t)row - 1].path.empty()) ? 1 : 0);
    }

    void bankRequest(const std::string& r) {
        std::lock_guard<std::mutex> g(ctl);
        const int k = bankTarget;
        if (k < 0 || k >= (int)lib.banks.size() || lib.banks[(size_t)k].path.empty()) {
            message("The " + (k < 0 || k >= (int)lib.banks.size() ? std::string("Yamaha FS1R") : lib.banks[(size_t)k].name) + " bank is read only");
            return;
        }
        const std::string old = lib.banks[(size_t)k].name, path = lib.banks[(size_t)k].path;
        const bool browsed = chosenBank().bank == k;
        Loaded was = loaded();
        std::string err;
        if (r == "editable") {
            const char* what = isSysex(lib.banks[(size_t)k]) ? "file" : "pack";
            if (makeEditable(k, err) < 0) { message(err); return; }
            message("\"" + old + "\" is a folder now; the " + what + " is in the library's Deleted folder");
            describeBank(bankSeen);
            return;
        } else if (r == "delete") {
            if (!lib.remove(k, err)) { message(err); return; }
            if (browsed) openBank(-1);
            message("Deleted the bank \"" + old + "\" (kept in the library's Deleted folder)");
        } else if (r == "details") {
            if (bankPack.slug.empty()) return message("The library is still being read");
            const Value edit = editBank({bankPack.slug, trimmed(st.data("bank.title")), trimmed(st.data("bank.author")), trimmed(st.data("bank.description")), trimmed(st.data("bank.licence")), st.data("bank.cover")});
            if (edit.type == Value::Null) return message(std::filesystem::u8path(st.data("bank.cover")).filename().u8string() + " is not a PNG");
            if (bankPack.theirs) search.call(valueOf({{"op", Value::string("editPack")}, {"pack", Value::string(bankPack.slug)}, {"set", valueOf({{"owner", Value::string("own")}})}}), nullptr);
            search.call(edit, [this, old](const Value& answer) {
                message(answer.get("ok") ? "Saved the details of \"" + old + "\"" : failure(answer));
                describeBank(std::string(bankSeen));
            }, true);
            return;
        } else if (r == "rename") {
            const std::string name = trimmed(st.data("bank.new_name"));
            if (name.empty() || name == old) return;
            std::string moved;
            if (!lib.rename(k, name, err, &moved)) { message(err); return; }
            const int now = lib.bankOf(moved);
            if (now >= 0) {
                if (browsed) openBank(now);
                if (was.path == path) was.path = lib.banks[(size_t)now].path;
            }
            message("Renamed the bank \"" + old + "\" to \"" + (now >= 0 ? lib.banks[(size_t)now].name : name) + "\"");
        } else {
            return;
        }
        relocate(was, was.path);
        writeLists();
        describeBank(bankSeen);
    }

    // The presets dropped on a row of the colours or the categories get it: 0 takes a colour off, category 0 is the second row.
    void dropOnFilter(const std::string& drop, bool colour) {
        const size_t row = drop.rfind('\t'), code = drop.rfind('\t', row - 1) + 1;
        const std::string tab = browseTab();
        std::vector<Target> dropped;
        std::istringstream codes(drop.substr(code, row - code));
        std::unique_lock<std::mutex> g(ctl);
        for (std::string c; std::getline(codes, c, ',');)
            if (const Target t = targetOf(tab == "voice" ? 1 : tab == "fseq" ? 2 : 0, c); itemOf(t)) dropped.push_back(t);
        const int to = std::atoi(drop.c_str() + row);
        if (dropped.empty()) return;
        if (colour) return mark(keysOf(dropped), to);
        if (std::any_of(dropped.begin(), dropped.end(), [&](const Target& t) { return convertible(bankOf(t)); })) {   // the dialog offers to make its bank editable
            describe(dropped[0], dropped);
            put(itemCategory, to - 1);
            openDetails();
            st.setData("hollow.modal", "dialog_preset_details");
            return;
        }
        target = dropped[0];
        targets = dropped;
        g.unlock();
        itemRequest("category", to - 1);
        g.lock();
        describeItem(itemSeen);   // the row right-clicked last is the menu's again
    }

    // The presets dropped on a bank are copied into it. The drop's last fields are their codes and the bank's row.
    void dropOnBank(const std::string& drop) {
        const size_t row = drop.rfind('\t'), code = drop.rfind('\t', row - 1) + 1;
        const int kind = browseKind();
        std::lock_guard<std::mutex> g(ctl);
        const int k = bankAt(std::atoi(drop.c_str() + row)).bank;
        if (k >= (int)lib.banks.size()) return;
        if (const std::string why = readOnly(k); !why.empty()) return message(why);
        std::vector<Library::Splice> e;
        std::string name;
        std::istringstream codes(drop.substr(code, row - code));
        for (std::string c; std::getline(codes, c, ',');) {
            const Target from = targetOf(kind, c);
            const Item* it = itemOf(from);
            if (!it) continue;
            if (it->fromDx) { message("\"" + it->name + "\" is a DX performance: edit it and Save to keep it as an FS1R performance"); return; }
            const Library::Ref* ref = refOf(from);
            e.push_back({0, 0, copyOf(*it, ref ? &lib.banks[(size_t)ref->bank] : nullptr)});
            name = it->name;
        }
        if (e.empty()) return;
        const Loaded was = loaded();
        std::string err;
        if (!lib.splice(k, e, err)) { message(err); return; }
        relocate(was, was.path);
        writeLists();
        message("Copied " + (e.size() == 1 ? "\"" + name + "\"" : std::to_string(e.size()) + " presets") + " to " + lib.banks[(size_t)k].name);
    }

    // The voice part p of a performance plays: its bank's, the factory's or an internal one; null when it is not there.
    const Item* voiceOf(const Item& perf, const Bank* bank, int p) const {
        const uint8_t* q = perf.data() + 192 + 52 * p;
        const int fv = factoryVoice(q[1], q[2]);
        return bank && perf.partVoice[p] >= 0 ? &bank->voices[(size_t)perf.partVoice[p]]
             : fv >= 0 && fv < (int)factory.voices.size() ? &factory.voices[(size_t)fv]
             : q[1] == 1 ? internal(bank, &Bank::voices, q[2]) : nullptr;
    }

    // A preset's sysex for another bank: a performance is followed by the voices and the Fseq it plays.
    std::vector<uint8_t> copyOf(const Item& it, const Bank* bank) {
        if (it.address >= 0x40) return readdress(it.syx, it.address < 0x60 ? 0x40 : 0x60, 0, 0);
        std::vector<uint8_t> out = it.syx;
        if (!it.address) return out;   // a DX voice
        const uint8_t* d = it.data();
        auto add = [&](const std::vector<uint8_t>& syx) { out.insert(out.end(), syx.begin(), syx.end()); };
        for (int p = 0; p < 4; ++p)
            if (const Item* v = voiceOf(it, bank, p)) add(v->address ? readdress(v->syx, 0x40 + p, 0, 0) : v->syx);
        const Item* f = bank && it.fseq >= 0 ? &bank->fseqs[(size_t)it.fseq] : d[0x15] ? internal(d[0x16] & 1 ? &factory : bank, &Bank::fseqs, d[0x17]) : nullptr;
        if (f) add(readdress(f->syx, 0x60, 0, 0));
        return out;
    }

    // A bank's performances, voices and Fseqs in order, without the voices and Fseqs a performance has in its own file.
    static std::array<std::vector<const Item*>, 3> presetsOf(const Bank& b) {
        std::array<std::vector<const Item*>, 3> out;
        std::set<int> voices, fseqs;
        auto add = [](std::vector<const Item*>& to, const std::vector<Item>& items, const std::set<int>& had) {
            for (int i = 0; i < (int)items.size(); ++i)
                if (!items[(size_t)i].ofVoice && !had.count(i)) to.push_back(&items[(size_t)i]);
        };
        for (auto& perf : b.perfs)
            if (!perf.ofVoice) voices.insert(perf.partVoice, perf.partVoice + 4), fseqs.insert(perf.fseq);
        add(out[0], b.perfs, {});
        add(out[1], b.voices, voices);
        add(out[2], b.fseqs, fseqs);
        return out;
    }

    static bool holdsDx(const Bank& b) {   // DX performances, which only a .syx keeps
        return std::any_of(b.perfs.begin(), b.perfs.end(), [](const Item& it) { return it.fromDx && !it.ofVoice; });
    }

    // A .syx bank as a folder: a .synp a preset, numbered as they stand, and the file to Deleted. The new bank, or -1.
    int convertBank(int k, std::string& err) {
        const Bank b = lib.banks[(size_t)k];
        if (holdsDx(b)) { err = "\"" + b.name + "\" holds DX performances, which only a .syx keeps"; return -1; }
        const auto was = presetsOf(b);
        std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
        for (auto& items : was)
            for (size_t i = 0; i < items.size(); ++i)
                files.push_back({(i < 999 ? std::to_string(1001 + i).substr(1) : std::to_string(i + 1)) + " " + trimmed(items[i]->name), copyOf(*items[i], &b)});
        const int made = lib.addFolder(b.name, files, err);
        if (made < 0) return -1;
        const std::string folder = lib.banks[(size_t)made].path;
        if (!lib.remove(lib.bankOf(b.path), err)) return -1;
        const auto now = presetsOf(lib.banks[(size_t)lib.bankOf(folder)]);
        for (size_t kind = 0; kind < 3; ++kind)
            for (size_t i = 0; i < was[kind].size() && was[kind].size() == now[kind].size(); ++i) rekeyed(keyOf(*was[kind][i]), keyOf(*now[kind][i]));
        return lib.bankOf(folder);
    }

    void exportFseq(const std::string& path) {
        std::vector<uint8_t> dump, fseq;
        {
            std::lock_guard<std::mutex> g(ctl);
            dev.getState(dump);
        }
        Model m;
        m.parse(dump, &fseq);
        if (fseq.empty()) { message("No Fseq is loaded"); return; }
        if (!writeFile(path, bulk(0x60, 0, 0, fseq.data(), fseq.size()))) message("Cannot write " + path);
        else message("Saved " + std::filesystem::u8path(path).filename().u8string());
    }

    // Import Audio: the analysis runs here, off the lock; the Fseq it makes is a bank of its own in the
    // library, named after the file, and plays on the performance's Fseq part (part 1 if none has it).
    void importAudio(const std::string& path) {
        message("Analysing " + std::filesystem::u8path(path).filename().u8string() + "...");
        std::vector<float> mono;
        double rate = 0;
        std::string err;
        if (!decodeAudio(path, mono, rate, err)) { message(err); return; }
        const std::string stem = std::filesystem::u8path(path).stem().u8string();
        int frames = 0;
        const std::vector<uint8_t> data = audioToFseq(mono, rate, stem, frames);
        std::lock_guard<std::mutex> g(ctl);
        const int k = lib.add(stem, bulk(0x60, 0, 0, data.data(), data.size()), err);
        if (k < 0) { message(err); return; }
        writeLists();
        const int n = lib.number(lib.fseqs, k, 0);
        putUser(fseqUser, userFseq, n);
        choose(fseqBank, 0);
        if (get(fseqPart) == 0) choose(fseqPart, 1);
        loadUserFseq(n);
        message("Made \"" + lib.banks[(size_t)k].name + "\": " + std::to_string(frames) + " frames");
    }

    // ---- Measure Sounds: synp plays a note of every performance or voice listed, on an engine of its own (sounds.h)

    Value measuring;         // the presets to measure, Null when it is off
    bool asked = false;      // an answer is to come
    int measured = 0;

    void toggleMeasuring() {
        if (measuring.type == Value::Object) {
            measuring = Value();
        } else {
            std::vector<std::string> keys;
            for (auto& t : browsed[browseTab() == "voice" ? 1 : 0]) keys.push_back(keyOf(t));
            measuring = valueOf({{"keys", Value::strings(keys)}, {"entries", Value::boolean(true)}, {"junk", Value::string("show")}});
            measured = 0;
        }
        measure();
    }

    void measure() {   // one at a time, until none is left
        const bool on = measuring.type == Value::Object;
        st.setData("live.measure", on ? "Stop" : "");
        if (!on || asked) return;
        asked = true;
        search.call(valueOf({{"op", Value::string("analyse")}, {"query", measuring}}), [this](const Value& answer) {
            asked = false;
            const Value* ok = answer.get("ok");
            const int left = ok ? (int)ok->get("left")->n : 0;
            measured += ok ? (int)ok->get("done")->n : 0;
            message(!ok ? "Cannot measure the sounds" : measured ? "Measured " + std::to_string(measured) + " sounds, " + std::to_string(left) + " to go"
                                                                 : "Every sound listed is measured");
            if (!left) measuring = Value();
            measure();
        });
    }

    // ---- the monitor -------------------------------------------------------------------------------

    // Every part's eight voiced operators as the engine makes them, for the operator panel's display: text
    // data live.wave.p<part>.<op>, 128 points 0..1 with the centre line at 0.5, and live.harmonics.p<part>.<op>,
    // the level of its first 16 harmonics, -48..0 dB as 0..1, which is what tells the spectral forms apart (a
    // sine is one line, the formant a band around its frequency). Live data: never saved.
    void waves() {
        static constexpr int kPeriod = 480, kN = 2 * kPeriod;   // operatorWave's two periods at 100 Hz (48 kHz), every sample
        static const std::vector<std::pair<float, float>> turn = [] {   // cos and sin of 2 pi i / kN
            std::vector<std::pair<float, float>> t(kN);
            for (int i = 0; i < kN; ++i) t[(size_t)i] = {(float)std::cos(2 * 3.14159265358979323846 * i / kN), (float)std::sin(2 * 3.14159265358979323846 * i / kN)};
            return t;
        }();
        std::vector<float> y(kN);
        auto put = [](std::string& s, double v) {   // three decimals, written out so that a host's locale has no say
            const int k = (int)std::lround(std::clamp(v, 0.0, 1.0) * 1000);
            s += k >= 1000 ? "1 " : "0." + std::string(k < 100 ? "0" : "") + std::string(k < 10 ? "0" : "") + std::to_string(k) + " ";
        };
        uint8_t now[4][608];   // the waves follow the part's voice alone (Device::operatorWave), so an unchanged voice is drawn already
        {
            std::lock_guard<std::mutex> g(ctl);
            std::memcpy(now, model.voice, sizeof now);
        }
        for (int p = 0; p < 4; ++p) {
            if (waveDrawn[p] && std::memcmp(now[p], waveVoice[p], 608) == 0) continue;
            std::memcpy(waveVoice[p], now[p], 608);
            waveDrawn[p] = true;
            for (int o = 0; o < 8; ++o) {
                dev.operatorWave(p, o, y.data(), kN);
                std::string wave, harm;
                for (int i = 0; i < 128; ++i) {   // each point the largest sample of its share, as operatorWave draws a trace
                    float m = y[(size_t)i * kN / 128];
                    for (int k = i * kN / 128; k < (i + 1) * kN / 128; ++k)
                        if (std::fabs(y[(size_t)k]) > std::fabs(m)) m = y[(size_t)k];
                    put(wave, 0.5 + 0.45 * m);
                }
                double mag[16], top = 1e-9;
                for (int h = 0; h < 16; ++h) {   // harmonic h + 1 is bin 2 (h + 1) of the two periods
                    double re = 0, im = 0;
                    for (int i = 0; i < kN; ++i) {
                        const auto& t = turn[(size_t)(2 * (h + 1) * i % kN)];
                        re += y[(size_t)i] * t.first, im -= y[(size_t)i] * t.second;
                    }
                    top = std::max(top, mag[h] = std::hypot(re, im));
                }
                for (double m : mag) put(harm, m > top * 1e-3 ? (20 * std::log10(m / top) + 48) / 48 : 0);
                const std::string at = "p" + std::to_string(p + 1) + "." + std::to_string(o + 1);
                st.setData("live.wave." + at, wave);
                st.setData("live.harmonics." + at, harm);
            }
        }
    }

    // Every part's operators on its last note and its output since the last look, for the meters on the matrix,
    // the all-ops rows and the part buttons: text data live.oplevel.v|u.p<part>.<op> and live.partlevel.p<part>,
    // -48..0 dB as 0..1 in hundredths. Published when they change, so a silent instance repaints nothing.
    void levels() {
        float op[4][2][8], peak[4];
        dev.levels(op, peak);
        auto put = [&](int& shown, double db, const auto& key) {
            const int k = (int)std::lround(std::clamp((db + 48) / 48, 0.0, 1.0) * 100);
            if (k == shown) return;
            shown = k;
            st.setData(key(), k == 100 ? "1" : "0." + std::string(k < 10 ? "0" : "") + std::to_string(k));
        };
        for (int p = 0; p < 4; ++p) {
            const std::string at = "p" + std::to_string(p + 1);
            for (int o = 0; o < 16; ++o)
                put(levelShown[p][o], op[p][o / 8][o % 8], [&] { return std::string("live.oplevel.") + "vu"[o / 8] + "." + at + "." + std::to_string(o % 8 + 1); });
            put(levelShown[p][16], peak[p] > 1e-10f ? 20 * std::log10(peak[p]) : -200.0, [&] { return "live.partlevel." + at; });
        }
    }

    // The 32 harmonics of the last note played, their level in the output (-60..0 dB as 0..1), for the
    // monitor's harmonic display. Published when they change, so a silent instance repaints nothing.
    void harmonics() {
        static constexpr size_t N = 4096;
        static const std::vector<double> hann = [] {
            std::vector<double> w(N);
            for (size_t i = 0; i < N; ++i) w[i] = 0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * (double)i / N);
            return w;
        }();
        float out[32] = {};
        const int note = lastNote;
        const size_t at = ringAt;
        auto x = [&](size_t i) { return ring[(at + ring.size() - N + i) % ring.size()]; };
        double peak = 0;
        for (size_t i = 0; note >= 0 && i < N; ++i) peak = std::max(peak, (double)std::fabs(x(i)));
        if (peak > 1e-6) {   // below it every harmonic reads 0 anyway
            const double f0 = 440.0 * std::pow(2.0, (note - 69) / 12.0);
            for (int h = 0; h < 32; ++h) {
                const double f = f0 * (h + 1);
                if (f >= hostRate / 2) break;
                const double w = 2 * std::cos(2 * 3.14159265358979323846 * f / hostRate);
                double s1 = 0, s2 = 0;
                for (size_t i = 0; i < N; ++i) {   // Goertzel under a Hann window
                    const double s = x(i) * hann[i] + w * s1 - s2;
                    s2 = s1;
                    s1 = s;
                }
                const double mag = std::sqrt(std::max(0.0, s1 * s1 + s2 * s2 - w * s1 * s2)) * 4 / N;
                out[h] = mag > 1e-6 ? (float)std::clamp((20 * std::log10(mag) + 60) / 60, 0.0, 1.0) : 0.0f;
            }
        }
        if (scopeDrawn && std::memcmp(out, scopeShown, sizeof out) == 0) return;
        std::memcpy(scopeShown, out, sizeof out);
        scopeDrawn = true;
        st.setScope(out, 32);
    }
};

} // namespace fsvr

namespace hollow {

const Info& pluginInfo() {
    static const Info info{"studio.musica.fsvr", "FSVR", "musica.studio", "https://github.com/musicastudio/FSVR", FSVR_VERSION,
                           "Yamaha FS1R", /*instrument*/ true, /*inputs*/ 0, /*outputs*/ 2, /*midiIn*/ true, /*midiOut*/ true};
    return info;
}

std::unique_ptr<Processor> createProcessor(State& state) { return std::make_unique<fsvr::Fsvr>(state); }

} // namespace hollow
