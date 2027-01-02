// check_bands: a nine-slice picture with no bands on an axis ("slice" 0 at both ends) is drawn from its start again where its
// rect is larger than its tile. At every size from 50% to 200% and for every widget of every view, none may be; and where the
// two are the same size at 1x, and so differ only by rounding, its first and last row or column have to be there.
// A smaller rect may cut off the lower edge only of kCut's places, and has to there, and of kGround any side.
// The engine draws a sliced picture at a size that isn't its own as a widget's or a view's fill, as a dial's or a meter's picture
// and as a scrollbar's track and thumb. Everything else (menus, steppers, a list's icons, keys) it draws at the picture's own
// size. A sliced picture that the skin uses at none of those places is a fault, since nothing here looks at it.
// (ctest runs it as "plugin-skin-bands")
#include <hollow/hollow.h>
#include "core/core.h"
#include "embedded_skin.h"
#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace hollow;

// The library's buttons that keep their square lower edge.
static const std::set<std::string> kCut = {
    "buttons/library_blank_narrow in library_browser:all_banks", "buttons/library_blank_narrow in library_browser:list", "buttons/library_blank_narrow in library_browser:grid",
    "buttons/library_blank_narrow in library_browser:clear", "buttons/library_blank_narrow in quick_browser:all_banks"};

// Plain ground with no edge to lose, so it may be cut anywhere. Starting again is still a fault.
static const char* const kGround = "backgrounds/library_stripes";

int main() {
    std::string err;
    const auto base = loadSkin();
    if (!base) return std::puts("no skin"), 1;
    struct Found { std::set<std::string> places; std::set<int> sizes; };
    std::map<std::string, Found> faults, cut;
    std::set<std::string> whole = kCut;   // of these, the ones not found cut
    std::set<int> looked;   // the pictures some place was checked for
    size_t drawn = 0;
    for (int size = 50; size <= 200; ++size) {
        const auto skin = scaledSkin(*base, size / 100.0, &err);
        if (!skin) return std::printf("no skin at %d%%: %s\n", size, err.c_str()), 1;
        const auto bare = [&](int image, int axis) {
            if (image < 0) return false;
            const Image& m = skin->images[(size_t)image];
            return m.sliced && !m.slice[axis ? 0 : 3] && !m.slice[axis ? 2 : 1];
        };
        for (int i = 0; i < (int)skin->images.size(); ++i)
            if (bare(i, 0) || bare(i, 1)) {   // each pixel says which of its tile's columns and rows it is
                Image& m = skin->images[(size_t)i];
                m.late.reset(), m.surface = false, m.passes = 1, m.px.assign((size_t)m.w * m.h, 0);
                for (int t = 0; t < m.tiles; ++t)
                    for (int y = 0; y < m.tile(t).h; ++y)
                        for (int x = 0; x < m.tile(t).w; ++x) m.px[(size_t)(m.tile(t).y + y) * m.w + m.tile(t).x + x] = 0xff000000u | (uint32_t)x << 12 | (uint32_t)y;
            }
        State st(skin->params);
        std::map<std::vector<int>, std::string> seen;   // each picture once in each pair of sizes
        const auto check = [&](const std::string& place, const Fill& fill, Rect r, Rect r1) {
            if (!r.empty()) looked.insert(fill.image);
            if (r.empty() || (!bare(fill.image, 0) && !bare(fill.image, 1))) return;
            const Rect t = skin->images[(size_t)fill.image].tile(0), t1 = base->images[(size_t)fill.image].tile(0);
            const bool first = seen.emplace(std::vector<int>{fill.image, r.w, r.h, r1.w, r1.h}, place).second;
            Widget w;
            w.rect = {0, 0, r.w, r.h}, w.fill = fill, w.fill.tint = 0, w.fill.tintRef.clear();
            View& v = skin->views["check_bands"];
            v = View(), v.name = "check_bands", v.w = r.w, v.h = r.h, v.widgets = {w}, v.order = {0};
            std::vector<uint32_t> px;
            if (first) px = Gui(skin.get(), st, nullptr, v.name).pixels(), ++drawn;
            for (int axis : {0, 1}) {
                if (!bare(fill.image, axis)) continue;
                const int n = axis ? r.h : r.w, tile = axis ? t.h : t.w, n1 = axis ? r1.h : r1.w, tile1 = axis ? t1.h : t1.w;
                const std::string what = skin->imageNames[(size_t)fill.image] + ", " + std::to_string(tile1) + (axis ? " high" : " wide") + ", drawn at " + std::to_string(n1);
                if (n1 < tile1) {
                    const std::string& name = skin->imageNames[(size_t)fill.image];
                    const std::string which = name + " in " + place;
                    if (axis) whole.erase(which);
                    const bool meant = name == kGround || (axis && kCut.count(which));
                    Found& f = meant ? cut[what] : faults[what + (axis ? ": its lower edge is cut off" : ": its right side is cut off")];
                    f.places.insert(place), f.sizes.insert(size);
                }
                if (!first) {
                    for (const char* how : {": starts again", ": an end is missing", ": isn't drawn"})
                        if (auto f = faults.find(what + how); f != faults.end() && f->second.places.count(seen[{fill.image, r.w, r.h, r1.w, r1.h}])) f->second.places.insert(place);
                    continue;
                }
                std::vector<int> at;
                for (int k = 0; k < n; ++k) {
                    const uint32_t p = px.size() == (size_t)r.w * r.h ? px[axis ? (size_t)k * r.w : (size_t)k] : 0;
                    at.push_back(p >> 24 ? (int)(axis ? p & 0xfff : p >> 12 & 0xfff) : -1);
                }
                const char* how = nullptr;
                for (int k = 0; k < n; ++k)
                    if (at[(size_t)k] < 0) how = ": isn't drawn";
                    else if (k && at[(size_t)k] < at[(size_t)k - 1] && !how) how = ": starts again";
                if (!how && n1 == tile1 && (at.front() != 0 || at.back() != tile - 1)) how = ": an end is missing";
                if (how) faults[what + how].places.insert(place), faults[what + how].sizes.insert(size);
            }
        };
        const auto picture = [](int image) {
            Fill f;
            f.image = image;
            return f;
        };
        for (const auto& [name, v1] : base->views) {
            const View& v = skin->views.at(name);
            check(name + " (the view)", v.fill, {0, 0, v.w, v.h}, {0, 0, v1.w, v1.h});
            for (size_t i = 0; i < v1.widgets.size(); ++i) {
                const Widget &w = v.widgets[i], &w1 = v1.widgets[i];
                const std::string place = name + ":" + w.name;
                check(place, w.fill, w.rect, w1.rect);
                if ((w.kind == Kind::Dial || w.kind == Kind::Meter) && !w.slider) check(place + " (picture)", picture(w.image), w.rect, w1.rect);
                const int wide = w.scroll.width, wide1 = w1.scroll.width;
                check(place + " (track)", picture(w.scroll.track), {0, 0, wide, w.rect.h}, {0, 0, wide1, w1.rect.h});
                check(place + " (thumb)", picture(w.scroll.thumb), {0, 0, wide, w.rect.h}, {0, 0, wide1, w1.rect.h});   // as long as its bar, and as short as it gets
                check(place + " (thumb)", picture(w.scroll.thumb), {0, 0, wide, std::min(wide, w.rect.h)}, {0, 0, wide1, std::min(wide1, w1.rect.h)});
            }
        }
    }
    for (size_t i = 0; i < base->images.size(); ++i)
        if (base->images[i].sliced && !looked.count((int)i)) faults[base->imageNames[i] + ": drawn nowhere this test looks"] = {{"?"}, {100}};
    const auto places = [](const std::set<std::string>& all) {
        std::string s;
        size_t n = 0;
        for (const auto& p : all)
            if (++n <= 4) s += (n > 1 ? ", " : "") + p;
        return all.size() > 4 ? s + " and " + std::to_string(all.size() - 4) + " more" : s;
    };
    if (!whole.empty()) faults["a lower edge that should be cut off isn't"] = {whole, {100}};
    for (const auto& [what, f] : cut) std::printf("cut off, as designed: %s: %s\n", what.c_str(), places(f.places).c_str());
    for (const auto& [what, f] : faults) std::printf("FAIL %s at %zu sizes, first %d%%: %s\n", what.c_str(), f.sizes.size(), *f.sizes.begin(), places(f.places).c_str());
    std::printf("check_bands: %s, %d files, %zu pictures drawn at 151 sizes, %zu faults\n", pluginInfo().name, (int)kSkinFileCount, drawn, faults.size());
    return !faults.empty() || !drawn;
}
