// check_gui: the FSVR editor end to end without a window. The real skin and the real processor, one Hollow
// Gui over them, driven as a mouse and a keyboard would drive it: widgets found by name, clicks, drags,
// right-clicks and typing, then the params, text data, menus and modals checked. The top bar's menus and
// toggles, the keyboard's lit keys, every page by its tab, the Operators tab's sub-tabs or the operator column's buttons, the operator panel,
// the waveform the engine draws for it, its Form header and its frequency box, the skin's keyboard shortcuts and the tooltips that name them,
// the focus (a press, Tab, the arrows, the Page keys, Home, End, Enter and Escape on a number, a knob, a dropdown, a list and a dialog's fields),
// the Parts page's steppers, keyboard, velocity curve and Poly/Mono radios, copy and paste of an operator, an envelope and a part, the
// Fseq speed's steppers across the values it skips, the browser and its right-click menus, every dialog, the modal's veil,
// Escape and close X, the close prompt, the Options page (the scales, the keyboard's two layouts, Modern EG Labels, the Init
// Patch, Turn off all Effects, an effect type's parameters, the Bypass lamp, times as BPM, the EQ plots, Init Current Patch, Init All and Quality / Speed) and the About box; then a sweep of every page's
// dials, faders, dropdowns and toggles. Exits non-zero on any failure.
//   build/<dir>/Release/check_gui      (ctest runs it as "gui")
// With FSVR_GUI_SHOTS set to a folder it also saves the window as a PNG at each u.shot("name"), to look at.
#include <hollow/hollow.h>
#include "core/core.h"
#include "display/display.h"
#include <map>
#include <cctype>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <array>
#include <set>
#include <sstream>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "stb/stb_image_write.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

using namespace hollow;
namespace fs = std::filesystem;

// Windows refuses to look at a file while another thread writes or deletes it, and exists() without an error code throws
static bool there(const fs::path& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("check_gui: FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++fails; } } while (0)

struct Ui {   // one instance and its editor, run a block and a GUI tick at a time
    std::shared_ptr<Skin> skin = loadSkin();
    std::unique_ptr<State> st = std::make_unique<State>(skinParams(*skin));
    std::unique_ptr<Processor> proc = createProcessor(*st);
    Gui gui{skin.get(), *st, nullptr};
    std::vector<float> l = std::vector<float>(512), r = std::vector<float>(512);
    int block = 512;   // frames a process call, up to 512
    Ui() { proc->prepare(48000, 512); }

    void run(int n = 1) {
        float* out[2] = {l.data(), r.data()};
        for (int k = 0; k < n; ++k) {
            proc->process(nullptr, out, block);
            gui.tick();
        }
        gui.pixels();   // paints what changed, so a paint that breaks shows up here
    }
    // A busy computer can take over a minute for the longest reverb's curve. Only a wait that fails lasts to its end, and
    // the ones after it are short.
    static inline std::chrono::seconds patience{300};
    template <class F> bool until(F done) {
        for (auto end = std::chrono::steady_clock::now() + patience; std::chrono::steady_clock::now() < end;) {
            run();
            if (done()) {
                run();   // the worker may have done it after that tick: now the editor shows it too
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        patience = std::chrono::seconds(10);
        return false;
    }
    // What was just done has arrived, however late the computer is: the worker has been round six times (200 ms when it is
    // on time), with blocks and ticks here in between, and no graph is still being worked out. The worker writes where
    // the Fseq stands every time round, so a mark put there is gone when it has been.
    void settle() {
        int rounds = -1;
        double mark = -1;
        const auto soonest = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        const bool ok = until([&] {
            if (rounds < 6 && !is("fseq.position", mark) && ++rounds < 6) set("fseq.position", mark = is("fseq.position", 511) ? 510 : 511);
            return rounds == 6 && !gui.framing() && std::chrono::steady_clock::now() >= soonest;
        });
        CHECK(ok, "the worker went round %d times, not 6, or a graph is still not there", rounds);
    }
    // Opens the Save modal from a menu or button and waits for the processor to fill it in: the name and bank
    // name cleared first, so a value left from an earlier save never passes for the new one.
    bool openSave(const std::function<void()>& open) {
        st->setData("save.name", "");
        st->setData("save.bank_name", "");
        open();
        const bool ok = until([&] { return gui.modal() == "dialog_save" && !data("save.name").empty() && !data("save.bank_name").empty(); });
        settle();
        return ok;
    }

    int at(const std::string& id) const { return st->indexOf(id); }
    double get(const std::string& id) const { return at(id) >= 0 ? st->get((size_t)at(id)) : -1e9; }
    bool is(const std::string& id, double v) const { return std::fabs(get(id) - v) < 1e-6; }
    void set(const std::string& id, double v) { if (at(id) >= 0) st->set((size_t)at(id), v); }
    std::string data(const std::string& k) const { return st->data(k); }
    int lines(const std::string& k) const { std::string d = st->data(k); return (int)std::count(d.begin(), d.end(), '\n'); }
    bool shows(const std::string& path) { Rect r; return gui.widgetRect(path, r); }
    void shot(const char* name) {   // the window as a PNG in FSVR_GUI_SHOTS, when it is set
        const char* dir = std::getenv("FSVR_GUI_SHOTS");
        if (!dir) return;
        const auto& px = gui.pixels();
        std::vector<uint8_t> rgba;
        for (uint32_t p : px) rgba.insert(rgba.end(), {uint8_t(p >> 16), uint8_t(p >> 8), uint8_t(p), 255});
        stbi_write_png((fs::path(dir) / (std::string(name) + ".png")).string().c_str(), gui.width(), gui.height(), 4, rgba.data(), gui.width() * 4);
    }
    std::string ui() const { return gui.uiJson(); }

    bool rect(const std::string& path, Rect& r) {
        if (gui.widgetRect(path, r)) return true;
        std::printf("check_gui: FAIL: no visible widget %s\n", path.c_str());
        ++fails;
        return false;
    }
    void clickAt(int x, int y, bool dbl = false) {
        gui.mouseMove(x, y, false);
        gui.mouseDown(x, y, false, dbl, false);
        gui.mouseUp(x, y, false);
        run(2);
    }
    bool click(const std::string& path) {
        Rect r;
        if (!rect(path, r)) return false;
        clickAt(r.x + r.w / 2, r.y + r.h / 2);
        return true;
    }
    void rclickAt(int x, int y) {
        gui.mouseMove(x, y, false);
        gui.mouseDown(x, y, true, false, false);
        gui.rightUp(x, y, false);
        run(2);
    }
    int bankShown(int n) const {   // where the Bank column shows its row n: the sections of the banks before it are folded away
        std::istringstream rows(st->data("bank.list"));
        int folded = 0, own = 0;
        std::string row;
        for (int k = 1; k <= n && std::getline(rows, row); ++k)
            if (row.compare(0, 1, " ") == 0) ++own;
            else folded += own, own = 0;
        return n - folded;
    }
    // A list's row n (browser lists: 23 px rows, 2 px apart), counted from the list's top as it is scrolled.
    bool row(const std::string& list, int n, bool right = false) {
        Rect r;
        run();   // the list scrolled to what it now shows
        if (!rect(list, r)) return false;
        if (list == "pages/library/banks") n = bankShown(n);
        const int x = r.x + 60, y = r.y + n * 25 + 11;
        if (right) rclickAt(x, y);
        else clickAt(x, y);
        return true;
    }
    bool tabLit(const std::string& tab) {   // a page tab sunk into the well (its grey floor), not raised (the bright aqua)
        Rect r;
        if (!gui.widgetRect(tab, r)) return false;
        const uint32_t p = gui.pixels()[(size_t)(r.y + r.h / 3) * gui.width() + r.x + 12];
        return (77 * (p >> 16 & 255) + 150 * (p >> 8 & 255) + 29 * (p & 255)) >> 8 < 180;
    }
    bool lit(const std::string& list, int n) {   // row n drawn in the browser's lit green (its selectFill)
        Rect r;
        if (!gui.widgetRect(list, r)) return false;
        const auto& px = gui.pixels();
        const int x = r.x + r.w - 20, y = r.y + n * 25 + 4;   // over a bank's lock
        return (px[(size_t)y * gui.width() + x] & 0xffffff) == 0x82ca9c;
    }
    void drag(int x, int y, int dx, int dy) {
        gui.mouseMove(x, y, false);
        gui.mouseDown(x, y, false, false, false);
        for (int k = 1; k <= 8; ++k) gui.mouseMove(x + dx * k / 8, y + dy * k / 8, false);
        gui.mouseUp(x + dx, y + dy, false);
        run(2);
    }
    // Into the field being edited: all of it replaced, then Enter. A character is delivered the way a
    // platform delivers it, the key first and then the character it typed, which only arrives because the
    // key left it to come (charPending): a key the editor spends takes its character with it. With a stored
    // key, after each character the text data under it must already hold what was typed so far, as a field
    // that commits "typing" does.
    void typeKeys(const std::string& text, const char* stored = nullptr) {
        gui.keyDown(KeySelectAll, false, true);
        for (size_t k = 0; k < text.size(); ++k) {
            const char c = text[k];
            const unsigned ch = c >= 'a' && c <= 'z' ? (unsigned)(c - 'a' + 'A')   // the key, as a platform reports it
                              : (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == ',' ? (unsigned)c : 0;
            gui.keyDown(KeyNone, false, false, false, ch);
            CHECK(gui.charPending(), "typing \"%s\": the key for '%c' took its own character", text.c_str(), c);
            if (gui.charPending()) gui.keyChar((unsigned char)c);
            if (stored) CHECK(data(stored) == text.substr(0, k + 1), "typing \"%s\": %s holds \"%s\" after '%c'", text.c_str(), stored, data(stored).c_str(), c);
        }
    }
    void type(const std::string& text) {
        typeKeys(text);
        gui.keyDown(KeyEnter, false, false);
        run(2);
    }
    // The same, left with Tab: in a dialog Enter would press its default button as well.
    void fill(const std::string& text) {
        typeKeys(text);
        gui.keyDown(KeyTab, false, false);
        run(2);
    }
    // How many of a browser list's rows hold text, counted from the list's top as it is scrolled, the last
    // one cut by the list's bottom left out: the rows past the data are drawn too, in the same fill, but empty.
    // The list's outer 3 px are left out, where the focus ring runs when the list has the keyboard.
    int shownRows(const std::string& list) {
        Rect r;
        if (!gui.widgetRect(list, r)) return -1;
        const auto& px = gui.pixels();
        int n = 0;
        for (int k = 0; k * 25 + 23 <= r.h; ++k) {
            bool ink = false;
            for (int y = std::max(r.y + k * 25, r.y + 3); y < r.y + k * 25 + 23 && !ink; ++y)
                for (int x = r.x + 3; x < r.x + 200 && !ink; ++x) {   // short of what an empty list says
                    const uint32_t p = px[(size_t)y * gui.width() + x] & 0xffffff;
                    ink = p != 0x434f50 && p != 0x82ca9c && p != 0x3a4546;
                }
            n += ink;
        }
        return n;
    }
    // One chord on a letter or a digit, as a platform would deliver it. True when the editor used the key;
    // false means it stays the host's.
    bool chord(char ch, bool shift, bool alt) {
        const bool used = gui.keyDown(KeyNone, shift, false, alt, (unsigned char)ch);
        run(2);
        return used;
    }
    bool altKey(char ch) { return chord(ch, false, true); }
    bool shiftKey(char ch) { return chord(ch, true, false); }
    // One press of an Alt chord delivered twice, as a host that both forwards through its plug-in API and
    // lets the key reach the window sends it. Back to back with nothing in between, so the window the second
    // copy has to fall inside is not a race against however long a paint takes. True when both were ours.
    // A busy computer can still come between the two for longer than the 50 ms they have: both act then, a cycle of two
    // is back where it was, and the press is made again, clear of the last.
    bool altKeyTwice(char ch) {
        for (const std::string before = ui();;) {
            const auto start = std::chrono::steady_clock::now();
            const bool a = gui.keyDown(KeyNone, false, false, true, (unsigned char)ch, false);
            const bool b = gui.keyDown(KeyNone, false, false, true, (unsigned char)ch, true);
            const bool late = std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(50);
            run(2);
            if (!late || ui() != before) return a && b;
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
        }
    }
    bool menuIs(const std::vector<std::string>& want, const char* what) {
        const auto got = gui.menuLabels();
        std::string g;
        for (auto& s : got) g += "[" + s + "]";
        CHECK(got == want, "%s: the menu reads %s", what, g.c_str());
        return got == want;
    }
    void presetMenuIs(const std::string& title, const char* what) {   // what a preset's menu opens with
        std::vector<std::string> want = {title, "-", "Rename", "Delete", "-", "Preset Details", "Copy Details", "Paste Details"}, got = gui.menuLabels();
        CHECK(std::find(got.begin(), got.end(), "Star") != got.end(), "%s: the menu has no Star", what);
        got.resize(std::min(got.size(), want.size()));
        CHECK(got == want, "%s: the menu does not open with Rename to Paste Details under \"%s\"", what, title.c_str());
    }
    bool choose(const std::string& label) {
        const bool ok = gui.chooseMenu(label);
        CHECK(ok, "no menu item \"%s\" to choose", label.c_str());
        run(2);
        return ok;
    }
    int lineOf(const std::string& key, const std::string& first) const {   // 1 + the line whose first field is first
        std::string d = st->data(key);
        int n = 1;
        for (size_t p = 0; p < d.size(); ++n) {
            size_t e = d.find('\n', p), t = d.find('\t', p);
            if (d.substr(p, (t < e ? t : e) - p) == first) return n;
            p = e + 1;
        }
        return 0;
    }
};

static const char* const kModal = "hollow_modal/";

// The keyboard strip fills the window's end at every size, below the editor and with the editor hidden: no row bare, none cut off.
// The strip is one colour here, and nothing lies on it. FSVR_ALL_SIZES in the environment: all from 50% to 200%; else those
// where a strip's two edges and its page round differently, and the five the skin lists.
static void checkStrips() {
    auto files = std::make_shared<std::map<std::string, std::string>>(*loadSkin()->files);
    for (auto f = files->begin(); f != files->end();)
        f = f->first.compare(0, 6, "views/") == 0 && f->first != "views/main.json" && f->first.compare(0, 10, "views/keys") != 0 ? files->erase(f) : std::next(f);
    Skin base;
    base.files = files;
    std::map<std::string, std::string> bare, cut;
    std::string bar;
    int tried = 0;
    for (int size = 50; size <= 200; ++size) {
        const double scale = size / 100.0;
        const auto apart = [&](int high) { return std::lround((738 + high) * scale) - std::lround(738 * scale) != std::lround(high * scale); };
        if (!std::getenv("FSVR_ALL_SIZES") && !apart(185) && !apart(214) && size != 50 && size != 75 && size != 100 && size != 150 && size != 200) continue;
        ++tried;
        std::string err;
        const auto skin = scaledSkin(base, scale, &err);
        CHECK(skin && skin->view("keys") && skin->view("keys_top"), "no skin at %gx", scale);
        if (!skin) return;
        for (Image& m : skin->images) m.late.reset(), m.px.assign((size_t)m.w * m.h, 0xff000000);
        constexpr uint32_t kStrip = 0xffff00ff;
        for (const char* name : {"keys", "keys_top"}) {
            View& v = skin->views[name];
            Image& m = skin->images[(size_t)v.fill.image];
            v.order.clear(), std::fill(m.px.begin(), m.px.end(), kStrip);
        }
        State st(skin->params);
        for (int top : {0, 1})
            for (int hidden : {0, 1}) {
                st.set((size_t)st.indexOf("gui.keys_top"), top), st.set((size_t)st.indexOf("gui.hide_editor"), hidden);
                Gui gui(skin.get(), st, nullptr, "main");
                const auto& px = gui.pixels();
                const int w = gui.width(), h = gui.height(), want = skin->images[(size_t)skin->view(top ? "keys_top" : "keys")->fill.image].tile(0).h;
                const std::string which = std::string(top ? "larger" : "compact") + (hidden ? ", editor hidden" : "");
                if (std::count(px.end() - w, px.end(), kStrip) != w) bare[which] += " " + std::to_string(size);
                else if (h < want || std::count(px.begin(), px.end(), kStrip) != (ptrdiff_t)w * want) cut[which] += " " + std::to_string(size);
            }
        st.set((size_t)st.indexOf("gui.hide_editor"), 0), st.set((size_t)st.indexOf("gui.hide_keys"), 1);
        if (Gui gui(skin.get(), st, nullptr, "main"); gui.height() != std::lround(738 * scale) + std::lround(6 * scale)) bar += " " + std::to_string(size);
    }
    const auto sizes = [](const std::string& list) { return (int)std::count(list.begin(), list.end(), ' '); };
    for (const auto& [which, list] : bare) CHECK(false, "the %s keyboard leaves the window's last row bare at %d sizes (%%):%s", which.c_str(), sizes(list), list.c_str());
    for (const auto& [which, list] : cut) CHECK(false, "the %s keyboard isn't shown whole at %d sizes (%%):%s", which.c_str(), sizes(list), list.c_str());
    std::printf("check_gui: the keyboard strip at %d sizes\n", tried);
    CHECK(bar.empty(), "the bar in place of a hidden keyboard has another height at (%%):%s", bar.c_str());
}

int main() {
    checkStrips();
    const fs::path tmp = fs::temp_directory_path() / ("fsvr_check_gui_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));   // runs side by side
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "Library");
#ifdef _WIN32
    _putenv_s("FSVR_LIBRARY", (tmp / "Library").u8string().c_str());
    _putenv_s("FSVR_PACKS", FSVR_PACKS_SOURCE);
#else
    setenv("FSVR_LIBRARY", (tmp / "Library").u8string().c_str(), 1);
    setenv("FSVR_PACKS", FSVR_PACKS_SOURCE, 1);
#endif
    {
        Ui u;
        const std::string M = kModal;
        CHECK(u.until([&] { return u.data("perf.name") == "Zap !"; }), "A001 did not load (\"%s\")", u.data("perf.name").c_str());
        CHECK(u.until([&] { return u.data("live.lcd.perf") == "A001 Zap !"; }), "the LCD reads \"%s\" for A001", u.data("live.lcd.perf").c_str());
        {   // a performance name from the host's sysex reaches the LCD, not just the parts' voices
            const uint8_t x[10] = {0xF0, 0x43, 0x10, 0x5E, 0x10, 0x00, 0x00, 0x00, 'X', 0xF7}, z[10] = {0xF0, 0x43, 0x10, 0x5E, 0x10, 0x00, 0x00, 0x00, 'Z', 0xF7};
            u.proc->midi(0, x, 10);
            CHECK(u.until([&] { return u.data("live.lcd.perf") == "Xap !"; }), "a sysex name left the LCD at \"%s\"", u.data("live.lcd.perf").c_str());
            u.proc->midi(0, z, 10);
            CHECK(u.until([&] { return u.data("live.lcd.perf") == "A001 Zap !"; }), "the LCD did not come back to A001 (\"%s\")", u.data("live.lcd.perf").c_str());
        }
        {   // a restored session publishes the LCD again: State::load clears the live data it was cached against
            u.st->load(u.st->save());
            CHECK(u.until([&] { return u.data("live.lcd.perf") == "A001 Zap !"; }), "a restored session left the LCD at \"%s\"", u.data("live.lcd.perf").c_str());
        }
        {   // a note played on the editor's own keyboard lights the MIDI lamp, as a host's note does
            const unsigned was = u.st->midiInCount();
            const uint8_t on[3] = {0x90, 60, 1}, off[3] = {0x80, 60, 0};
            u.st->pushMidi(on, 3);
            u.st->pushMidi(off, 3);
            CHECK(u.st->midiInCount() == was + 2, "a note from the editor did not count as MIDI in");
        }

        // ---- the top bar ------------------------------------------------------------------------------
        if (u.click("topbar/save_menu"))
            u.menuIs({"Save Current Preset...", "-", "Export Current Preset...", "Export to FS1R SysEx..."}, "Save");
        u.gui.keyDown(KeyEscape, false, false);
        CHECK(u.gui.menuLabels().empty(), "Escape left the Save menu open");
        if (u.click("topbar/import_menu")) u.menuIs({"Import..."}, "Import");
        u.gui.keyDown(KeyEscape, false, false);
        {   // its one entry opens a dialog of several files to the import key, every kind of patch file and any file
            const Action* a = nullptr;
            for (auto& w : u.gui.skin().views.at("topbar").widgets)
                if (w.name == "import_menu" && w.items.size() == 1) a = &w.items[0].action;
            std::string types;
            if (a)
                for (auto& t : a->vars) types += ";" + t.second;
            types += ";";
            CHECK(a && a->type == Action::File && a->target == "open" && a->key == "patch.import" && a->multiple, "Import... is not an open of several files to patch.import");
            for (const char* t : {"syx", "fs1", "synp", "fsvr", "mid", "ini", "bin", "dat", "dx7voice", "*"})
                CHECK(types.find(";" + std::string(t) + ";") != std::string::npos, "Import...'s dialog does not list %s (%s)", t, types.c_str());
        }
        // With nothing of ours open, Escape is nobody's: the platform forwards exactly what keyDown refuses,
        // and a host closing the plug-in's window on Escape is what that forwarding is for.
        CHECK(!u.gui.keyDown(KeyEscape, false, false), "Escape with nothing open was taken from the host");

        const int tall = u.gui.height();
        u.click("topbar/show_editor");
        CHECK(u.get("gui.hide_editor") == 1 && u.gui.height() < tall, "Editor did not hide the editor (%d px)", u.gui.height());
        u.click("topbar/show_editor");
        CHECK(u.get("gui.hide_editor") == 0 && u.gui.height() == tall, "Editor did not bring it back (%d px)", u.gui.height());
        u.click("topbar/show_keys");
        CHECK(u.get("gui.hide_keys") == 1 && u.gui.height() < tall, "Keys did not hide the keyboard");
        u.click("topbar/show_keys");
        CHECK(u.gui.height() == tall, "Keys did not bring it back");

        {   // a note that comes in takes its key all the way down, whenever the editor looks; a clicked key turns round where it is let go
            Rect at;
            CHECK(u.gui.widgetRect("keys/piano", at), "no piano in the window");
            const auto piano = [&] {
                std::vector<uint32_t> v;
                const auto& px = u.gui.pixels();
                for (int y = at.y; y < at.y + at.h; ++y) v.insert(v.end(), px.begin() + (ptrdiff_t)((size_t)y * u.gui.width() + at.x), px.begin() + (ptrdiff_t)((size_t)y * u.gui.width() + at.x + at.w));
                return v;
            };
            const int x = at.x + at.w / 2, y = at.y + at.h * 9 / 10;   // a white key's front
            u.gui.mouseMove(x, y, false), u.run();
            const auto rest = piano();
            const auto arrived = [&] { u.gui.tick(), std::this_thread::sleep_for(std::chrono::milliseconds(100)), u.gui.tick(); return piano(); };
            const auto passes = [&](const std::vector<uint32_t>& want) {   // whether it is seen before the keys are at rest again
                bool seen = false;
                CHECK(u.until([&] { const auto now = piano(); seen = seen || now == want; return now == rest; }), "a key didn't come back to rest");
                return seen;
            };
            const uint8_t on[3] = {0x90, 60, 100}, off[3] = {0x80, 60, 0};
            u.st->midiIn(on, 3);
            const auto down = arrived();
            u.st->midiIn(off, 3);
            CHECK(down != rest, "a held note didn't move its key");
            passes(rest);
            u.st->midiIn(on, 3), u.gui.tick(), u.st->midiIn(off, 3);
            CHECK(passes(down), "a short note the editor saw sounding didn't take its key all the way down");
            u.st->midiIn(on, 3), u.st->midiIn(off, 3);
            CHECK(u.st->noteOns(60) > 0 && !u.st->noteHeld(60), "a short note left no trace");
            CHECK(passes(down), "a note over before the editor looked didn't take its key all the way down");
            u.st->midiIn(on, 3), u.st->midiIn(off, 3);
            CHECK(u.until([&] { return piano() == down; }), "the key didn't get down");   // and one look more: it is on its way back
            u.st->midiIn(on, 3), u.gui.tick(), u.st->midiIn(off, 3);
            CHECK(passes(down), "a key struck again on its way back didn't go all the way down");
            for (int wait : {3, 7, 12, 17, 23, 30, 41}) {   // a tick and a frame, and only then a painting, as when a window is late
                bool seen = false, back = false;
                u.st->midiIn(on, 3);
                if (wait % 2) u.st->midiIn(off, 3);
                for (int i = 0; i < 1000 && !back; ++i) {
                    u.gui.tick(), u.gui.frame();
                    if (!i) u.st->midiIn(off, 3);
                    const auto now = piano();
                    seen = seen || now == down, back = i && now == rest;
                    std::this_thread::sleep_for(std::chrono::milliseconds(wait));
                }
                CHECK(seen && back, "looked at twice before each painting, every %d ms, a short note's key was %s", wait, seen ? "not back at rest" : "never painted all the way down");
            }
            u.st->midiIn(on, 3), u.st->midiIn(off, 3), u.gui.tick();
            for (int i = 0; i < 1000 && u.gui.framing(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10)), u.gui.tick(), u.gui.frame();
            CHECK(!u.gui.framing(), "a piano that is never painted went on asking for frames");
            CHECK(piano() == rest, "a piano that is never painted kept a key down");
            u.gui.mouseDown(x, y, false, false, false);
            CHECK(piano() != rest, "a click moved its key only at the next tick");
            const auto clicked = arrived();
            u.gui.mouseUp(x, y, false), passes(rest);
            u.gui.mouseDown(x, y, false, false, false), u.gui.mouseUp(x, y, false);
            CHECK(!passes(clicked), "a clicked key let go halfway didn't turn round");
        }
        // The keyboard lights a key from its note on to its note off and follows no sustain pedal.
        {
            const uint8_t pedalDown[3] = {0xb0, 64, 127}, on[3] = {0x90, 60, 100}, off[3] = {0x80, 60, 0}, pedalUp[3] = {0xb0, 64, 0};
            u.st->midiIn(pedalDown, 3);
            u.st->midiIn(on, 3);
            CHECK(u.st->noteHeld(60), "a note on did not light its key");
            u.st->midiIn(off, 3);
            CHECK(!u.st->noteHeld(60), "a key stayed lit past its note off while the sustain pedal was down");
            u.st->midiIn(pedalUp, 3);
        }

        u.click("topbar/part_3");
        CHECK(u.ui().find("\"part\":\"p3\"") != std::string::npos, "Part 3 did not select part 3");
        u.click("topbar/part_1");
        u.click("topbar/knobs_kn");
        CHECK(u.shows("topbar/kn1") && !u.shows("topbar/attack"), "KN did not show KN1 to KN4");
        u.click("topbar/knobs_tone");
        CHECK(u.shows("topbar/attack") && !u.shows("topbar/kn1"), "Tone did not show the part's knobs");

        // Play, and Alt+A on every page, play a riff and stop it.
        auto playing = [&](bool on) { return u.until([&] { return (u.data("live.riff") == "Stop") == on; }); };
        u.click("pages/play");
        CHECK(playing(true), "Play did not play");
        u.shot("library_play");
        CHECK(u.gui.tipOf("pages/play").find("(Alt+A)") != std::string::npos, "Play's tooltip does not name Alt+A");
        CHECK(u.altKey('A') && playing(false), "Alt+A did not stop the riff");
        CHECK(u.altKey('A') && playing(true), "Alt+A did not play the riff");
        u.click("pages/play");
        CHECK(playing(false), "Stop did not stop it");
        u.click("tab_performance");
        CHECK(u.altKey('A') && playing(true), "Alt+A did not play the riff on another page");
        CHECK(u.altKey('A') && playing(false), "Alt+A did not stop the riff on another page");
        u.click("tab_browser");

        // The LCD's arrows step the factory performances in the factory bank and the user performances in a user or
        // built-in bank; each bank shows the arrows bound to its own param, and both wrap at the ends.
        u.row("pages/library/banks", 2);   // Templates
        CHECK(u.until([&] { return u.lines("live.browse.perf.list") == 7; }), "the Templates bank lists %d performances", u.lines("live.browse.perf.list"));
        u.row("pages/library/perfs", 6);   // Noise, the last template
        CHECK(u.until([&] { return u.data("perf.name") == "Noise" && u.is("perf.bank", 1); }), "the last template did not load (\"%s\")",
              u.data("perf.name").c_str());
        CHECK(u.until([&] { return u.shows("topbar/next_user_patch") && !u.shows("topbar/next_patch"); }), "a user performance shows the factory arrows");
        const double userLast = u.get("perf.user");
        CHECK(u.is("perf.user", u.lines("perf.user.list")), "the last template is U%g of %d user performances", userLast, u.lines("perf.user.list"));
        u.click("topbar/next_user_patch");
        CHECK(u.until([&] { return u.data("perf.name") == "Init Patch" && u.is("perf.user", userLast - 6); }), "Next past the last template left U%g at \"%s\"",
              u.get("perf.user"), u.data("perf.name").c_str());
        u.click("topbar/prev_user_patch");
        CHECK(u.until([&] { return u.is("perf.user", userLast) && u.data("perf.name") == "Noise"; }), "Previous before the first template left U%g at \"%s\"",
              u.get("perf.user"), u.data("perf.name").c_str());
        u.row("pages/library/perfs", 2);   // Silence EG 0
        CHECK(u.until([&] { return u.data("perf.name") == "Silence EG 0" && u.is("perf.bank", 1); }), "the template did not load (\"%s\")",
              u.data("perf.name").c_str());
        const double userPerf = u.get("perf.user");
        u.click("topbar/next_user_patch");
        CHECK(u.until([&] { return u.data("perf.name") == "FM Pair" && u.is("perf.user", userPerf + 1); }), "Next left \"%s\" at U%g",
              u.data("perf.name").c_str(), u.get("perf.user"));
        u.click("topbar/prev_user_patch");
        CHECK(u.until([&] { return u.data("perf.name") == "Silence EG 0" && u.is("perf.user", userPerf); }), "Previous left \"%s\" at U%g",
              u.data("perf.name").c_str(), u.get("perf.user"));
        u.row("pages/library/banks", 1);   // Bonus
        CHECK(u.until([&] { return u.data("live.browse.view") == "0 -2 0" && u.lines("live.browse.perf.list") == 512; }), "the Bonus bank lists %d performances", u.lines("live.browse.perf.list"));
        const int bonusCount = u.lines("live.browse.perf.list");
        u.row("pages/library/perfs", 0);   // the first user performance in the library
        CHECK(u.until([&] { return u.is("perf.user", 1) && u.is("perf.bank", 1) && u.data("perf.name") != "Silence EG 0"; }), "the first user performance did not load");
        const std::string bonusFirst = u.data("perf.name");
        u.set("perf.user", bonusCount);   // the last of the Bonus bank, not the last in the library
        CHECK(u.until([&] { return u.is("perf.user", bonusCount) && u.is("perf.bank", 1) && u.data("perf.name") != bonusFirst; }), "the last Bonus performance did not load");
        const std::string bonusLast = u.data("perf.name");
        u.click("topbar/next_user_patch");
        CHECK(u.until([&] { return u.is("perf.user", 1) && u.data("perf.name") == bonusFirst; }), "Next past the last Bonus performance left U%g at \"%s\"",
              u.get("perf.user"), u.data("perf.name").c_str());
        u.click("topbar/prev_user_patch");
        CHECK(u.until([&] { return u.is("perf.user", bonusCount) && u.data("perf.name") == bonusLast; }), "Previous before the first Bonus performance left U%g at \"%s\"",
              u.get("perf.user"), u.data("perf.name").c_str());
        u.set("perf.user", bonusCount + 1);   // a host's pick of the next bank's first is no step
        CHECK(u.until([&] { return u.is("perf.user", bonusCount + 1) && u.data("perf.name") == "Init Patch"; }), "U%d set by the host left U%g at \"%s\"",
              bonusCount + 1, u.get("perf.user"), u.data("perf.name").c_str());
        u.set("perf.user", bonusCount - 1);
        CHECK(u.until([&] { return u.data("perf.name") != "Init Patch"; }), "U%d did not load", bonusCount - 1);
        u.click("topbar/next_user_patch");   // two steps before the worker looks
        u.click("topbar/next_user_patch");
        CHECK(u.until([&] { return u.is("perf.user", 1) && u.data("perf.name") == bonusFirst; }), "Next twice from U%d left U%g at \"%s\"",
              bonusCount - 1, u.get("perf.user"), u.data("perf.name").c_str());
        u.row("pages/library/banks", 0);   // back to the factory bank
        CHECK(u.until([&] { return u.data("live.browse.view") == "-1 -2 0" && u.lines("live.browse.perf.list") == 384; }),
              "the factory bank did not come back (bank %g, category %g)", u.get("browse.bank"), u.get("browse.category"));
        std::string whole;
        CHECK(u.until([&] { return !(whole = u.data("live.info.cover")).empty(); }), "the factory bank shows no cover");
        {   // its mark unfolds its sections: three of performances, eleven of voices
            Rect r;
            CHECK(u.rect("pages/library/banks", r), "the Bank column is not on the page");
            auto dark = [&] { return (u.gui.pixels()[(size_t)(r.y + 11) * u.gui.width() + r.x + 5] & 0xff00) < 0x6000; };   // the mark's middle, by its green
            CHECK(dark(), "the chosen bank's mark is light on its light row");
            u.clickAt(r.x + 5, r.y + 11);
            CHECK(dark(), "opened, the chosen bank's mark is light on its light row");
            u.shot("library_open");
            u.row("pages/library/banks", 2);
            CHECK(!dark(), "the mark of a bank not chosen is dark on its dark row");
            CHECK(u.until([&] { return u.data("live.browse.view") == "-1.1 -2 0" && u.lines("live.browse.perf.list") == 128; }), "Preset B lists %d performances", u.lines("live.browse.perf.list"));
            CHECK(u.until([&] { return u.data("live.info.bank") == "Yamaha FS1R"; }), "the right column shows \"%s\"", u.data("live.info.bank").c_str());
            CHECK(u.until([&] { return u.data("live.info.cover") != whole; }), "Preset B shows the bank's cover");
            u.shot("library_sections");
            u.click("pages/library/tab_voice");
            CHECK(u.until([&] { return u.lineOf("bank.list", "  Preset K") == 11; }) && u.data("live.browse.view") == "-1.1 -2 0", "the Voices tab has not the voices' sections");
            u.row("pages/library/banks", 11);
            CHECK(u.until([&] { return u.data("live.browse.view") == "-1.10 -2 0" && u.lines("live.browse.voice.list") == 128; }), "Preset K lists %d voices", u.lines("live.browse.voice.list"));
            u.click("pages/library/tab_perf");   // which has no K
            CHECK(u.until([&] { return u.data("live.browse.view") == "-1 -2 0" && u.lines("live.browse.perf.list") == 384; }), "back on Performances the bank lists %d", u.lines("live.browse.perf.list"));
            u.clickAt(r.x + 5, r.y + 11);
            u.row("pages/library/banks", 1);
            CHECK(u.until([&] { return u.data("live.browse.view") == "0 -2 0"; }), "the folded bank shows its sections still");
            u.row("pages/library/banks", 0);
            CHECK(u.until([&] { return u.data("live.browse.view") == "-1 -2 0"; }), "the factory bank did not come back");
        }
        u.row("pages/library/perfs", 0);
        CHECK(u.until([&] { return u.data("perf.name") == "Zap !" && u.is("perf.bank", 0); }), "Zap ! did not load (\"%s\")", u.data("perf.name").c_str());
        CHECK(u.shows("topbar/next_patch") && !u.shows("topbar/next_user_patch"), "a factory performance shows the user arrows");
        u.click("topbar/next_patch");
        CHECK(u.until([&] { return u.data("perf.name") == "Shaman" && u.is("perf.program", 1); }), "Next left \"%s\" at %g",
              u.data("perf.name").c_str(), u.get("perf.program"));
        u.click("topbar/prev_patch");
        CHECK(u.until([&] { return u.data("perf.name") == "Zap !" && u.is("perf.program", 0); }), "Previous left \"%s\" at %g",
              u.data("perf.name").c_str(), u.get("perf.program"));
        u.click("topbar/prev_patch");
        CHECK(u.until([&] { return u.is("perf.program", 383) && u.data("perf.name") != "Zap !"; }), "Previous before A001 left \"%s\" at %g",
              u.data("perf.name").c_str(), u.get("perf.program"));
        u.click("topbar/next_patch");
        CHECK(u.until([&] { return u.data("perf.name") == "Zap !" && u.is("perf.program", 0); }), "Next past C128 left \"%s\" at %g",
              u.data("perf.name").c_str(), u.get("perf.program"));

        // The scales are the skin's, each drawn at its own size rather than the 1x canvas magnified, picked on the
        // Options page, where the window's own is lit.
        const int wide = u.gui.width();
        u.click("tab_options");
        u.click("pages/list/display/scale_200");
        CHECK(u.gui.zoom() == 2 && u.gui.scale() == 1 && u.gui.width() == 2 * wide, "200%% drew %d px wide at %gx (%d repeats), not %d",
              u.gui.width(), u.gui.zoom(), u.gui.scale(), 2 * wide);
        CHECK(u.ui().find("\"scale\":2,") != std::string::npos, "the session does not keep 200%%");
        u.click("pages/list/display/scale_75");
        CHECK(u.gui.zoom() == 0.75 && u.shows("tab_parts"), "75%% did not draw the window");
        u.click("pages/list/display/scale_100");
        CHECK(u.gui.zoom() == 1 && u.gui.width() == wide, "100%% came back %d px wide, not %d", u.gui.width(), wide);
        // The standalone on a 150% display: 100% is drawn at 1.5x and is still 100%, saved and shown.
        u.gui.setDisplayScale(1.5);
        CHECK(u.gui.zoom() == 1.5 && u.gui.picked() == 1 && u.ui().find("\"scale\":1,") != std::string::npos,
              "100%% on a 150%% display drew at %gx and kept %g", u.gui.zoom(), u.gui.picked());
        u.gui.setDisplayScale(1);
        CHECK(u.gui.zoom() == 1 && u.gui.width() == wide, "back on a 100%% display, 100%% drew at %gx", u.gui.zoom());
        {
            // Ctrl with minus or plus steps through the skin's scales, wrapping at either end, and Ctrl with
            // period steps up too. Ctrl+Shift+= is the plus key as it comes when Shift types its +.
            auto ctrlKey = [&](char ch, bool shift) {
                const bool used = u.gui.keyDown(KeyNone, shift, true, false, (unsigned char)ch);
                u.run(2);
                return used;
            };
            for (double s : {1.5, 2.0, 0.5, 0.75, 1.0})
                CHECK(ctrlKey('=', false) && u.gui.picked() == s, "Ctrl+= went to %gx, not %gx", u.gui.picked(), s);
            CHECK(ctrlKey('-', false) && u.gui.picked() == 0.75, "Ctrl+- went from 1x to %gx, not 0.75x", u.gui.picked());
            CHECK(ctrlKey('=', true) && u.gui.picked() == 1, "Ctrl+Shift+= went from 0.75x to %gx, not 1x", u.gui.picked());
            CHECK(ctrlKey('.', false) && u.gui.picked() == 1.5 && u.gui.zoom() == 1.5, "Ctrl+. went from 1x to %gx, not 1.5x",
                  u.gui.picked());
            CHECK(u.ui().find("\"scale\":1.5,") != std::string::npos, "the session does not keep the scale Ctrl+. chose");
            CHECK(!u.chord('-', false, false) && !u.chord('.', false, false), "a bare - or . was taken from the host");
            u.click("pages/list/display/scale_100");
            CHECK(u.gui.picked() == 1 && u.gui.width() == wide, "100%% came back %d px wide after the shortcuts", u.gui.width());
        }
        {
            Rect a, b;   // the radio pair's lit tile is darker than its raised one, at the same point of each
            auto lum = [&](const Rect& r) { const uint32_t p = u.gui.pixels()[(size_t)(r.y + r.h / 2) * u.gui.width() + r.x + 4];
                                             return (77 * (p >> 16 & 255) + 150 * (p >> 8 & 255) + 29 * (p & 255)) >> 8; };
            CHECK(u.rect("pages/list/display/scale_100", a) && u.rect("pages/list/display/scale_50", b) && lum(a) != lum(b), "the window's scale is not lit apart from the others");
        }

        // Right-clicking empty space opens nothing: the scales are the Options page's.
        u.rclickAt(3, 3);
        CHECK(u.gui.menuLabels().empty(), "a right-click on empty space opened a menu");

        u.click("topbar/logo");   // About is a modal: in the window here, or in a window of its own where this one is a bar
        CHECK(u.gui.modal() == "dialog_about" && u.shows(M + "close_x"), "the logo did not open About (modal \"%s\")", u.gui.modal().c_str());
        u.click(M + "close_x");
        CHECK(u.gui.modal().empty(), "About's X did not close it");

        // the LCD's performance name opens the quick browser: what is typed finds, a click loads, and it stays open
        u.click("topbar/patch_list");
        CHECK(u.gui.modal() == "quick_browser", "the LCD's name opened \"%s\"", u.gui.modal().c_str());
        u.shot("quick_browser");
        u.click(M + "filter");
        u.typeKeys("shaman", "live.browse.filter");
        u.run(3);
        Rect ql;
        if (u.rect(M + "perfs", ql)) u.clickAt(ql.x + 60, ql.y + 11);
        CHECK(u.until([&] { return u.data("live.lcd.perf") == "A002 Shaman"; }) && u.gui.modal() == "quick_browser", "the quick browser loaded \"%s\"", u.data("live.lcd.perf").c_str());
        u.st->setData("live.browse.filter", "");
        u.run(2);
        if (u.rect(M + "perfs", ql)) u.clickAt(ql.x + 60, ql.y + 11);
        CHECK(u.until([&] { return u.data("live.lcd.perf") == "A001 Zap !"; }), "the first row loaded \"%s\"", u.data("live.lcd.perf").c_str());
        u.click(M + "close");
        CHECK(u.gui.modal().empty(), "Close did not close the quick browser");

        // ---- every page: the tabs, and the operator column's buttons ----------------------------------
        const std::pair<const char*, const char*> pages[] = {
            {"tab_parts", "page_parts"}, {"tab_performance", "page_master"}, {"tab_effects", "page_fx"}, {"tab_fseq", "page_fseq"},
            {"tab_quick", "page_quick"}, {"tab_operators", "page_operator"}, {"pages/subtabs/tab_all_ops", "page_all_ops"},
            {"pages/subtabs/tab_all_envs", "page_all_envs"}, {"pages/subtabs/tab_mod_matrix", "page_mod_matrix"},
            {"pages/subtabs/tab_key_scaling", "page_key_scaling"}, {"pages/subtabs/tab_filter", "page_filter"}, {"pages/subtabs/tab_pitch", "page_pitch"},
            {"pages/subtabs/tab_operator", "page_operator"}, {"opcol/page_all_ops", "page_all_ops"}, {"opcol/page_all_envs", "page_all_envs"},
            {"opcol/page_mod", "page_mod_matrix"}, {"opcol/page_keysc", "page_key_scaling"}, {"opcol/page_filter", "page_filter"},
            {"opcol/page_pitch", "page_pitch"}, {"opcol/edit", "page_operator"}, {"tab_options", "page_options"}, {"tab_browser", "page_library"}};
        for (auto& p : pages) {
            u.click(p.first);
            CHECK(u.ui().find(std::string("\"view\":\"") + p.second + "\"") != std::string::npos || (std::string(p.second) == "page_library" && u.shows("pages/library")),
                  "%s did not open %s", p.first, p.second);
            // The Operators tab stands for all seven of its pages, and sinks into the well for any of them.
            const bool expert = std::string(p.second) == "page_operator" || u.shows("pages/subtabs");
            CHECK(u.tabLit("tab_operators") == expert, "%s: the Operators tab is %s", p.second, expert ? "not lit" : "lit");
        }

        // ---- the Options page --------------------------------------------------------------------------
        {
            const fs::path dir = tmp;   // the library's parent, where the options live
            auto has = [&](const char* text) {
                std::ifstream f(dir / "Settings.json");
                return std::string(std::istreambuf_iterator<char>(f), {}).find(text) != std::string::npos;
            };
            u.click("tab_options");
            CHECK(u.shows("pages/list/display") && u.shows("pages/list/special") && !u.shows("pages/list/audio"), "Audio and MIDI shows outside the standalone");
            const int compact = u.gui.height();
            CHECK(u.shows("keys") && !u.shows("keys_top") && compact == 923, "the compact keyboard is not the default (%d px)", compact);
            u.click("pages/list/display/keys_top");
            CHECK(u.get("gui.keys_top") == 1 && u.gui.height() == 952 && u.shows("keys_top") && !u.shows("keys"),
                  "More Keys did not put the wheels over 88 keys (%d px)", u.gui.height());
            CHECK(u.until([&] { return has("\"keysTop\": 1"); }), "Settings.json did not follow More Keys");
            u.click("pages/list/display/keys_top");
            CHECK(u.gui.height() == compact && u.shows("keys") && !u.shows("keys_top"), "the compact keyboard did not come back (%d px)", u.gui.height());
            // Modern EG Labels: the columns named by their stages, in place of the unit's numbers; the Time and Level rows either way
            u.click("opcol/edit");
            CHECK(u.shows("pages/env_num_2") && !u.shows("pages/env_col_2") && u.shows("pages/env_time_label"),
                  "the EG columns are not numbered as the unit numbers them by default");
            u.click("tab_options");
            u.click("pages/list/display/eg_modern");
            u.click("opcol/edit");
            CHECK(u.shows("pages/env_col_2") && u.shows("pages/env_time_label") && !u.shows("pages/env_num_2"), "Modern EG Labels did not name the columns");
            u.click("opcol/page_pitch");
            CHECK(u.shows("pages/env_col_1") && !u.shows("pages/env_num_1"), "Modern EG Labels did not reach the Pitch page");
            u.click("tab_options");
            u.click("pages/list/display/eg_modern");
            CHECK(u.until([&] { return has("\"egModern\": 0"); }), "Settings.json did not follow Modern EG Labels");
            // Turn off all Effects
            u.set("fx.rev.type", 1), u.set("fx.var.type", 2), u.set("fx.ins.type", 3), u.set("fx.eq.low_gain", 6);
            u.click("pages/list/special/fx_off");
            CHECK(u.until([&] { return u.get("fx.rev.type") == 0 && u.get("fx.var.type") == 0 && u.get("fx.ins.type") == 0 && u.get("fx.eq.low_gain") == 0; }),
                  "Turn off all Effects left reverb %g, variation %g, insertion %g, low EQ %g", u.get("fx.rev.type"), u.get("fx.var.type"),
                  u.get("fx.ins.type"), u.get("fx.eq.low_gain"));
            // An effect type chosen in the editor brings its parameters, as the unit's does (EffectHost::reverbTypeChanged
            // and its two siblings put the type's own into the performance), here from Delay LCR to Hall1 or Chorus
            {
                auto slot = [](const display::Slot& s) {   // the slot param a Data List address is, 1..16, else 0
                    const int a = s.msb << 7 | s.lsb;
                    return a >= 0x50 && a < 0x60 ? (a - 0x50) / 2 + 1 : a >= 0x60 && a < 0x68 ? a - 0x60 + 9
                         : a >= 0x68 && a < 0x88 ? (a - 0x68) / 2 + 1 : a >= 0x88 && a < 0xA8 ? (a - 0x88) / 2 + 1 : 0;
                };
                struct Change { const char* block; const display::EffectType* types; int from, to; };
                // At 44.1 kHz in blocks of 8 the engine renders its 256 samples once in some 30 process calls, so the
                // worker reads the engine back between the type's change and that render: the defaults have to be there
                u.proc->prepare(44100, 8);
                u.block = 8;
                for (const Change& c : {Change{"rev", display::REVERB, 13, 1}, Change{"var", display::VARIATION, 20, 1}, Change{"ins", display::INSERTION, 33, 1}}) {
                    const std::string b = std::string("fx.") + c.block + ".";
                    const display::EffectType& t = c.types[c.to];
                    std::string wrong;
                    auto loaded = [&] {
                        wrong.clear();
                        for (int k = 0; k < t.count; ++k)
                            if (const int p = slot(t.slot[k]); p && u.get(b + "p" + std::to_string(p)) != t.slot[k].init)
                                wrong += " " + std::string(t.slot[k].label) + " " + std::to_string((int)u.get(b + "p" + std::to_string(p))) + " for " +
                                         std::to_string(t.slot[k].init) + ",";
                        return wrong.empty();
                    };
                    u.set(b + "type", c.from);
                    u.settle();
                    u.set(b + "type", c.to);
                    CHECK(u.until(loaded), "%s from %s kept the old type's parameters:%s", t.name, c.types[c.from].name, wrong.c_str());
                }
                u.proc->prepare(48000, 512);
                u.block = 512;
                // A slot shows a value its type does not take as the unit reads it, at the end of its range: Chorus's FB Level
                // takes 1..127, Delay LCR's Cch Delay in the same slot 5000
                u.click("tab_effects");
                u.set("fx.ins.p3", 127);
                u.settle();
                const std::string top = u.gui.textOf("pages/both/ins_p3_1");
                u.set("fx.ins.p3", 5000);
                u.settle();
                CHECK(u.gui.textOf("pages/both/ins_p3_1") == top, "Chorus's FB Level at 5000 reads \"%s\", not \"%s\" as at 127",
                      u.gui.textOf("pages/both/ins_p3_1").c_str(), top.c_str());
                // A param of a few values is keys side by side, in every layout, the one that holds lit
                for (const char* show : {"graphs", "numbers", "both"}) {
                    u.click(std::string("pages/fx_show_") + show);
                    u.settle();
                    const std::string at = std::string("pages/") + show + "/ins_p15_1_";
                    for (int v : {1, 0}) {
                        u.click(at + std::to_string(v));
                        CHECK(u.get("fx.ins.p15") == v, "Chorus's %s key in %s set Mode to %g", v ? "stereo" : "mono", show, u.get("fx.ins.p15"));
                    }
                }
                // The Bypass lamp turns FX Bypass on and off, and what it bypasses still edits meanwhile
                u.click("pages/fx_bypass");
                CHECK(u.get("fx.bypass") == 1, "the Bypass lamp left FX Bypass at %g", u.get("fx.bypass"));
                u.click("pages/both/ins_p15_1_1");
                CHECK(u.get("fx.ins.p15") == 1, "bypassed, Chorus's stereo key left Mode at %g", u.get("fx.ins.p15"));
                u.click("pages/fx_bypass");
                CHECK(u.get("fx.bypass") == 0, "the Bypass lamp did not turn FX Bypass off (%g)", u.get("fx.bypass"));
                for (const char* id : {"fx.rev.type", "fx.var.type", "fx.ins.type"}) u.set(id, 0);
                u.settle();
                u.click("tab_options");
            }
            // BPM reads the delay times as the tempo they make a quarter note, 60000 / ms, and the LFO rates as the
            // tempo of one cycle a beat, Hz * 60; a number typed then is a tempo, and the right-click menu goes back
            {
                auto text = [&](const char* w) { return u.gui.textOf(std::string("pages/both/") + w); };
                auto bpm = [](double x) { char s[32]; std::snprintf(s, sizeof s, "%.1f", x); return std::string(s); };
                auto typeInto = [&](const char* w, const char* t) {
                    Rect r;
                    if (!u.rect(std::string("pages/both/") + w, r)) return;
                    u.clickAt(r.x + r.w / 2, r.y + r.h / 2, true);
                    u.type(t);
                };
                u.click("tab_effects");
                u.set("fx.ins.type", 33);   // Delay LCR: Lch Delay, 0.1 ms a step
                u.settle();
                u.set("fx.ins.p1", 5000);
                u.settle();
                CHECK(text("ins_p1_33") == "500.0", "Lch Delay at 5000 reads \"%s\" in ms", text("ins_p1_33").c_str());
                u.click("pages/fx_time_bpm");
                CHECK(text("ins_p1_33") == "120.0", "Lch Delay at 500 ms reads \"%s\" as BPM, not 120.0", text("ins_p1_33").c_str());
                typeInto("ins_p1_33", "100");
                CHECK(u.get("fx.ins.p1") == 6000, "100 BPM typed into Lch Delay left it at %g, not 6000 (600 ms)", u.get("fx.ins.p1"));
                {
                    Rect r;
                    if (u.rect("pages/both/ins_p1_33", r)) u.rclickAt(r.x + r.w / 2, r.y + r.h / 2);
                    u.menuIs({"Times in ms and Hz", "Times as BPM"}, "a delay time's right-click");
                    u.choose("Times in ms and Hz");
                }
                CHECK(text("ins_p1_33") == "600.0", "Times in ms and Hz left Lch Delay reading \"%s\"", text("ins_p1_33").c_str());
                u.set("fx.ins.type", 1);   // Chorus: LFO Freq in Hz
                u.settle();
                u.set("fx.ins.p1", 64);
                u.settle();
                const double hz = std::atof(text("ins_p1_1").c_str());
                u.click("pages/fx_time_bpm");
                CHECK(text("ins_p1_1") == bpm(hz * 60), "LFO Freq at %g Hz reads \"%s\" as BPM, not %s", hz, text("ins_p1_1").c_str(), bpm(hz * 60).c_str());
                typeInto("ins_p1_1", "120");   // the nearest the table holds to 2 Hz
                const double got = std::atof(text("ins_p1_1").c_str());
                CHECK(got > 110 && got < 130 && u.get("fx.ins.p1") != 64, "120 BPM typed into LFO Freq left it reading %g", got);
                u.click("pages/fx_time_ms");
                CHECK(text("ins_p1_1").find('.') != std::string::npos && std::atof(text("ins_p1_1").c_str()) < 3,
                      "back in ms and Hz, LFO Freq reads \"%s\"", text("ins_p1_1").c_str());
                u.set("fx.ins.type", 24);   // Compressor: its Release counts from 0 where a wah's does from 52
                CHECK(u.until([&] { return text("ins_p2_24") == "25"; }), "the compressor comes with Release at %g, which reads \"%s\", not 25 ms",
                      u.get("fx.ins.p2"), text("ins_p2_24").c_str());
                typeInto("ins_p2_24", "680");
                CHECK(u.get("fx.ins.p2") == 15, "680 typed into the compressor's Release set %g, not 15", u.get("fx.ins.p2"));
                u.set("fx.ins.type", 0);
                u.settle();
                u.click("tab_options");
            }
            // An insertion type's EQ is a plot in place of its numbers: a band's dot drags its frequency across and its
            // gain up, a double-click puts the gain back to 0 dB, the wheel steps the mid band's Q, and no number of any
            // type stands under its plot
            {
                u.click("tab_effects");
                u.set("fx.ins.type", 1);   // Chorus: L p6 p7, M p11 p12 Q p13, H p8 p9
                u.settle();
                for (auto [id, v] : {std::pair{"fx.ins.p6", 4}, {"fx.ins.p7", 64}, {"fx.ins.p8", 58}, {"fx.ins.p9", 64}, {"fx.ins.p11", 34}, {"fx.ins.p12", 64}, {"fx.ins.p13", 10}})
                    u.set(id, v);
                u.settle();
                auto find = [&](const std::string& prefix) {   // the first widget shown whose name starts so; a caption has no param
                    Gui::Probe at{"", nullptr, {}, -1};
                    for (auto& x : u.gui.probes())
                        if (!at.w && x.path.rfind("pages/both/" + prefix, 0) == 0 && x.w->kind != Kind::Plate) at = x;
                    return at;
                };
                auto shows = [&](const char* prefix) { return find(prefix).w != nullptr; };
                auto press = [&](const std::string& prefix) {
                    const Gui::Probe at = find(prefix);
                    CHECK(at.w, "no %s to press", prefix.c_str());
                    u.clickAt(at.r.x + at.r.w / 2, at.r.y + at.r.h / 2);
                };
                auto typeNumber = [&](const char* prefix, const char* text) {
                    const Gui::Probe at = find(prefix);
                    CHECK(at.w, "no %s to type into", prefix);
                    u.clickAt(at.r.x + at.r.w / 2, at.r.y + at.r.h / 2, true);
                    u.type(text);
                };
                Rect r;
                press("ins_view_eq_");   // it opens on its LFO
                if (u.rect("pages/both/ins_eq_1", r)) {
                    const int mid = r.y + 47, left = r.x + 45;   // 0 dB, and 32 Hz, inside the scales' margins
                    u.drag(left, mid, 40, -20);
                    CHECK(u.get("fx.ins.p6") > 4 && u.get("fx.ins.p7") > 64 && u.get("fx.ins.p12") == 64,
                          "dragging the low band's dot left it at %g, gain %g (the mid band's %g)", u.get("fx.ins.p6"), u.get("fx.ins.p7"), u.get("fx.ins.p12"));
                    u.set("fx.ins.p7", 70);   // +6 dB
                    u.settle();
                    u.clickAt(left + 40, mid - 20, true);
                    CHECK(u.get("fx.ins.p7") == 64, "a double-click on the low band left its gain at %g, not 64 (0 dB)", u.get("fx.ins.p7"));
                    u.gui.wheel(r.x + r.w / 2, mid, 1, false);
                    u.run(2);
                    CHECK(u.get("fx.ins.p13") == 11, "the wheel over the mid band left its Q at %g, not 11", u.get("fx.ins.p13"));
                    u.gui.mouseMove(r.x + r.w / 2, mid, false);   // the mid band's readout
                    u.run(2);
                    u.shot("fx_eq");
                    // The numbers beside the plot are one band's: the band last pressed there, or on its key
                    CHECK(shows("ins_eq_q_M") && !shows("ins_eq_freq_L"), "the wheel over the mid band did not bring its numbers");
                    u.clickAt(left, mid);
                    CHECK(shows("ins_eq_freq_L") && !shows("ins_eq_freq_M") && !shows("ins_eq_q"), "pressing the low band did not bring its numbers");
                    press("ins_eq_band_M");
                    typeNumber("ins_eq_gain_M", "-6");
                    typeNumber("ins_eq_q_M", "2.0");
                    CHECK(u.get("fx.ins.p12") == 58 && u.get("fx.ins.p13") == 20, "-6 and 2.0 typed for the mid band left its gain at %g and its Q at %g, not 58 and 20",
                          u.get("fx.ins.p12"), u.get("fx.ins.p13"));
                    typeNumber("ins_eq_freq_M", "2500");   // the table's 2.5k, and 1.2k as it reads
                    const double typed = u.get("fx.ins.p11");
                    typeNumber("ins_eq_freq_M", "1.2k");
                    CHECK(typed == 42 && u.get("fx.ins.p11") == 36, "2500 and 1.2k typed for the mid band set %g and %g, not 42 and 36", typed, u.get("fx.ins.p11"));
                    u.set("fx.ins.type", 5);   // Phaser 1 has no mid band: its first band's numbers
                    u.settle();
                    CHECK(shows("ins_eq_freq_L") && !shows("ins_eq_freq_H"), "a type without the band chosen shows no band's numbers, or two");
                }
                // A name from outside is one plain choice of a menu, whatever it holds
                CHECK(menuLine("#1 Out > L/R") == "1 Out - L/R" && menuLine("-") == "(unnamed)" && menuLine("Line 1/2") == "Line 1/2", "menuLine left a name that reads as menu syntax");
                // The Preset menu under a Type: Init, the type's presets, Save as... a command;
                // a pick sets the caption to its name
                u.set("fx.rev.type", 1);   // Hall 1
                u.settle();
                if (u.click("pages/rev_preset")) {
                    const std::vector<std::string> top = u.gui.menuLabels();
                    std::string listed;
                    for (const std::string& l : top) listed += l + "|";
                    CHECK(!top.empty() && top[0] == "Init (the FS1R's own)" && std::count(top.begin(), top.end(), "Basic 1") == 1 && std::count(top.begin(), top.end(), "Basic 2") == 1 &&
                              std::count(top.begin(), top.end(), "Save as...") == 1,
                          "Hall 1's Preset menu reads %s", listed.c_str());
                    u.run(2);
                    u.shot("fx_preset_menu");
                    const std::string pick = "Basic 2";
                    u.choose(pick);
                    CHECK(u.until([&] { return u.data("live.fx.rev.preset_name") == pick; }), "picking \"%s\" left the caption \"%s\"", pick.c_str(),
                          u.data("live.fx.rev.preset_name").c_str());
                }
                // Phaser1's are too many for one column: submenus
                u.set("fx.ins.type", 5);
                u.settle();
                if (u.click("pages/ins_preset")) {
                    const std::vector<std::string> top = u.gui.menuLabels();
                    CHECK(std::count(top.begin(), top.end(), "Stages") == 1 && top.size() < 15, "Phaser1's Preset menu has %zu rows, or no Stages", top.size());
                    u.run(2);
                    u.shot("fx_preset_phaser");
                    u.gui.keyDown(KeyEscape, false, false);
                }
                // Effects from... lists the insertion types in one column, as long as nobody has saved their own; its
                // 3-Band EQ submenu, 79 chains, in columns of an even share
                if (u.click("pages/fx_section_preset")) {
                    const std::vector<std::string> top = u.gui.menuLabels();
                    const size_t rows = top.size();
                    const int left = rows ? u.gui.menuItemRect(0, 0).x : -1, last = rows ? u.gui.menuItemRect(0, (int)rows - 1).x : -2;
                    CHECK(rows > 30 && left == last, "Effects from...'s %zu rows stand in more than one column", rows);
                    u.run(2);
                    u.shot("fx_section_menu");
                    int downs = 0, eq = -1;
                    for (const std::string& l : top) {
                        if (l == "-" || l.rfind("From performances", 0) == 0) continue;   // what the arrows pass over
                        ++downs;
                        if (eq < 0 && l == "3-Band EQ") eq = downs;
                    }
                    u.gui.keyDown(KeyHome, false, false);
                    for (int k = 1; k < eq; ++k) u.gui.keyDown(KeyDown, false, false);
                    u.gui.keyDown(KeyRight, false, false);
                    const std::vector<std::string> chains = u.gui.menuLabels();
                    const size_t subs = chains.size();
                    CHECK(eq > 0 && subs > 36 && chains != top, "the arrows reached a 3-Band EQ submenu of %zu items", subs);
                    std::map<int, size_t> cols;   // its rows by column: shared evenly, none left nearly empty
                    for (size_t k = 0; k < subs; ++k) ++cols[u.gui.menuItemRect(1, (int)k).x];
                    size_t fewest = subs, most = 0;
                    for (auto& c : cols) fewest = std::min(fewest, c.second), most = std::max(most, c.second);
                    CHECK(cols.size() > 1 && most - fewest <= 1, "3-Band EQ's %zu rows stand in %zu columns of %zu to %zu", subs, cols.size(), fewest, most);
                    u.run(2);
                    u.shot("fx_section_sub");
                    u.gui.keyDown(KeyEscape, false, false);
                    // By the mouse the submenu stays open across the menu's edge and a row passed on the way to it
                    u.click("pages/fx_section_preset");
                    const int row = int(std::find(top.begin(), top.end(), "3-Band EQ") - top.begin());
                    const Rect from = u.gui.menuItemRect(0, row), menu = u.gui.menuItemRect(0, -1);
                    const int fy = from.y + from.h / 2, below = fy + from.h;   // the row's middle, and the next row's
                    const auto open = [&] { return u.gui.menuLabels() == chains; };
                    u.gui.mouseMove(from.x + 10, fy, false);
                    CHECK(open(), "the pointer on 3-Band EQ opened no submenu");
                    u.gui.mouseMove(menu.x + menu.w - 1, fy, false);
                    CHECK(open(), "the menu's right edge closed the submenu");
                    u.gui.mouseMove(from.x + 10, fy, false);
                    u.gui.mouseMove(from.x + from.w - 4, below, false);
                    CHECK(open(), "a row passed on the way to the submenu closed it");
                    const Rect sub = u.gui.menuItemRect(1, -1);
                    u.gui.mouseMove(sub.x + 2, sub.y + 2, false);   // its edge: a row there is a submenu of its own, and opens it
                    CHECK(open(), "the submenu closed as the pointer reached it");
                    u.gui.mouseMove(from.x + 10, below, false);   // back to the next row: it takes over
                    CHECK(!open(), "the row under 3-Band EQ did not take over from its submenu");
                    u.gui.keyDown(KeyEscape, false, false);
                }
                // Filters are dragged in the same plots: across the cutoff, up and down the resonance where there is one
                u.set("fx.rev.type", 2);   // Hall 2: HPF p4, LPF p5, both thru
                u.settle();
                for (auto [id, v] : {std::pair{"fx.rev.p4", 0}, {"fx.rev.p5", 60}}) u.set(id, v);
                u.settle();
                press("rev_view_filter_");   // it opens on its decay
                if (const Gui::Probe at = find("rev_filter_"); at.w) {
                    const int zero = at.r.y + 9 + (at.r.h - 25) * 6 / 30, right = at.r.x + at.r.w - 10;   // 0 dB of -24 to 6
                    u.drag(right, zero, -60, 10);
                    const double cut = u.get("fx.rev.p5");
                    CHECK(cut > 34 && cut < 60 && u.get("fx.rev.p4") == 0, "dragging the open LPF's dot left the LPF at %g and the HPF at %g", cut, u.get("fx.rev.p4"));
                    u.gui.mouseMove(right - 60, zero, false);
                    u.run(2);
                    u.shot("fx_filter_rev");
                    u.clickAt(right - 60, zero + 4, true);
                    CHECK(u.get("fx.rev.p5") == 60, "a double-click on the LPF left it at %g, not 60 (thru)", u.get("fx.rev.p5"));
                } else CHECK(false, "Hall 2 shows no filter plot");
                press("rev_view_decay_");
                u.set("fx.rev.type", 0);
                u.set("fx.ins.type", 18);   // Wah + Dist + Delay: cutoff p12, resonance p13
                u.settle();
                for (auto [id, v] : {std::pair{"fx.ins.p12", 64}, {"fx.ins.p13", 10}}) u.set(id, v);
                u.settle();
                press("ins_view_eq_");   // it opens on its delay's taps
                if (const Gui::Probe at = find("ins_filter_"); at.w) {
                    const int zero = at.r.y + 9 + (at.r.h - 25) * 24 / 42, x = at.r.x + at.r.w / 2 + 18;
                    u.drag(x, zero, 20, -20);
                    CHECK(u.get("fx.ins.p12") > 64 && u.get("fx.ins.p13") > 20, "dragging the wah's dot up and right left its cutoff at %g and resonance at %g",
                          u.get("fx.ins.p12"), u.get("fx.ins.p13"));
                    const double q = u.get("fx.ins.p13");
                    u.gui.wheel(x + 20, zero - 20, -1, false);
                    u.run(2);
                    CHECK(u.get("fx.ins.p13") == q - 1, "the wheel over the wah left its resonance at %g, not %g", u.get("fx.ins.p13"), q - 1);
                    u.gui.mouseMove(x + 20, zero - 20, false);
                    u.run(2);
                    u.shot("fx_filter_wah");
                } else CHECK(false, "Wah + Dist + Delay shows no filter plot");
                press("ins_view_taps_");
                // A delay's taps: a dot dragged across sets its time and up its level, the axis holding still under it, the
                // repeats' dot sets the feedback, and the keys under the band's numbers bring the EQ in its place
                u.set("fx.rev.type", 13);   // Delay LCR: L p1, R p2, C p3 at level p6, feedback p4 at p5
                u.settle();
                for (auto [id, v] : {std::pair{"fx.rev.p1", 1000}, {"fx.rev.p2", 2000}, {"fx.rev.p3", 3000}, {"fx.rev.p4", 4000}, {"fx.rev.p5", 96}, {"fx.rev.p6", 90}}) u.set(id, v);
                u.settle();
                if (const Gui::Probe at = find("rev_taps_"); at.w) {   // 0 to 1000 ms over the plot's inside: left, right and feedback
                    const int x0 = at.r.x + at.r.w - 254, wide = 247, y0 = at.r.y + 6, fbY = y0 + 64;
                    u.drag(x0 + wide * 3 / 10, y0 + 39, 25, -6);   // C, heard on both sides, by its dot on the right
                    CHECK(std::fabs(u.get("fx.rev.p3") - 4000) < 150 && u.get("fx.rev.p6") > 90 && u.get("fx.rev.p1") == 1000 && u.get("fx.rev.p2") == 2000,
                          "dragging the C tap 100 ms later and up left it at %g, level %g (L %g, R %g)", u.get("fx.rev.p3"), u.get("fx.rev.p6"), u.get("fx.rev.p1"),
                          u.get("fx.rev.p2"));
                    u.set("fx.rev.p3", 3000);   // the axis back to 1000 ms
                    u.settle();
                    u.drag(x0 + wide * 4 / 10, fbY, 0, -4);
                    CHECK(u.get("fx.rev.p5") > 96 && u.get("fx.rev.p4") == 4000, "dragging the feedback up left it at %g, at %g", u.get("fx.rev.p5"),
                          u.get("fx.rev.p4"));
                    const double fb = u.get("fx.rev.p5");
                    u.gui.wheel(x0 + wide * 4 / 10, fbY - 4, -1, false);
                    u.run(2);
                    CHECK(u.get("fx.rev.p5") == fb - 1, "the wheel over the feedback left it at %g, not %g", u.get("fx.rev.p5"), fb - 1);
                    u.gui.mouseMove(x0 + wide * 4 / 10, fbY - 4, false);
                    u.run(2);
                    u.shot("fx_taps");
                    // A bar is in the colours of the inputs it came from: Delay LCR adds both up, Echo keeps them apart
                    auto blueOnTheRight = [&] {
                        int n = 0;
                        for (int y = y0 + 27; y < y0 + 49; ++y)
                            for (int x = x0 + 2; x < x0 + wide; ++x) {
                                const uint32_t p = u.gui.pixels()[(size_t)y * u.gui.width() + x];
                                n += int(p & 255) > int(p >> 16 & 255) + 60;
                            }
                        return n;
                    };
                    const int mixed = blueOnTheRight();
                    u.set("fx.rev.type", 15);
                    u.settle();
                    const int apart = blueOnTheRight();
                    u.set("fx.rev.type", 13);
                    u.settle();
                    CHECK(mixed > 10 && apart == 0, "the left input's colour on the right output: %d pixels in Delay LCR, %d in Echo", mixed, apart);
                    press("rev_view_eq_");
                    CHECK(shows("rev_eq_13") && !shows("rev_taps_"), "the EQ key did not bring Delay LCR's EQ in place of its taps");
                    press("rev_view_taps_");
                    CHECK(!shows("rev_eq_13") && shows("rev_taps_"), "the Delay key did not bring the taps back");
                } else CHECK(false, "Delay LCR shows no taps");
                u.set("fx.rev.type", 0);
                // A touch wah's picture: its dot, the release after the tone stops, sets the release across and the
                // sensitivity up, a press anywhere taking it, and the wheel steps the sensitivity
                u.set("fx.ins.type", 16);   // Touch Wah + Dist: sensitivity p1, release p16
                u.settle();
                press("ins_view_touch_");
                u.set("fx.ins.p1", 64), u.set("fx.ins.p16", 60);
                u.settle();
                if (const Gui::Probe at = find("ins_touch_"); at.w) {
                    const int x = at.r.x + at.r.w / 2, y = at.r.y + at.r.h / 2;
                    u.drag(x, y, 0, -20);
                    CHECK(u.get("fx.ins.p1") > 64 && u.get("fx.ins.p16") == 60, "dragging the touch wah's dot up left its sensitivity at %g and its release at %g, not 60",
                          u.get("fx.ins.p1"), u.get("fx.ins.p16"));
                    const double sense = u.get("fx.ins.p1");
                    u.drag(x, y, 30, 0);
                    CHECK(u.get("fx.ins.p16") > 60 && u.get("fx.ins.p1") == sense, "dragging the touch wah's dot right left its release at %g and its sensitivity at %g, not %g",
                          u.get("fx.ins.p16"), u.get("fx.ins.p1"), sense);
                    u.gui.wheel(x, y, -1, false);
                    u.run(2);
                    CHECK(u.get("fx.ins.p1") == sense - 1, "the wheel over the touch wah left its sensitivity at %g, not %g", u.get("fx.ins.p1"), sense - 1);
                    u.gui.mouseMove(x, y, false);
                    u.run(2);
                    u.shot("fx_touch");
                } else CHECK(false, "Touch Wah + Dist shows no touch picture");
                press("ins_view_drive_");   // off the touch picture, and not onto an EQ, which would hide the tremolo's LFO
                // An LFO's picture: its dot, where a cycle ends, sets the frequency across and the depth up, the axis holding
                // still under it, and what is drawn is what the effect does
                u.set("fx.ins.type", 11);   // Tremolo: frequency p1, AM depth p2
                u.settle();
                for (auto [id, v] : {std::pair{"fx.ins.p1", 20}, {"fx.ins.p2", 64}, {"fx.ins.p14", 64}}) u.set(id, v);
                u.settle();
                if (const Gui::Probe at = find("ins_lfo_"); at.w) {   // 0.92 Hz: a cycle is 1092 ms, of 2500 over the plot's inside
                    const int x0 = at.r.x + at.r.w - 254, wide = 247, y0 = at.r.y + 6, x = x0 + wide * 1092 / 2500, y = y0 + 42;
                    auto lit = [&](int column, int lane) {   // how high the curve stands there
                        int n = 0;
                        for (int row = y0 + 43 * lane; row < y0 + 43 * (lane + 1) - 2; ++row) {
                            const uint32_t p = u.gui.pixels()[(size_t)row * u.gui.width() + x0 + column];
                            n += std::abs(int(p & 255) - int(p >> 16 & 255)) > 60;
                        }
                        return n;
                    };
                    auto swing = [&] {
                        int low = 1000, high = 0;
                        for (int c = 2; c < wide * 1092 / 2500 - 4; ++c) low = std::min(low, lit(c, 1)), high = std::max(high, lit(c, 1));
                        return high - low;
                    };
                    const int some = swing();
                    u.drag(x, y, 0, -20);
                    CHECK(u.get("fx.ins.p1") == 20 && u.get("fx.ins.p2") > 84, "dragging the LFO's dot straight up left its frequency at %g, not 20, and its depth at %g",
                          u.get("fx.ins.p1"), u.get("fx.ins.p2"));
                    u.gui.mouseMove(5, 5, false);
                    u.settle();   // the new curve is worked out beside the editor
                    const int more = swing();
                    CHECK(some > 8 && more > some, "the tremolo swings %d pixels at depth 64 and %d at %g", some, more, u.get("fx.ins.p2"));
                    const double deep = u.get("fx.ins.p2");
                    u.gui.wheel(x, y, -1, false);
                    u.run(2);
                    CHECK(u.get("fx.ins.p2") == deep - 1, "the wheel over the LFO left its depth at %g, not %g", u.get("fx.ins.p2"), deep - 1);
                    u.drag(x, y - 20, -wide * 546 / 2500, 0);   // half the cycle: twice the frequency
                    CHECK(std::fabs(u.get("fx.ins.p1") - 40) < 2, "dragging the LFO's dot to half its time left its frequency at %g, not 40", u.get("fx.ins.p1"));
                    u.gui.mouseMove(x, y0 + 20, false);   // the level under the pointer
                    u.run(2);
                    u.shot("fx_lfo");
                    u.click("pages/fx_time_bpm");
                    if (const Gui::Probe dot = find("ins_lfo_"); dot.w) u.gui.mouseMove(dot.r.x + 123, dot.r.y + 27, false);   // the dot
                    u.run(2);
                    u.shot("fx_lfo_bpm");
                    u.click("pages/fx_time_ms");
                    press("ins_view_eq_");
                    CHECK(shows("ins_eq_11") && !shows("ins_lfo_"), "the EQ key did not bring the tremolo's EQ in place of its LFO");
                    press("ins_view_taps_");
                    CHECK(!shows("ins_eq_11") && shows("ins_lfo_"), "the LFO key did not bring the LFO back");
                } else CHECK(false, "Tremolo shows no LFO");
                // A drive plot's dot sets the threshold or the drive across and the output level up
                u.set("fx.ins.type", 24);   // Compressor: threshold p3, 79 to 121 for -48 to -6 dB, output level p5
                u.settle();
                for (auto [id, v] : {std::pair{"fx.ins.p3", 99}, {"fx.ins.p5", 64}}) u.set(id, v);
                u.settle();
                if (const Gui::Probe at = find("ins_drive_"); at.w) {
                    const int x0 = at.r.x + at.r.w - 254, wide = (247 - 10) / 2, x = x0 + wide * (60 - 28) / 66;   // -28 dB
                    int y = at.r.y + 40;
                    for (int row = at.r.y + 8; row < at.r.y + 80; ++row) {   // the dot, the only white there
                        const uint32_t p = u.gui.pixels()[(size_t)row * u.gui.width() + x];
                        if ((p & 255) > 220 && (p >> 8 & 255) > 220 && (p >> 16 & 255) > 220) { y = row + 2; break; }
                    }
                    u.drag(x, y, wide * 10 / 66, -8);   // 10 dB later, and up
                    CHECK(std::fabs(u.get("fx.ins.p3") - 109) <= 1 && u.get("fx.ins.p5") > 64, "dragging the compressor's dot 10 dB right and up left its threshold at %g, not 109, and its level at %g",
                          u.get("fx.ins.p3"), u.get("fx.ins.p5"));
                    const double th = u.get("fx.ins.p3");
                    u.gui.wheel(x, y, -1, false);
                    u.run(2);
                    CHECK(u.get("fx.ins.p3") == th - 1, "the wheel over the compressor left its threshold at %g, not %g", u.get("fx.ins.p3"), th - 1);
                    // and the dots at its right Attack (p1) and Release (p2), across the half each stands on
                    for (auto [id, v] : {std::pair{"fx.ins.p1", 5}, {"fx.ins.p2", 8}}) u.set(id, v);
                    u.settle();
                    const int side = x0 + wide + 10, half = wide / 2, mid = at.r.y + at.r.h / 2;
                    u.drag(side + half / 2, mid, 20, 0);
                    u.drag(side + half + half / 2, mid, -20, 0);
                    CHECK(u.get("fx.ins.p1") > 5 && u.get("fx.ins.p2") < 8, "dragging the compressor's time dots left Attack at %g (was 5) and Release at %g (was 8)",
                          u.get("fx.ins.p1"), u.get("fx.ins.p2"));
                    const double release = u.get("fx.ins.p2");
                    u.gui.wheel(side + half + half / 2, mid, 1, false);
                    u.run(2);
                    CHECK(u.get("fx.ins.p2") == release + 1, "the wheel over the compressor's off half left Release at %g, not %g", u.get("fx.ins.p2"), release + 1);
                    u.set("fx.ins.type", 28);   // Distortion: its EQ in place of its curve
                    u.settle();
                    press("ins_view_eq_");
                    CHECK(shows("ins_eq_28") && !shows("ins_drive_"), "the EQ key did not bring the distortion's EQ in place of its curve");
                    press("ins_view_drive_");
                    CHECK(!shows("ins_eq_28") && shows("ins_drive_"), "the Drive key did not bring the curve back");
                } else CHECK(false, "Compressor shows no curve");
                // A reverb opens on its decay, whose dot sets the Reverb Time across and High Damp up. Early has a dot on the
                // first reflection, which moves with Init Delay, and one where the reverb begins, which moves with Rev Delay
                auto dots = [&](Rect in) {   // the middles of the white dots, from the left
                    std::vector<std::pair<int, int>> at;
                    for (int x = in.x + 24; x < in.x + in.w - 2; ++x)
                        for (int y = in.y + 4; y < in.y + in.h - 14; ++y) {
                            const uint32_t p = u.gui.pixels()[(size_t)y * u.gui.width() + x];
                            if ((p & 255) < 225 || (p >> 8 & 255) < 225 || (p >> 16 & 255) < 225) continue;
                            if (std::none_of(at.begin(), at.end(), [&](auto& d) { return std::abs(d.first - x) < 6 && std::abs(d.second - y) < 6; })) at.push_back({x + 1, y});
                        }
                    return at;
                };
                u.set("fx.rev.type", 1);   // Hall 1: 2.0 s
                u.settle();
                u.set("fx.rev.p14", 5);    // High Damp 0.5
                u.settle();
                if (const Gui::Probe at = find("rev_decay_"); at.w) {
                    u.shot("fx_decay");
                    const auto dot = dots(at.r);
                    CHECK(dot.size() == 1, "Hall 1's decay has %d dots, not 1", (int)dot.size());
                    const double was = u.get("fx.rev.p1");
                    if (!dot.empty()) u.drag(dot[0].first, dot[0].second, -50, -30);   // half a second sooner, of 2.5 across 247 pixels
                    CHECK(std::fabs(u.get("fx.rev.p1") - (was - 5)) <= 1 && u.get("fx.rev.p14") > 6, "dragging the decay's dot half a second sooner and up left Reverb Time at step %g, not %g, and High Damp at %g",
                          u.get("fx.rev.p1"), was - 5, u.get("fx.rev.p14"));
                    const double now = u.get("fx.rev.p1");
                    u.gui.wheel(at.r.x + 100, at.r.y + 40, 1, false);
                    u.run(2);
                    CHECK(u.get("fx.rev.p1") == now + 1, "the wheel over the decay left Reverb Time at step %g, not %g", u.get("fx.rev.p1"), now + 1);
                    // The longest reverb takes half a second to run out: the editor goes on with the last curve, and draws the
                    // new one by itself when it is there
                    auto late = [&] {   // how much of the lines stands in the later half of the plot
                        int n = 0;
                        for (int y = at.r.y + 20; y < at.r.y + at.r.h - 14; ++y)
                            for (int x = at.r.x + at.r.w / 2; x < at.r.x + at.r.w - 2; ++x) {
                                const uint32_t p = u.gui.pixels()[(size_t)y * u.gui.width() + x];
                                const int a = p & 255, b = p >> 8 & 255, c = p >> 16 & 255;
                                n += std::max({a, b, c}) - std::min({a, b, c}) > 60;
                            }
                        return n;
                    };
                    u.settle();
                    u.set("fx.rev.p1", 69);
                    const auto start = std::chrono::steady_clock::now();
                    u.run();
                    const int first = late();
                    std::printf("check_gui: the longest reverb held the editor up for %.0f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
                    CHECK(first == 0, "the longest reverb was drawn before the editor went on: %d pixels", first);
                    CHECK(u.until([&] { return late() > 50; }), "the longest reverb's curve did not come by itself: %d pixels", late());
                    u.shot("fx_decay_long");
                    {   // while something is held the frame clock runs, and a late picture comes by its frames alone
                        const int x = at.r.x + at.r.w / 2, y = at.r.y + at.r.h / 2;
                        u.settle();
                        CHECK(!u.gui.framing(), "the frame clock runs with nothing held and nothing late");
                        u.gui.mouseMove(x, y, false);
                        u.gui.mouseDown(x, y, false, false, false);
                        u.gui.mouseMove(x - 20, y, false);
                        CHECK(u.gui.framing(), "a drag did not start the frame clock");
                        const auto before = u.gui.pixels();
                        bool drawn = false;
                        for (int i = 0; i < 6000 && !drawn; ++i) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                            u.gui.frame();
                            drawn = u.gui.pixels() != before;
                        }
                        CHECK(drawn, "the curve of a drag did not come by the frames");
                        u.gui.mouseUp(x - 20, y, false);
                        CHECK(u.until([&] { return !u.gui.framing(); }), "the frame clock still runs after the drag");
                    }
                    {   // an instance closed while its curve is still being worked out takes that with it
                        Ui other;
                        other.until([&] { return other.data("live.lcd.perf") == "A001 Zap !"; });
                        other.click("tab_effects");
                        other.set("fx.rev.type", 1);
                        other.settle();
                        other.set("fx.rev.p1", 69);
                        other.run();
                        CHECK(other.shows("pages/both/rev_decay_1"), "the second instance shows no decay");
                    }
                } else CHECK(false, "Hall 1 shows no decay");
                u.set("fx.rev.p1", 17);
                press("rev_view_early_");
                u.settle();
                if (const Gui::Probe at = find("rev_early_"); at.w && !shows("rev_decay_")) {
                    u.shot("fx_early");
                    auto dot = dots(at.r);
                    CHECK(dot.size() == 2, "Hall 1's early reflections have %d dots, not 2", (int)dot.size());
                    const double init = u.get("fx.rev.p3"), rev = u.get("fx.rev.p11");
                    if (dot.size() == 2) {   // 200 ms across 247 pixels
                        u.drag(dot[1].first, dot[1].second, 25, 0);
                        CHECK(u.get("fx.rev.p3") == init && u.get("fx.rev.p11") > rev + 5, "dragging where the reverb begins later left Rev Delay at %g, from %g, and Init Delay at %g, from %g",
                              u.get("fx.rev.p11"), rev, u.get("fx.rev.p3"), init);
                        u.set("fx.rev.p11", rev);
                        u.settle();
                        u.drag(dot[0].first, dot[0].second, 12, 0);   // 10 ms
                        CHECK(u.get("fx.rev.p3") > init + 3 && u.get("fx.rev.p3") < init + 10 && u.get("fx.rev.p11") == rev, "dragging the first reflection 10 ms later left Init Delay at %g, from %g",
                              u.get("fx.rev.p3"), init);
                        const auto moved = dots(at.r);
                        CHECK(moved.size() == 2 && std::abs(moved[0].first - dot[0].first - 12) <= 3, "the first reflection's dot did not follow");
                    }
                } else CHECK(false, "the Early key did not bring Hall 1's reflections");
                press("rev_view_filter_");
                CHECK(shows("rev_filter_") && !shows("rev_early_") && !shows("rev_decay_"), "the Filter key did not bring Hall 1's filters");
                press("rev_view_decay_");
                CHECK(shows("rev_decay_") && !shows("rev_filter_") && !shows("rev_early_"), "the Decay key did not bring Hall 1's decay back");
                u.set("fx.rev.type", 0);
                u.set("fx.ins.type", 37);   // Early Reflection 1: the last one's dot is the Room Size
                u.settle();
                if (const Gui::Probe at = find("ins_early_"); at.w) {
                    const auto dot = dots(at.r);
                    const double size = u.get("fx.ins.p2"), init = u.get("fx.ins.p4");
                    CHECK(dot.size() == 3, "Early Reflection 1 has %d dots, not 3", (int)dot.size());
                    if (dot.size() == 3) u.drag(dot[2].first, dot[2].second, 30, 0);
                    CHECK(u.get("fx.ins.p2") > size + 3 && u.get("fx.ins.p4") == init, "dragging the last reflection later left Room Size at %g, from %g, and Init Delay at %g, from %g",
                          u.get("fx.ins.p2"), size, u.get("fx.ins.p4"), init);
                } else CHECK(false, "Early Reflection 1 shows no reflections");
                u.set("fx.ins.type", 0);
                u.settle();
                std::string under, wrong;
                int plots = 0, filters = 0, delays = 0, lfos = 0, drives = 0, earlies = 0, decays = 0;
                struct Block { const char* id; const display::EffectType* types; int count; };
                for (const Block& b : {Block{"ins", display::INSERTION, 41}, Block{"var", display::VARIATION, 29}, Block{"rev", display::REVERB, 17}}) {
                    const std::string type = std::string("fx.") + b.id + ".type";
                    for (int t = 1; t < b.count; ++t) {
                        u.set(type, t);
                        u.run(2);
                        Rect eq, w;
                        if (find(std::string(b.id) + "_view_drive_").w) press(std::string(b.id) + "_view_drive_");
                        if (const Gui::Probe curve = find(std::string(b.id) + "_drive_"); curve.w) {
                            ++drives;
                            u.settle();
                            u.shot((std::string("fx_drive_") + b.id + "_" + std::to_string(t)).c_str());
                            for (auto& x : u.gui.probes())
                                if (x.w != curve.w && x.path.rfind("pages/both/" + std::string(b.id) + "_", 0) == 0 && x.path.find("_frame") == std::string::npos && !(x.r & curve.r).empty())
                                    under += " " + x.path + " over " + b.types[t].name + "'s curve,";
                        }
                        const std::string view = std::string(b.id) + "_view_";
                        for (const char* key : {"eq_", "taps_"})
                            if (find(view + key).w) press(view + key);
                        const bool slide = find(std::string(b.id) + "_slide_").w, lfo = slide || find(std::string(b.id) + "_lfo_").w;   // a pitch changer's delays
                        if (const Gui::Probe taps = find(std::string(b.id) + (slide ? "_slide_" : lfo ? "_lfo_" : "_taps_")); taps.w) {
                            ++(lfo ? lfos : delays);
                            u.settle();                      // the type's own defaults, read back
                            u.shot((std::string(lfo ? "fx_lfo_" : "fx_taps_") + b.id + "_" + std::to_string(t)).c_str());
                            for (auto& x : u.gui.probes())
                                if (x.w != taps.w && x.path.rfind("pages/both/" + std::string(b.id) + "_", 0) == 0 && x.path.find("_frame") == std::string::npos &&
                                    !(x.r & taps.r).empty())
                                    under += " " + x.path + " over " + b.types[t].name + (lfo ? "'s LFO," : "'s taps,");
                            if (find(view + "eq_").w) press(view + "eq_");
                        }
                        for (const char* what : {"early", "decay"}) {   // a reverb's
                            if (!find(view + what).w) continue;
                            press(view + what);
                            const Gui::Probe plot = find(std::string(b.id) + "_" + what + "_");
                            if (!plot.w) continue;
                            ++(what[0] == 'e' ? earlies : decays);
                            u.settle();
                            u.shot((std::string("fx_") + what + "_" + b.id + "_" + std::to_string(t)).c_str());
                            for (auto& x : u.gui.probes())
                                if (x.w != plot.w && x.path.rfind("pages/both/" + std::string(b.id) + "_", 0) == 0 && !(x.r & plot.r).empty())
                                    under += " " + x.path + " over " + b.types[t].name + "'s " + what + " plot,";
                        }
                        if (find(view + "filter_").w) press(view + "filter_");
                        const Gui::Probe filter = find(std::string(b.id) + "_filter_");
                        if (filter.w) eq = filter.r, ++filters;
                        else if (u.gui.widgetRect(std::string("pages/both/") + b.id + "_eq_" + std::to_string(t), eq)) ++plots;
                        else continue;
                        for (int s = 1; s <= 16; ++s)
                            for (const char* part : {"_", "_label_"})
                                if (u.gui.widgetRect(std::string("pages/both/") + b.id + "_p" + std::to_string(s) + part + std::to_string(t), w) && (w & eq).w > 0 &&
                                    (w & eq).h > 0)
                                    under += " " + std::string(b.types[t].name) + " p" + std::to_string(s) + ",";
                        if (filter.w) continue;
                        // Each band's key brings the numbers of the params its dot moves, and nothing lies over anything
                        const std::string eqs = std::string(b.id) + "_eq_";
                        for (auto& band : find(eqs + std::to_string(t)).w->json["bands"].items) {
                            if (!band.has("gain")) continue;   // a filter, whose numbers stay in the grid
                            press(eqs + "band_" + band["label"].str());
                            for (const char* f : {"freq", "gain", "q"}) {
                                const Gui::Probe at = find(eqs + f + "_");
                                if ((at.w ? at.param : -1) != (band.has(f) ? u.at(band[f]["param"].str()) : -1))
                                    wrong += " " + std::string(b.types[t].name) + " " + band["label"].str() + " " + f + ",";
                            }
                            const auto all = u.gui.probes();
                            auto inGrid = [&](const std::string& path) {   // the type's numbers, the band's and the plot
                                const std::string block = "pages/both/" + std::string(b.id) + "_";
                                return path.rfind(block + "eq_", 0) == 0 || path.rfind(block + "view_", 0) == 0 ||
                                       (path.rfind(block + "p", 0) == 0 && std::isdigit((unsigned char)path[block.size() + 1]));
                            };
                            for (size_t i = 0; i < all.size(); ++i)
                                for (size_t k = i + 1; k < all.size(); ++k)
                                    if (inGrid(all[i].path) && inGrid(all[k].path) && !(all[i].r & all[k].r).empty())
                                        wrong += " " + all[i].path + " over " + all[k].path + ",";
                        }
                    }
                    u.set(type, 0);
                }
                CHECK(delays == 20 && lfos == 25, "%d types with a delay's taps, not 20, or %d with an LFO or a pitch changer, not 25", delays, lfos);
                CHECK(drives == 22, "%d types with a drive's or a compressor's curve, a wah's distortion's or a Lo-Fi's, not 22", drives);
                CHECK(earlies == 20 && decays == 16, "%d types with early reflections, not 20, or %d with a decay, not 16", earlies, decays);
                CHECK(under.empty() && plots == 47 && filters == 28, "%d EQ plots, not 47, %d types with filters alone, not 28, or numbers under one:%s", plots, filters,
                      under.c_str());
                CHECK(wrong.empty(), "an EQ band's numbers are not its own, or lie over something:%s", wrong.substr(0, 400).c_str());
                // Graphs has every plot of a type at once and a number for each param no plot sets, Numbers a number for each
                // and no plot: together the same params as Both, and nothing on top of anything
                {
                    std::function<void(const Json&, std::set<int>&)> sets = [&](const Json& j, std::set<int>& out) {   // what a plot's mouse sets
                        if (j.has("values")) return;   // only read
                        if (j["param"].type == Json::String) out.insert(u.at(j["param"].str()));
                        for (auto& x : j.items) sets(x, out);
                        for (auto& m : j.members)
                            if (m.first != "model" && m.first != "showIf" && m.first != "valueText") sets(m.second, out);
                    };
                    std::string missing, over;
                    int most = 0;
                    for (const Block& b : {Block{"ins", display::INSERTION, 41}, Block{"var", display::VARIATION, 29}, Block{"rev", display::REVERB, 17}}) {
                        const std::string type = std::string("fx.") + b.id + ".type";
                        for (int t = 1; t < b.count; ++t) {
                            u.set(type, t);
                            u.run(2);
                            std::set<int> has[3];
                            int plotted[3] = {};
                            for (int v = 0; v < 3; ++v) {
                                const std::string name = std::array{"graphs", "numbers", "both"}[(size_t)v], own = "pages/" + name + "/" + b.id + "_";
                                u.click(("pages/fx_show_" + name).c_str());
                                std::vector<Gui::Probe> mine;
                                for (auto& x : u.gui.probes())
                                    if (x.path.rfind(own, 0) == 0 || (x.path.rfind("pages/" + std::string(b.id) + "_", 0) == 0 && x.path.find("_frame") == std::string::npos)) mine.push_back(x);
                                for (auto& x : mine) {
                                    if (x.w->kind == Kind::Custom) ++plotted[v], sets(x.w->json, has[v]);
                                    else if (x.param >= 0 && x.path.rfind(own, 0) == 0) has[v].insert(x.param);
                                    for (auto& y : mine)
                                        if (v < 2 && x.w != y.w && x.path.rfind(own, 0) == 0 && !(x.r & y.r).empty()) over += " " + x.path + " over " + y.path + ",";
                                }
                                if (v < 2 && std::getenv("FSVR_GUI_SHOTS")) u.settle(), u.shot(("fx_show_" + name + "_" + b.id + "_" + std::to_string(t)).c_str());
                            }
                            most = std::max(most, plotted[0]);
                            if (has[0] != has[1] || !std::includes(has[1].begin(), has[1].end(), has[2].begin(), has[2].end()) || plotted[1]) missing += " " + std::string(b.types[t].name) + ",";
                        }
                        u.set(type, 0);
                    }
                    CHECK(missing.empty() && most == 4, "Graphs or Numbers lacks a param, for:%s (%d plots at most, not 4)", missing.c_str(), most);
                    CHECK(over.empty(), "a layout has something on top of something:%s", over.substr(0, 400).c_str());
                }
                // A type picked again draws its own EQ: the pick shows its plot at once, with the other type's values, and
                // the read-back of its own must draw it again though they are the values it drew last time it showed.
                // In that order, as a window has it: the pick painted, the read-back, then the editor's tick.
                {
                    auto pick = [&](const char* label) {
                        const double was = u.get("fx.ins.p2");
                        u.click("pages/ins_type");
                        CHECK(u.gui.chooseMenu(label), "no insertion type \"%s\" to pick", label);
                        u.gui.pixels();
                        float* out[2] = {u.l.data(), u.r.data()};
                        u.proc->process(nullptr, out, u.block);
                        for (int k = 0; k < 200 && u.get("fx.ins.p2") == was; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                        u.settle();
                    };
                    auto plot = [&] {
                        std::vector<uint32_t> px;
                        if (u.gui.widgetRect("pages/both/ins_eq_25", r))
                            for (int y = r.y; y < r.y + r.h; ++y) {
                                const uint32_t* row = &u.gui.pixels()[(size_t)y * u.gui.width() + r.x];
                                px.insert(px.end(), row, row + r.w);
                            }
                        return px;
                    };
                    pick("Comp + Distortion");
                    pick("Comp + Dist + Delay");
                    pick("Comp + Distortion");
                    const std::vector<uint32_t> shown = plot();
                    u.click("tab_options");
                    u.click("tab_effects");
                    CHECK(!shown.empty() && shown == plot(), "Comp + Distortion picked again kept the EQ drawn with Comp + Dist + Delay's values");
                    u.set("fx.ins.type", 0);
                    u.settle();
                }
                // The master EQ's plot: its frequencies are its params' labels, its Q steps by the param's 0.1, and a
                // shelf takes no Q from the wheel until its shape is Peaking
                for (auto [id, v] : {std::pair{"fx.eq.low_shape", 0.0}, {"fx.eq.low_freq", 0.0}, {"fx.eq.low_gain", 0.0}, {"fx.eq.low_q", 1.0},
                                     {"fx.eq.mid_freq", 18.0}, {"fx.eq.mid_gain", 0.0}, {"fx.eq.mid_q", 1.0}, {"fx.eq.high_freq", 30.0}, {"fx.eq.high_gain", 0.0}})
                    u.set(id, v);
                u.settle();
                if (u.rect("pages/both/eq_master", r)) {
                    const int mid = r.y + 47, left = r.x + 45;   // 0 dB, and 32 Hz, inside the scales' margins
                    u.drag(left, mid, 30, -15);
                    CHECK(u.get("fx.eq.low_freq") > 0 && u.get("fx.eq.low_gain") > 0, "dragging the master EQ's low band left it at %g, gain %g",
                          u.get("fx.eq.low_freq"), u.get("fx.eq.low_gain"));
                    u.gui.wheel(r.x + r.w / 2, mid, 1, false);
                    u.run(2);
                    CHECK(std::fabs(u.get("fx.eq.mid_q") - 1.1) < 1e-6, "the wheel over the master EQ's mid band left its Q at %g, not 1.1", u.get("fx.eq.mid_q"));
                    u.gui.wheel(left + 30, mid - 15, 1, false);
                    u.run(2);
                    CHECK(u.get("fx.eq.low_q") == 1.0, "the wheel over the low shelf moved its Q to %g", u.get("fx.eq.low_q"));
                    u.set("fx.eq.low_shape", 1);
                    u.settle();
                    u.gui.wheel(left + 30, mid - 15, 1, false);
                    u.run(2);
                    CHECK(std::fabs(u.get("fx.eq.low_q") - 1.1) < 1e-6, "the wheel over the low band made Peaking left its Q at %g, not 1.1", u.get("fx.eq.low_q"));
                    // Its knobs: the shape's keys free and hold Q, a notch is a step, a gain is typed in dB, and the rim lights to the value
                    auto wheelOn = [&](const char* knob) {
                        Rect k;
                        CHECK(u.rect(std::string("pages/both/") + knob, k), "no %s", knob);
                        u.gui.wheel(k.x + k.w / 2, k.y + k.h / 2, 1, false);
                        u.run(2);
                    };
                    u.click("pages/both/eq_low_shape_shelf");
                    const double held = u.get("fx.eq.low_q");
                    wheelOn("eq_low_q");
                    CHECK(u.get("fx.eq.low_shape") == 0 && u.get("fx.eq.low_q") == held, "Shelf left the low shape at %g, or its Q knob live", u.get("fx.eq.low_shape"));
                    u.click("pages/both/eq_low_shape_peak");
                    wheelOn("eq_low_q");
                    CHECK(u.get("fx.eq.low_shape") == 1 && std::fabs(u.get("fx.eq.low_q") - held - 0.1) < 1e-6, "Peak left the low shape at %g, and a notch its Q at %g",
                          u.get("fx.eq.low_shape"), u.get("fx.eq.low_q"));
                    const double hz = u.get("fx.eq.mid_freq");
                    wheelOn("eq_mid_freq");
                    CHECK(u.get("fx.eq.mid_freq") == hz + 1, "a notch on the Mid Freq knob moved it from %g to %g", hz, u.get("fx.eq.mid_freq"));
                    typeNumber("eq_high_gain_value", "-6");
                    CHECK(u.get("fx.eq.high_gain") == -6 && u.gui.textOf("pages/both/eq_high_gain_value") == "-6 dB", "-6 typed for the high gain set %g, reading \"%s\"",
                          u.get("fx.eq.high_gain"), u.gui.textOf("pages/both/eq_high_gain_value").c_str());
                    typeNumber("eq_mid_freq_value", "1200");   // as near to 1.1 as to 1.3 kHz; then a label as it reads
                    const std::string typed = u.gui.textOf("pages/both/eq_mid_freq_value");
                    typeNumber("eq_mid_freq_value", "2.3 kHz");
                    CHECK(typed == "1.1 kHz" || typed == "1.3 kHz", "1200 typed for the mid frequency reads \"%s\"", typed.c_str());
                    CHECK(u.gui.textOf("pages/both/eq_mid_freq_value") == "2.3 kHz", "2.3 kHz typed for the mid frequency reads \"%s\"", u.gui.textOf("pages/both/eq_mid_freq_value").c_str());
                    auto lit = [&] {   // the High Gain knob's rim, left of its top: lit while the gain is below 0
                        Rect k;
                        u.rect("pages/both/eq_high_gain", k);
                        const uint32_t px = u.gui.pixels()[(size_t)(k.y + k.h / 2 - (int)(k.h * 0.4)) * u.gui.width() + k.x + k.w / 2 - (int)(k.w * 0.23)];
                        return (int)(px >> 16 & 255) - (int)(px >> 8 & 255) > 60;
                    };
                    const bool below = lit();
                    u.set("fx.eq.high_gain", 6);
                    u.settle();
                    CHECK(below && !lit(), "the High Gain knob's rim does not light from 0 down to -6");
                    // The mid peak's Q handles: with the pointer on its dot a yellow bar stands each side of it on 0 dB,
                    // and one dragged outwards widens the bell, so its Q falls
                    for (auto [id, v] : {std::pair{"fx.eq.mid_freq", 18.0}, {"fx.eq.mid_gain", 0.0}, {"fx.eq.mid_q", 1.0}})
                        u.set(id, v);
                    u.settle();
                    auto yellow = [&] {   // the centres of the runs of the mid band's colour along 0 dB
                        std::vector<int> at;
                        int from = -1;
                        for (int x = r.x; x <= r.x + r.w; ++x) {
                            const uint32_t px = x < r.x + r.w ? u.gui.pixels()[(size_t)mid * u.gui.width() + x] : 0;
                            const bool on = (px >> 16 & 255) > 180 && (px >> 8 & 255) > 150 && (px & 255) < 110;
                            if (on && from < 0) from = x;
                            if (!on && from >= 0) at.push_back((from + x - 1) / 2), from = -1;
                        }
                        return at;
                    };
                    const std::vector<int> dot = yellow();
                    CHECK(dot.size() == 1, "the mid band's dot is %d runs of yellow along 0 dB", (int)dot.size());
                    if (dot.size() == 1) {
                        u.gui.mouseMove(dot[0], mid, false);
                        u.run(2);
                        const std::vector<int> bars = yellow();
                        CHECK(bars.size() == 3 && bars[0] < dot[0] - 8 && bars[2] > dot[0] + 8, "the pointer on the mid dot shows %d runs of yellow, not its dot and two Q handles",
                              (int)bars.size());
                        if (bars.size() == 3) {
                            u.drag(bars[2], mid, 12, 0);
                            CHECK(u.get("fx.eq.mid_q") < 1.0 && u.get("fx.eq.mid_freq") == 18.0, "dragging the mid band's Q handle out left Q %g and moved its frequency to %g",
                                  u.get("fx.eq.mid_q"), u.get("fx.eq.mid_freq"));
                            const double wide = u.get("fx.eq.mid_q");
                            u.gui.mouseMove(dot[0], mid, false);
                            u.run(2);
                            const std::vector<int> moved = yellow();
                            if (moved.size() == 3) u.drag(moved[0], mid, 10, 0);
                            CHECK(u.get("fx.eq.mid_q") > wide, "dragging the mid band's lower Q handle in left Q at %g", u.get("fx.eq.mid_q"));
                        }
                        // The dot under the pointer outlines the fields it sets, and a field under it haloes the dot
                        Rect f;
                        CHECK(u.rect("pages/both/eq_mid_gain_value", f), "no eq_mid_gain_value");
                        auto outlined = [&] { return (u.gui.pixels()[(size_t)f.y * u.gui.width() + f.x + f.w / 2] & 0xffffff) == 0x2fb487; };
                        auto halo = [&] {   // the pixels around the dot
                            std::vector<uint32_t> v;
                            for (int y = mid - 8; y <= mid + 8; ++y)
                                for (int x = dot[0] - 8; x <= dot[0] + 8; ++x) v.push_back(u.gui.pixels()[(size_t)y * u.gui.width() + x]);
                            return v;
                        };
                        u.gui.mouseMove(r.x - 40, r.y - 40, false);
                        u.run(2);
                        const std::vector<uint32_t> bare = halo();
                        CHECK(!outlined(), "Mid Gain's field is outlined with no dot under the pointer");
                        u.gui.mouseMove(dot[0], mid, false);
                        u.run(2);
                        CHECK(outlined(), "the pointer on the mid band's dot leaves Mid Gain's field without its outline");
                        u.shot("fx_eq_lit");
                        u.gui.mouseMove(f.x + f.w / 2, f.y + f.h / 2, false);
                        u.run(2);
                        CHECK(!outlined() && halo() != bare, "the pointer on Mid Gain's field leaves the mid band's dot without its halo");
                        u.gui.mouseMove(r.x - 40, r.y - 40, false);
                        u.run(2);
                    }
                    u.shot("fx_eq_master");
                }
                for (auto [id, v] : {std::pair{"fx.eq.low_shape", 0.0}, {"fx.eq.low_freq", 28.0}, {"fx.eq.low_gain", 0.0}, {"fx.eq.low_q", 1.0},
                                     {"fx.eq.mid_q", 1.0}, {"fx.eq.high_freq", 4.0}})
                    u.set(id, v);
                u.settle();
                u.click("tab_options");
            }
            // The Init Patch: the performance playing, then the factory's again
            CHECK(u.data("opt.init_name") == "A001 Zap ! (factory)", "the Init Patch reads \"%s\"", u.data("opt.init_name").c_str());
            u.set("perf.program", 4);
            CHECK(u.until([&] { return u.data("perf.name") == "Snow Decay"; }), "A005 did not load");
            u.click("pages/list/startup/init_set");
            CHECK(u.until([&] { return there(dir / "Init.synp") && u.data("opt.init_name") == "Snow Decay"; }),
                  "Use Current did not make Snow Decay the Init Patch (\"%s\")", u.data("opt.init_name").c_str());
            u.click("pages/list/startup/init_clear");
            CHECK(u.until([&] { return !there(dir / "Init.synp") && u.data("opt.init_name") == "A001 Zap ! (factory)"; }), "Use Factory left the Init Patch");
            // Init Current Patch asks first, then loads the Init Patch and leaves the system settings alone
            u.set("sys.pgm_mode", 1);
            u.set("perf.program", 2);
            CHECK(u.until([&] { return u.data("perf.name") == "Nightmare"; }), "A003 did not load");
            u.click("pages/list/special/init_patch");
            CHECK(u.gui.modal() == "dialog_init_patch", "Init Current Patch did not ask (modal \"%s\")", u.gui.modal().c_str());
            u.click(M + "init");
            CHECK(u.until([&] { return u.gui.modal().empty() && u.data("perf.name") == "Zap !"; }) && u.get("sys.pgm_mode") == 1,
                  "Init Current Patch left %s, Multi %g", u.data("perf.name").c_str(), u.get("sys.pgm_mode"));
            // Init All asks first, then resets the system settings and loads the Init Patch
            u.set("perf.program", 2);
            CHECK(u.until([&] { return u.data("perf.name") == "Nightmare"; }), "A003 did not load");
            u.click("pages/list/special/init_all");
            CHECK(u.gui.modal() == "dialog_init", "Init All did not ask (modal \"%s\")", u.gui.modal().c_str());
            u.click(M + "init");
            CHECK(u.until([&] { return u.gui.modal().empty() && u.get("sys.pgm_mode") == 0 && u.get("perf.program") == 0 && u.data("perf.name") == "Zap !"; }),
                  "Init All left Multi %g and %s", u.get("sys.pgm_mode"), u.data("perf.name").c_str());
            // Quality / Speed reaches the engine, which still plays at its cheapest
            u.set("opt.speed", 3);
            const uint8_t on[3] = {0x90, 60, 100}, off[3] = {0x80, 60, 0};
            u.proc->midi(0, on, 3);
            float peak = 0;
            for (int k = 0; k < 40; ++k) {
                u.run();
                for (float v : u.l) peak = std::max(peak, std::fabs(v));
            }
            u.proc->midi(0, off, 3);
            CHECK(peak > 1e-4f, "at Fastest the engine made no sound (peak %g)", peak);
            CHECK(u.until([&] { return has("\"speed\": 3"); }), "Settings.json did not follow Quality / Speed");
            u.set("opt.speed", 0);
            // 32 Filtered Voices is on by default and its toggle reaches Settings.json
            CHECK(u.get("opt.filter32") == 1, "32 Filtered Voices was not on by default");
            u.click("pages/list/special/filter32");
            CHECK(u.until([&] { return u.get("opt.filter32") == 0 && has("\"filter32\": 0"); }), "Settings.json did not follow 32 Filtered Voices");
            u.click("pages/list/special/filter32");
            // Polyphony's slider reaches Settings.json; check_plugin plays the notes past 32
            u.set("opt.poly", 3);
            CHECK(u.until([&] { return has("\"poly\": 3"); }), "Settings.json did not follow Polyphony");
            u.set("opt.poly", 0);
            u.shot("options");
        }

        // ---- the operator panel: it picks the operator the operator page shows, and draws the engine's wave
        u.click("opcol/op_6");
        CHECK(u.ui().find("\"op\":\"6\"") != std::string::npos, "the panel's 6 did not pick operator 6");
        u.click("opcol/edit");
        CHECK(u.ui().find("\"view\":\"page_operator\"") != std::string::npos && u.shows("pages/fm_matrix/op_6"),
              "Edit Operator did not open the operator page");
        {   // the selected box's ring is whole: its right side is inside the box, which clips it
            Rect r;
            if (u.rect("pages/fm_matrix/op_6", r)) {
                const uint32_t p = u.gui.pixels()[(size_t)(r.y + r.h / 2) * u.gui.width() + r.x + r.w - 1] & 0xffffff;
                CHECK(p == 0xe8f3ef, "the selected matrix box's ring has no right side (%06x)", p);
            }
        }
        {   // levels: a matrix box lights from the bottom of its art up, under its ring; a part's button shows the part's
            // output; an All Ops row its operator's level on the layer shown. Silenced first, so the processor's own
            // levels stay at 0 and publish nothing over the ones set here.
            u.set("gui.panic", 1);
            u.settle();
            u.set("gui.panic", 0);
            u.settle();
            auto px = [&](int x, int y) { return u.gui.pixels()[(size_t)y * u.gui.width() + x] & 0xffffff; };
            auto put = [&](const char* key, const char* v) { u.st->setData(key, v); u.run(); };
            Rect r;
            if (u.rect("pages/fm_matrix/op_6", r)) {
                const int x = r.x + 6, low = r.y + r.h * 3 / 4, high = r.y + r.h / 4;   // clear of the letter
                put("live.oplevel.v.p1.6", "0");
                const uint32_t low0 = px(x, low), high0 = px(x, high);
                put("live.oplevel.v.p1.6", "0.3");
                CHECK(px(x, low) != low0 && px(x, high) == high0, "a level of 0.3 did not light the bottom of op 6's box alone");
                put("live.oplevel.v.p1.6", "1");
                CHECK(px(x, high) != high0, "a full level did not light op 6's box to the top");
                CHECK(px(r.x + r.w - 1, r.y + r.h / 2) == 0xe8f3ef, "the lit box lost its ring");
                put("live.oplevel.v.p1.6", "0");
                CHECK(px(x, low) == low0, "op 6's box stayed lit at level 0");
            }
            put("live.partlevel.p1", "1");
            if (u.rect("topbar/part_1_level", r)) CHECK(px(r.x + 1, r.y) == 0x85d1a3 && px(r.x + 1, r.y + r.h - 1) == 0x85d1a3, "part 1's button shows no level");
            put("live.partlevel.p1", "0");
            if (u.rect("topbar/part_1_level", r)) CHECK(px(r.x + 1, r.y + r.h - 1) != 0x85d1a3, "part 1's button stayed lit at level 0");
            u.click("pages/subtabs/tab_all_ops");
            u.click("pages/unvoiced");
            put("live.oplevel.v.p1.1", "1");
            if (u.rect("pages/level_meter_1", r)) CHECK(px(r.x + 1, r.y) != 0x6e9eee, "All Ops row 1 shows the voiced level on the N layer");
            put("live.oplevel.v.p1.1", "0");
            put("live.oplevel.u.p1.1", "0.5");
            if (u.rect("pages/level_meter_1", r))
                CHECK(px(r.x + 1, r.y + r.h - 1) == 0x6e9eee && px(r.x + 1, r.y) != 0x6e9eee, "All Ops row 1 does not show half the unvoiced level on the N layer");
            put("live.oplevel.u.p1.1", "0");
            u.click("pages/voiced");
            u.click("pages/subtabs/tab_operator");
        }
        {   // FSVR#72: a double-click on an amount in the matrix sets it to 0, Op1's (default 99) too
            const double alg = u.get("voice.alg.p1"), lvl = u.get("op.1.v.level.p1");
            u.set("voice.alg.p1", 1);
            u.run(2);
            Rect r;
            if (u.rect("pages/fm_matrix/1_to_out", r)) u.clickAt(r.x + r.w / 2, r.y + r.h / 2, true);
            CHECK(u.get("op.1.v.level.p1") == 0, "a double-click left Op1's output amount at %g", u.get("op.1.v.level.p1"));
            u.set("op.1.v.level.p1", lvl);
            u.set("voice.alg.p1", alg);
            u.run(2);
        }
        {   // OP Atten reads the FS1R's dB under Voiced, its value on Level's row; Level's fader stands under Noise
            const std::string db = u.st->text((size_t)u.at("op.6.v.carrier_corr.p1"), 15);
            CHECK(db == "-22.5", "OP Atten's last step reads \"%s\", not -22.5 dB", db.c_str());
            Rect att, lvl, fader, vb, nb;
            if (u.rect("pages/amp_v_value", att) && u.rect("pages/level_value", lvl) && u.rect("pages/level", fader) &&
                u.rect("pages/voiced", vb) && u.rect("pages/unvoiced", nb)) {
                auto mid2 = [](const Rect& r) { return 2 * r.x + r.w; };   // twice the centre, so a half pixel counts
                CHECK(att.y == lvl.y && att.h == lvl.h, "OP Atten's value and Level's are not on one row");
                CHECK(std::abs(mid2(att) - mid2(vb)) <= 2, "OP Atten is not under Voiced");
                CHECK(std::abs(mid2(fader) - mid2(nb)) <= 2, "Level's fader is not under Noise");
            }
        }
        {   // An operator the Fseq drives takes its level from the frame, not from Level, Amp Vel or the level key scaling, voiced or unvoiced, so those controls take no input then; with the operator's switch off, or the Fseq on another part, they still do
            const double fseqPart = u.get("fseq.part"), vsw = u.get("op.6.v.fseq_sw.p1"), usw = u.get("op.6.u.fseq_sw.p1");
            auto moves = [&](const std::string& path, const std::string& id) {   // a drag, up or down, changes the param
                Rect r;
                if (!u.rect(path, r)) return false;
                const double was = u.get(id);
                bool changed = false;
                for (int dy : {30, -30}) {
                    u.drag(r.x + r.w / 2, r.y + r.h / 2, 0, dy);
                    changed = changed || u.get(id) != was;
                    u.set(id, was);
                }
                u.run(2);
                return changed;
            };
            struct Case { const char* what; int sw, part; bool live; };
            const Case cases[] = {{"on, the Fseq on part 1", 1, 1, false}, {"on, the Fseq on part 2", 1, 2, true}, {"off, the Fseq on part 1", 0, 1, true}};
            struct Control { const char* path; const char* param; };
            const Control voiced[] = {{"pages/level", "level"}, {"pages/level_value", "level"}, {"pages/amp_vel", "amp_vel"},
                                      {"pages/amp_vel_value", "amp_vel"}, {"opcol/level", "level"}, {"opcol/level_value", "level"}};
            const Control unvoiced[] = {{"pages/level", "level"}, {"pages/level_value", "level"}, {"pages/amp_vel", "amp_vel"},
                                        {"pages/amp_vel_value", "amp_vel"}, {"pages/amp_u_value", "level_key_scale"}};
            for (const char* layer : {"v", "u"}) {
                if (layer[0] == 'u') u.click("pages/unvoiced");
                for (const Case& c : cases) {
                    u.set(std::string("op.6.") + layer + ".fseq_sw.p1", c.sw);
                    u.set("fseq.part", c.part);
                    u.run(2);
                    const Control* first = layer[0] == 'v' ? voiced : unvoiced;
                    for (size_t k = 0; k < (layer[0] == 'v' ? std::size(voiced) : std::size(unvoiced)); ++k)
                        CHECK(moves(first[k].path, std::string("op.6.") + layer + "." + first[k].param + ".p1") == c.live,
                              "%s of operator 6 %s with its Fseq switch %s", first[k].path, c.live ? "does not move" : "moves", c.what);
                }
                u.set(std::string("op.6.") + layer + ".fseq_sw.p1", layer[0] == 'v' ? vsw : usw);
            }
            u.click("pages/voiced");
            if (u.click("pages/subtabs/tab_all_ops")) {   // the all-operators page's Level dial follows the same rule
                for (const Case& c : cases) {
                    u.set("op.6.v.fseq_sw.p1", c.sw);
                    u.set("fseq.part", c.part);
                    u.run(2);
                    CHECK(moves("pages/level_6", "op.6.v.level.p1") == c.live, "pages/level_6 %s with operator 6's Fseq switch %s", c.live ? "does not move" : "moves", c.what);
                }
                u.click("opcol/edit");
            }
            u.set("op.6.v.fseq_sw.p1", vsw);
            u.set("fseq.part", fseqPart);
            u.run(2);
        }
        {   // A control the operator's form or frequency mode leaves unread takes no input, and is drawn faded
            const char* const keep[] = {"op.6.v.form.p1", "op.6.v.mode.p1", "op.6.u.mode.p1", "op.6.v.fseq_sw.p1", "voice.alg.p1"};
            double was[std::size(keep)];
            for (size_t k = 0; k < std::size(keep); ++k) was[k] = u.get(keep[k]);
            auto moves = [&](const std::string& path, const std::string& id) {
                Rect r;
                if (!u.rect(path, r)) return false;
                const double before = u.get(id);
                bool changed = false;
                for (int dy : {30, -30}) {
                    u.drag(r.x + r.w / 2, r.y + r.h / 2, 0, dy);
                    changed = changed || u.get(id) != before;
                    u.set(id, before);
                }
                u.run(2);
                return changed;
            };
            struct Case { const char* what; int form, mode; const char* live; };   // live: the controls that take input
            const Case voiced[] = {{"Sine, Ratio", 0, 0, "pm"}, {"All 1, Ratio", 1, 0, "skirt pm"}, {"Res 1, Ratio", 5, 0, "skirt band pm"},
                                   {"Sine, Fixed", 0, 1, "freq"}, {"Formant", 7, 0, "skirt band trans bw freq pm"}};
            struct Control { const char* path; const char* param; const char* key; };
            const Control controls[] = {{"pages/osc_skirt", "skirt", "skirt"}, {"pages/osc_band_ratio", "band_ratio", "band"},
                                        {"pages/osc_transpose", "transpose", "trans"}, {"pages/sens_bw_bias", "bw_bias", "bw"},
                                        {"pages/sens_freq_mod", "freq_mod", "freq"}, {"pages/sens_freq_vel", "freq_vel", "freq"},
                                        {"pages/sens_freq_bias", "freq_bias", "freq"}, {"pages/sens_note_scaling", "note_scaling", "freq"},
                                        {"pages/sens_pitch_mod", "pitch_mod", "pm"}};
            u.click("pages/voiced");
            for (const Case& c : voiced) {
                u.set("op.6.v.form.p1", c.form);
                u.set("op.6.v.mode.p1", c.mode);
                u.run(2);
                for (const Control& k : controls) {
                    const bool live = (std::string(" ") + c.live + " ").find(std::string(" ") + k.key + " ") != std::string::npos;
                    CHECK(moves(k.path, std::string("op.6.v.") + k.param + ".p1") == live, "%s %s for a %s operator", k.path, live ? "does not move" : "moves", c.what);
                }
                CHECK(u.shows("pages/mode_ratio") == (c.form != 7), "Ratio/Fixed %s for a %s operator", c.form == 7 ? "shows" : "is hidden", c.what);
            }
            for (int sw : {0, 1}) {
                u.set("op.6.v.fseq_sw.p1", sw);
                u.run(2);
                CHECK(moves("pages/sens_fseq_track", "op.6.v.fseq_track.p1") == (sw == 1), "Fseq Trk %s with the operator's Fseq switch %s",
                      sw ? "does not move" : "moves", sw ? "on" : "off");
            }
            for (int alg : {1, 4, 37}) {   // operator 6 is a carrier in 1 and 4, a modulator in 37; 4 has no feedback
                u.set("voice.alg.p1", alg);
                u.run(2);
                CHECK(moves("pages/amp_v_value", "op.6.v.carrier_corr.p1") == (alg != 37), "OP Att of operator 6 %s in algorithm %d",
                      alg != 37 ? "does not move" : "moves", alg);
                CHECK(moves("pages/fm_matrix/feedback_pot", "voice.feedback.p1") == (alg != 4), "Feedback %s in algorithm %d",
                      alg != 4 ? "does not move" : "moves", alg);
            }
            Rect r;   // the same value, drawn live and faded, differs
            if (u.rect("pages/osc_skirt", r)) {
                auto sum = [&] { long long s = 0; for (int y = r.y; y < r.y + r.h; ++y) for (int x = r.x; x < r.x + r.w; ++x) s += u.gui.pixels()[(size_t)y * u.gui.width() + x] & 0xff; return s; };
                u.set("op.6.v.form.p1", 1); u.run(2); const long long live = sum();
                u.set("op.6.v.form.p1", 0); u.run(2);
                CHECK(sum() != live, "Skirt is drawn the same for Sine, where it takes no input, as for All 1");
            }
            u.click("pages/unvoiced");
            u.click("pages/env_tab_freq");   // the frequency EG's boxes are under its tab
            for (int mode : {0, 1, 2}) {
                u.set("op.6.u.mode.p1", mode);
                u.run(2);
                for (const char* p : {"fine", "freq_mod", "freq_vel", "freq_bias", "note_scaling", "feg_init", "feg_decay"}) {
                    const std::string path = std::string(p) == "fine"      ? "pages/fine"
                                             : std::string(p, 4) == "feg_" ? std::string("pages/freq_") + (p + 4)
                                                                           : std::string("pages/sens_") + p;
                    CHECK(moves(path, std::string("op.6.u.") + p + ".p1") == (mode == 0), "%s of a Noise operator %s in %s mode", path.c_str(),
                          mode == 0 ? "does not move" : "moves", mode == 0 ? "Normal" : mode == 1 ? "Link FO" : "Link FF");
                }
                for (const char* p : {"skirt", "transpose"})
                    CHECK(moves(std::string("pages/osc_") + p, std::string("op.6.u.") + p + ".p1"), "pages/osc_%s of a Noise operator does not move", p);
            }
            u.click("pages/env_tab_amp");
            u.click("pages/voiced");
            for (size_t k = 0; k < std::size(keep); ++k) u.set(keep[k], was[k]);
            u.run(2);
            if (u.click("tab_parts")) {   // a part through the insertion effect takes its dry level and sends from the effect
                const double ins = u.get("part.ins_sw.p1");
                for (int sw : {0, 1}) {
                    u.set("part.ins_sw.p1", sw);
                    u.run(2);
                    for (const char* k : {"dry", "rev_send", "var_send"})
                        CHECK(moves(std::string("pages/") + k + "_1", std::string("part.") + k + ".p1") == (sw == 0), "Part 1's %s %s with Insertion FX %s", k,
                              sw ? "moves" : "does not move", sw ? "on" : "off");
                }
                u.set("part.ins_sw.p1", ins);
                u.click("tab_operators");
                u.run(2);
            }
        }
        CHECK(u.until([&] { return u.data("live.wave.p1.6").size() > 128; }), "the engine drew no wave for operator 6 (\"%s\")",
              u.data("live.wave.p1.6").substr(0, 40).c_str());
        CHECK(u.st->save().find("live.wave") == std::string::npos, "the panel's wave went into the saved session");
        u.click("opcol/op_1");
        {   // Form is the screen's header, a menu; the frequency a box under Ratio and Fixed whose steppers move Coarse
            const double form = u.get("op.1.v.form.p1"), mode = u.get("op.1.v.mode.p1"), coarse = u.get("op.1.v.coarse.p1");
            if (u.click("opcol/form")) u.menuIs({"Sine", "All 1", "All 2", "Odd 1", "Odd 2", "Res 1", "Res 2", "Formant"}, "the Form header's");
            u.choose("Formant");
            CHECK(u.get("op.1.v.form.p1") == 7, "Formant from the header left the form at %g", u.get("op.1.v.form.p1"));
            u.run();
            CHECK(u.shows("opcol/transpose") && u.shows("opcol/detune"), "Formant hid Detune or Transpose");
            CHECK(!u.shows("opcol/mode_ratio") && !u.shows("opcol/mode_fixed") && u.shows("opcol/fixed_mark"),
                  "Formant did not replace Ratio and Fixed with the Fixed mark");
            u.set("op.1.v.transpose.p1", -12);
            CHECK(u.get("op.1.v.transpose.p1") == -12, "Transpose did not take -12");
            CHECK(u.shows("opcol/wave_fixed") && !u.shows("opcol/wave_ratio") && u.shows("opcol/freq_hz_frmt"),
                  "Formant did not show the frequency in Hz");
            u.set("op.1.v.coarse.p1", 1);
            Rect r;
            if (u.rect("opcol/wave_fixed", r)) u.clickAt(r.x + r.w - 3, r.y + r.h / 2);
            CHECK(u.get("op.1.v.coarse.p1") == 2, "the frequency's up stepper left Coarse at %g, from 1", u.get("op.1.v.coarse.p1"));
            if (u.rect("opcol/wave_fixed", r)) u.clickAt(r.x + 3, r.y + r.h / 2);
            CHECK(u.get("op.1.v.coarse.p1") == 1, "the frequency's down stepper left Coarse at %g, from 2", u.get("op.1.v.coarse.p1"));
            u.set("op.1.v.form.p1", 0);
            u.set("op.1.v.mode.p1", 0);
            u.run();
            CHECK(u.shows("opcol/wave_ratio") && !u.shows("opcol/wave_fixed"), "Ratio did not show the frequency ratio");
            u.set("op.1.v.coarse.p1", 1);
            if (u.rect("opcol/wave_ratio", r)) u.clickAt(r.x + r.w - 3, r.y + r.h / 2);
            CHECK(u.get("op.1.v.coarse.p1") == 2, "the frequency's up stepper left Coarse at %g, from 1", u.get("op.1.v.coarse.p1"));
            if (u.rect("opcol/wave_ratio", r)) u.clickAt(r.x + 3, r.y + r.h / 2);
            CHECK(u.get("op.1.v.coarse.p1") == 1, "the frequency's down stepper left Coarse at %g, from 2", u.get("op.1.v.coarse.p1"));
            if (u.rect("opcol/wave_ratio", r)) {   // the ratio is read off Coarse and Fine, so Fine alone repaints it
                auto box = [&] {
                    std::vector<uint32_t> px;
                    for (int y = r.y; y < r.y + r.h; ++y)
                        px.insert(px.end(), u.gui.pixels().begin() + (size_t)y * u.gui.width() + r.x, u.gui.pixels().begin() + (size_t)y * u.gui.width() + r.x + r.w);
                    return px;
                };
                const double fine = u.get("op.1.v.fine.p1");
                u.set("op.1.v.fine.p1", 0);
                u.run();
                const auto before = box();
                u.set("op.1.v.fine.p1", 50);
                u.run();
                CHECK(box() != before, "Fine moved from 0 to 50 and the frequency ratio did not repaint");
                u.set("op.1.v.fine.p1", fine);
            }
            u.click("opcol/mode_fixed");
            CHECK(u.shows("opcol/wave_fixed") && !u.shows("opcol/wave_ratio") && u.shows("opcol/freq_hz_label"), "Fixed did not show the frequency in Hz");
            u.set("op.1.v.form.p1", form), u.set("op.1.v.mode.p1", mode), u.set("op.1.v.coarse.p1", coarse);
            u.run();
        }

        // ---- the keyboard shortcuts (skin.json "keys", issue #11) -------------------------------------
        {
            auto opened = [&](const char* view) {
                return u.ui().find(std::string("\"view\":\"") + view + "\"") != std::string::npos ||
                       (std::string(view) == "page_library" && u.shows("pages/library"));
            };
            const std::pair<char, const char*> chords[] = {
                {'E', "page_all_envs"},   {'O', "page_all_ops"}, {'M', "page_mod_matrix"}, {'K', "page_key_scaling"},
                {'F', "page_filter"},     {'P', "page_pitch"},   {'X', "page_fx"},         {'S', "page_fseq"},
                {'Z', "page_quick"},      {'T', "page_parts"},   {'R', "page_master"},     {'B', "page_library"}};
            for (auto& c : chords) {
                CHECK(u.altKey(c.first), "Alt+%c was not used", c.first);
                CHECK(opened(c.second), "Alt+%c did not open %s", c.first, c.second);
            }
            for (char n = '1'; n <= '8'; ++n) {   // the operator pages
                CHECK(u.altKey(n), "Alt+%c was not used", n);
                CHECK(opened("page_operator") && u.ui().find(std::string("\"op\":\"") + n + "\"") != std::string::npos,
                      "Alt+%c did not open operator %c's page", n, n);
            }
            // Alt+N steps the voiced/unvoiced var and wraps back on the second press, N being the FS1R's own mark for an unvoiced operator.
            CHECK(u.altKey('N') && u.ui().find("\"layer\":\"u\"") != std::string::npos, "Alt+N did not show the unvoiced operators");
            CHECK(u.altKey('N') && u.ui().find("\"layer\":\"v\"") != std::string::npos, "Alt+N twice did not go back to the voiced ones");
            for (char n = '1'; n <= '4'; ++n) {   // Shift+1..4 pick the part, whatever page is up
                CHECK(u.shiftKey(n), "Shift+%c was not used", n);
                CHECK(u.ui().find(std::string("\"part\":\"p") + n + "\"") != std::string::npos, "Shift+%c did not select part %c", n, n);
            }
            u.shiftKey('1');
            // A host that forwards a chord through its plug-in API and also lets it reach the window delivers
            // one press twice (seen with Shift+digit). Alt+N cycles, so acting twice would land back
            // where it started and look like nothing happened: the second copy is ours but must not act.
            CHECK(u.altKeyTwice('N'), "a copy of Alt+N was handed back to the host");
            CHECK(u.ui().find("\"layer\":\"u\"") != std::string::npos, "one press of Alt+N delivered twice cycled twice");
            CHECK(u.altKey('N') && u.ui().find("\"layer\":\"v\"") != std::string::npos,
                  "the press after a doubled one did not act, so the guard swallowed a real press");

            // What the skin does not bind stays the host's, so a DAW keeps its own keys.
            CHECK(!u.altKey('U'), "Alt+U was taken though the voiced/unvoiced chord is Alt+N");
            CHECK(!u.altKey('Q'), "Alt+Q was taken though nothing binds it");
            CHECK(!u.chord('F', false, false), "a bare F was taken for Alt+F");
            CHECK(!u.chord('F', true, false), "Shift+F was taken for Alt+F");
            CHECK(!u.chord('5', true, false), "Shift+5 was taken though only Shift+1 to 4 are bound");

            // Every shortcut names itself in the tooltip of the control that does the same thing, so the chord
            // is never written out twice and never hides. The wording of a tip is the skin's to change, so
            // only the chord it ends with is checked here, and that it kept the words it had.
            u.click("tab_quick");
            auto tipEnds = [&](const char* path, const char* chord) {
                const std::string got = u.gui.tipOf(path), want = std::string(" (") + chord + ")";
                CHECK(got.size() > want.size() && got.compare(got.size() - want.size(), want.size(), want) == 0,
                      "%s reads \"%s\", not something ending \"%s\"", path, got.c_str(), want.c_str());
            };
            tipEnds("opcol/page_filter", "Alt+F");
            tipEnds("tab_effects", "Alt+X");
            tipEnds("tab_browser", "Alt+B");
            tipEnds("opcol/page_all_ops", "Alt+O");
            tipEnds("opcol/page_all_envs", "Alt+E");
            tipEnds("opcol/page_mod", "Alt+M");
            tipEnds("opcol/page_keysc", "Alt+K");
            tipEnds("opcol/page_pitch", "Alt+P");
            tipEnds("tab_fseq", "Alt+S");
            tipEnds("tab_parts", "Alt+T");
            tipEnds("tab_performance", "Alt+R");
            tipEnds("tab_quick", "Alt+Z");
            tipEnds("topbar/part_2", "Shift+2");
            u.click("opcol/page_all_ops");
            tipEnds("pages/subtabs/tab_filter", "Alt+F");   // the Operators tab's sub-tabs name the chords too
            tipEnds("pages/fm_matrix/op_3", "Alt+3");   // the matrix's box opens the operator's page, as Alt+3 does
            // Alt+N cycles the var, so both buttons that set one of its values own the chord.
            tipEnds("pages/voiced", "Alt+N");
            tipEnds("pages/unvoiced", "Alt+N");

            // F1 to F4 pick the part, Shift+F1 opens About (whose Enter closes it), Ctrl+S Save Current Preset,
            // Ctrl+Comma the Options page and Ctrl+O Import; the menus and tooltips name them
            auto fkey = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            const Key parts[4] = {KeyF1, KeyF2, KeyF3, KeyF4};
            for (int n = 3; n >= 0; --n)
                CHECK(fkey(parts[n]) && u.ui().find("\"part\":\"p" + std::to_string(n + 1) + "\"") != std::string::npos, "F%d did not select part %d", n + 1, n + 1);
            CHECK(fkey(KeyF1, true) && u.gui.modal() == "dialog_about", "Shift+F1 opened \"%s\", not About", u.gui.modal().c_str());
            CHECK(fkey(KeyEnter) && u.gui.modal().empty(), "Enter left About open");
            CHECK(u.gui.keyDown(KeyNone, false, true, false, 'S') && u.until([&] { return u.gui.modal() == "dialog_save"; }), "Ctrl+S opened \"%s\"", u.gui.modal().c_str());
            fkey(KeyEscape);
            CHECK(u.gui.modal().empty() && u.chord(',', false, false) == false, "Escape left the Save dialog open, or a bare comma was taken");
            CHECK(u.gui.keyDown(KeyNone, false, true, false, ',') && (u.run(2), opened("page_options")), "Ctrl+Comma did not open the Options page");
            CHECK(u.gui.keyDown(KeyNone, false, true, false, 'O'), "Ctrl+O was left to the host");   // a file dialog, which a test has no window for
            tipEnds("topbar/logo", "Shift+F1");
            tipEnds("tab_options", "Ctrl+,");
            if (u.click("topbar/save_menu")) {
                CHECK(u.gui.menuShortcuts() == std::vector<std::string>({"Ctrl+S", "", "", ""}), "the Save menu names no Ctrl+S");
                fkey(KeyEscape);
            }
            if (u.click("topbar/import_menu")) {
                CHECK(u.gui.menuShortcuts() == std::vector<std::string>({"Ctrl+O"}), "the Import menu names no Ctrl+O");
                fkey(KeyEscape);
            }
            u.shiftKey('1');
        }

        // ---- the focus: a press gives a control the keyboard, Tab moves it on, and the control takes the keys
        // it has a use for and no others, so the rest stay the chords' and the host's ------------------------
        {
            auto key = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            auto focus = [&] { return u.gui.focusPath(); };
            const std::string rate = "part.lfo1_rate.p1", field = "pages/lfo1_rate_value";
            const double rateWas = u.get(rate), sw = u.get("part.filter_sw.p1");
            u.altKey('Z');
            CHECK(focus().empty() && !u.gui.wantsKeys() && !key(KeyUp) && !key(KeyTab), "with nothing focused the editor wanted the keyboard, or took Up or Tab");
            // a knob and its value field are one stop: the press on the knob puts the ring on the field
            u.click("pages/lfo1_rate");
            CHECK(focus() == field && u.gui.wantsKeys(), "a press on the LFO1 Speed knob focused \"%s\"", focus().c_str());
            u.shot("focus_number");
            u.set(rate, 0);
            CHECK(key(KeyUp) && u.get(rate) == 1, "Up left the focused number at %g, not 1", u.get(rate));
            CHECK(key(KeyUp, true) && u.get(rate) == 11, "Shift+Up left it at %g, not 11", u.get(rate));
            CHECK(key(KeyPageDown) && u.get(rate) == 1, "Page Down left it at %g, not 1", u.get(rate));
            CHECK(key(KeyPageUp) && key(KeyDown, true) && u.get(rate) == 1, "Page Up and Shift+Down left it at %g, not 1", u.get(rate));
            CHECK(key(KeyLeft) && u.get(rate) == 0 && key(KeyRight) && key(KeyDown) && u.get(rate) == 0, "Left, Right and Down left it at %g, not 0", u.get(rate));
            u.set(rate, 60);
            CHECK(key(KeyUp, true) && u.get(rate) == 63 && key(KeyUp) && u.get(rate) == 63, "a step past the top left it at %g, not 63", u.get(rate));
            // Home and End are the range's ends, Delete and Backspace the default
            CHECK(key(KeyEnd) && u.get(rate) == 63 && key(KeyHome) && u.get(rate) == -64, "End and Home left it at %g, not -64", u.get(rate));
            CHECK(key(KeyDelete) && u.get(rate) == 0, "Delete left it at %g, not its default 0", u.get(rate));
            u.set(rate, 5);
            CHECK(key(KeyBackspace) && u.get(rate) == 0, "Backspace left it at %g, not its default 0", u.get(rate));
            // what it has no use for is still the host's, and a chord is never the control's
            CHECK(!u.gui.keyDown(KeyNone, false, false) && !u.chord('A', false, false), "a focused number took Space or A from the host");
            CHECK(!u.gui.keyDown(KeyUp, false, true) && !u.gui.keyDown(KeyUp, false, false, true) && u.get(rate) == 0, "Ctrl+Up or Alt+Up stepped the focused number");
            {   // one press a host delivers twice, to the window and through its API, steps once, and the next press acts
                const bool a = u.gui.keyDown(KeyUp, false, false, false, 0, false), b = u.gui.keyDown(KeyUp, false, false, false, 0, true);
                CHECK(a && b && u.get(rate) == 1, "one Up delivered twice left the number at %g, not 1", u.get(rate));
                CHECK(key(KeyDown) && u.get(rate) == 0, "the press after a doubled one did not act");
            }
            // Tab goes on in the skin's order, each knob with its field as one stop, and round the window's ends
            CHECK(key(KeyTab) && focus() == "pages/lfo1_pmod_value", "Tab went to \"%s\"", focus().c_str());
            CHECK(key(KeyTab, true) && focus() == field, "Shift+Tab went back to \"%s\"", focus().c_str());
            {
                int stops = 0;
                bool knob = false;
                do {
                    key(KeyTab);
                    knob = knob || focus() == "pages/lfo1_rate" || focus() == "pages/volume";
                } while (++stops < 400 && focus() != field);
                CHECK(stops > 20 && stops < 400 && !knob, "Tab came round in %d stops%s", stops, knob ? ", a knob among them though its field is its stop" : "");
            }
            // Enter opens the number for typing; Enter again stores it and the number keeps the focus
            CHECK(key(KeyEnter) && u.gui.typing(), "Enter did not open the focused number for typing");
            u.type("42");
            CHECK(u.get(rate) == 42 && !u.gui.typing() && focus() == field, "typing 42 left %g, the focus on \"%s\"", u.get(rate), focus().c_str());
            // a digit, minus or point on the focused number starts typing, the old value replaced; Shift+digit stays a chord
            u.type("17");
            CHECK(u.get(rate) == 17 && !u.gui.typing() && focus() == field, "typing 17 straight onto the focused number left %g", u.get(rate));
            u.type("-5");
            CHECK(u.get(rate) == -5 && focus() == field, "typing -5 straight onto it left %g", u.get(rate));
            CHECK(u.shiftKey('1') && !u.gui.typing() && u.ui().find("\"part\":\"p1\"") != std::string::npos, "Shift+1 on a focused number started typing");
            CHECK(!u.chord('A', false, false) && !u.gui.typing(), "a letter on a focused number started typing, or was taken from the host");
            u.type("42");
            key(KeyEnter);
            u.typeKeys("7");
            CHECK(key(KeyTab) && u.get(rate) == 7 && !u.gui.typing() && focus() == "pages/lfo1_pmod_value", "Tab in a number being typed left %g, the focus on \"%s\"",
                  u.get(rate), focus().c_str());
            key(KeyTab, true);
            key(KeyEnter);
            u.typeKeys("9");
            CHECK(key(KeyEscape) && u.get(rate) == 7 && focus() == field, "Escape in a number being typed left %g, the focus on \"%s\"", u.get(rate), focus().c_str());
            // a button and the piano leave the focus alone; the page it is on shown again keeps it; empty space lets go
            u.click("pages/filter_sw");
            CHECK(u.get("part.filter_sw.p1") != sw && focus() == field, "a press on a button moved the focus to \"%s\"", focus().c_str());
            u.click("pages/filter_sw");
            u.click("keys/piano");
            CHECK(focus() == field, "a press on the piano moved the focus to \"%s\"", focus().c_str());
            CHECK(u.altKey('Z') && focus() == field && key(KeyUp) && u.get(rate) == 8, "the page shown again left the focus on \"%s\", the number at %g", focus().c_str(), u.get(rate));
            Rect pg;
            if (u.rect("pages", pg)) u.clickAt(pg.x + 3, pg.y + pg.h - 3);
            CHECK(focus().empty() && !u.gui.wantsKeys(), "a press on empty space left the focus on \"%s\"", focus().c_str());
            // Escape lets go, and the one after it is the host's again
            u.click(field);
            CHECK(focus() == field && key(KeyEscape) && focus().empty() && !u.gui.wantsKeys(), "Escape did not let go of the focused number");
            CHECK(!key(KeyEscape), "Escape with nothing focused was taken from the host");
            u.set(rate, rateWas);

            // the same control of another operator keeps the focus, and another page drops it
            const double f1 = u.get("op.1.v.fine.p1"), f2 = u.get("op.2.v.fine.p1");
            u.altKey('1');
            u.click("pages/fine");
            u.set("op.1.v.fine.p1", 10);
            u.set("op.2.v.fine.p1", 20);
            CHECK(focus() == "pages/fine" && key(KeyUp) && u.get("op.1.v.fine.p1") == 11, "Up on Fine left operator 1 at %g", u.get("op.1.v.fine.p1"));
            CHECK(u.altKey('2') && focus() == "pages/fine", "Alt+2 left the focus on \"%s\"", focus().c_str());
            CHECK(key(KeyUp) && u.get("op.2.v.fine.p1") == 21 && u.get("op.1.v.fine.p1") == 11, "Up after Alt+2 left operator 2 at %g and operator 1 at %g",
                  u.get("op.2.v.fine.p1"), u.get("op.1.v.fine.p1"));
            u.set("op.1.v.fine.p1", f1);
            u.set("op.2.v.fine.p1", f2);
            u.altKey('1');

            // a dropdown: a press opens its menu and focuses it, Up and Down set the choice above and below, Enter opens the menu
            const std::string form = "op.1.v.form.p1";
            const double formWas = u.get(form);
            {
                Rect r;
                CHECK(u.rect("opcol/form", r), "no Form dropdown in the operator panel");
                const auto shown = [&](int x, int y) {
                    u.gui.mouseMove(x, y, false);
                    std::vector<uint32_t> v;
                    const auto& px = u.gui.pixels();
                    for (int row = r.y; row < r.y + r.h; ++row) v.insert(v.end(), px.begin() + (ptrdiff_t)((size_t)row * u.gui.width() + r.x), px.begin() + (ptrdiff_t)((size_t)row * u.gui.width() + r.x + r.w));
                    return v;
                };
                const auto off = shown(1, 1);
                CHECK(shown(r.x + r.w / 2, r.y + r.h / 2) != off, "the operator panel's Form dropdown didn't light up under the mouse");
            }
            u.click("pages/form");
            CHECK(!u.gui.menuLabels().empty() && key(KeyEscape) && focus() == "pages/form", "the Form dropdown's press left the focus on \"%s\"", focus().c_str());
            u.shot("focus_dropdown");
            u.set(form, 0);
            CHECK(key(KeyDown) && u.get(form) == 1, "Down left Form at %g, not All 1", u.get(form));
            CHECK(key(KeyUp) && key(KeyUp) && u.get(form) == 0, "Up twice left Form at %g, not Sine", u.get(form));
            u.set(form, 7);
            CHECK(key(KeyDown) && u.get(form) == 7, "Down from the last choice left Form at %g", u.get(form));
            CHECK(key(KeyEnter) && !u.gui.menuLabels().empty(), "Enter did not open the focused dropdown's menu");
            CHECK(key(KeyUp) && key(KeyEnter) && u.gui.menuLabels().empty() && u.get(form) == 6, "Up and Enter in its menu left Form at %g, not Res 2", u.get(form));
            CHECK(key(KeyHome) && u.get(form) == 0 && key(KeyEnd) && u.get(form) == 7 && key(KeyDelete) && u.get(form) == 0, "Home, End and Delete left Form at %g, not Sine", u.get(form));
            CHECK(focus() == "pages/form" && !key(KeyLeft) && !key(KeyPageUp), "a focused dropdown took Left or Page Up from the host");
            // a control that goes out of sight lets go: Form is the voiced layer's
            CHECK(u.altKey('N') && focus().empty() && !u.gui.wantsKeys(), "the Form dropdown, hidden, kept the focus");
            u.altKey('N');
            u.set(form, formWas);
            u.click("pages/fine");
            CHECK(u.altKey('F') && focus().empty() && !u.gui.wantsKeys(), "the focus outlived its page, on \"%s\"", focus().c_str());
            // a menu button holds no value and takes no focus
            u.click("topbar/save_menu");
            key(KeyEscape);
            CHECK(focus().empty(), "the Save menu's button took the focus");
            // a wheel with no value field has the focus itself; the pitch wheel, which springs back, takes none
            u.click("keys/mod_wheel");
            const double mod = u.get("keys.mod_wheel");
            CHECK(focus() == "keys/mod_wheel" && mod < 127 && key(KeyUp) && u.get("keys.mod_wheel") == mod + 1, "Up on the mod wheel left it at %g, from %g", u.get("keys.mod_wheel"), mod);
            u.click("keys/pitch_wheel");
            CHECK(focus() == "keys/mod_wheel" && key(KeyHome) && u.get("keys.mod_wheel") == 0, "the pitch wheel took the focus, or Home left the mod wheel at %g", u.get("keys.mod_wheel"));
            key(KeyEscape);
        }

        // ---- Alt+period and Alt+comma jump to the first control of the next or previous group, the box a page
        // draws around its controls; F6 and Shift+F6 to the next or previous pane: top bar, page, operator
        // column, keyboard. Both go round the ends, and with nothing focused start from the first or the last.
        {
            auto focus = [&] { return u.gui.focusPath(); };
            auto in = [&](const char* pane) { return focus().rfind(pane, 0) == 0; };
            auto key = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            auto coarse = [&] { return focus() == "pages/coarse_ratio" || focus() == "pages/coarse_fixed"; };
            u.altKey('1');
            u.click("pages/fine");
            CHECK(u.altKey('.') && focus() == "pages/form", "Alt+period from Fine went to \"%s\", not the Oscillator box's Form", focus().c_str());
            CHECK(u.altKey(',') && coarse(), "Alt+comma from Form went to \"%s\", not Coarse, the Frequency box's first", focus().c_str());
            // the algorithm matrix, an embed of its own, comes before the boxes in the page's order
            CHECK(u.altKey(',') && in("pages/fm_matrix/"), "Alt+comma from the Frequency box went to \"%s\", not the matrix", focus().c_str());
            CHECK(u.altKey(',') && in("topbar/"), "Alt+comma from the page's first group went to \"%s\", not the top bar", focus().c_str());
            CHECK(u.altKey(',') && in("keys/"), "Alt+comma from the top bar went to \"%s\", not round to the keyboard", focus().c_str());
            CHECK(u.altKey('.') && in("topbar/") && u.altKey('.') && in("pages/fm_matrix/") && u.altKey('.') && coarse(),
                  "Alt+period from the keyboard on went to \"%s\"", focus().c_str());
            CHECK(key(KeyF6) && in("opcol/"), "F6 from the page went to \"%s\", not the operator column", focus().c_str());
            CHECK(key(KeyF6) && in("keys/"), "F6 from the operator column went to \"%s\", not the keyboard", focus().c_str());
            CHECK(key(KeyF6) && in("topbar/"), "F6 from the keyboard went to \"%s\", not round to the top bar", focus().c_str());
            CHECK(key(KeyF6) && in("pages/fm_matrix/"), "F6 from the top bar went to \"%s\", not the page's first control", focus().c_str());
            CHECK(key(KeyF6, true) && in("topbar/"), "Shift+F6 from the page went to \"%s\", not the top bar", focus().c_str());
            key(KeyEscape);
            CHECK(u.altKey('.') && in("topbar/"), "Alt+period with nothing focused went to \"%s\", not the first group", focus().c_str());
            key(KeyEscape);
            CHECK(key(KeyF6, true) && in("keys/"), "Shift+F6 with nothing focused went to \"%s\", not the last pane", focus().c_str());
            key(KeyEscape);
            CHECK(focus().empty(), "Escape left the focus on \"%s\"", focus().c_str());
            CHECK(u.gui.tipOf("pages/fine").empty(), "a focus chord named itself in a tooltip it does not belong to");
        }

        // ---- the operator page's EG plot -------------------------------------
        {
            u.click("opcol/op_1");
            u.click("opcol/edit");
            const char* ids[] = {"eg_hold", "eg_t1", "eg_l1", "eg_t2", "eg_l2", "eg_t3", "eg_l3", "eg_t4", "eg_l4", "eg_time_scale"};
            const double vals[] = {40, 30, 99, 40, 50, 40, 0, 40, 0, 0};
            auto id = [](const char* p) { return std::string("op.1.v.") + p + ".p1"; };
            auto reset = [&](double l3) {   // the values above, with L3 at l3
                for (size_t i = 0; i < std::size(ids); ++i) u.set(id(ids[i]), vals[i]);
                u.set(id("eg_l3"), l3);
                u.run(2);
            };
            reset(vals[6]);
            for (auto p : {"part.attack.p1", "part.decay.p1", "part.release.p1"}) u.set(p, 0);
            u.set("gui.eg_db", 1);
            u.set("gui.eg_overlay", 0);   // so only this operator sets the time axis
            u.run(3);
            u.shot("eg_operator");
            Rect env;
            const uint32_t dot = 0xeffff8;   // the handles' inside, the page's "handle" colour
            auto handles = [&]() {   // centres of the handle dots, left to right
                std::vector<Rect> boxes;
                const auto& px = u.gui.pixels();
                for (int y = env.y; y < env.y + env.h; ++y)
                    for (int x = env.x; x < env.x + env.w; ++x) {
                        if ((px[(size_t)y * u.gui.width() + x] & 0xffffff) != dot) continue;
                        Rect* in = nullptr;
                        for (auto& b : boxes)
                            if (x >= b.x - 2 && x <= b.x + b.w + 1 && y >= b.y - 2 && y <= b.y + b.h + 1) in = &b;
                        if (!in) boxes.push_back({x, y, 1, 1});
                        else *in = *in | Rect{x, y, 1, 1};
                    }
                std::vector<std::pair<int, int>> c;
                for (auto& b : boxes) c.push_back({b.x + b.w / 2, b.y + b.h / 2});
                std::sort(c.begin(), c.end());
                return c;
            };
            auto picture = [&]() {
                const auto& px = u.gui.pixels();
                uint64_t h = 1469598103934665603ull;
                for (int y = env.y; y < env.y + env.h; ++y)
                    for (int x = env.x; x < env.x + env.w; ++x) h = (h ^ px[(size_t)y * u.gui.width() + x]) * 1099511628211ull;
                return h;
            };
            // Drags handle a by (dx, dy), and gives the handles mid-drag; shot, if given, is taken then, and seen gets the
            // plot's picture then.
            auto hold = [&](std::pair<int, int> a, int dx, int dy, const char* shot = nullptr, uint64_t* seen = nullptr) {
                u.gui.mouseMove(a.first, a.second, false);
                u.gui.mouseDown(a.first, a.second, false, false, false);
                for (int k = 1; k <= 8; ++k) u.gui.mouseMove(a.first + dx * k / 8, a.second + dy * k / 8, false);
                u.run(1);
                if (shot) u.shot(shot);
                if (seen) *seen = picture();
                auto mid = handles();
                u.gui.mouseUp(a.first + dx, a.second + dy, false);
                u.run(2);
                return mid;
            };
            if (u.rect("pages/envelope", env)) {
                auto hs = handles();
                CHECK(hs.size() == 5, "the amplitude EG plot shows %zu handles, not 5", hs.size());
                if (hs.size() == 5) {
                    const auto p = hs[2];   // level 2
                    // Mid-drag, the handle is under the pointer.
                    const int tx = p.first + 17, ty = p.second + 11;
                    u.gui.mouseMove(p.first, p.second, false);
                    u.gui.mouseDown(p.first, p.second, false, false, false);
                    for (int k = 1; k <= 8; ++k) u.gui.mouseMove(p.first + 17 * k / 8, p.second + 11 * k / 8, false);
                    u.run(1);
                    CHECK((u.gui.pixels()[(size_t)ty * u.gui.width() + tx] & 0xffffff) == dot, "the held handle is not under the pointer");
                    u.gui.mouseMove(p.first, p.second + 12, false);
                    u.gui.mouseUp(p.first, p.second + 12, false);
                    u.run(2);
                    // Released 12 px lower: the level went down.
                    auto after = handles();
                    CHECK(u.get(id("eg_l2")) < 50 && after.size() == 5, "a point dragged down left L2 at %g", u.get(id("eg_l2")));
                    if (after.size() == 5) {
                        const double l2 = u.get(id("eg_l2")), t2 = u.get(id("eg_t2"));
                        u.drag(after[2].first, after[2].second, 40, 0);
                        CHECK(u.get(id("eg_t2")) > t2 && std::abs(u.get(id("eg_l2")) - l2) <= 1, "a point dragged right moved T2 to %g and L2 to %g", u.get(id("eg_t2")), u.get(id("eg_l2")));
                    }
                    if ((after = handles()).size() == 5) {
                        const auto q = after[2];
                        u.gui.mouseMove(q.first, q.second, false);
                        u.gui.mouseDown(q.first, q.second, false, false, false);
                        int off = 0;
                        for (int k = 1; k <= 10; ++k) {
                            u.gui.mouseMove(q.first, q.second + 3 * k, false);
                            u.run(1);
                            auto now = handles();
                            int best = 1 << 20;
                            for (auto& n : now) best = std::min(best, std::max(std::abs(n.first - q.first), std::abs(n.second - q.second - 3 * k)));
                            off = std::max(off, best);
                        }
                        u.gui.mouseUp(q.first, q.second + 30, false);
                        u.run(2);
                        CHECK(off <= 1, "a point dragged straight down strayed %d px from the pointer", off);
                    }
                    // A level dragged leaves the stage after it as long as it was; a time dragged moves the points after it.
                    const double t3 = vals[5];
                    reset(vals[6]);
                    if (auto a = handles(); a.size() == 5) {
                        // Straight down: T3 makes up for the shorter decay 2, so point 3 and the release stay put.
                        auto down = hold(a[2], 0, 15, "eg_drag");
                        CHECK(u.get(id("eg_l2")) < vals[4] && u.get(id("eg_t3")) != t3, "a point dragged down left L2 at %g and T3 at %g", u.get(id("eg_l2")), u.get(id("eg_t3")));
                        CHECK(down.size() == 5 && std::abs(down[3].first - a[3].first) <= 1 && down[4] == a[4], "a point dragged down moved the points after it mid-drag");
                        // Right: point 3 moves as far as point 2 does (mid-drag, before the plot refits), and only T2 changes.
                        reset(vals[6]);
                        a = handles();
                        auto right = hold(a[2], 30, 0, nullptr);
                        CHECK(right.size() == 5 && right[2].first > a[2].first && std::abs((right[3].first - a[3].first) - (right[2].first - a[2].first)) <= 1,
                              "a point dragged right did not move point 3 along with it");
                        CHECK(u.get(id("eg_l2")) == vals[4] && u.get(id("eg_t3")) == t3, "a point dragged right left L2 at %g and T3 at %g", u.get(id("eg_l2")), u.get(id("eg_t3")));
                        // The release's end dragged along the floor: every level there draws on the floor, so L4 stays.
                        reset(30);
                        if ((a = handles()).size() == 5) {
                            hold(a[4], -60, 0, nullptr);
                            CHECK(u.get(id("eg_l4")) == 0 && u.get(id("eg_t4")) != vals[7], "the release dragged along the floor moved L4 to %g and T4 to %g",
                                  u.get(id("eg_l4")), u.get(id("eg_t4")));
                        }
                        // Onto the floor a level goes to 0, not to the lowest level drawn above it; to the top, 99.
                        // The levels below about -120 dB all draw on the floor, and the drag used to stop at their edge, 1.
                        reset(30);
                        if ((a = handles()).size() == 5) {
                            hold(a[3], 0, env.h, "eg_floor");
                            CHECK(u.get(id("eg_l3")) == 0, "the sustain dragged onto the floor left L3 at %g, not 0", u.get(id("eg_l3")));
                        }
                        reset(vals[6]);
                        if ((a = handles()).size() == 5) {
                            hold(a[2], 0, env.h, nullptr);
                            CHECK(u.get(id("eg_l2")) == 0, "a point dragged onto the floor left L2 at %g, not 0", u.get(id("eg_l2")));
                        }
                        reset(vals[6]);
                        if ((a = handles()).size() == 5) {   // at L1's 99 decay 1 takes no time, so up to point 1
                            hold(a[2], a[1].first - a[2].first, -env.h, nullptr);
                            CHECK(u.get(id("eg_l2")) == 99, "a point dragged to the top left L2 at %g, not 99", u.get(id("eg_l2")));
                        }
                        // View > Steps off: the same drag draws no step lines or rings, and moves the point the same.
                        uint64_t on = 0, off = 0;
                        reset(vals[6]);
                        if ((a = handles()).size() == 5) hold(a[2], 0, 15, nullptr, &on);
                        const double l2 = u.get(id("eg_l2"));
                        u.click("pages/env_steps");
                        CHECK(u.get("gui.eg_steps") == 0, "the Steps toggle did not turn gui.eg_steps off");
                        reset(vals[6]);
                        if ((a = handles()).size() == 5) hold(a[2], 0, 15, "eg_drag_no_steps", &off);
                        CHECK(on != off && u.get(id("eg_l2")) == l2, "Steps off drew the same drag (L2 %g, was %g)", u.get(id("eg_l2")), l2);
                        u.click("pages/env_steps");
                        reset(vals[6]);
                    }
                    // The wheel zooms, a drag on empty plot pans, a double-click fits again. The wheel can't zoom out past the fit.
                    const int ex = env.x + env.w - 30, ey = env.y + 12;   // empty plot, away from the handles
                    u.clickAt(ex, ey, true);   // start from the fit
                    auto fit = handles();
                    if (fit.size() == 5) {
                        u.gui.wheel(fit[1].first, fit[1].second, 2, false);
                        u.run(2);
                        auto zoom = handles();
                        CHECK(zoom.size() >= 3 && zoom[2].first - zoom[1].first > fit[2].first - fit[1].first + 4, "the wheel did not zoom the plot in");
                        u.drag(ex, ey, -20, 0);
                        auto panned = handles();
                        bool shifted = panned.size() == zoom.size() && !panned.empty() && panned[0].first < zoom[0].first;
                        for (size_t k = 0; shifted && k < panned.size(); ++k) shifted = std::abs((panned[k].first - zoom[k].first) - (panned[0].first - zoom[0].first)) <= 1;
                        CHECK(shifted, "a drag on empty plot did not pan every handle alike");
                        u.clickAt(ex, ey, true);
                        CHECK(handles() == fit, "a double-click did not fit the plot again");
                        u.gui.wheel(ex, ey, -20, false);
                        u.run(2);
                        CHECK(handles() == fit, "the wheel zoomed out past the fit");
                    }
                    // A very long envelope still fits, and switching operators refits.
                    u.set(id("eg_l3"), 90);
                    u.set(id("eg_t4"), 99);   // minutes of release
                    u.run(2);
                    auto slow = handles();
                    CHECK(!slow.empty() && slow.back().first > env.x + env.w * 3 / 4, "a long release ends off the plot");
                    u.gui.wheel(env.x + 40, ey, 4, false);
                    u.run(2);
                    CHECK(handles() != slow, "the wheel did not zoom the long envelope in");
                    u.click("opcol/op_2");
                    u.click("opcol/op_1");
                    u.run(2);
                    CHECK(handles() == slow, "coming back to an operator did not show its envelope fitted");
                }
                u.set("gui.eg_overlay", 1);
                u.run(2);
                u.shot("eg_overlay");   // All: the other operators' envelopes, each in its own colour
                const uint64_t db = picture();
                u.click("pages/env_db");
                CHECK(u.get("gui.eg_db") == 0 && picture() != db, "the dB toggle did not redraw the plot as linear amplitude");
                u.click("pages/env_db");
                std::vector<double> before;
                for (auto i : ids) before.push_back(u.get(id(i)));
                const uint64_t all = picture();
                u.click("pages/env_all");
                std::vector<double> now;
                for (auto i : ids) now.push_back(u.get(id(i)));
                CHECK(u.get("gui.eg_overlay") == 0 && picture() != all && now == before, "the overlay toggle did not redraw the plot alone");
                u.click("pages/env_all");
            }
            // Overview page: with Sync on, the eight plots share one time axis.
            u.click("opcol/page_all_envs");
            u.run(2);
            u.shot("eg_all");
            Rect one;
            if (u.rect("pages/env_1", one) && u.rect("pages/env_2", env)) {   // picture() is operator 2's plot now
                const int ox = one.x + one.w / 2, oy = one.y + one.h / 2;
                u.set("gui.eg_sync", 1);
                u.set(id("eg_t4"), 40);
                u.run(2);
                uint64_t was = picture();
                u.set(id("eg_t4"), 99);
                u.run(2);
                CHECK(picture() != was, "synced, operator 1's long release did not rescale operator 2's plot");
                was = picture();
                u.gui.wheel(ox, oy, 3, false);
                u.run(2);
                CHECK(picture() != was, "synced, the wheel over operator 1's plot did not zoom operator 2's");
                u.click("pages/envs_sync");
                was = picture();
                u.set(id("eg_t4"), 40);
                u.gui.wheel(ox, oy, 3, false);
                u.run(2);
                CHECK(u.get("gui.eg_sync") == 0 && picture() == was, "not synced, operator 2's plot still followed operator 1's");
                u.click("pages/envs_sync");
            }
            // The side pane's plot is the same model plot: the wheel zooms, a double-click fits again.
            if (u.rect("opcol/envelope", env)) {
                u.set(id("eg_t4"), 40);
                u.run(2);
                const int ex = env.x + env.w / 3, ey = env.y + env.h / 2;
                u.clickAt(env.x + env.w - 10, env.y + 6, true);
                const uint64_t fit = picture();
                u.gui.wheel(ex, ey, 3, false);
                u.run(2);
                CHECK(picture() != fit, "the wheel did not zoom the side pane's EG plot");
                u.clickAt(env.x + env.w - 10, env.y + 6, true);
                CHECK(picture() == fit, "a double-click did not fit the side pane's EG plot again");
            }
            // The Freq tab puts the operator's frequency EG in the plot's place: three handles, Init, the attack level
            // and the end of the decay. The attack level dragged up keeps the decay after it as long, so the decay's
            // end stays put while its time makes up for the longer swing. Amp brings the amplitude EG back.
            u.click("opcol/edit");
            u.run(2);
            u.click("pages/env_tab_freq");
            CHECK(u.get("gui.eg_freq") == 1, "the Freq tab did not switch the operator's EG plot");
            const char* fids[] = {"feg_init", "feg_attack_level", "feg_attack", "feg_decay"};
            const double fvals[] = {-20, 25, 40, 50};
            for (size_t i = 0; i < std::size(fids); ++i) u.set(id(fids[i]), fvals[i]);
            u.run(3);
            u.shot("eg_freq");
            if (u.rect("pages/freq_envelope", env)) {
                auto hs = handles();
                CHECK(hs.size() == 3, "the frequency EG plot shows %zu handles, not 3", hs.size());
                if (hs.size() == 3) {
                    auto mid = hold(hs[1], 0, -6, "eg_freq_held");
                    CHECK(u.get(id("feg_attack_level")) > fvals[1], "the frequency EG's attack level dragged up stayed at %g", u.get(id("feg_attack_level")));
                    CHECK(mid.size() == 3 && std::abs(mid[2].first - hs[2].first) <= 1 && std::abs(mid[1].first - hs[1].first) <= 1,
                          "the frequency EG's attack level dragged up moved a point in time mid-drag");
                    CHECK(u.get(id("feg_decay")) != fvals[3], "the frequency EG's attack level dragged up left the decay time at %g", u.get(id("feg_decay")));
                    // The decay's end dragged right: a slower decay (a longer time), the levels as they were. The plot
                    // refits its time axis after the drag, so the end is read off the params, not the pixels.
                    hs = handles();
                    const double decay = u.get(id("feg_decay")), level = u.get(id("feg_attack_level"));
                    hold(hs[2], std::min(120, env.x + env.w - 12 - hs[2].first), 0);   // a time step is about 100 px here
                    CHECK(u.get(id("feg_decay")) > decay && u.get(id("feg_attack_level")) == level,
                          "the frequency EG's decay end dragged right set decay %g from %g, attack level %g from %g", u.get(id("feg_decay")), decay,
                          u.get(id("feg_attack_level")), level);
                }
            }
            u.click("pages/env_tab_amp");
            u.run(2);
            CHECK(u.get("gui.eg_freq") == 0 && u.rect("pages/envelope", env) && handles().size() == 5, "the Amp tab did not bring the amplitude EG back");
        }

        // ---- the Filter and Pitch pages' EG plots: a handle where each starts, and a level moved leaves time alone ----
        {
            Rect env;
            const uint32_t dot = 0xeffff8;   // the handles' inside, the pages' "handle" colour
            auto handles = [&]() {   // centres of the handle dots, left to right
                std::vector<Rect> boxes;
                const auto& px = u.gui.pixels();
                for (int y = env.y; y < env.y + env.h; ++y)
                    for (int x = env.x; x < env.x + env.w; ++x) {
                        if ((px[(size_t)y * u.gui.width() + x] & 0xffffff) != dot) continue;
                        Rect* in = nullptr;
                        for (auto& b : boxes)
                            if (x >= b.x - 2 && x <= b.x + b.w + 1 && y >= b.y - 2 && y <= b.y + b.h + 1) in = &b;
                        if (!in) boxes.push_back({x, y, 1, 1});
                        else *in = *in | Rect{x, y, 1, 1};
                    }
                std::vector<std::pair<int, int>> c;
                for (auto& b : boxes) c.push_back({b.x + b.w / 2, b.y + b.h / 2});
                std::sort(c.begin(), c.end());
                return c;
            };
            // Holds handle a moved by (dx, dy) and gives the handles mid-drag; shot, if given, is taken then.
            auto hold = [&](std::pair<int, int> a, int dx, int dy, const char* shot = nullptr) {
                u.gui.mouseMove(a.first, a.second, false);
                u.gui.mouseDown(a.first, a.second, false, false, false);
                for (int k = 1; k <= 8; ++k) u.gui.mouseMove(a.first + dx * k / 8, a.second + dy * k / 8, false);
                u.run(1);
                if (shot) u.shot(shot);
                auto mid = handles();
                u.gui.mouseUp(a.first + dx, a.second + dy, false);
                u.run(2);
                return mid;
            };
            // Each handle after the held one stays within a pixel of where it was in time.
            auto still = [](const std::vector<std::pair<int, int>>& a, const std::vector<std::pair<int, int>>& b, size_t from) {
                if (a.size() != b.size()) return false;
                for (size_t k = from; k < a.size(); ++k)
                    if (std::abs(a[k].first - b[k].first) > 1) return false;
                return true;
            };

            u.set("part.filter_sw.p1", 1);
            u.click("opcol/page_filter");
            const char* fids[] = {"eg_l4", "eg_l1", "eg_l2", "eg_l3", "eg_t1", "eg_t2", "eg_t3", "eg_t4", "eg_attack_vel", "eg_time_scale"};
            const double fvals[] = {-10, 40, 20, 10, 40, 40, 40, 40, 0, 0};
            auto fid = [](const char* p) { return std::string("voice.filter.") + p + ".p1"; };
            for (size_t i = 0; i < std::size(fids); ++i) u.set(fid(fids[i]), fvals[i]);
            u.run(3);
            u.shot("eg_filter");
            if (u.rect("pages/envelope", env)) {
                auto a = handles();
                CHECK(a.size() == 5, "the filter EG plot shows %zu handles, not 5", a.size());
                if (a.size() == 5) {
                    // The start is Level 4, as is the release's end: the firmware starts the filter EG there.
                    CHECK(std::abs(a[0].second - a[4].second) <= 1, "the filter EG's start and release end are not at one level");
                    // Level 1 straight down: the attack and decay 1 take their time whatever their swing (as measured on
                    // the unit), so no point moves and no time changes.
                    const double t1 = u.get(fid("eg_t1")), t2 = u.get(fid("eg_t2"));
                    auto mid = hold(a[1], 0, 10);
                    CHECK(u.get(fid("eg_l1")) < fvals[1], "the filter EG's Level 1 dragged down stayed at %g", u.get(fid("eg_l1")));
                    CHECK(still(a, mid, 1) && u.get(fid("eg_t1")) == t1 && u.get(fid("eg_t2")) == t2,
                          "the filter EG's Level 1 dragged down moved a point in time (T1 %g, T2 %g)", u.get(fid("eg_t1")), u.get(fid("eg_t2")));
                    // Decay 2's level straight down: decay 2 and the release are approaches, slower over a longer swing,
                    // so T3 and T4 change to keep the points where they were, as on the amplitude EG.
                    a = handles();
                    const double t3 = u.get(fid("eg_t3")), t4 = u.get(fid("eg_t4"));
                    mid = hold(a[3], 0, 15);
                    CHECK(u.get(fid("eg_l3")) < fvals[3], "the filter EG's Level 3 dragged down stayed at %g", u.get(fid("eg_l3")));
                    CHECK(still(a, mid, 1), "the filter EG's Level 3 dragged down moved a point in time mid-drag");
                    CHECK(u.get(fid("eg_t3")) != t3 && u.get(fid("eg_t4")) != t4,
                          "the filter EG's Level 3 dragged down left T3 at %g and T4 at %g", u.get(fid("eg_t3")), u.get(fid("eg_t4")));
                    // The start dragged up raises Level 4, and the release's end with it.
                    a = handles();
                    hold(a[0], 0, -12);
                    auto b = handles();
                    CHECK(u.get(fid("eg_l4")) > fvals[0] && b.size() == 5 && std::abs(b[0].second - b[4].second) <= 1 && b[4].second < a[4].second,
                          "the filter EG's start dragged up left Level 4 at %g", u.get(fid("eg_l4")));
                }
            }

            u.click("opcol/page_pitch");
            const char* pids[] = {"l0", "l1", "l2", "l3", "l4", "t1", "t2", "t3", "t4", "vel", "time_scale", "range"};
            const double pvals[] = {0, 25, -10, 0, 0, 50, 50, 50, 50, 0, 0, 0};
            auto pid = [](const char* p) { return std::string("voice.peg.") + p + ".p1"; };
            for (size_t i = 0; i < std::size(pids); ++i) u.set(pid(pids[i]), pvals[i]);
            u.run(3);
            u.shot("eg_pitch");
            if (u.rect("pages/envelope", env)) {
                auto a = handles();
                CHECK(a.size() == 5, "the pitch EG plot shows %zu handles, not 5", a.size());
                if (a.size() == 5) {
                    // Level 1 a little down: its time makes up for the shorter attack, and T2 for the longer decay 1.
                    auto mid = hold(a[1], 0, 6);
                    CHECK(u.get(pid("l1")) < pvals[1], "the pitch EG's Level 1 dragged down stayed at %g", u.get(pid("l1")));
                    CHECK(still(a, mid, 1), "the pitch EG's Level 1 dragged down moved a point in time mid-drag");
                    CHECK(u.get(pid("t1")) != pvals[5] && u.get(pid("t2")) != pvals[6],
                          "the pitch EG's Level 1 dragged down left T1 at %g and T2 at %g", u.get(pid("t1")), u.get(pid("t2")));
                    // The start is Level 0.
                    a = handles();
                    hold(a[0], 0, -10);
                    CHECK(u.get(pid("l0")) > pvals[0], "the pitch EG's start dragged up left Level 0 at %g", u.get(pid("l0")));
                }
            }
            // Pixel by pixel: a drag moves the other points steadily, never back and forth, and a sideways drag never
            // changes a level. A stage with no swing at the press is not kept, so Level 3 dragged off Level 4 grows the
            // release at its speed, up to 8 px a pixel. Patches: plain, small swings, and Time Scale 7 with velocity and
            // range 2, where a time barely changes a stage. Without the readout, whose box can cover part of a handle.
            {
                Json* readout = nullptr;
                for (auto& w : u.skin->views.at("page_pitch").widgets)
                    if (w.name == "envelope")
                        for (auto& m : w.json.members)
                            if (m.first == "readout") readout = &m.second;
                CHECK(readout && readout->b, "the pitch EG has no readout to hide");
                if (readout) readout->b = false;
                const double patches[][12] = {{0, 25, -10, 0, 0, 50, 50, 50, 50, 0, 0, 0},
                                              {0, 5, -3, 0, 0, 60, 70, 80, 60, 0, 0, 0},
                                              {0, 12, 4, 6, 0, 40, 55, 65, 50, 1, 7, 2}};
                struct Drag { int patch, point, dx, dy; bool fine = false; };   // fine: with Shift, a tenth of a pixel a step
                const Drag drags[] = {{0, 1, 1, 0}, {0, 2, -1, 0}, {0, 3, 1, 0}, {0, 2, 0, 1}, {0, 4, 1, 0}, {1, 1, -1, 0}, {1, 2, 0, -1},
                                      {1, 3, 0, 1}, {1, 4, 0, 1}, {2, 1, 1, 0}, {2, 2, -1, 0}, {2, 3, 0, 1},
                                      {1, 2, 0, -1, true}};
                auto load = [&](const double* patch) {   // the patch's params, and the handles it gives
                    for (size_t i = 0; i < std::size(pids); ++i) u.set(pid(pids[i]), patch[i]);
                    u.run(3);
                    return handles();
                };
                for (const Drag& d : drags) {
                    auto a = load(patches[d.patch]);
                    const bool stays = !d.dx && d.point == 2;   // its stage keeps its swing on both sides of the levels it crosses
                    if (a.size() != 5) { CHECK(false, "the pitch EG plot shows %zu handles before a sweep", a.size()); break; }
                    double lv[5];
                    for (int k = 0; k < 5; ++k) lv[k] = u.get(pid(pids[k]));
                    u.gui.mouseMove(a[d.point].first, a[d.point].second, false);
                    u.gui.mouseDown(a[d.point].first, a[d.point].second, false, false, false);
                    const int moves = d.fine ? 100 : 20;
                    int step = 0, back = 0, off = 0, last[5] = {};
                    auto prev = a;
                    for (int k = 1; k <= moves; ++k) {
                        u.gui.mouseMove(a[d.point].first + d.dx * k, a[d.point].second + d.dy * k, d.fine), u.run(1);
                        auto b = handles();
                        if (b.size() != 5) continue;
                        if (stays) off = std::max(off, std::abs(b[(size_t)d.point].first - a[(size_t)d.point].first));
                        for (int j = 0; j < 5; ++j) {
                            if (j == d.point) continue;
                            const int mx = b[(size_t)j].first - prev[(size_t)j].first;
                            step = std::max(step, std::abs(mx) + std::abs(b[(size_t)j].second - prev[(size_t)j].second));
                            if (mx && last[j] && (mx > 0) != (last[j] > 0)) back++;
                            if (mx) last[j] = mx;
                        }
                        prev = b;
                    }
                    u.gui.mouseUp(a[d.point].first + d.dx * moves, a[d.point].second + d.dy * moves, false);
                    u.run(2);
                    bool levels = true;
                    for (int k = 0; k < 5; ++k) levels = levels && u.get(pid(pids[k])) == lv[k];
                    CHECK(step <= 10 && back <= 1, "the pitch EG's point %d dragged by (%d, %d) on patch %d moved another point %d px in a pixel, %d times back",
                          d.point, d.dx, d.dy, d.patch, step, back);
                    CHECK(off <= 1, "the pitch EG's point %d dragged by (%d, %d) on patch %d left the pointer by %d px", d.point, d.dx, d.dy, d.patch, off);
                    CHECK(d.dy || levels, "the pitch EG's point %d dragged sideways on patch %d changed a level", d.point, d.patch);
                }
                if (readout) readout->b = true;
                // Level 3 equals level 4 in the plain patch, so the release has no swing and its time does nothing:
                // dragging level 3 down leaves time 4 alone rather than making the release instant to keep its one tick.
                auto a = load(patches[0]);
                if (a.size() == 5) {
                    hold(a[3], 0, 15);
                    CHECK(u.get(pid("t4")) == patches[0][8], "the pitch EG's Level 3 dragged off Level 4 set T4 to %g", u.get(pid("t4")));
                    // and a sideways drag of the release's end, a stage with no swing, still sets its time
                    a = load(patches[0]);
                    hold(a[4], 30, 0);
                    CHECK(u.get(pid("t4")) > patches[0][8], "the pitch EG's release end dragged right left T4 at %g", u.get(pid("t4")));
                    // A picture of Level 2 held, its values by it, for the eye.
                    a = load(patches[0]);
                    hold(a[2], 0, 3, "eg_pitch_held");
                }
            }
        }

        // ---- sliders: the volume knob, Performance's Volume and Easy's attack fader drag, and a double-click resets -------
        {
            Rect r;
            // The top bar's knob is Master Volume, a level on the output and no part of the performance (#67).
            const double m0 = u.get("master.volume");
            u.set("gui.edited", 0);   // the sweep above edited the performance
            u.run(10);
            if (u.rect("topbar/volume", r)) u.drag(r.x + r.w / 2, r.y + r.h / 2, 0, 40);
            CHECK(u.get("master.volume") < m0, "dragging the top bar's Volume down left Master Volume at %g", u.get("master.volume"));
            u.run(10);
            CHECK(u.get("gui.edited") == 0, "Master Volume marked the performance edited");
            if (u.rect("topbar/volume", r)) u.clickAt(r.x + r.w / 2, r.y + r.h / 2, true);
            CHECK(u.get("master.volume") == 64, "a double-click did not reset Master Volume to 64 (%g)", u.get("master.volume"));
            u.click("tab_performance");
            const double v0 = u.get("perf.volume");
            if (u.rect("pages/volume", r)) u.drag(r.x + r.w / 2, r.y + r.h / 2, 0, 40);
            CHECK(u.get("perf.volume") < v0, "dragging Performance's Volume down left it at %g", u.get("perf.volume"));
            CHECK(u.until([&] { return u.get("gui.edited") == 1; }), "an edit did not mark the performance edited");
            if (u.rect("pages/volume", r)) u.clickAt(r.x + r.w / 2, r.y + r.h / 2, true);
            CHECK(u.get("perf.volume") == u.st->def((size_t)u.at("perf.volume")).def, "a double-click did not reset Volume (%g)", u.get("perf.volume"));
            u.click("tab_quick");
            if (u.rect("pages/attack", r)) u.drag(r.x + r.w / 2, r.y + r.h / 2, 0, -300);
            CHECK(u.get("part.attack.p1") == 63, "Easy's Attack fader reached %g, not 63", u.get("part.attack.p1"));
        }

        // ---- the Parts page: the voice by name, the steppers, the keyboard, velocity and Poly/Mono ------
        {
            u.click("tab_parts");
            CHECK(u.until([&] { return !u.data("part.voice.p1").empty() && u.data("part.voice.p1") != "off"; }) && u.data("part.voice.p2") == "off",
                  "the parts' voices read \"%s\" and \"%s\"", u.data("part.voice.p1").c_str(), u.data("part.voice.p2").c_str());
            Rect r;
            const double rsv = u.get("part.note_reserve.p1");
            if (u.rect("pages/reserve_1", r)) u.clickAt(r.x + r.w - 3, r.y + r.h / 2);
            CHECK(u.get("part.note_reserve.p1") == rsv + 1, "the reserve's up stepper left it at %g, from %g", u.get("part.note_reserve.p1"), rsv);
            if (u.rect("pages/reserve_1", r)) u.clickAt(r.x + 3, r.y + r.h / 2);
            CHECK(u.get("part.note_reserve.p1") == rsv, "the reserve's down stepper left it at %g", u.get("part.note_reserve.p1"));
            const double ch = u.get("part.rcv_ch.p1");   // the MIDI channel is a menu: 1 to 16, the performance channel and off
            u.click("pages/rcv_1");
            u.choose("5");
            CHECK(u.get("part.rcv_ch.p1") == 4, "the MIDI channel menu's 5 gave %g", u.get("part.rcv_ch.p1"));
            u.click("pages/rcv_1");
            u.choose("Pfm");
            CHECK(u.get("part.rcv_ch.p1") == 16, "the MIDI channel menu's Pfm gave %g", u.get("part.rcv_ch.p1"));
            u.set("part.rcv_ch.p1", ch);
            u.settle();
            // the keyboard: a key three quarters up moves the range's top down to it; the slider over the keys shifts
            if (u.rect("pages/keys_1", r)) u.clickAt(r.x + r.w * 3 / 4, r.y + r.h - 3);
            CHECK(u.get("part.note_high.p1") < 127 && u.get("part.note_high.p1") > 64, "a key three quarters up made the top %g", u.get("part.note_high.p1"));
            if (u.rect("pages/keys_1", r)) u.clickAt(r.x + (int)std::lround(48.5 * r.w / 128), r.y + 4);   // over C2: middle C an octave down
            CHECK(u.get("part.note_shift.p1") == -12, "a press on the shift's rail over C2 made the shift %g", u.get("part.note_shift.p1"));
            if (u.rect("pages/keys_1", r)) u.clickAt(r.x + 20, r.y + 4);   // on its caption, left of the rail
            CHECK(u.get("part.note_shift.p1") == -12, "a press on the Note Shift caption moved the shift to %g", u.get("part.note_shift.p1"));
            if (u.rect("pages/keys_1", r)) u.drag(r.x + r.w / 2, r.y + 4, 30, 0);
            CHECK(u.get("part.note_shift.p1") > 0, "dragging the shift's triangle right left the shift at %g", u.get("part.note_shift.p1"));
            if (u.rect("pages/keys_1", r)) u.clickAt(r.x + r.w / 2, r.y + 4, true);
            CHECK(u.get("part.note_shift.p1") == 0, "a double-click on the strip left the shift at %g", u.get("part.note_shift.p1"));
            // velocity: the right handle, dragged down, lowers the depth
            const double depth = u.get("part.vel_depth.p1");
            if (u.rect("pages/velocity_1", r)) u.drag(r.x + r.w - 7, r.y + 7, 0, 20);
            CHECK(u.get("part.vel_depth.p1") < depth, "dragging the velocity curve's right end down left the depth at %g", u.get("part.vel_depth.p1"));
            // either end dragged past the other inverts the range: all but the gap between them plays, and is lit
            u.set("part.note_low.p1", 40);
            u.set("part.note_high.p1", 80);
            if (u.rect("pages/keys_1", r)) {
                auto keyX = [&](int n) {   // white key n's middle, along the 75 white keys
                    int i = 0;
                    for (int m = 0; m < n; ++m) i += !(0x54a >> (m % 12) & 1);   // 0x54a: the black keys in an octave
                    return r.x + (int)((i + 0.4) * r.w / 75);
                };
                u.drag(keyX(40), r.y + r.h - 3, keyX(100) - keyX(40), 0);
                auto keyLit = [&](int n) { return (u.gui.pixels()[(size_t)(r.y + r.h - 3) * u.gui.width() + keyX(n)] & 0xffffff) == 0x82ca9c; };
                CHECK(u.get("part.note_low.p1") > 90 && u.get("part.note_high.p1") == 80, "dragging the low key past the high one gave %g to %g",
                      u.get("part.note_low.p1"), u.get("part.note_high.p1"));
                CHECK(keyLit(21) && keyLit(77) && !keyLit(84) && keyLit(120), "an inverted range lit keys 21 %d, 77 %d, 84 (in the gap) %d, 120 %d",
                      keyLit(21), keyLit(77), keyLit(84), keyLit(120));
            }
            u.set("part.vel_high.p1", 64);
            if (u.rect("pages/velocity_1", r)) u.drag(r.x + 7, r.y + r.h - 7, r.w - 14, 0);
            CHECK(u.get("part.vel_low.p1") > 100 && u.get("part.vel_high.p1") == 64, "dragging the velocity's low end past its high one gave %g to %g",
                  u.get("part.vel_low.p1"), u.get("part.vel_high.p1"));
            u.shot("parts_inverted");
            u.set("part.note_low.p1", 0);
            u.set("part.note_high.p1", 127);
            u.set("part.vel_low.p1", 1);
            u.set("part.vel_high.p1", 127);
            // Poly and Mono are radio buttons; the priorities show with Mono only
            u.click("pages/poly_1");
            CHECK(u.get("part.poly.p1") == 1 && !u.shows("pages/prio_top_1"), "Poly left the part at %g, its priorities showing", u.get("part.poly.p1"));
            u.click("pages/mono_1");
            CHECK(u.get("part.poly.p1") == 0 && u.shows("pages/prio_top_1"), "Mono did not make the part mono and show its priorities");
            u.click("pages/prio_top_1");
            CHECK(u.get("part.priority.p1") == 1, "Top set the priority to %g", u.get("part.priority.p1"));
            u.click("pages/poly_1");
            CHECK(u.get("part.poly.p1") == 1 && !u.shows("pages/prio_top_1"), "Poly did not bring the part back");
            // the lamp turns the part off, its voice bank off, and on again with the bank it had
            const double bank = u.get("part.bank.p1");
            u.click("pages/part_1_select");
            CHECK(u.until([&] { return u.get("part.bank.p1") == 0 && u.data("part.voice.p1") == "off"; }) && u.get("part.on.p1") == 0,
                  "the lamp left the part's bank at %g, the lamp at %g", u.get("part.bank.p1"), u.get("part.on.p1"));
            u.click("pages/part_1_select");
            CHECK(u.until([&] { return u.get("part.bank.p1") == bank && u.data("part.voice.p1") != "off"; }) && u.get("part.on.p1") == 1,
                  "the lamp brought the bank back as %g, not %g", u.get("part.bank.p1"), bank);
            // the voice opens the Browser's voices on it (B021, Sound FX): the category the browser had stays while the
            // voice is in it, and gives way to All when it is not
            for (const double cat : {18.0, 3.0}) {
                u.set("browse.category", cat);
                u.settle();
                u.click("pages/voice_1");
                CHECK(u.shows("pages/library") && u.ui().find("\"browse\":\"voice\"") != std::string::npos, "the voice did not open the Browser's voices");
                CHECK(u.until([&] { return u.get("browse.focus") == 0 && u.get("browse.bank") == 0 && u.get("browse.category") == (cat == 18 ? 18 : 0); }),
                      "from category %g the voice opened the browser on bank %g, category %g", cat, u.get("browse.bank"), u.get("browse.category"));
                u.click("tab_parts");
            }
            u.click("tab_browser");
            u.click("pages/library/tab_perf");   // back to the performances, where the browser's checks start
        }

        // ---- stars: a click on a row's star puts it on or takes it off, without loading the row; the star beside the search
        // box shows only the starred rows ----
        {
            Rect L, f;
            if (u.rect("pages/library/perfs", L) && u.rect("pages/library/starred", f)) {
                u.row("pages/library/banks", 0);
                u.row("pages/library/category_list", 0);
                u.settle();
                u.gui.wheel(L.x + 200, L.y + 100, 40, false);   // the top of the list
                u.run(2);
                const double program = u.get("perf.program");
                auto stars = [&](const char* want, const char* what) {
                    CHECK(u.until([&] { return u.data("live.star.perf") == want; }), "%s: the stars are \"%s\"", what, u.data("live.star.perf").c_str());
                };
                auto star = [&](int row) { u.clickAt(L.x + 6 + 774 + 10, L.y + row * 25 + 11); };
                star(1);
                stars("A002\t1\n", "a star clicked");
                star(3);
                stars("A002\t1\nA004\t1\n", "a second one");
                u.shot("library_stars");
                CHECK(u.until([&] { return u.data("live.message").empty(); }), "the last message stays: \"%s\"", u.data("live.message").c_str());   // it lies over the list's last rows
                u.clickAt(f.x + f.w / 2, f.y + f.h / 2);
                u.run(2);
                CHECK(u.get("browse.starred") == 1 && u.shownRows("pages/library/perfs") == 2, "the star beside the search box shows %d rows, not 2", u.shownRows("pages/library/perfs"));
                star(1);   // the second row shown is A004
                stars("A002\t1\n", "the second starred row's star");
                u.clickAt(f.x + f.w / 2, f.y + f.h / 2);
                u.run(2);
                CHECK(u.get("browse.starred") == 0 && u.shownRows("pages/library/perfs") == 17, "every row did not come back");
                u.rclickAt(L.x + 60, L.y + 25 + 11);
                u.choose("Star");
                stars("", "Star in the row's menu");
                CHECK(u.get("perf.program") == program, "a star loaded a preset");

                // Grid: the same rows as cells of 158 x 22 in five columns of 77, and a click on one still chooses it. A star takes a
                // press only where there is one, the tooltip has what the cell leaves out, and the count is of what is shown
                star(1);
                stars("A002\t1\n", "a star for the grid");
                u.click("pages/library/grid");
                u.run(2);
                const double was = u.get("browse.perf");
                u.clickAt(L.x + 161 + 148, L.y + 25 + 11);   // where a starred one has its star, on the second column's second
                CHECK(u.until([&] { return u.get("browse.perf") == 79; }), "the second cell of the grid's second column chose row %g, not 79", u.get("browse.perf"));
                auto key = [&](Key k, double to, const char* what) {
                    u.gui.keyDown(k, false, false);
                    u.run(2);
                    CHECK(u.get("browse.perf") == to, "%s in the grid went to row %g, not %g", what, u.get("browse.perf"), to);
                };
                key(KeyDown, 80, "Down");
                key(KeyRight, 157, "Right");
                key(KeyLeft, 80, "Left");
                key(KeyUp, 79, "Up");
                key(KeyLeft, 2, "Left");
                key(KeyLeft, 2, "Left in the first column");
                stars("A002\t1\n", "a press where a cell shows no star");
                u.gui.mouseMove(L.x + 60, L.y + 25 + 11, false);
                CHECK(u.gui.tipOf("pages/library/perfs").rfind("Vocal\n", 0) == 0 && u.gui.tipOf("pages/library/perfs").find("002\nMIDI: ") != std::string::npos, "the second cell's tooltip is \"%s\"",
                      u.gui.tipOf("pages/library/perfs").c_str());
                CHECK(u.until([&] { return u.data("live.browse.perf.count") == "384 performances"; }) && u.shows("pages/library/count_perf") && !u.shows("pages/library/head_name"), "over the grid it says \"%s\"",
                      u.data("live.browse.perf.count").c_str());
                u.st->setData("mark.drop", "\tcopy\t1\tA003,A009\t4");
                CHECK(u.until([&] { return u.data("live.mark.perf") == "A003\t4\nA009\t4\n"; }), "the colours are \"%s\"", u.data("live.mark.perf").c_str());
                u.run(2);
                u.shot("library_grid");
                u.st->setData("mark.drop", "\tcopy\t2\tA003,A009\t0");
                CHECK(u.until([&] { return u.data("live.mark.perf").empty(); }), "the colours stayed");
                u.set("browse.starred", 1);
                CHECK(u.until([&] { return u.data("live.browse.perf.count") == "1 performance"; }) && u.shownRows("pages/library/perfs") == 1, "with the starred ones it says \"%s\"", u.data("live.browse.perf.count").c_str());
                u.set("browse.starred", 0);
                u.st->setData("live.browse.filter", "vocoder");
                u.run(2);
                u.shot("library_grid_few");
                u.set("browse.grid", 0);   // a row to a line, to count them by
                CHECK(u.until([&] { return u.data("live.browse.perf.count") == std::to_string(u.shownRows("pages/library/perfs")) + " performances"; }), "a search says \"%s\" of %d rows",
                      u.data("live.browse.perf.count").c_str(), u.shownRows("pages/library/perfs"));
                u.st->setData("live.browse.filter", "");
                u.set("browse.grid", 1);
                u.settle();
                u.gui.wheel(L.x + 200, L.y + 100, 40, false);
                u.run(2);
                u.clickAt(L.x + 148, L.y + 25 + 11);
                stars("", "a press on a cell's star");
                u.click("pages/library/list");
                u.run(2);
                CHECK(u.get("browse.grid") == 0 && u.shows("pages/library/head_name"), "List left the grid");
                u.clickAt(L.x + 60, L.y + (int)(was - 1) * 25 + 11);
                CHECK(u.until([&] { return u.get("browse.perf") == was; }), "back in the list row %g did not load", was);
            }
        }

        // ---- All: every bank's presets, each with its bank; a bank picked again lists its own ----
        {
            u.click("pages/library/all_banks");
            CHECK(u.until([&] { return u.lines("live.browse.perf.list") == u.lines("perf.user.list") + 384; }), "All lists %d performances", u.lines("live.browse.perf.list"));
            CHECK(!u.lit("pages/library/banks", 0), "the factory bank is lit while every bank is listed");
            const Rect lit = [&] { Rect r; u.rect("pages/library/banks", r); return r; }();
            const auto pixel = [&](int x) { return u.gui.pixels()[(size_t)(lit.y + 4) * u.gui.width() + x]; };
            CHECK(pixel(lit.x + 2) == pixel(lit.x + lit.w - 20), "the factory bank's row is still drawn lit while every bank is listed");
            u.shot("library_all");
            u.row("pages/library/banks", 0);
            CHECK(u.until([&] { return u.is("browse.all", 0) && u.lines("live.browse.perf.list") == 384; }), "the factory bank lists %d performances", u.lines("live.browse.perf.list"));
        }

        // ---- linked envelopes: an edit to one goes to the other linked ones, the whole envelope, on its layer --
        {
            u.click("tab_parts");   // the Browser page has no operator column
            u.click("opcol/layer_v");
            u.click("opcol/page_all_envs");
            u.set("op.1.v.eg_l1.p1", 91), u.set("op.1.v.eg_t2.p1", 33);
            for (const char* o : {"2", "3"}) u.set(std::string("op.") + o + ".v.eg_l1.p1", 12), u.set(std::string("op.") + o + ".v.eg_t2.p1", 13);
            u.set("op.2.u.eg_l1.p1", 14), u.set("op.2.v.eg_bias.p1", 3), u.set("op.1.v.eg_bias.p1", 5);
            u.settle();
            u.click("pages/env_1_link");
            u.click("pages/env_2_link_icon");   // the icon is part of the button
            u.settle();
            u.shot("eg_linked");
            CHECK(u.get("gui.eg_link.1") == 1 && u.get("gui.eg_link.2") == 1, "the link buttons did not turn the links on");
            CHECK(u.get("op.2.v.eg_l1.p1") == 12, "turning a link on changed operator 2's envelope");
            u.set("op.1.v.eg_l1.p1", 77);
            CHECK(u.until([&] { return u.get("op.2.v.eg_l1.p1") == 77 && u.get("op.2.v.eg_t2.p1") == 33; }),
                  "linked, operator 2 did not take operator 1's envelope: L1 %g, T2 %g", u.get("op.2.v.eg_l1.p1"), u.get("op.2.v.eg_t2.p1"));
            CHECK(u.get("op.3.v.eg_l1.p1") == 12, "an unlinked operator took the envelope");
            CHECK(u.get("op.2.u.eg_l1.p1") == 14 && u.get("op.2.v.eg_bias.p1") == 3, "the link reached past the voiced envelope");
            u.set("op.2.v.eg_t2.p1", 44);
            CHECK(u.until([&] { return u.get("op.1.v.eg_t2.p1") == 44; }), "an edit to operator 2 did not reach operator 1");
            u.click("pages/env_1_link");
            u.click("pages/env_2_link");
            u.set("op.1.v.eg_l1.p1", 20);
            u.settle();
            CHECK(u.get("op.2.v.eg_l1.p1") == 77, "unlinked, operator 2 still followed operator 1");
        }

        // ---- copy and paste from the right-click menus: an operator, an envelope from V to N, a part --------
        {
            Rect r;
            auto menu = [&](const std::string& path) { if (u.rect(path, r)) u.rclickAt(r.x + r.w / 2, r.y + r.h / 2); };
            u.click("opcol/layer_v");
            u.set("op.1.v.coarse.p1", 5), u.set("op.1.v.eg_l1.p1", 40), u.set("op.2.v.coarse.p1", 1), u.set("op.2.v.eg_l1.p1", 99);
            u.settle();
            menu("opcol/op_1");
            u.menuIs({"Operator 1", "-", "Copy Operator", "Paste Operator"}, "operator 1's");
            u.choose("Copy Operator");
            u.settle();   // the worker takes one request a tick
            menu("opcol/op_2");
            u.choose("Paste Operator");
            CHECK(u.until([&] { return u.get("op.2.v.coarse.p1") == 5 && u.get("op.2.v.eg_l1.p1") == 40; }),
                  "Paste Operator left operator 2 at Coarse %g, L1 %g", u.get("op.2.v.coarse.p1"), u.get("op.2.v.eg_l1.p1"));
            u.click("opcol/op_1");
            menu("opcol/envelope");
            u.menuIs({"Operator 1 Envelope", "-", "Copy Envelope", "Paste Envelope"}, "the panel's envelope");
            u.choose("Copy Envelope");
            u.settle();
            u.click("opcol/layer_u");
            u.click("opcol/op_3");
            menu("opcol/envelope");
            u.choose("Paste Envelope");
            CHECK(u.until([&] { return u.get("op.3.u.eg_l1.p1") == 40; }), "an envelope pasted from V to N left L1 at %g", u.get("op.3.u.eg_l1.p1"));
            u.click("opcol/layer_v");
            u.click("opcol/op_1");
            const double ch = u.get("part.rcv_ch.p2");   // a part takes the voice and the settings, and keeps its channel
            u.set("part.volume.p1", 77);
            u.settle();
            menu("topbar/part_1");
            u.menuIs({"Part 1", "-", "Copy Part", "Paste Part"}, "part 1's");
            u.choose("Copy Part");
            u.settle();
            menu("topbar/part_2");
            u.choose("Paste Part");
            CHECK(u.until([&] { return u.data("part.voice.p2") == u.data("part.voice.p1") && u.get("part.volume.p2") == 77; }) && u.get("part.rcv_ch.p2") == ch,
                  "Paste Part gave part 2 \"%s\" at volume %g on channel %g, from \"%s\" on %g", u.data("part.voice.p2").c_str(), u.get("part.volume.p2"),
                  u.get("part.rcv_ch.p2"), u.data("part.voice.p1").c_str(), ch);

            // Shift+F10 or the menu key opens the focused control's menu, and a control with none has its box's: the
            // Operator page's boxes the operator's, its envelope box the envelope's, a Parts column its part's. The
            // menu takes the arrows and Enter. With nothing focused the keys are the host's.
            auto key = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            u.altKey('1');
            u.set("op.1.v.coarse.p1", 7), u.set("op.4.v.coarse.p1", 1);
            u.settle();
            u.click("pages/fine");
            CHECK(key(KeyF10, true), "Shift+F10 on Fine was left to the host");
            u.menuIs({"Operator 1", "-", "Copy Operator", "Paste Operator"}, "Shift+F10 on Fine");
            key(KeyDown);   // the heading takes no highlight: Down lands on Copy
            key(KeyEnter);
            CHECK(u.gui.menuLabels().empty(), "Enter on the highlighted item left the menu open");
            u.settle();
            u.altKey('4');
            CHECK(u.gui.focusPath() == "pages/fine" && key(KeyMenu), "the menu key on operator 4's Fine was left to the host");
            u.menuIs({"Operator 4", "-", "Copy Operator", "Paste Operator"}, "the menu key on operator 4's Fine");
            u.choose("Paste Operator");
            CHECK(u.until([&] { return u.get("op.4.v.coarse.p1") == 7; }), "Paste Operator from the keyboard left operator 4 at Coarse %g", u.get("op.4.v.coarse.p1"));
            u.click("pages/env_eg_t1");
            CHECK(key(KeyF10, true), "Shift+F10 on T1 was left to the host");
            u.menuIs({"Operator 4 Envelope", "-", "Copy Envelope", "Paste Envelope"}, "Shift+F10 in the envelope box");
            key(KeyEscape);
            u.click("tab_parts");
            u.click("pages/note_low_3");
            CHECK(key(KeyF10, true), "Shift+F10 on part 3's Note Low was left to the host");
            u.menuIs({"Part 3", "-", "Copy Part", "Paste Part"}, "Shift+F10 in part 3's column");
            key(KeyEscape);
            key(KeyEscape);
            CHECK(u.gui.focusPath().empty() && !key(KeyF10, true) && !key(KeyMenu), "Shift+F10 or the menu key with nothing focused was taken from the host");
            u.altKey('1');
        }

        // ---- the Fseq speed skips 0.5 to 9.9, where nothing plays: the steppers step across, a value there lands on its nearer end
        {
            u.click("tab_fseq");
            const double speed = u.get("fseq.speed");
            u.set("fseq.speed", 10);
            u.run();
            Rect r;
            if (u.rect("pages/speed", r)) u.clickAt(r.x + 3, r.y + r.h / 2);
            const std::string t = u.st->text((size_t)u.at("fseq.speed"), u.get("fseq.speed"));
            CHECK(u.get("fseq.speed") == 0.4 && t == "MIDI 4/1", "the speed's down stepper from 10.0 gave %g (\"%s\")", u.get("fseq.speed"), t.c_str());
            if (u.rect("pages/speed", r)) u.clickAt(r.x + r.w - 3, r.y + r.h / 2);
            CHECK(u.get("fseq.speed") == 10, "the speed's up stepper from MIDI 4/1 gave %g", u.get("fseq.speed"));
            u.set("fseq.speed", 5);
            CHECK(u.get("fseq.speed") == 0.4, "a speed of 5.0 became %g, not MIDI 4/1", u.get("fseq.speed"));
            u.set("fseq.speed", 6);
            CHECK(u.get("fseq.speed") == 10, "a speed of 6.0 became %g, not 10.0", u.get("fseq.speed"));
            u.set("fseq.speed", speed);
            u.click("tab_browser");
        }

        // ---- the close prompt, with the performance edited -------------------------------------------
        CHECK(!u.gui.closeRequested() && u.gui.modal() == "dialog_quit", "closing an edited performance did not ask (modal \"%s\")", u.gui.modal().c_str());
        if (u.gui.modal() == "dialog_quit") u.menuIs({}, "no menu over the modal");
        // The veil: a click on the top bar behind the modal does nothing.
        {
            Rect r;
            const double hide = u.get("gui.hide_editor");
            if (u.rect("topbar/show_editor", r)) u.clickAt(r.x + r.w / 2, r.y + r.h / 2);
            CHECK(u.get("gui.hide_editor") == hide && u.gui.modal() == "dialog_quit", "a click went through the modal's veil");
        }
        u.click(M + "cancel");
        CHECK(u.gui.modal().empty(), "Cancel did not close the close prompt");
        CHECK(!u.gui.closeRequested(), "closing asked only once");
        u.gui.keyDown(KeyEscape, false, false);
        u.run(2);
        CHECK(u.gui.modal().empty(), "Escape did not close the close prompt");
        u.gui.closeRequested();
        u.click(M + "close_x");
        CHECK(u.gui.modal().empty(), "the close X did not close the close prompt");
        u.gui.closeRequested();
        CHECK(u.openSave([&] { u.click(M + "save"); }) && u.data("save.name") == "Zap !", "Save... did not open the Save modal on the name (\"%s\", \"%s\")",
              u.gui.modal().c_str(), u.data("save.name").c_str());   // Save... goes on to Save Current Preset
        u.click(M + "cancel");

        // ---- Save Current Preset into a new bank, typed into the modal -------------------------------
        u.click("tab_browser");
        CHECK(u.openSave([&] { u.click("topbar/save_menu"); u.choose("Save Current Preset..."); }) && u.data("save.name") == "Zap !",
              "Save Current Preset did not open the Save modal (\"%s\")", u.data("save.name").c_str());
        u.row(M + "banks", 0);
        CHECK(u.get("save.bank") == 0 && u.shows(M + "bank_name"), "<New Bank> did not ask for the new bank's name");
        // The shortcuts are inert while a modal is up, and while a text field has the keyboard: the dialog
        // takes every key, space included, so Alt+F types nothing and moves no page behind it.
        CHECK(u.altKey('F'), "a modal let Alt+F through to the host");
        CHECK(u.ui().find("\"view\":\"page_filter\"") == std::string::npos, "Alt+F changed the page behind a modal");
        const std::string was = u.data("save.name");
        u.click(M + "name");
        CHECK(u.altKey('F'), "a text field being edited let Alt+F through to the host");
        CHECK(u.ui().find("\"view\":\"page_filter\"") == std::string::npos, "Alt+F changed the page while a text field was being edited");
        u.gui.keyDown(KeyTab, false, false);   // commits, so what the chord did or did not type shows up (Enter would save too)
        u.run(2);
        CHECK(u.data("save.name") == was, "Alt+F typed into the field being edited: \"%s\"", u.data("save.name").c_str());
        // Escape abandons the edit, and is the editor's: a host that closes the plug-in's window on Escape
        // must not also see this one. The next Escape, with no edit to cancel, is the one that reaches it.
        u.click(M + "name");
        u.gui.keyDown(KeyNone, false, false, false, 'X');
        u.gui.keyChar('X');
        CHECK(u.gui.keyDown(KeyEscape, false, false), "Escape in a text field being edited was left to the host");
        u.run(2);
        CHECK(u.data("save.name") == was, "Escape did not abandon the edit: \"%s\"", u.data("save.name").c_str());
        u.click(M + "name");
        u.fill("Zap Edit");
        u.click(M + "bank_name");
        u.fill("GUI Bank");
        CHECK(u.data("save.name") == "Zap Edit" && u.data("save.bank_name") == "GUI Bank", "typing gave \"%s\" and \"%s\"", u.data("save.name").c_str(),
              u.data("save.bank_name").c_str());
        u.click(M + "save");
        CHECK(u.gui.modal().empty(), "Save did not close the modal");
        CHECK(u.until([&] { return u.lineOf("bank.list", "GUI Bank") > 0 && u.data("perf.user.name") == "Zap Edit" && u.get("gui.edited") == 0; }),
              "the save made no \"GUI Bank\" (%s)", u.data("live.message").c_str());
        CHECK(u.gui.closeRequested(), "closing asked though the performance is saved");

        // The browser shows the new bank, the saved row lit; clicking off it and back keeps its rows.
        const int bankRow = u.lineOf("bank.list", "GUI Bank");
        CHECK(u.until([&] { return u.get("browse.bank") == bankRow && u.lines("live.browse.perf.list") == 1 && u.get("browse.perf") == 1; }),
              "the browser is on bank %g, %d rows, row %g lit", u.get("browse.bank"), u.lines("live.browse.perf.list"), u.get("browse.perf"));
        u.row("pages/library/category_list", 5);   // Guitar: a filter left from elsewhere
        u.row("pages/library/banks", 0);
        u.settle();
        u.row("pages/library/banks", bankRow);
        CHECK(u.until([&] { return u.get("browse.category") == 0 && u.lines("live.browse.perf.list") == 1; }), "back on the bank: category %g, %d rows",
              u.get("browse.category"), u.lines("live.browse.perf.list"));
        // A selected row keeps the keys that act on a selection and no others: Space and the letters are still
        // the host's transport and computer keyboard, and the chords still work.
        CHECK(u.gui.wantsKeys(), "a selected browser row did not take the keyboard");
        CHECK(!u.chord(' ', false, false), "a selected browser row took Space from the host");
        CHECK(!u.chord('A', false, false), "a selected browser row took A from the host's computer keyboard");
        CHECK(u.gui.keyDown(KeyDown, false, false), "a selected browser row left Down to the host");
        CHECK(u.gui.keyDown(KeyEscape, false, false) && !u.gui.wantsKeys(), "Escape did not let go of the selected browser row");
        u.row("pages/library/banks", bankRow);
        CHECK(u.altKey('B') && u.shows("pages/library"), "Alt+B did nothing while a browser row was selected");

        // ---- a list of 10,000 rows scrolls as one of ten does: Hollow reads its rows once, not at every wheel notch
        // and paint. The Banks column's rows are the text data bank.list, given 10,000 for a moment. ----
        {
            Rect L{};
            CHECK(u.rect("pages/library/banks", L), "the Banks column is not on the page");
            const std::string banks = u.data("bank.list");
            std::string many;
            for (int k = 1; k <= 10000; ++k) many += "Bank " + std::to_string(k) + "\n";
            u.st->setData("bank.list", many);
            u.gui.wheel(L.x + 80, L.y + 100, 1e6, false);   // the top
            u.gui.pixels();
            const int built = u.gui.listBuilds("bank.list");
            double ms = 0, quickest = 1e9;
            for (int k = 0; k < 40; ++k) {
                const auto t0 = std::chrono::steady_clock::now();
                u.gui.wheel(L.x + 80, L.y + 100, -1, false);
                u.gui.pixels();
                const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                ms += took;
                quickest = std::min(quickest, took);
            }
            std::printf("check_gui: 40 wheel notches over 10,000 rows: %.1f ms, the rows read %d times\n", ms, u.gui.listBuilds("bank.list") - built);
            CHECK(u.gui.listBuilds("bank.list") == built, "40 wheel notches read the list's 10,000 rows %d times", u.gui.listBuilds("bank.list") - built);
#ifdef NDEBUG
            CHECK(quickest < 1500 / 40, "the quickest wheel notch over 10,000 rows took %.0f ms", quickest);   // a busy computer holds the others up
#endif
            // rows that change are read again, and then not at the next paint
            const int before = u.gui.listBuilds("bank.list");
            u.st->setData("bank.list", banks);
            u.gui.wheel(L.x + 80, L.y + 100, 1e6, false);
            u.settle();
            u.gui.pixels();
            const int after = u.gui.listBuilds("bank.list");
            u.gui.pixels();
            CHECK(after > before && u.gui.listBuilds("bank.list") == after, "the Banks column's own rows, put back, were read %d times and %d at a paint after",
                  after - before, u.gui.listBuilds("bank.list") - after);
        }

        // ---- a factory preset's right-click menu: read only, its details copy -------------------------
        u.row("pages/library/banks", 0);
        u.settle();
        u.row("pages/library/perfs", 1, true);   // A002 Shaman
        CHECK(u.lit("pages/library/perfs", 1) && !u.lit("pages/library/perfs", 0), "the right-clicked row is not the lit one");
        u.presetMenuIs("Performance: Shaman", "a factory preset's");
        u.choose("Delete");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_delete" && u.get("item.readonly") == 1; }) && !u.shows(M + "delete"),
              "a factory preset's Delete offered to delete it");
        u.click(M + "cancel");
        u.row("pages/library/perfs", 1, true);
        u.choose("Preset Details");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_preset_details" && u.data("item.name") == "Shaman"; }) && !u.shows(M + "ok"),
              "a factory preset's details opened writable (\"%s\")", u.data("item.name").c_str());
        u.click(M + "copy");
        CHECK(u.until([&] { return u.data("live.message").rfind("Copied", 0) == 0; }), "Copy Details said \"%s\"", u.data("live.message").c_str());
        u.click(M + "cancel");
        CHECK(u.gui.modal().empty(), "Cancel did not close Preset Details");
        u.row("pages/library/perfs", 2);   // a left-click after all that still loads, and lights its row alone
        CHECK(u.until([&] { return u.data("perf.name") == "Nightmare"; }), "a left-click after the right-click menus loaded \"%s\"", u.data("perf.name").c_str());
        CHECK(u.lit("pages/library/perfs", 2) && !u.lit("pages/library/perfs", 1), "after the right-click menus the lit row is not the loaded one");

        // Several picked: the menu is for them all, so it has no Rename
        u.st->setData("live.browse.perf.picked", "A002\nA003\n");
        u.row("pages/library/perfs", 1, true);
        {
            const auto labels = u.gui.menuLabels();
            CHECK(!labels.empty() && labels[0] == "2 performances" && std::find(labels.begin(), labels.end(), "Rename") == labels.end() &&
                      std::find(labels.begin(), labels.end(), "Preset Details") != labels.end(), "two presets' menu opens with \"%s\"", labels.empty() ? "" : labels[0].c_str());
        }
        u.gui.keyDown(KeyEscape, false, false);
        u.st->setData("live.browse.perf.picked", "");

        // Presets dragged onto a colour take it, and a click on the colour lists them alone
        {
            Rect list, strip;
            if (u.rect("pages/library/perfs", list) && u.rect("pages/library/colours", strip)) {
                auto cell = [&](int n) { return strip.x + n * 51 + 25; };
                u.drag(list.x + 60, list.y + 2 * 25 + 11, cell(4) - list.x - 60, strip.y + 11 - list.y - 2 * 25 - 11);
                CHECK(u.until([&] { return u.data("live.mark.perf") == "A003\t4\n"; }), "a drag onto green marked \"%s\"", u.data("live.mark.perf").c_str());
                u.clickAt(cell(4), strip.y + 11);
                CHECK(u.until([&] { return u.lines("live.browse.perf.list") == 1; }), "a click on green lists %d performances", u.lines("live.browse.perf.list"));
                u.settle();
                CHECK((u.gui.pixels()[(size_t)(strip.y + 1) * u.gui.width() + cell(4)] & 0xffffff) == 0x82ca9c, "the chosen colour is not lit");
                u.shot("library_colours");
                u.drag(list.x + 60, list.y + 11, cell(0) - list.x - 60, strip.y + 11 - list.y - 11);
                CHECK(u.until([&] { return u.data("live.mark.perf").empty(); }), "a drag onto All left \"%s\"", u.data("live.mark.perf").c_str());
                u.clickAt(cell(0), strip.y + 11);
                CHECK(u.until([&] { return u.lines("live.browse.perf.list") == 384; }), "All lists %d performances", u.lines("live.browse.perf.list"));
            }
        }

        // ---- the filter box in the browser's header: the rows that hold its text, the clicks and the lit row kept ----
        {
            const std::string L = "pages/library/", list = L + "perfs", box = L + "filter", kFilter = "live.browse.filter";
            std::vector<std::vector<std::string>> all;   // the factory performances' rows, to say what the box should leave
            std::istringstream in(u.data("live.browse.perf.list"));
            for (std::string row; std::getline(in, row);) {
                all.emplace_back();
                std::istringstream cells(row);
                for (std::string cell; std::getline(cells, cell, '\t');) all.back().push_back(cell);
            }
            auto low = [](std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; };
            auto has = [&](const std::vector<std::string>& row, const std::string& needle) {
                for (auto& cell : row)
                    if (low(cell).find(low(needle)) != std::string::npos) return true;
                return false;
            };
            auto expect = [&](const std::string& needle, const std::string& name, int& count, int& place) {   // rows kept, and where the one named stands among them
                count = 0;
                place = -1;
                for (auto& row : all)
                    if (has(row, needle)) {
                        if (row[1] == name) place = count;
                        ++count;
                    }
            };
            auto filter = [&](const std::string& text) {   // click into the box and type, no Enter
                u.click(box);
                u.typeKeys(text, kFilter.c_str());
                u.run(3);
            };
            Rect fr;
            CHECK(all.size() == 384, "the factory bank lists %d performances", (int)all.size());
            if (u.rect(box, fr)) {
                int count = 0, place = 0;
                CHECK(u.shownRows(list) == 17, "the browser shows %d rows with nothing typed", u.shownRows(list));
                // Clear Filters is there while something narrows the list, and lets all of it go
                CHECK(u.until([&] { return u.get("browse.filtered") == 0; }), "the list counts as narrowed with nothing to clear");   // the worker writes it after the list
                CHECK(!u.shows(L + "clear"), "Clear Filters shows with nothing to clear");
                u.click(L + "starred");
                filter("xyzzy");
                CHECK(u.until([&] { return u.get("browse.filtered") == 1; }), "a search and the star filter nothing");
                u.settle();
                u.shot("library_empty");
                u.click(L + "clear");
                CHECK(u.until([&] { return u.data(kFilter).empty() && u.get("browse.starred") == 0 && u.get("browse.filtered") == 0; }) && u.shownRows(list) == 17,
                      "Clear Filters left \"%s\", the star %g and %d rows", u.data(kFilter).c_str(), u.get("browse.starred"), u.shownRows(list));
                // Nightmare is the one loaded and lit: a filter that leaves it out lights nothing, and the row left loads what it names
                filter("shaman");
                expect("shaman", "Shaman", count, place);
                CHECK(count == 1 && place == 0 && u.shownRows(list) == 1, "\"shaman\" shows %d rows, %d expected", u.shownRows(list), count);
                CHECK(!u.lit(list, 0), "the row left by the filter is lit though Nightmare is the one loaded");
                u.row(list, 0);
                CHECK(u.until([&] { return u.data("perf.name") == "Shaman"; }), "the only row left loaded \"%s\", not Shaman", u.data("perf.name").c_str());
                CHECK(u.lit(list, 0) && u.shownRows(list) == 1, "Shaman is not lit in the filtered list");
                // in any case, in any column, and the loaded row stays lit wherever the filter puts it
                for (const char* text : {"VOCAL", "b028", "zap", "xyzzy"}) {
                    filter(text);
                    expect(text, "Shaman", count, place);
                    CHECK(u.shownRows(list) == std::min(count, 17), "\"%s\" shows %d rows, %d expected", text, u.shownRows(list), count);
                    if (place >= 0 && place < 17) CHECK(u.lit(list, place), "\"%s\" does not light Shaman, row %d", text, place);
                    else CHECK(!u.lit(list, 0) && !u.lit(list, 1), "\"%s\" lights a row though Shaman is not among them", text);
                    if (std::string(text) == "VOCAL") u.shot("library_filter");
                }
                u.row(list, 0);   // no row where the filter left none
                u.settle();
                CHECK(u.data("perf.name") == "Shaman", "a click where the filter left no row loaded \"%s\"", u.data("perf.name").c_str());
                // Backspace stores as well, and Escape ends the entry with the text kept
                u.click(box);
                u.typeKeys("zapx", kFilter.c_str());
                u.gui.keyDown(KeyBackspace, false, false);
                CHECK(u.data(kFilter) == "zap", "Backspace left \"%s\" in the filter", u.data(kFilter).c_str());
                u.gui.keyDown(KeyEscape, false, false);
                u.run(2);
                CHECK(u.data(kFilter) == "zap" && !u.gui.wantsKeys(), "Escape left \"%s\" in the filter, keys wanted %d", u.data(kFilter).c_str(), u.gui.wantsKeys());
                // the cross at the box's right end empties it and leaves the box open for typing; the lit row is still Shaman's
                u.clickAt(fr.x + fr.w - fr.h / 2, fr.y + fr.h / 2);
                CHECK(u.data(kFilter).empty() && u.shownRows(list) == 17 && u.gui.wantsKeys(), "the cross left \"%s\", %d rows, keys wanted %d", u.data(kFilter).c_str(),
                      u.shownRows(list), u.gui.wantsKeys());
                CHECK(u.lit(list, 1) && !u.lit(list, 2), "after the cross the lit row is not Shaman's");
                u.typeKeys("nightmare", kFilter.c_str());
                u.run(3);
                expect("nightmare", "Nightmare", count, place);
                CHECK(count == 1 && u.shownRows(list) == 1 && !u.lit(list, 0), "\"nightmare\" shows %d rows, %d expected", u.shownRows(list), count);
                // another bank opens with the box empty
                u.row(L + "banks", bankRow);
                CHECK(u.until([&] { return u.get("browse.bank") == bankRow && u.data(kFilter).empty(); }), "the bank opened with \"%s\" in the filter", u.data(kFilter).c_str());

                // a user bank's rows are the processor's text, and a right-click names its row by the place it has without the filter
                u.settle();
                const std::string rows = "U1\tAlpha One\tPiano\tA001\t1\nU2\tBravo Two\tBass\tA002\t2\nU3\tCharlie\tBass\tA003\t3\nU4\tDelta Four\tOrgan\tA004\t4\n";
                u.st->setData("live.browse.perf.list", rows);
                u.run(3);
                const std::string bank = L + "perfs";
                CHECK(u.shownRows(bank) == 4, "the bank's list shows %d rows, not the 4 given", u.shownRows(bank));
                filter("bass");
                CHECK(u.until([&] { return u.data("live.browse.perf.list") != rows; }), "the library did not answer the search for \"bass\"");
                u.settle();
                u.st->setData("live.browse.perf.list", rows);   // its answer wrote the bank's own rows back
                u.run(3);
                CHECK(u.shownRows(bank) == 2, "\"bass\" shows %d of the bank's rows, not 2", u.shownRows(bank));
                u.row(bank, 1, true);
                CHECK(u.data("item.context").rfind("2\tU3\t3\tCharlie", 0) == 0, "the right-click on the second row left shown named \"%s\"", u.data("item.context").c_str());
                u.presetMenuIs("Performance: Charlie", "a filtered user preset's");
                u.gui.keyDown(KeyEscape, false, false);
                u.run(2);
                filter("bass");   // leaving the bank for another empties the box again, and coming back lists the processor's own rows
                u.row(L + "banks", 0);
                CHECK(u.until([&] { return u.data(kFilter).empty() && u.get("browse.bank") == 0; }), "the factory bank opened with \"%s\" in the filter", u.data(kFilter).c_str());
                u.row(L + "banks", bankRow);
                CHECK(u.until([&] { return u.get("browse.bank") == bankRow && u.lines("live.browse.perf.list") == 1; }), "back on the bank: %d rows", u.lines("live.browse.perf.list"));
            }
        }

        {   // a preset dragged onto a bank
            Rect from{}, to{};
            if (u.rect("pages/library/perfs", from) && u.rect("pages/library/banks", to))
                u.drag(from.x + 80, from.y + 11, to.x + 40 - from.x - 80, to.y + u.bankShown(bankRow) * 25 - from.y);
            CHECK(u.until([&] { return u.lines("live.browse.perf.list") == 2; }), "a preset dragged onto its bank left %d there (%s)", u.lines("live.browse.perf.list"),
                  u.data("live.message").c_str());
            u.row("pages/library/perfs", 1, true);
            u.choose("Delete");
            u.settle();
            u.click(M + "delete");
            CHECK(u.until([&] { return u.lines("live.browse.perf.list") == 1; }), "the copy was not deleted");
        }

        // ---- a user preset's right-click menu: Rename, Preset Details, Paste Details, Delete -----------
        u.row("pages/library/banks", bankRow);
        u.settle();
        u.row("pages/library/perfs", 0, true);
        u.presetMenuIs("Performance: Zap Edit", "a user preset's");
        u.choose("Rename");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_rename" && u.data("item.new_name") == "Zap Edit"; }), "Rename opened on \"%s\"", u.data("item.new_name").c_str());
        u.settle();
        u.click(M + "name");
        u.fill("Zap Two");
        u.click(M + "rename");
        CHECK(u.until([&] { return u.data("live.browse.perf.list").find("\tZap Two\t") != std::string::npos; }), "Rename did not rename (%s)", u.data("live.message").c_str());
        u.row("pages/library/perfs", 0, true);
        u.choose("Paste Details");
        CHECK(u.until([&] { return u.data("live.browse.perf.list").find("Zap Two\tVocal") != std::string::npos && u.get("item.category") == 19; }),
              "Paste Details did not paste Shaman's Vocal");
        u.settle();
        u.row("pages/library/perfs", 0, true);
        u.choose("Preset Details");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_preset_details" && u.data("item.name") == "Zap Two"; }) && u.shows(M + "ok"), "a user preset's details are not writable");
        u.settle();
        u.click(M + "category");
        u.choose("Bass");
        u.click(M + "author");
        u.fill("Ann");
        u.click(M + "tags");
        u.fill("warm, wide");
        u.shot("dialog_preset_details");
        u.click(M + "ok");
        CHECK(u.until([&] { return u.data("live.browse.perf.list").find("Zap Two\tBass") != std::string::npos; }), "Preset Details did not set Bass");
        u.settle();
        u.row("pages/library/perfs", 0, true);
        u.choose("Preset Details");
        CHECK(u.until([&] { return u.data("item.author") == "Ann" && u.data("item.file_tags") == "warm, wide"; }), "Preset Details opened again with the author \"%s\", tags \"%s\"",
              u.data("item.author").c_str(), u.data("item.file_tags").c_str());
        u.click(M + "cancel");
        u.row("pages/library/perfs", 0);   // loads it (the rename moved nothing, but it is its own row now)
        u.settle();
        u.row("pages/library/perfs", 0, true);
        u.choose("Delete");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_delete" && u.data("item.what") == "performance \"Zap Two\""; }) && u.shows(M + "delete"),
              "Delete asked about \"%s\"", u.data("item.what").c_str());
        u.click(M + "delete");
        CHECK(u.until([&] { return there(tmp / "Library" / "Deleted" / "Zap Edit.synp"); }) && u.lineOf("bank.list", "GUI Bank") > 0, "deleting the folder's only preset did not leave it empty");

        // ---- a bank's right-click menu: Rename, Delete; and the same from the keyboard, with Enter in each dialog
        auto press = [&](Key k) {
            const bool used = u.gui.keyDown(k, false, false);
            u.run(2);
            return used;
        };
        u.openSave([&] { u.click("topbar/save_menu"); u.choose("Save Current Preset..."); });
        CHECK(u.data("save.bank_name") == "My Presets", "the new bank offered is \"%s\"", u.data("save.bank_name").c_str());
        u.row(M + "banks", 0);
        CHECK(press(KeyEnter), "Enter in the Save dialog was left to the host");   // Save, into the offered new bank, "My Presets"
        CHECK(u.until([&] { return u.lineOf("bank.list", "My Presets") > 0; }), "Enter in the Save dialog did not make \"My Presets\"");
        u.row("pages/library/banks", 0, true);
        u.menuIs({"Bank: Yamaha FS1R", "-", "Rename", "Delete"}, "the factory bank's");
        u.choose("Delete");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_bank_delete" && u.get("bank.readonly") == 1; }) && !u.shows(M + "delete"), "the factory bank offered deleting");
        u.click(M + "cancel");
        // A .syx bank has one more
        {
            u.st->setData("sysex.export", (tmp / "Library" / "Old.syx").u8string());
            CHECK(u.until([&] { return u.lineOf("bank.list", "Old") > 0; }), "a .syx in the library folder is not a bank");
            u.row("pages/library/banks", u.lineOf("bank.list", "Old"), true);
            u.menuIs({"Bank: Old", "-", "Rename", "Make SysEx Editable", "Delete"}, "a .syx bank's");
            u.gui.keyDown(KeyEscape, false, false);
            // and its presets are read only: the dialogs say why, and offer to make it editable
            u.row("pages/library/banks", u.lineOf("bank.list", "Old"));
            u.settle();
            const std::pair<const char*, const char*> asks[] = {{"Rename", "dialog_rename"}, {"Delete", "dialog_delete"}, {"Preset Details", "dialog_preset_details"}};
            for (auto& [choice, dialog] : asks) {
                u.row("pages/library/perfs", 0, true);
                u.choose(choice);
                CHECK(u.until([&] { return u.gui.modal() == dialog && u.get("item.readonly") == 2 && u.data("item.why").rfind("The Old bank is read only. Make Editable", 0) == 0; }) &&
                          u.shows(M + "read_only") && u.shows(M + "editable"), "%s on a .syx bank's preset does not say why not (\"%s\")", choice, u.data("item.why").c_str());
                u.settle();
                u.shot((std::string("syx_") + dialog).c_str());
                u.click(M + "cancel");
            }
            // Make Editable in one of them: the bank is a folder, and the dialog goes on about the preset there
            u.row("pages/library/perfs", 0, true);
            u.choose("Rename");
            CHECK(u.until([&] { return u.gui.modal() == "dialog_rename" && u.get("item.readonly") == 2; }), "Rename did not open");
            u.settle();
            u.click(M + "editable");
            CHECK(u.until([&] { return u.get("item.readonly") == 0 && there(tmp / "Library" / "Old"); }) && u.gui.modal() == "dialog_rename" && u.shows(M + "rename") && !u.shows(M + "editable"),
                  "Make Editable said \"%s\"", u.data("live.message").c_str());
            CHECK(!there(tmp / "Library" / "Old.syx") && u.get("browse.bank") == u.lineOf("bank.list", "Old"), "the .syx is still there, or its folder is not the bank browsed");
            u.settle();
            u.click(M + "name");
            u.fill("Now Mine");
            u.click(M + "rename");
            CHECK(u.until([&] { return u.data("live.browse.perf.list").find("\tNow Mine\t") != std::string::npos; }), "Rename after Make Editable said \"%s\"", u.data("live.message").c_str());
            fs::remove_all(tmp / "Library" / "Old", ec);
            CHECK(u.until([&] { return u.lineOf("bank.list", "Old") == 0; }), "the folder is still a bank");
        }
        // The focused list's ring lies under what is on a higher layer: the status box over the Banks column's foot
        // covers the ring's right edge, which shows above the box
        {
            Rect B{}, S{};
            u.row("pages/library/banks", u.lineOf("bank.list", "My Presets"));
            u.settle();
            CHECK(u.until([&] { return u.data("live.message").empty(); }), "the last message stays: \"%s\"", u.data("live.message").c_str());   // its end would take the next one along
            u.st->setData("live.message", "Imported 12 files into My Presets: a message as wide as the Banks column and more");
            u.run(2);
            const auto at = [&](int x, int y) { return u.gui.pixels()[(size_t)y * u.gui.width() + x]; };
            CHECK(u.rect("pages/library/banks", B) && u.rect("pages/library/message", S), "the Banks column or the status box is not on the page");
            if (B.w > 0 && S.w > 0) {
                const int x = B.x + B.w - 1, under = S.y + S.h / 2, above = B.y + B.h / 3;
                CHECK(u.gui.focusPath() == "pages/library/banks", "the Banks column is not focused (%s)", u.gui.focusPath().c_str());
                const uint32_t ringUnder = at(x, under), ringAbove = at(x, above);
                u.shot("focus_under_status");
                press(KeyEscape);   // the focus let go
                CHECK(u.gui.focusPath().empty(), "Escape left the focus on %s", u.gui.focusPath().c_str());
                CHECK(ringAbove != at(x, above), "the Banks column's ring does not show above the status box (%08x)", ringAbove);
                CHECK(ringUnder == at(x, under), "the Banks column's ring shows over the status box (%08x, %08x without it)", ringUnder, at(x, under));
            }
            u.st->setData("live.message", "");
        }
        // F2 on the selected row opens Rename with the name focused; the first key replaces it, Enter renames
        u.row("pages/library/banks", u.lineOf("bank.list", "My Presets"));
        u.settle();
        CHECK(press(KeyF2) && u.until([&] { return u.gui.modal() == "dialog_bank_rename" && u.data("bank.name") == "My Presets" && u.data("bank.new_name") == "My Presets"; }),
              "F2 on the bank's row opened \"%s\" on \"%s\"", u.gui.modal().c_str(), u.data("bank.name").c_str());
        u.settle();
        CHECK(u.gui.focusPath() == M + "name" && !u.gui.typing(), "Rename Bank opened with the focus on \"%s\"", u.gui.focusPath().c_str());
        u.typeKeys("Renamed Bank");
        press(KeyEnter);
        CHECK(u.until([&] { return u.lineOf("bank.list", "Renamed Bank") > 0 && u.lineOf("bank.list", "My Presets") == 0; }), "Enter in Rename Bank did not rename");
        // Delete on the selected row asks, and Enter deletes
        u.row("pages/library/banks", u.lineOf("bank.list", "Renamed Bank"));
        u.settle();
        CHECK(press(KeyDelete) && u.until([&] { return u.gui.modal() == "dialog_bank_delete" && u.data("bank.name") == "Renamed Bank"; }),
              "Delete on the bank's row asked about \"%s\"", u.data("bank.name").c_str());
        press(KeyEnter);
        CHECK(u.until([&] { return u.lineOf("bank.list", "Renamed Bank") == 0; }) && there(tmp / "Library" / "Deleted" / "Renamed Bank"),
              "Delete Bank did not move the bank to Deleted");

        // A bank that is a folder has Details and can be exported
        {
            const fs::path folder = tmp / "Library" / "Shared";
            fs::create_directories(folder, ec);
            u.st->setData("fsvr.export", (folder / "One.synp").u8string());
            CHECK(u.until([&] { return u.lineOf("bank.list", "Shared") > 0; }), "the folder is no bank");
            u.settle();
            u.row("pages/library/banks", u.lineOf("bank.list", "Shared"), true);
            u.menuIs({"Bank: Shared", "-", "Bank Details...", "Export Bank as Sound Pack...", "Rename", "Delete"}, "a folder's");
            u.choose("Bank Details...");
            CHECK(u.until([&] { return u.gui.modal() == "dialog_bank_details" && u.data("bank.title") == "Shared"; }), "Bank Details opened on \"%s\"", u.data("bank.title").c_str());
            u.settle();
            u.typeKeys("Sounds to share");
            u.shot("dialog_bank_details");
            u.click(M + "ok");
            CHECK(u.until([&] { return there(folder / "pack.json") && u.data("bank.title") == "Sounds to share"; }), "OK wrote no pack.json with the title \"%s\"", u.data("bank.title").c_str());
            CHECK(u.until([&] { return fs::remove_all(folder, ec), u.lineOf("bank.list", "Shared") == 0; }), "the folder is still a bank");
        }

        // An .fs1, as other editors save a performance (its bulk and its four voices'), dropped on the window
        // imports as a bank of its own and plays; one put in the library folder is a bank too. Several dropped
        // at once share a bank, each performance with its own voices, though a loose voice came between them.
        {
            const fs::path unit = tmp / "unit.syx", fs1 = tmp / "Dropped.fs1", second = tmp / "Second.fs1", loose = tmp / "Loose.syx", wav = tmp / "Dropped.wav";
            u.st->setData("sysex.export", unit.u8string());
            CHECK(u.until([&] { return there(unit) && fs::file_size(unit, ec) > 0 && !ec; }), "Export SysEx wrote nothing");
            u.settle();
            std::ifstream in(unit, std::ios::binary);
            const std::vector<uint8_t> dump((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            auto named = [](std::vector<uint8_t> m, const std::string& name) {   // a bulk's name, its checksum redone
                std::copy(name.begin(), name.end(), m.begin() + 9);
                int sum = 0;
                for (size_t k = 4; k + 2 < m.size(); ++k) sum += m[k];
                m[m.size() - 2] = (uint8_t)(-sum & 0x7F);
                return m;
            };
            // The dump's performance and part voices, the performance and part 1's voice renamed so that what loads shows; names padded to their length (12, 10).
            int bulks = 0;
            auto fs1Of = [&](const std::string& perf, const std::string& voice, std::vector<uint8_t>* first = nullptr) {
                std::vector<uint8_t> out;
                bulks = 0;
                for (size_t i = 0; i < dump.size();) {
                    const size_t j = std::find(dump.begin() + (long)i, dump.end(), (uint8_t)0xF7) - dump.begin();
                    if (j >= dump.size()) break;
                    const uint8_t ah = j - i > 9 ? dump[i + 6] : 0;
                    if (dump[i + 3] == 0x5E && (ah == 0x10 || (ah >= 0x40 && ah <= 0x43))) {
                        std::vector<uint8_t> m(dump.begin() + (long)i, dump.begin() + (long)j + 1);
                        if (ah == 0x10) m = named(m, perf);
                        if (ah == 0x40) m = named(m, voice);
                        if (ah == 0x40 && first) *first = m;
                        out.insert(out.end(), m.begin(), m.end());
                        ++bulks;
                    }
                    i = j + 1;
                }
                return out;
            };
            auto put = [](const fs::path& f, const std::vector<uint8_t>& b) { std::ofstream(f, std::ios::binary).write((const char*)b.data(), (std::streamsize)b.size()); };
            std::vector<uint8_t> looseVoice;
            put(fs1, fs1Of("Dropped Perf", "DROPVOX   "));
            CHECK(bulks == 5, "the unit's dump has %d performance and part voice bulks, not 5", bulks);
            put(second, fs1Of("Second Perf ", "SECONDVOX "));
            fs1Of("Unused Perf ", "LOOSEVOX  ", &looseVoice);
            put(loose, looseVoice);   // one voice for part 1, after no performance of its own
            CHECK(u.gui.dropAccepts(fs1.u8string()) && u.gui.dropAccepts((tmp / "X.SYX").u8string()) && u.gui.dropAccepts((tmp / "No Extension").u8string()) &&
                  u.gui.dropAccepts(tmp.u8string()), "the window refuses a file or a folder");
            put(wav, {'R', 'I', 'F', 'F'});   // a file the window takes and nothing can be read in: named, with the reason
            CHECK(u.gui.drop({wav.u8string()}), "the window refused the .wav");
            CHECK(u.until([&] { return u.data("live.message") == "Nothing FSVR can read in Dropped.wav: not a patch file FSVR knows"; }),
                  "the dropped .wav said \"%s\"", u.data("live.message").c_str());
            u.st->setData("live.browse.filter", "zz");   // the bank the import opens shows its rows, not the last bank's filter
            CHECK(u.gui.drop({fs1.u8string()}), "the window refused the .fs1");
            CHECK(u.until([&] { return u.lineOf("bank.list", "Dropped") > 0 && u.data("perf.name") == "Dropped Perf"; }),
                  "the dropped .fs1 did not import and play (\"%s\")", u.data("perf.name").c_str());
            CHECK(u.data("live.browse.filter").empty(), "the dropped .fs1's bank opened with \"%s\" in the filter", u.data("live.browse.filter").c_str());
            fs::copy_file(fs1, tmp / "Library" / "Copied.fs1", ec);
            CHECK(u.until([&] { return u.lineOf("bank.list", "Copied") > 0; }), "an .fs1 in the library folder is not a bank");

            const std::string shared = tmp.filename().u8string();   // the folder the files came from
            CHECK(u.gui.drop({fs1.u8string(), loose.u8string(), second.u8string()}), "the window refused three files");
            CHECK(u.until([&] { return u.lineOf("bank.list", shared) > 0 && u.get("browse.bank") == u.lineOf("bank.list", shared); }),
                  "the three files made no bank \"%s\" (%s)", shared.c_str(), u.data("live.message").c_str());
            CHECK(u.until([&] { return u.lines("live.browse.perf.list") == 2 && u.lines("live.browse.voice.list") == 9; }), "the shared bank has %d performances and %d voices, not 2 and 9",
                  u.lines("live.browse.perf.list"), u.lines("live.browse.voice.list"));
            const char* const perfs[2] = {"Dropped Perf", "Second Perf"}, *const voices[2] = {"DROPVOX", "SECONDVOX"};
            for (int k = 0; k < 2; ++k) {
                u.set("browse.perf", 0);
                u.run(2);
                u.set("browse.perf", k + 1);
                CHECK(u.until([&] { return u.data("perf.name") == perfs[k] && u.data("part.voice.p1") == voices[k]; }),
                      "%s plays \"%s\" on part 1, not its own %s (performance \"%s\")", perfs[k], u.data("part.voice.p1").c_str(), voices[k], u.data("perf.name").c_str());
            }
        }

        // ---- the focus in a list and in a dialog: the arrows, Home, End and the Page keys move the selection as a
        // click does, Tab goes through a dialog's fields and stays in it, and the list has the keyboard again after
        {
            auto key = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            auto focus = [&] { return u.gui.focusPath(); };
            const std::string list = "pages/library/perfs", M = kModal;
            auto litRows = [&] {   // how many of the list's rows are drawn lit, wherever it is scrolled to
                Rect r;
                if (!u.gui.widgetRect(list, r)) return -1;
                const auto& px = u.gui.pixels();
                int n = 0;
                bool was = false;
                for (int y = r.y + 3; y < r.y + r.h - 3; ++y) {   // inside the focus ring
                    const bool on = (px[(size_t)y * u.gui.width() + r.x + r.w - 20] & 0xffffff) == 0x82ca9c;
                    n += on && !was;
                    was = on;
                }
                return n;
            };
            auto loads = [&](const char* name) { return u.until([&] { return u.data("perf.name") == name; }); };
            // The key, then the row it should reach: that program chosen and loaded (its name is its label after the code), one row lit.
            auto reaches = [&](Key k, int program) {
                const bool used = key(k);
                const std::string name = u.st->def((size_t)u.at("perf.program")).labels[(size_t)program].substr(5);
                return used && u.until([&] { return u.get("perf.program") == program && u.data("perf.name") == name; }) && litRows() == 1;
            };
            u.click("tab_browser");
            u.click("pages/library/tab_perf");
            u.row("pages/library/banks", 0);
            u.row("pages/library/category_list", 0);
            u.settle();
            u.row(list, 1);
            loads("Shaman");
            u.row(list, 0);
            CHECK(focus() == list && loads("Zap !") && u.lit(list, 0), "a press on the first row left the focus on \"%s\", \"%s\" loaded", focus().c_str(), u.data("perf.name").c_str());
            u.shot("focus_list");
            CHECK(reaches(KeyDown, 1) && u.lit(list, 1) && !u.lit(list, 0), "Down left program %g, \"%s\" loaded", u.get("perf.program"), u.data("perf.name").c_str());
            CHECK(reaches(KeyUp, 0) && reaches(KeyUp, 0) && u.lit(list, 0), "Up, and Up at the top, left program %g", u.get("perf.program"));
            CHECK(reaches(KeyPageDown, 15) && u.lit(list, 15), "Page Down left program %g, not 15", u.get("perf.program"));
            CHECK(reaches(KeyPageDown, 30), "Page Down again left program %g, %d rows lit", u.get("perf.program"), litRows());
            CHECK(reaches(KeyPageUp, 15), "Page Up left program %g, %d rows lit", u.get("perf.program"), litRows());
            CHECK(reaches(KeyEnd, 383) && reaches(KeyDown, 383), "End, and Down at the end, left program %g, %d rows lit", u.get("perf.program"), litRows());
            CHECK(reaches(KeyUp, 382), "Up from the last row left program %g, %d rows lit", u.get("perf.program"), litRows());
            CHECK(reaches(KeyHome, 0) && u.lit(list, 0), "Home left program %g, \"%s\" loaded", u.get("perf.program"), u.data("perf.name").c_str());
            CHECK(!key(KeyLeft) && !key(KeyRight) && !u.gui.keyDown(KeyNone, false, false), "a focused list took Left, Right or Space from the host");
            // with a filter the keys move among the rows it leaves: Zap ! and BeatBox, for its voice Beat Zap
            u.click("pages/library/filter");
            u.typeKeys("zap");
            u.run(3);
            u.row(list, 0);
            CHECK(focus() == list && reaches(KeyDown, 14) && u.lit(list, 1), "Down in the filtered list left program %g", u.get("perf.program"));
            CHECK(reaches(KeyHome, 0) && u.lit(list, 0), "Home in the filtered list left program %g", u.get("perf.program"));
            Rect fr;
            if (u.rect("pages/library/filter", fr)) u.clickAt(fr.x + fr.w - fr.h / 2, fr.y + fr.h / 2);   // its cross
            key(KeyEscape);
            u.row(list, 0);
            loads("Zap !");

            // Shift+F10 opens the selected row's menu, the row given to it as a right-click gives it
            CHECK(reaches(KeyDown, 1) && key(KeyF10, true) && u.data("item.context").rfind("1\tA002\t002\tShaman", 0) == 0, "Shift+F10 on Shaman's row named \"%s\"",
                  u.data("item.context").c_str());
            CHECK(u.gui.menuLabels().size() > 2 && u.gui.menuLabels()[0] == "Performance: Shaman", "Shift+F10 on Shaman's row opened no menu of its own");
            {   // the menu names the keys that choose its items without it
                std::string got;
                for (auto& s : u.gui.menuShortcuts()) got += "[" + s + "]";
                CHECK(got.rfind("[][][F2][Delete][][Enter][Ctrl+C][Ctrl+V]", 0) == 0, "the row's menu names its keys as %s", got.c_str());
            }
            u.shot("focus_row_menu");
            key(KeyEscape);
            // and those keys choose them on the selected row, with no menu open
            CHECK(focus() == list && key(KeyF2) && u.until([&] { return u.gui.modal() == "dialog_rename"; }) && u.data("item.context").rfind("1\tA002", 0) == 0,
                  "F2 on Shaman's row opened \"%s\" for \"%s\"", u.gui.modal().c_str(), u.data("item.context").c_str());
            key(KeyEscape);
            CHECK(u.gui.modal().empty() && focus() == list && key(KeyEnter) && u.until([&] { return u.gui.modal() == "dialog_preset_details"; }),
                  "Enter on the row opened \"%s\", the focus on \"%s\"", u.gui.modal().c_str(), focus().c_str());
            key(KeyEscape);
            CHECK(key(KeyDelete) && u.until([&] { return u.gui.modal() == "dialog_delete"; }), "Delete on the row opened \"%s\"", u.gui.modal().c_str());
            key(KeyEscape);
            CHECK(key(KeyBackspace) && u.until([&] { return u.gui.modal() == "dialog_delete"; }), "Backspace on the row opened \"%s\"", u.gui.modal().c_str());
            key(KeyEscape);
            u.st->setData("live.message", "");
            CHECK(u.gui.keyDown(KeyNone, false, true, false, 'C') && u.until([&] { return u.data("live.message").rfind("Copied", 0) == 0; }),
                  "Ctrl+C on the row said \"%s\"", u.data("live.message").c_str());
            CHECK(u.gui.keyDown(KeyNone, false, true, false, 'V') && u.data("item.request") == "paste", "Ctrl+V on the row asked \"%s\"", u.data("item.request").c_str());
            u.settle();
            CHECK(!u.chord('X', false, false) && !u.gui.keyDown(KeyF7, false, false), "a focused row took X or F7, keys nothing binds");
            CHECK(focus() == list && reaches(KeyHome, 0), "the row's keys left the focus on \"%s\"", focus().c_str());

            // a dialog with nothing to focus: the list under it has the keyboard again when it closes
            u.row(list, 1, true);
            u.choose("Delete");
            CHECK(u.until([&] { return u.gui.modal() == "dialog_delete"; }) && focus().empty(), "the Delete dialog opened with the focus on \"%s\"", focus().c_str());
            CHECK(key(KeyTab) && focus().empty() && key(KeyDown) && u.get("perf.program") == 0, "a key reached the list behind a dialog");
            key(KeyEscape);
            CHECK(u.gui.modal().empty() && focus() == list && key(KeyDown) && loads("Shaman"), "after the dialog the focus is on \"%s\", \"%s\" loaded", focus().c_str(),
                  u.data("perf.name").c_str());
            key(KeyHome);
            loads("Zap !");

            // the Save dialog opens with the name focused, and Tab stays inside; a field the focus reaches waits for
            // its first key, which replaces the text
            CHECK(u.openSave([&] { u.click("topbar/save_menu"); u.choose("Save Current Preset..."); }), "Save Current Preset did not open the Save modal");
            CHECK(focus() == M + "name" && !u.gui.typing(), "the Save dialog opened with the focus on \"%s\", not the name", focus().c_str());
            CHECK(key(KeyTab, true) && focus() == M + "banks" && !u.gui.typing(), "Shift+Tab from the name went to \"%s\"", focus().c_str());
            CHECK(key(KeyHome) && u.get("save.bank") == 0 && u.shows(M + "bank_name"), "Home in its bank list did not choose <New Bank>");
            u.shot("focus_dialog");
            CHECK(key(KeyTab) && focus() == M + "name" && !u.gui.typing(), "Tab went to \"%s\", typing %d", focus().c_str(), u.gui.typing());
            u.typeKeys("Tabbed");
            CHECK(key(KeyTab) && u.data("save.name") == "Tabbed" && focus() == M + "bank_name" && !u.gui.typing(), "Tab from the name left \"%s\", the focus on \"%s\"",
                  u.data("save.name").c_str(), focus().c_str());
            CHECK(key(KeyEnd) && u.gui.typing() && key(KeyBackspace) && key(KeyEscape) && u.data("save.bank_name") == "My Presets" && focus().empty(),
                  "End, Backspace and Escape on a waiting field left \"%s\", the focus on \"%s\"", u.data("save.bank_name").c_str(), focus().c_str());
            for (int k = 0; k < 3; ++k) key(KeyTab);   // the bank list, the name, the bank's name
            CHECK(focus() == M + "bank_name" && key(KeyTab) && focus() == M + "banks" && !u.gui.typing(), "Tab from the last field went to \"%s\"", focus().c_str());
            CHECK(key(KeyTab, true) && focus() == M + "bank_name" && !u.gui.typing(), "Shift+Tab from the first went to \"%s\"", focus().c_str());
            // Escape on a focused field closes the dialog, as Cancel does
            CHECK(key(KeyEscape) && u.gui.modal().empty() && focus() == list, "after Escape in the Save dialog the modal is \"%s\", the focus on \"%s\"",
                  u.gui.modal().c_str(), focus().c_str());
            key(KeyEscape);
            CHECK(focus().empty() && !u.gui.wantsKeys(), "Escape did not let go of the list");
        }

        // ---- every page's controls: each dial and fader drags, each dropdown opens a menu, each toggle flips
        int dials = 0, drops = 0, toggles = 0;
        for (auto& p : pages) {
            u.click(p.first);
            for (const auto& w : u.gui.probes()) {
                const Widget& x = *w.w;
                const bool here = w.path.rfind("pages/", 0) == 0 || w.path.rfind("topbar/", 0) == 0 || w.path.rfind("opcol/", 0) == 0;
                if (!here || w.path.find("hollow_modal") != std::string::npos) continue;
                const int cx = w.r.x + w.r.w / 2, cy = w.r.y + w.r.h / 2;
                if (x.kind == Kind::Dial && w.param >= 0 && x.midi < 0) {
                    const double before = u.st->get((size_t)w.param);
                    const int d = x.vertical ? (before >= u.st->def((size_t)w.param).max ? 50 : -50) : 0, h = x.vertical ? 0 : (before >= u.st->def((size_t)w.param).max ? -50 : 50);
                    u.drag(cx, cy, h, d);
                    CHECK(u.st->get((size_t)w.param) != before, "%s: dragging %s left it at %g", p.second, w.path.c_str(), before);
                    ++dials;
                } else if (x.kind == Kind::Dropdown && x.menuStyle != "native") {
                    u.clickAt(cx, cy);
                    CHECK(!u.gui.menuLabels().empty(), "%s: %s opened no menu", p.second, w.path.c_str());
                    u.gui.keyDown(KeyEscape, false, false);
                    ++drops;
                } else if (x.kind == Kind::Button && x.toggle && w.param >= 0 && x.action.type == Action::None && w.path.find("midi_learn") == std::string::npos &&
                           w.path.find("show_") == std::string::npos) {
                    const double before = u.st->get((size_t)w.param);
                    u.clickAt(cx, cy);
                    CHECK(u.st->get((size_t)w.param) != before, "%s: %s did not toggle", p.second, w.path.c_str());
                    u.clickAt(cx, cy);
                    ++toggles;
                }
                CHECK(u.gui.modal().empty(), "%s: %s opened the modal \"%s\"", p.second, w.path.c_str(), u.gui.modal().c_str());
                if (!u.gui.modal().empty()) u.gui.keyDown(KeyEscape, false, false);
            }
        }
        CHECK(dials > 100 && drops > 30 && toggles > 10, "the sweep found only %d dials, %d dropdowns, %d toggles", dials, drops, toggles);
        std::printf("check_gui: swept %d dials and faders, %d dropdowns and %d toggles on %zu pages\n", dials, drops, toggles, sizeof pages / sizeof pages[0]);
        u.proc.reset();
    }
    {   // the browser without Yamaha's packs: it says what to import, and Init and the arrows stay in the Templates
#ifdef _WIN32
        _putenv_s("FSVR_LIBRARY", (tmp / "Bare" / "Library").u8string().c_str());
        _putenv_s("FSVR_PACKS", (tmp / "Bare" / "Packs").u8string().c_str());
#else
        setenv("FSVR_LIBRARY", (tmp / "Bare" / "Library").u8string().c_str(), 1);
        setenv("FSVR_PACKS", (tmp / "Bare" / "Packs").u8string().c_str(), 1);
#endif
        Ui u;
        CHECK(u.until([&] { return u.data("live.lcd.perf") == "Init Patch"; }), "without the packs the LCD reads \"%s\"", u.data("live.lcd.perf").c_str());
        u.click("tab_browser");
        u.row("pages/library/banks", 0);
        CHECK(u.until([&] { return u.data("live.browse.empty").find("Import Yamaha FS1R.synpack") != std::string::npos; }), "the empty factory bank says \"%s\"", u.data("live.browse.empty").c_str());
        u.shot("library_no_packs");
        u.row("pages/library/banks", 1);
        CHECK(u.until([&] { return u.lines("live.browse.perf.list") == 7; }), "the Templates list %d performances", u.lines("live.browse.perf.list"));
        u.proc.reset();
    }
    fs::remove_all(tmp, ec);
    if (!fails) std::printf("check_gui: the top bar, its menus and toggles, every page and the Operators tab's sub-tabs, the keyboard shortcuts and their tooltips, the focus and its keys, the Parts page's steppers, keyboard, velocity curve and radios, copy and paste, the Fseq speed, the browser's right-click menus and ratings, every dialog, the modal's veil, Escape and close X, the close prompt, the Options page and About all pass\n");
    return fails ? 1 : 0;
}
