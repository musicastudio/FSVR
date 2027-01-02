// Goes through an element's parts and fills its pixels. A row at a time, each part in turn: the middle of a part, where
// its surface is level, goes by runs of pixels, and only its edges are worked out pixel by pixel.
#include "art.h"
#include "texture.h"
#include <atomic>
#include <cstring>
#include <set>
#include <system_error>
#include <thread>

namespace hollow::paint {

const uint8_t* srgbTable() {
    static const std::vector<uint8_t> table = [] {
        std::vector<uint8_t> t(4097);
        for (size_t i = 0; i < t.size(); ++i) {
            const double v = (double)i / 4096;
            t[i] = (uint8_t)std::lround(255 * (v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055));
        }
        return t;
    }();
    return table.data();
}

const float* linearTable() {
    static const std::vector<float> table = [] {
        std::vector<float> t(256);
        for (size_t i = 0; i < t.size(); ++i) t[i] = linear((float)i / 255);
        return t;
    }();
    return table.data();
}

bool Outline::crease(float px, float py, float reach, Spot& other, float& off) const {
    if (shape.kind != Shape::Rect || perimeter <= 0) return false;
    const auto [x, y] = place.back(px, py);
    const auto& k = shape.sides;
    const float d[4] = {y - shape.y, shape.x + shape.w - x, shape.y + shape.h - y, x - shape.x};
    size_t near = 4, next = 4;   // sides, by px inside them as the profile counts it
    for (size_t i = 0; i < 4; ++i) {
        if (k[i] <= 0) continue;
        if (near == 4 || d[i] * k[near] < d[near] * k[i]) next = near, near = i;
        else if (next == 4 || d[i] * k[next] < d[next] * k[i]) next = i;
    }
    if (next == 4 || d[near] < 0) return false;
    const bool across = (near + 2) % 4 == next;
    if (!across) {
        const float r = shape.radius[(near + 1) % 4 == next ? next : near];   // of the corner between them
        if (d[near] < r && d[next] < r) return false;   // it is round there
    }
    const float a = 1 / k[near], b = 1 / k[next];
    off = (d[next] * b - d[near] * a) / (across ? a + b : std::sqrt(a * a + b * b));
    if (off >= reach) return false;
    // As at() has it where the crease is just passed, straight towards that side.
    const float go = d[next] - d[near] * k[next] / k[near] + 0.01f, turn[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
    const auto to = place(x + go * turn[next][0], y + go * turn[next][1]);
    other = at(to[0], to[1]), other.in = d[next], other.open = 1e6f;
    for (size_t i = 0; i < 4; ++i) if (k[i] <= 0) other.open = std::min(other.open, d[i]);
    return true;
}

namespace {

constexpr float kDegrees = 3.14159265f / 180;
constexpr float kSoft = 1.24f;       // how wide an edge is, pixels to one of the filter's width
constexpr int64_t kShare = 1 << 16;  // pixels a thread has to have to itself to be worth starting
constexpr float kLevel = 1e-3f;      // px of height that count as none
constexpr int kRows = 16;            // rows a thread takes at a time
constexpr uint32_t kOpacitySeed = 101;   // not the colours' noise, or the two would move together
constexpr int kNone = -1, kSeveral = -2;   // in place of the one material that shows

// Stands for what is under a cut where its file names no material: how a face there is lit against level ground.
const Material kUnder;

// The surface that is drawn so far at a pixel. Its normal is packed: a large window's are written several times over.
struct Ground {
    float height = 0;
    int16_t x = 0, y = 0;   // of the normal, in 1/16383 and doubled; y's last bit: the pixel holds more than this one surface
    Ground(float height = 0) : height(height) {}
    Ground(float height, Vec n, bool mixed = false) : height(height), x(half(n.x)), y((int16_t)(half(n.y) | (int)mixed)) {}
    static int16_t half(float v) { return (int16_t)(std::lround(v * 16383) * 2); }
    bool mixed() const { return y & 1; }
    operator float() const { return height; }
};

// A part made ready for one element at one scale.
struct Layer {
    const Part& part;
    std::shared_ptr<Surface> surface;                // its light; another part of the same body may have turned it since
    std::vector<Look*> looks;                        // of the surface's materials; null for what is under it
    bool cuts = false, shows = true, opaque = false;
    bool uniform = false;                            // its light depends only on how far inside a pixel is and which way the edge faces
    bool thin = false;                               // it is narrower than its edge is soft, so that a pixel can reach over all of it
    std::shared_ptr<const Outline::Cover> cover;     // a path's, by pixel
    float solid = 0;                                 // px inside the outline from which on nothing under it shows
    float whole = 0;                                 // px from any side, an open one too, from which on a pixel is covered whole
    float height = 0;                                // of its level middle
    float steady = 1e9f;                             // px inside from which on its pixels differ only in texture and in what is under them
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;              // the pixels it can touch
    int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;          // and with its shadow
    // What a pixel's place inside the outline comes to, by column: down a straight side it stays the same.
    struct Side { float in = -1e9f, facing = 0, open = 0, cover = 0, height = 0, slope = 0, deep = 0, solid = 1; const Material* material = nullptr; Vec normal; int look = kNone; Lit lit; bool fixed = false, outside = false; };   // fixed: it is the same in every row by an upright side
    std::vector<Side> sides;
    std::vector<Lit> lits;                           // of the columns where several materials show: each one's
    // The light its shadow leaves on the ground, by row and column from the shadow's first pixel on; the pixels under the part's
    // own middle are left out. Parts with one body share it, and so do threads: whichever needs a place first works it out.
    struct Shade {
        struct Row { int from = 0, to = 0; size_t start = 0; };   // the columns left out; where its pixels begin
        std::vector<Row> rows;
        Outline outline;                             // of the first of them, whose shadow is worked out for all,
        float x, y;                                  // and its first pixel's middle
        size_t count = 0;
        // The ground's height, and the light there. `more` has room for a second height: where parts stand close together, one
        // shadow falls on the sheet here and on the next part there.
        using Cells = std::unique_ptr<std::atomic<uint64_t>[]>;
        Cells at, more;
        std::once_flag twice;
        Shade(const Outline& o, float x, float y) : outline(o), x(x), y(y) {}
        Cells cells() const {
            Cells c(new std::atomic<uint64_t>[count]);
            for (size_t i = 0; i < count; ++i) c[i].store(pack(NAN, 0), std::memory_order_relaxed);
            return c;
        }
        static uint64_t pack(float height, float light) { uint64_t v; const float q[2] = {height, light}; std::memcpy(&v, q, sizeof v); return v; }
        template <class Work> float light(size_t i, float height, Work&& work) {
            float q[2];
            const auto has = [&](const Cells& c) { const uint64_t v = c[i].load(std::memory_order_relaxed); std::memcpy(q, &v, sizeof v); return q[0] == height; };
            if (has(at)) return q[1];
            const bool taken = !std::isnan(q[0]);
            if (taken) {
                std::call_once(twice, [&] { more = cells(); });
                if (has(more)) return q[1];
            }
            const float got = work();
            (taken ? more : at)[i].store(pack(height, got), std::memory_order_relaxed);
            return got;
        }
    };
    std::shared_ptr<Shade> shade;
    float reach = 0;                                 // px from the outline at which its shadow ends
    bool mixed = false;                              // its materials differ in opacity
    float through = 0;                               // the share of what is under it that shows by its edge
    int ux = 0, uy = 0, uw = 0, uh = 0;              // the shadow's pixels, those outside the element too
    std::vector<uint32_t> flat[2];                   // the level middle's colours by level, encoded, plain and hued

    explicit Layer(const Part& p) : part(p) {}
};

float valueOf(const std::vector<std::array<float, 2>>& stops, float at) {
    if (at <= stops.front()[0]) return stops.front()[1];
    for (size_t i = 1; i < stops.size(); ++i)
        if (at < stops[i][0]) return stops[i - 1][1] + (stops[i][1] - stops[i - 1][1]) * (at - stops[i - 1][0]) / (stops[i][0] - stops[i - 1][0]);
    return stops.back()[1];
}

class Drawing {
public:
    Drawing(Element& e, double scale, Shared& shared)
        : e(e), s((float)scale), shared(shared), x0(e.pixels(scale)[0]), y0(e.pixels(scale)[1]), w(e.pixels(scale)[2]), h(e.pixels(scale)[3]) {
        auto add = [&](const auto& v) { rig.append((const char*)&v, sizeof v); };
        add(s), add(e.light.sky), add(e.light.filter), add(e.light.bounce);
        for (const Sun& u : e.light.suns) add(u);
        const Lit g = shine(e.light, kUnder, {0, 0, 1}, {});
        const Rgb c = g.plain + g.tint;
        if (std::min({c.r, c.g, c.b}) > 0) ground = c;   // no light: nothing to compare with
    }

    // One tile whose parts have been read. The first one that is drawn leaves what every tile starts with; another is then a
    // copy of it, drawn again only where it differs. A tile's pixels are the same whichever were drawn before it.
    void tile(size_t k, Image& img) {
        out = &img, step = img.w;
        const Bounds all{0, 0, w, h};
        const Parts& t = e.tiles[k];
        if (e.tiles.size() == 1) return draw(t, 0, t.size(), all, 0);
        const int to = (int)k;
        keepHeights = true;
        const Parts& next = other();
        settle(t, next);
        if (drawn.empty()) {
            common = std::min(alike(t, e.tiles[0]), alike(t, next));
            begin(t, to);
            draw(t, common, t.size(), all, to);
            if (!e.recolour[k]) drawn.push_back(k);
            return;
        }
        const size_t first = drawn[0];
        const Parts& f = e.tiles[first];
        const auto like = std::find_if(drawn.begin(), drawn.end(), [&](size_t i) { return same(e.tiles[i], t); });
        const size_t from = like == drawn.end() ? first : *like;
        for (int y = 0; y < h; ++y) std::copy_n(pixels((int)from, y), w, pixels(to, y));
        const bool copied = like != drawn.end();
        if (!e.recolour[k]) drawn.push_back(k);   // no tile starts as a copy of one that has lost its colours
        if (copied) return;
        if (const size_t both = alike(t, f); both < common) {
            common = both;
            for (int y = 0; y < h; ++y) std::fill_n(pixels(to, y), w, 0u);
            begin(f, to);
            for (int y = 0; y < h; ++y) std::copy_n(pixels((int)first, y), w, pixels(to, y));
        }
        Bounds box{w, h, 0, 0};
        for (size_t i = common; i < std::max(t.size(), f.size()); ++i)
            if (at(t, i) != at(f, i))
                for (const auto* p : {at(t, i), at(f, i)})
                    if (p) {
                        const Layer& l = layer(*p);
                        box = {std::min(box.x0, l.sx0), std::min(box.y0, l.sy0), std::max(box.x1, l.sx1), std::max(box.y1, l.sy1)};
                    }
        if (box.x0 < box.x1) {
            for (int y = box.y0; y < box.y1; ++y) {
                std::copy_n(start.data() + (size_t)y * w + box.x0, box.x1 - box.x0, pixels(to, y) + box.x0);
                std::copy_n(startHeights.data() + (size_t)y * w + box.x0, box.x1 - box.x0, heights.data() + (size_t)y * w + box.x0);
            }
            draw(t, common, t.size(), box, to);
        }
        // What only this tile showed goes, but for the light on parts that come back in another place.
        for (auto i = layers.begin(); i != layers.end();) {
            auto in = [&](const Parts& q) { return std::any_of(q.begin(), q.end(), [&](const auto& p) { return p.get() == i->first; }); };
            i = in(f) || in(t) ? std::next(i) : layers.erase(i);
        }
        for (auto i = surfaces.begin(); i != surfaces.end();) i = i->second.use_count() > 1 ? std::next(i) : (settled = false, surfaces.erase(i));
    }

    void recolour(size_t k) {
        for (int y = 0; y < h; ++y)
            for (uint32_t *p = pixels((int)k, y), *end = p + w; p < end; ++p) *p = (*p & 0xff000000u) | (e.recolour[k] & 0xffffffu);
    }

private:
    struct Bounds { int x0, y0, x1, y1; };
    using Parts = std::vector<std::shared_ptr<const Part>>;
    using Runs = std::vector<std::pair<int, int>>;

    Element& e;
    float s;
    Image* out = nullptr;
    Shared& shared;
    int x0, y0, w, h;                                // the element's place in the window and its size, in pixels
    int step = 0;                                    // from a row of the image to the next
    bool keepHeights = false;
    std::vector<Ground> heights, startHeights;       // of what is drawn: the whole tile's, or one row's
    std::vector<uint32_t> start;                     // a tile with only the parts that all have in common, the first `common`
    size_t common = 0;
    std::vector<size_t> drawn;                       // the tiles, in the order they were asked for
    bool settled = false;                            // see settle()
    std::map<const Part*, std::unique_ptr<Layer>> layers;
    std::map<std::string, std::shared_ptr<Surface>> surfaces;   // by body: this element's own
    std::string rig;                                 // what the light of any other is known by
    Rgb ground{1, 1, 1};                             // what level ground of the material `kUnder` shows
    std::map<const Material*, std::unique_ptr<Look>> looks;
    const uint8_t* toByte = srgbTable();
    const float* toLight = linearTable();

    uint32_t* pixels(int tile, int y) { return out->px.data() + (e.axisX ? (size_t)y * step + (size_t)tile * w : ((size_t)tile * h + y) * step); }
    float px(int x) const { return ((float)(x0 + x) + 0.5f) / s; }
    float py(int y) const { return ((float)(y0 + y) + 0.5f) / s; }
    int firstPixel(float x) const { return (int)std::ceil(std::clamp(x, -1e5f, 1e5f) * s - 0.5f) - x0; }   // whose middle is at or past x

    // ---- tiles ----

    static const Part* at(const Parts& t, size_t i) { return i < t.size() ? t[i].get() : nullptr; }
    static size_t alike(const Parts& a, const Parts& b) {   // how many parts they start with in common
        size_t i = 0;
        while (i < std::min(a.size(), b.size()) && a[i] == b[i]) ++i;
        return i;
    }
    static bool same(const Parts& a, const Parts& b) {
        for (size_t i = 0; i < std::max(a.size(), b.size()); ++i)
            if (at(a, i) != at(b, i)) return false;
        return true;
    }

    // The first tile that isn't the first one over again.
    const Parts& other() {
        std::string wrong;
        for (; second < e.tiles.size(); ++second)
            if (readTile(e, second, wrong) && !same(e.tiles[second], e.tiles[0])) return e.tiles[second];
        return e.tiles[0];
    }
    size_t second = 1;

    // The light on a part that turns is worked out at a few turns, counted from where it first stood. So that this doesn't
    // depend on which tile is asked for first, such parts stand as in the first two tiles before they stand as in another.
    void settle(const Parts& t, const Parts& next) {
        if (settled) return;
        std::map<std::string, const Place*> places;
        for (const Parts* q : {(const Parts*)&e.tiles[0], &next})
            for (const auto& p : *q)
                if (p) places.try_emplace(p->body, &p->place);
        std::set<std::string> met;
        const bool moves = std::any_of(t.begin(), t.end(), [&](const auto& p) {
            if (!p || !met.insert(p->body).second) return false;
            const auto was = places.find(p->body);
            return was != places.end() && std::memcmp(was->second, &p->place, sizeof(Place)) != 0;
        });
        if (!moves) return;
        for (const Parts* q : {(const Parts*)&e.tiles[0], &next}) stand(*q, 0, q->size());
        settled = true;
    }

    // Draws what all have in common into a tile, and keeps it.
    void begin(const Parts& t, int to) {
        heights.assign((size_t)w * h, 0);
        draw(t, 0, common, {0, 0, w, h}, to);
        start.clear();
        for (int y = 0; y < h; ++y) start.insert(start.end(), pixels(to, y), pixels(to, y) + w);
        startHeights = heights;
    }

    // ---- making parts ready ----

    Look* look(const Material* m) {
        auto& l = looks[m];
        if (!l) l = std::make_unique<Look>(*m, s, x0, y0, w, h, e.tiles.size() > 1, shared);
        return l.get();
    }

    Layer& layer(const Part& p) {
        auto& slot = layers[&p];
        if (slot) return *slot;
        slot = std::make_unique<Layer>(p);
        Layer& l = *slot;
        const Profile& q = p.profile;
        l.cuts = q.cuts(), l.height = q.last(), l.thin = 2 * p.outline.deepest() * s < kSoft * e.light.filter;
        if (p.shape.kind == Shape::Path) {   // each of its pixels is worked out for itself, and takes its cover from a table
            std::string key = "cover " + p.shape.path;
            for (float v : {s, e.light.filter, p.shape.x, p.shape.y, p.shape.w, p.shape.h, p.place.c, p.place.s, p.place.dx, p.place.dy}) key.append((const char*)&v, sizeof v);
            auto& had = shared.kept[key];
            if (!had) had = std::make_shared<Outline::Cover>(p.outline.cover(s, kSoft * e.light.filter));
            l.cover = std::static_pointer_cast<const Outline::Cover>(had), l.thin = true;
        }
        if (p.blend) look(p.blend);   // now, not while threads draw
        l.shows = l.cuts || p.material || std::any_of(p.edges.begin(), p.edges.end(), [](const Material* m) { return m != nullptr; });
        if (l.shows) {
            auto& had = surfaces[p.body];
            if (!had && e.light.areas.empty())   // another element's, but that its lamps stand by its size
                if (const auto k = shared.kept.find("light " + rig + p.body); k != shared.kept.end()) had = std::make_shared<Surface>(*std::static_pointer_cast<Surface>(k->second));
            if (!had) {
                std::vector<const Material*> mats;
                const int stretches = q.stretch(q.reach());
                for (int i = 0; i <= stretches; ++i) {
                    const Material* m = i < stretches && (size_t)i < p.edges.size() ? p.edges[(size_t)i] : p.material;
                    mats.push_back(m ? m : &kUnder);
                }
                had = std::make_shared<Surface>(e.light, p.shape, p.place, q, mats, p.tone, s);
            }
            l.surface = had;
            for (const Material* m : l.surface->materials()) l.looks.push_back(m == &kUnder ? nullptr : look(m));
            l.uniform = l.surface->even() && l.surface->band() < p.outline.deepest();
        }
        float wide = 1;
        for (float k : p.shape.sides) wide = std::max(wide, k);
        auto solid = [&](const Material* m) { return m && m->solid(); };
        l.opaque = p.fade.empty() && p.opacity >= 1 && !p.blend && solid(p.material);
        // Half the soft edge, and what a round corner takes: a pixel so deep in one lies soft / 2 or more from its middle, so soft / 20 at most.
        l.solid = l.whole = std::max(1.0f, kSoft * e.light.filter * (0.5f + 0.05f)) / s;
        for (size_t i = 0, k = 1; k < q.points.size(); ++k) {
            if (q.points[k][0] - q.points[k - 1][0] < 1e-4f) continue;
            if (i < p.edges.size() && !solid(p.edges[i])) l.solid = q.points[k][0] * wide + l.whole;
            ++i;
        }
        if (l.shows && l.looks.back() && l.surface->even() && !p.blend) {
            l.steady = std::max(l.surface->band(), q.reach() * wide + l.whole + kSoft * e.light.filter / s);
            for (const Gradient& g : p.fade) l.steady = std::max(l.steady, g.along == Gradient::In && (!g.facing || g.stops.back()[1] == 0) ? g.stops.back()[0] + 0.01f : 1e9f);
        }
        const Material* rim = p.edges.empty() ? p.material : p.edges[0];
        if (p.material && std::count(p.edges.begin(), p.edges.end(), nullptr) == 0) l.mixed = std::any_of(p.edges.begin(), p.edges.end(), [&](const Material* m) { return m->opacity != p.material->opacity; });
        l.through = rim ? 1 - std::clamp((p.fade.empty() ? p.opacity : 1) * rim->opacity, 0.0f, 1.0f) : 1;
        const Box b = p.outline.box();
        auto bounds = [&](float m, int& ax, int& ay, int& bx, int& by) {
            ax = std::clamp(firstPixel(b.x0 - m), 0, w), ay = std::clamp((int)std::ceil((b.y0 - m) * s - 0.5f) - y0, 0, h);
            bx = std::clamp(firstPixel(b.x1 + m), 0, w), by = std::clamp((int)std::ceil((b.y1 + m) * s - 0.5f) - y0, 0, h);
        };
        bounds(1 / s, l.x0, l.y0, l.x1, l.y1);
        l.reach = !l.cuts && p.shadow > 0 ? shadowReach(e.light, q, 0) : 0;
        const float reach = std::max(l.reach, 1 / s);
        bounds(reach, l.sx0, l.sy0, l.sx1, l.sy1);
        if (!l.cuts && p.shadow > 0 && e.light.areas.empty()) {   // it is the same wherever the part lies, to a part of a pixel
            l.ux = firstPixel(b.x0 - reach), l.uy = (int)std::ceil((b.y0 - reach) * s - 0.5f) - y0;
            l.uw = firstPixel(b.x1 + reach) - l.ux, l.uh = (int)std::ceil((b.y1 + reach) * s - 0.5f) - y0 - l.uy;
            auto part = [&](float v) { return std::to_string(std::lround((v * s - std::floor(v * s + 1e-3f)) * 256)) + " "; };
            auto& had = shared.kept["shadow " + rig + p.body + std::to_string(p.place.c) + " " + std::to_string(p.place.s) + " " + part(b.x0) + part(b.y0)];
            if (!had) {
                auto to = std::make_shared<Layer::Shade>(p.outline, px(l.ux), py(l.uy));
                for (int i = 0; i <= std::max(l.uh, 0); ++i) {
                    Layer::Shade::Row row;
                    float fa, fb;
                    if (l.opaque && p.outline.flat(py(l.uy + i), l.solid, fa, fb, l.whole)) row.from = firstPixel(fa) - l.ux, row.to = std::max(firstPixel(fb) - l.ux, row.from);
                    row.start = to->count, to->count += (size_t)std::max(l.uw - row.to + row.from, 0);
                    to->rows.push_back(row);
                }
                to->at = to->cells(), had = to;
            }
            l.shade = std::static_pointer_cast<Layer::Shade>(had);
        }
        return l;
    }

    // ---- drawing ----

    float faded(const std::vector<Gradient>& list, const Layer& l, float x, float y, const Spot& at) const {
        float v = 0;
        std::array<float, 2> own{};
        bool have = false;
        for (const Gradient& g : list) {
            if (g.along != Gradient::In && !have) own = l.part.place.back(x, y), have = true;
            const float k = g.facing ? std::max(0.0f, std::cos((at.facing - g.angle) * kDegrees)) : 1;
            if (k > 0) v += k * valueOf(g.stops, g.along == Gradient::In ? at.in : own[g.along == Gradient::X ? 0 : 1]);
        }
        return std::clamp(v, 0.0f, 1.0f);
    }

    // A round edge covers less of a pixel than a straight one: as if it lay further in by half the filter's variance over the radius.
    // edge() is a filter whose variance is soft^2 / 20, so by soft^2 / (40 r).
    // shortcut: the first term only; a disc or a round end whose radius is under 1.5 of the filter's deviation still covers too much.
    float bend(const Part& p, float x, float y) const {
        const float soft = kSoft * e.light.filter / s;
        return soft * soft / 40 * p.outline.tight(x, y);
    }

    // Its opacity times its cover. By its edge the two change together, so a pixel gets the mean of what it reaches over.
    float faded(const Layer& l, float x, float y, const Spot& at, float cover) const {
        const float reach = e.light.filter / s;
        if (l.thin || at.in >= reach) return faded(l.part.fade, l, x, y, at) * cover;   // shortcut: a bend deeper in is read at a point, average there too if one shows
        constexpr int kTaps = 4;
        const float bent = bend(l.part, x, y);
        float v = 0, was = 0;
        for (int i = -kTaps; i <= kTaps; ++i) {   // the pixel's share up to each of them, by the soft edge's own curve
            const float d = reach * (float)i / kTaps, upto = i < kTaps ? edge(d + reach / (2 * kTaps), kSoft * reach) : 1;
            Spot there = at;
            there.in += d;
            v += (upto - was) * edge(there.in - bent, reach / kTaps) * faded(l.part.fade, l, x, y, there);
            was = upto;
        }
        return v;
    }

    // A material's opacity at a pixel. Its noise leaves out the soft pixels of an edge.
    float opacityAt(const Material& m, float solid, float cover, int x, int y) const {
        if (m.opacityNoise <= 0 || cover < 1) return solid;
        return std::clamp(solid * (1 + m.opacityNoise * Noise{kOpacitySeed}.value(x0 + x, y0 + y)), 0.0f, 1.0f);
    }

    // Lays own (its colour times its cover) over a pixel.
    void lay(uint32_t& p, Rgb own, Rgb keep, float cover, float opacity) const {
        if (opacity < 1) own = own * opacity, cover *= opacity, keep = keep * opacity + Rgb{1, 1, 1} * (1 - opacity);
        const uint32_t a = p >> 24;
        const Rgb had{toLight[p >> 16 & 255], toLight[p >> 8 & 255], toLight[p & 255]};
        if (a == 255) {
            p = encode(had * keep + own, toByte);
            return;
        }
        const float was = (float)a / 255, left = was * (1 - cover), sum = left + cover;
        if (sum <= 0) return;
        p = encode((had * keep * was + own) * (1 / sum), sum);
    }

    // The height that is left for a later cut to meet: a part of a kLevel more where wall from farther out still shows in the
    // pixel, and more than that where the ground past an open side does.
    float meets(const Profile& p, float in, float open, float wide, float height) const {
        float slope;
        const float reach = kSoft * e.light.filter / s;
        return height + (open < reach / 2 ? 0.9f : p.at((in - reach) / wide, slope) > height + kLevel ? 0.5f : 0) * kLevel;
    }
    // Whether a cut shows there: where it is the deeper, and where its floor meets another's of the same depth, over what is left of the wall.
    static bool cutsInto(const Layer::Side& q, float ground) { return q.deep <= ground - kLevel || q.height < ground - kLevel / 4; }

    // How much of a pixel a cut's surface shows in, over what is cut there already: all or nothing, as `shows` says, but where
    // its slope and the ground's cross at an angle, by the distance to the crease between them. Where the pixel holds several
    // surfaces already, one that is no shallower takes the place of them all.
    float showing(float height, Vec normal, const Ground& g, bool shows) const {
        if (g.mixed() && height <= g.height + kLevel / 4) return 1;
        if (normal.z >= 1 || (g.x == 0 && (g.y & ~1) == 0)) return shows;
        const float gx = (float)g.x / 32766, gy = (float)(g.y & ~1) / 32766, gz = std::sqrt(std::max(1 - gx * gx - gy * gy, 1e-6f));
        const float ax = normal.x / normal.z, ay = normal.y / normal.z, bx = gx / gz, by = gy / gz;   // px of height lost per px to the right and down
        const float a = ax * ax + ay * ay, b = bx * bx + by * by, apart = (ax - bx) * (ax - bx) + (ay - by) * (ay - by);
        if (apart * 4 <= std::max(a, b)) return shows;   // they run side by side
        return edge((g.height - height) / std::sqrt(apart) * s, kSoft * e.light.filter);
    }

    // What a surface that shows in a share of a pixel leaves there for a later part to meet.
    static void leave(Ground& g, float height, Vec normal, float share, bool creased = false) {
        if (share > 0.5f) g = {height, normal, creased || share < 1};
        else g.y |= 1;
    }

    // The mean opacity of the stretches a pixel reaches over, each by its share.
    float opacityOf(const Part& p, const Spot& at) const {
        const float soft = kSoft * e.light.filter / s, wide = p.outline.wide(at.facing), all = edge(at.in, soft);
        if (all <= 0) return p.edges[0]->opacity;
        const auto& q = p.profile.points;
        float sum = 0, from = all;
        for (size_t i = 0, k = 1; k < q.size(); ++k) {
            if (q[k][0] - q[k - 1][0] < 1e-4f) continue;
            const float to = edge(at.in - q[k][0] * wide, soft);
            sum += (from - to) * (i < p.edges.size() ? p.edges[i] : p.material)->opacity, from = to, ++i;
        }
        return (sum + from * p.material->opacity) / all;
    }
    // What a material's light counts for where the opacity is the pixel's mean.
    static float weight(const Layer& l, const Layer::Side& q, size_t m) { return l.mixed && q.solid > 0 ? l.surface->materials()[m]->opacity / q.solid : 1; }

    // What a place inside the outline comes to. column: where its lights go in l.lits when several materials show.
    void settle(Layer& l, const Spot& at, float fx, float fy, Layer::Side& q, int column) const {
        const Part& part = l.part;
        const float a = at.facing * kDegrees, wide = part.outline.wide(at.facing), in = std::max(at.in, 0.0f);
        q.in = at.in, q.facing = at.facing, q.open = at.open;
        q.deep = part.profile.at((in + 0.75f / s) / wide, q.slope), q.height = part.profile.at(in / wide, q.slope), q.height = meets(part.profile, in, at.open, wide, q.height);
        q.slope /= wide, q.normal = unit({std::sin(a) * q.slope, -std::cos(a) * q.slope, 1});
        if (part.outline.tilts()) {
            const auto t = part.outline.tilt();
            q.height += part.outline.lift(fx, fy), q.deep += part.outline.lift(fx - std::sin(a) * 0.75f / s, fy + std::cos(a) * 0.75f / s);
            q.normal = unit({std::sin(a) * q.slope - t[0], -std::cos(a) * q.slope - t[1], 1});
        }
        q.material = materialAt(part, at);
        const float soft = kSoft * e.light.filter;
        const float bent = bend(part, fx, fy);
        q.cover = (l.cover ? l.cover->at((int)std::floor(fx * s), (int)std::floor(fy * s)) : l.thin ? part.outline.share(fx, fy, soft / s, bent) : edge((at.in - bent) * s, soft)) * (at.open * s < 1 ? edge(at.open * s, soft) : 1);
        q.solid = l.mixed ? opacityOf(part, at) : q.material->opacity;
        q.look = kNone;
        if (!l.uniform || at.in >= l.surface->band()) return;
        const size_t n = l.looks.size();
        l.lits.resize((l.sides.size() + 1) * n);
        for (size_t m = 0; m < n; ++m) {
            const Lit t = l.lits[(size_t)column * n + m] = l.surface->at(m, at, fx, fy) * weight(l, q, m);
            if (t.tint.g == 0 && t.plain.g == 0 && t.tint.r == 0 && t.tint.b == 0) continue;
            if (!l.looks[m]) { q.look = kNone; return; }
            q.lit = t, q.look = q.look == kNone ? (int)m : kSeveral;
        }
    }

    // One pixel of a part, wherever it lies.
    void pixel(Layer& l, int x, int y, uint32_t& p, Ground* ground) {
        const float fx = px(x), fy = py(y);
        const Part& part = l.part;
        if (l.sides.empty()) l.sides.resize((size_t)(l.x1 - l.x0));
        Layer::Side& q = l.sides[(size_t)(x - l.x0)];
        const Spot at = part.outline.at(fx, fy, 1 / s);
        q.fixed = false, q.outside = at.in * s < -1 || at.open * s < -1;
        if (q.outside) return;
        const Surface& face = *l.surface;
        const bool near = at.in < face.band();
        if (l.thin || part.outline.tilts() || q.in != at.in || q.facing != at.facing || q.open != at.open) {
            settle(l, at, fx, fy, q, x - l.x0);
        }
        const float share = l.cuts ? showing(q.height, q.normal, *ground, cutsInto(q, *ground)) : 1;
        if (share <= 0) return;
        const Material& mat = *q.material;
        const float height = q.height;
        const Vec normal = q.normal;
        const float opacity = (part.fade.empty() ? part.opacity * q.cover : faded(l, fx, fy, at, q.cover)) * opacityAt(mat, q.solid, q.cover, x, y);
        Rgb keep, colour = coloured(l, q, at, x, y, keep);
        const float soft = kSoft * e.light.filter;
        Spot past;
        float off;
        const bool creased = near && !l.thin && part.outline.crease(fx, fy, soft / 2 / s, past, off);
        if (creased) {
            Layer::Side other;
            settle(l, past, fx, fy, other, (int)l.sides.size());
            Rgb kept;
            const Rgb c = coloured(l, other, past, x, y, kept);
            const float t = edge(off * s, soft);
            colour = mix(c, colour, t), keep = mix(kept, keep, t);
        }
        if (part.blend) {
            const Lit t = shine(e.light, *part.blend, normal, {fx, fy, height});
            colour = mix(colour, t.plain + t.tint * shown(*look(part.blend), x, y, normal), faded(part.blendBy, l, fx, fy, at));
        }
        lay(p, colour, keep, q.look < 0 && &mat == &kUnder ? 0 : 1, opacity * share);
        if (ground && at.in >= 0 && at.open >= 0) leave(*ground, height, normal, share, creased);
    }

    // What a part shows at a place that is settled. keep: the light on what is under it, where its material leaves that to be seen.
    Rgb coloured(const Layer& l, const Layer::Side& q, const Spot& at, int x, int y, Rgb& keep) const {
        if (q.look >= 0) return q.lit.plain + q.lit.tint * shown(*l.looks[(size_t)q.look], x, y, q.normal);   // one material, in a light that is known
        const Surface& face = *l.surface;
        const bool near = at.in < face.band();
        Rgb colour;
        for (size_t m = near ? 0 : l.looks.size() - 1; m < l.looks.size(); ++m) {   // the level middle shows the last material
            const Lit t = near ? face.at(m, at, px(x), py(y)) * weight(l, q, m) : face.level(px(x), py(y));
            if (!l.looks[m]) keep = keep + against(t);
            else if (t.tint.g != 0 || t.plain.g != 0 || t.tint.r != 0 || t.tint.b != 0) colour = colour + t.plain + t.tint * shown(*l.looks[m], x, y, q.normal);
        }
        return colour;
    }

    // The material of the stretch a point lies on.
    static const Material* materialAt(const Part& p, const Spot& at) {
        const float in = std::max(at.in, 0.0f) / p.outline.wide(at.facing);
        const size_t k = in < p.profile.reach() ? (size_t)p.profile.stretch(in) : p.edges.size();
        const Material* m = k < p.edges.size() ? p.edges[k] : p.material;
        return m ? m : &kUnder;
    }
    // A face of `kUnder` against level ground of it.
    Rgb against(const Lit& q) const {
        const Rgb c = q.plain + q.tint;
        return {c.r / ground.r, c.g / ground.g, c.b / ground.b};
    }

    Rgb shown(Look& k, int x, int y, Vec normal) const {
        float hue;
        const int i = k.at(x, y, normal, hue);
        return hue > 0 ? mix(k.colours()[i], k.colours(1)[i], hue) : k.colours()[i];
    }

    std::vector<int> levels;
    std::vector<Rgb> sums;

    // Lays a colour over a pixel at a place that is settled, if the part shows there.
    void put(const Layer& l, const Layer::Side& q, Rgb colour, int x, int y, uint32_t& p, Ground* ground) const {
        const float share = l.cuts ? showing(q.height, q.normal, *ground, cutsInto(q, *ground)) : 1;
        if (share <= 0) return;
        const float opacity = q.cover * opacityAt(*q.material, q.solid, q.cover, x, y) * share;
        if (opacity >= 1) p = encode(colour, toByte);
        else lay(p, colour, {}, 1, opacity);
        if (ground && q.in >= 0 && q.open >= 0) leave(*ground, q.height, q.normal, share);
    }

    // A run of pixels that all show one material in one light, and nothing of what is under it. In the level middle under
    // lamps the light changes from pixel to pixel.
    void level(Layer& l, int y, int from, int to, Lit lit, size_t mat, bool middle, Vec normal, uint32_t* row) {
        Look& k = *l.looks[mat];
        const bool lamps = middle && !l.surface->even();
        if (k.plain() && !lamps) {
            std::fill(row + from, row + to, encode(lit.plain + lit.tint * k.colours()[k.middle()], toByte));
            return;
        }
        levels.resize((size_t)w);
        const float *hue = k.row(y, from, to, levels.data(), normal), fy = py(y);
        const Rgb *c = k.colours(), *d = k.colours(1);
        if (!middle || lamps || (int64_t)(l.x1 - l.x0) * (l.y1 - l.y0) < 2 * Look::kSteps) {
            for (int x = from; x < to; ++x) {
                if (lamps) lit = l.surface->level(px(x), fy);
                const int i = levels[(size_t)x];
                row[x] = encode(lit.plain + lit.tint * (hue && hue[x] > 0 ? mix(c[i], d[i], hue[x]) : c[i]), toByte);
            }
            return;
        }
        for (int i = 0; i < 2 && l.flat[i].empty(); ++i)
            if (const Rgb* q = k.colours(i))
                for (int n = 0; n < Look::kSteps; ++n) l.flat[i].push_back(encode(lit.plain + lit.tint * q[n], toByte));
        const uint32_t *f = l.flat[0].data(), *g = l.flat[1].data();
        for (int x = from; x < to; ++x) row[x] = f[levels[(size_t)x]];
        if (hue)
            for (int x = from; x < to; ++x)
                if (const uint32_t t = (uint32_t)(hue[x] * 256); t) {   // two channels at a time
                    const uint32_t p = row[x], q = g[levels[(size_t)x]], v = 256 - t;
                    row[x] = 0xff000000u | (((p & 0xff00ff) * v + (q & 0xff00ff) * t + 0x800080) >> 8 & 0xff00ff) | (((p & 0xff00) * v + (q & 0xff00) * t + 0x8000) >> 8 & 0xff00);
                }
    }

    // A run of pixels so deep inside a part that pixel() would work out the same for each but its texture.
    void steady(Layer& l, int y, int from, int to, uint32_t* row, Ground* ground) {
        const Part& p = l.part;
        Look& k = *l.looks.back();
        const Lit t = l.surface->level(px(from), py(y));
        const float opacity = p.fade.empty() ? p.opacity : faded(p.fade, l, 0, 0, Spot{1e6f, 0});
        Layer::Side q;
        q.deep = q.height = l.height;
        Rgb colour = t.plain + t.tint * k.colours()[k.middle()];
        for (int x = from; x < to; ++x) {
            const float share = l.cuts ? showing(l.height, {0, 0, 1}, ground[x], cutsInto(q, ground[x])) : 1;
            if (share <= 0) continue;
            if (!k.plain()) colour = t.plain + t.tint * shown(k, x, y, {0, 0, 1});
            lay(row[x], colour, {}, 1, opacity * opacityAt(*p.material, p.material->opacity, 1, x, y) * share);
            if (ground) leave(ground[x], l.height, {0, 0, 1}, share);
        }
    }

    // A run of pixels at one and the same distance inside the outline, or all of them in its level middle.
    void run(Layer& l, int y, int from, int to, const Spot* spot, uint32_t* row, Ground* ground) {
        const Part& part = l.part;
        if (from >= to) return;
        const Surface& face = *l.surface;
        bool simple = part.fade.empty() && part.opacity >= 1 && !part.blend && (!spot || l.uniform);
        size_t mat = l.looks.size() - 1;
        Lit lit;
        float height = l.height, slope = 0;
        Vec normal{0, 0, 1};
        if (simple && spot) {
            height = part.profile.at(spot->in / part.outline.wide(spot->facing), slope);
            simple = spot->in * s >= 1 && spot->open * s >= 1;
            int shows = 0;
            for (size_t m = 0; simple && m < l.looks.size(); ++m)
                if (const Lit q = face.at(m, *spot, px(from), py(y)); q.tint.g != 0 || q.plain.g != 0) lit = q, mat = m, ++shows;
            simple = simple && shows == 1;
        } else if (simple) lit = face.level(px(from), py(y));
        if (simple) {
            const Material* m = face.materials()[mat];
            simple = l.looks[mat] && m->solid();
            if (slope != 0) {
                const float a = spot->facing * kDegrees, k = slope / part.outline.wide(spot->facing);
                normal = unit({std::sin(a) * k, -std::cos(a) * k, 1});
            }
        }
        if (simple && l.cuts) {
            int above = 0;
            const float level = height + kLevel;
            if (slope == 0) for (int x = from; x < to; ++x) above += ground[x] > level;
            else for (int x = from; x < to; ++x) above += ground[x] > level && showing(height, normal, ground[x], true) >= 1;
            simple = above == to - from;
        }
        if (!simple && spot && l.uniform && part.fade.empty() && part.opacity >= 1 && !part.blend) {   // several materials, or an edge's soft row
            if (spot->in * s < -1 || spot->open * s < -1) return;
            if (l.sides.empty()) l.sides.resize((size_t)(l.x1 - l.x0));
            Layer::Side q;
            const int column = (int)l.sides.size();
            settle(l, *spot, px(from), py(y), q, column);
            if (q.look != kNone) {
                sums.assign((size_t)(to - from), {});
                levels.resize((size_t)w);
                for (size_t m = 0; m < l.looks.size(); ++m) {
                    const Lit& t = l.lits[(size_t)column * l.looks.size() + m];
                    if (t.tint.g == 0 && t.plain.g == 0 && t.tint.r == 0 && t.tint.b == 0) continue;
                    const float* hue = l.looks[m]->row(y, from, to, levels.data(), q.normal);
                    const Rgb *c = l.looks[m]->colours(), *d = l.looks[m]->colours(1);
                    for (int x = from; x < to; ++x) {
                        const int i = levels[(size_t)x];
                        Rgb& sum = sums[(size_t)(x - from)];
                        sum = sum + t.plain + t.tint * (hue && hue[x] > 0 ? mix(c[i], d[i], hue[x]) : c[i]);
                    }
                }
                for (int x = from; x < to; ++x) put(l, q, sums[(size_t)(x - from)], x, y, row[x], ground ? ground + x : nullptr);
                return;
            }
        }
        if (!simple) {
            int a = to, b = to;
            if (!spot && l.steady < 1e9f && filled(l, y, l.steady, a, b, l.whole)) a = std::clamp(a, from, to), b = std::clamp(b, a, to);
            else a = b = to;
            for (int x = from; x < a; ++x) pixel(l, x, y, row[x], ground ? ground + x : nullptr);
            if (a < b) steady(l, y, a, b, row, ground);
            for (int x = b; x < to; ++x) pixel(l, x, y, row[x], ground ? ground + x : nullptr);
            return;
        }
        level(l, y, from, to, lit, mat, !spot, normal, row);
        if (ground) std::fill(ground + from, ground + to, Ground(spot ? meets(part.profile, spot->in, spot->open, part.outline.wide(spot->facing), height) : height, normal));
    }

    // The pixels of a row a part's level middle fills: from `in` px inside on.
    bool filled(const Layer& l, int y, float in, int& from, int& to, float least = 0) const {
        float a, b;
        if (!l.part.outline.flat(py(y), in, a, b, least)) return false;
        from = std::max(firstPixel(a), 0), to = std::min(firstPixel(b), w);
        return from < to;
    }

    // The pixels of a row beside the level middle. By an upright side a column is the same in every row but for its texture.
    void columns(Layer& l, int y, int from, int to, uint32_t* row, Ground* ground) {
        const Part& p = l.part;
        const bool upright = from < to && l.uniform && p.fade.empty() && p.opacity >= 1 && !p.blend && p.outline.upright(py(y), std::max(l.surface->band(), 2 / s));
        if (!upright) {
            for (int x = from; x < to; ++x) pixel(l, x, y, row[x], ground ? ground + x : nullptr);
            return;
        }
        if (l.sides.empty()) l.sides.resize((size_t)(l.x1 - l.x0));
        for (int x = from; x < to; ++x)
            if (Layer::Side& q = l.sides[(size_t)(x - l.x0)]; !q.fixed) {
                const Spot at = p.outline.at(px(x), py(y), 1 / s);
                q.outside = at.in * s < -1 || at.open * s < -1;
                if (!q.outside) settle(l, at, px(x), py(y), q, x - l.x0);
                q.fixed = true;
            }
        for (int x = from; x < to;) {
            const Layer::Side* q = &l.sides[(size_t)(x - l.x0)];
            if (!q->outside && q->look == kNone) {
                pixel(l, x, y, row[x], ground ? ground + x : nullptr);
                l.sides[(size_t)(x - l.x0)].fixed = true;
                ++x;
                continue;
            }
            if (q->outside) { ++x; continue; }
            if (q->look == kSeveral) {
                Rgb sum;
                for (size_t m = 0, n = l.looks.size(); m < n; ++m) {
                    const Lit& t = l.lits[(size_t)(x - l.x0) * n + m];
                    if (t.tint.g != 0 || t.plain.g != 0 || t.tint.r != 0 || t.tint.b != 0) sum = sum + t.plain + t.tint * shown(*l.looks[m], x, y, q->normal);
                }
                put(l, *q, sum, x, y, row[x], ground ? ground + x : nullptr);
                ++x;
                continue;
            }
            Look& k = *l.looks[(size_t)q->look];
            const Patches* patches = l.surface->materials()[(size_t)q->look]->patches.get();
            auto leans = [&](const Layer::Side& o) { return patches && patches->bend != 0 && o.slope != 0; };   // each column looks the patches up elsewhere
            if (leans(*q)) {
                put(l, *q, q->lit.plain + q->lit.tint * shown(k, x, y, q->normal), x, y, row[x], ground ? ground + x : nullptr);
                ++x;
                continue;
            }
            int end = x + 1;
            for (const Layer::Side* o = q + 1; end < to && o->fixed && !o->outside && o->look == q->look && !leans(*o); ++o) ++end;
            levels.resize((size_t)w);
            const float* hue = k.row(y, x, end, levels.data());
            const Rgb *c = k.colours(), *d = k.colours(1);
            for (; x < end; ++x, ++q) {
                const int i = levels[(size_t)x];
                put(l, *q, q->lit.plain + q->lit.tint * (hue && hue[x] > 0 ? mix(c[i], d[i], hue[x]) : c[i]), x, y, row[x], ground ? ground + x : nullptr);
            }
        }
    }

    // Leaves out the ends of a run of pixels by a level side where another side shows in them too.
    void creased(const Layer& l, int y, int& a, int& b) const {
        Spot past;
        float off;
        auto at = [&](int x) { return l.uniform && l.part.outline.crease(px(x), py(y), kSoft * e.light.filter / 2 / s, past, off); };
        while (a < b && at(a)) ++a;
        while (a < b && at(b - 1)) --b;
    }

    void part(Layer& l, int y, int from, int to, uint32_t* row, Ground* ground) {
        from = std::max(from, l.x0), to = std::min(to, l.x1);
        if (from >= to) return;
        if (l.thin) {
            for (int x = from; x < to; ++x) pixel(l, x, y, row[x], ground ? ground + x : nullptr);
            return;
        }
        int a, b;
        float fa, fb;
        Spot spot{};
        const Spot* same = nullptr;
        const float band = l.surface->band();
        if (!filled(l, y, band, a, b)) {
            if (l.part.outline.even(py(y), fa, fb, spot) && spot.in < band) a = firstPixel(fa), b = firstPixel(fb), same = &spot, creased(l, y, a, b);
            else a = b = to;
        }
        a = std::clamp(a, from, to), b = std::clamp(b, a, to);
        columns(l, y, from, a, row, ground);
        run(l, y, a, b, same, row, ground);
        columns(l, y, b, to, row, ground);
    }

    // Whether it throws a shadow into the tile. A part that fills the tile does too: past its round corners, and under it where it is see-through.
    static bool throws(const Layer& l) { return l.reach > 0 && l.sx1 > l.sx0 && l.sy1 > l.sy0; }

    void shadow(const Layer& l, int y, int from, int to, uint32_t* row, const Ground* ground) const {
        from = std::max(from, l.sx0), to = std::min(to, l.sx1);
        int a = to, b = to;
        if (l.opaque) filled(l, y, l.solid, a, b, l.whole);   // none of it shows under the part itself
        const Layer::Shade::Row* kept = l.shade && y - l.uy < (int)l.shade->rows.size() ? &l.shade->rows[(size_t)(y - l.uy)] : nullptr;
        for (int x = from; x < to; ++x) {
            if (x == a && b > a) x = b;
            if (x >= to) break;
            const float strong = l.part.shadowBy.empty() ? l.part.shadow : faded(l.part.shadowBy, l, px(x), py(y), l.part.outline.at(px(x), py(y)));
            if (strong <= 0) continue;
            const float g = ground ? ground[x].height : 0;
            auto light = [&](const Outline& o, float fx, float fy) { return shadowed(e.light, o, l.part.profile, fx, fy, g, l.reach, kSoft * e.light.filter / s, l.through); };
            const int c = x - l.ux, i = !kept || c < kept->from ? c : c >= kept->to ? c - kept->to + kept->from : -1;
            float got;
            if (kept && i >= 0 && i < l.uw - kept->to + kept->from)
                got = l.shade->light(kept->start + (size_t)i, g, [&] { return light(l.shade->outline, l.shade->x + (float)(x - l.ux) / s, l.shade->y + (float)(y - l.uy) / s); });
            else got = light(l.part.outline, px(x), py(y));
            const float left = 1 - (1 - got) * strong;
            if (left < 0.999f) lay(row[x], {}, {left, left, left}, 1 - left, 1);
        }
    }

    // The lowest that a part's surface lies anywhere in a box.
    static float lowest(const Part& p, const Box& b) {
        float in = 0, slope;
        if (p.outline.tilts()) return -1e9f;
        if (p.shape.kind == Shape::Rect || p.shape.kind == Shape::Circle) {   // nowhere in the box is nearer to such an outline than at a corner of it
            in = std::min({p.outline.in(b.x0, b.y0), p.outline.in(b.x1, b.y0), p.outline.in(b.x0, b.y1), p.outline.in(b.x1, b.y1)});
            in = std::max(in / std::max(1.0f, *std::max_element(p.shape.sides.begin(), p.shape.sides.end())), 0.0f);
        }
        float low = p.profile.at(in, slope);
        for (const auto& q : p.profile.points)
            if (q[0] >= in) low = std::min(low, q[1]);
        return low;
    }

    // How far inside a cut hides what is under it when that is nowhere lower than `ground`; -1: nowhere.
    static float deeper(const Layer& l, float ground) {
        const auto& points = l.part.profile.points;
        if (l.part.outline.tilts()) return -1;
        size_t k = points.size();
        while (k > 0 && points[k - 1][1] <= ground) --k;   // the first of the last points that are all below it
        if (k == points.size()) return -1;
        const float wide = std::max(1.0f, *std::max_element(l.part.shape.sides.begin(), l.part.shape.sides.end()));
        return std::max(l.solid, points[k][0] * wide + l.whole);
    }

    // Has parts [first, last) of a tile stand where they are in it. Those that share a light take a copy each. lit: ready to draw.
    std::vector<Layer*> stand(const Parts& parts, size_t first, size_t last, bool lit = false) {
        std::vector<Layer*> list;
        std::vector<const Surface*> taken;
        for (size_t i = first; i < last; ++i) {
            if (!parts[i]) continue;
            Layer& l = layer(*parts[i]);
            list.push_back(&l);
            if (!l.shows) continue;
            if (std::find(taken.begin(), taken.end(), l.surface.get()) != taken.end()) l.surface = std::make_shared<Surface>(*l.surface);
            l.surface->stand(l.part.place);
            taken.push_back(l.surface.get());
            if (lit && l.surface->prepare() && e.light.areas.empty())
                if (auto& k = shared.kept["light " + rig + l.part.body]; !k) k = std::make_shared<Surface>(*l.surface);
        }
        return list;
    }

    // Draws parts [first, last) of a tile inside a box.
    void draw(const Parts& parts, size_t first, size_t last, const Bounds& box, int tile) {
        const std::vector<Layer*> list = stand(parts, first, last, true);
        // How far inside each part hides what is under it, px; below 0: nowhere. A cut does where it is deeper than anything
        // before it can be there. Heights count only while a cut or a shadow is to come.
        std::vector<float> hides(list.size());
        size_t heighted = 0;
        for (size_t i = 0; i < list.size(); ++i) {
            const Layer& l = *list[i];
            hides[i] = l.opaque && !(first > 0 && l.cuts) ? l.solid : -1;
            if (hides[i] >= 0 && l.cuts) {
                float ground = 0;
                for (size_t j = 0; j < i; ++j)
                    if (const Layer& k = *list[j]; k.x0 < l.x1 && l.x0 < k.x1 && k.y0 < l.y1 && l.y0 < k.y1) ground = std::min(ground, lowest(k.part, l.part.outline.box()));
                hides[i] = deeper(l, ground - kLevel);
            }
            if (l.cuts || throws(l)) heighted = i + 1;
        }
        if (!keepHeights) heights.assign((size_t)w, 0);
        const int64_t area = (int64_t)(box.x1 - box.x0) * (box.y1 - box.y0);
        int most = (int)std::min<int64_t>(shared.threads, area / kShare);
        if (most > 1) most = std::min(most, (int)std::thread::hardware_concurrency());   // asking takes a while
        if (most < 2 || keepHeights) {
            rows(list, hides, heighted, box, tile);
            return;
        }
        // Each thread takes the next few rows and draws them with a copy of all that changes on the way.
        std::atomic<int> next{box.y0};
        auto work = [&](Drawing& d, const std::vector<Layer*>& own) {
            for (int y; (y = next.fetch_add(kRows)) < box.y1;) d.rows(own, hides, heighted, {box.x0, y, box.x1, std::min(y + kRows, box.y1)}, tile);
        };
        struct Hand { std::unique_ptr<Drawing> drawing; std::vector<Layer*> list; std::thread thread; };
        std::vector<Hand> hands((size_t)most - 1);
        for (Hand& h : hands) {
            h.drawing = copy(list, h.list);
            try { h.thread = std::thread([&work, &h] { work(*h.drawing, h.list); }); } catch (const std::system_error&) { break; }   // no more to be had: the others do it
        }
        work(*this, list);
        for (Hand& h : hands)
            if (h.thread.joinable()) h.thread.join();
    }

    // Another drawing of the same picture with layers of its own, for another thread.
    std::unique_ptr<Drawing> copy(const std::vector<Layer*>& list, std::vector<Layer*>& own) const {
        auto d = std::make_unique<Drawing>(e, s, shared);
        d->out = out, d->step = step;
        d->heights.assign((size_t)w, 0);
        for (const auto& [m, l] : looks) d->looks[m] = std::make_unique<Look>(*l);
        for (const Layer* l : list) {
            auto c = std::make_unique<Layer>(*l);
            for (Look*& k : c->looks)
                if (k) for (const auto& [m, had] : looks) if (had.get() == k) { k = d->looks[m].get(); break; }
            own.push_back(c.get());
            d->layers[&l->part] = std::move(c);
        }
        return d;
    }

    void rows(const std::vector<Layer*>& list, const std::vector<float>& hides, size_t heighted, const Bounds& box, int tile) {
        Runs open, next;
        std::vector<Runs> show(list.size());
        for (int y = box.y0; y < box.y1 && !(shared.stop && *shared.stop); ++y) {
            uint32_t* row = pixels(tile, y);
            Ground* ground = keepHeights ? heights.data() + (size_t)y * w : heights.data();
            if (!keepHeights) std::fill(heights.begin(), heights.end(), 0.0f);
            open.assign(1, {box.x0, box.x1});
            for (size_t i = list.size(); i-- > 0;) {   // from the top down: what each part has left to show
                const Layer& l = *list[i];
                show[i] = open;
                int a, b;
                if (hides[i] < 0 || y < l.y0 || y >= l.y1 || !filled(l, y, hides[i], a, b, l.cuts ? hides[i] : l.whole)) continue;
                next.clear();
                for (const auto& r : open) {
                    if (r.first < std::min(a, r.second)) next.push_back({r.first, std::min(a, r.second)});
                    if (std::max(b, r.first) < r.second) next.push_back({std::max(b, r.first), r.second});
                }
                std::swap(open, next);
            }
            for (size_t i = 0; i < list.size(); ++i) {
                Layer& l = *list[i];
                if (y < l.sy0 || y >= l.sy1) continue;
                Ground* g = keepHeights || i < heighted ? ground : nullptr;
                for (const auto& r : show[i]) {
                    if (throws(l)) shadow(l, y, r.first, r.second, row, g);
                    if (l.shows && y >= l.y0 && y < l.y1) part(l, y, r.first, r.second, row, g);
                }
            }
        }
    }
};

class Tiles : public Strip {
public:
    Element e;
    Tiles(double scale, Shared& shared) : scale(scale), shared(shared) {}

    // The image's size and tiles; false when it would be empty or far too large.
    bool measure(Image& out) const {
        const int n = (int)e.tiles.size(), w = e.pixels(scale)[2], h = e.pixels(scale)[3];
        if (w <= 0 || h <= 0 || (int64_t)w * h * n > 1 << 27) return false;
        out.w = e.axisX ? w * n : w, out.h = e.axisX ? h : h * n;
        out.tiles = n, out.axisX = e.axisX, out.sliced = e.sliced, out.moves = e.moves;
        out.size[0] = e.w, out.size[1] = e.h;
        for (size_t i = 0; i < 4; ++i) out.slice[i] = (int)std::lround(e.slice[i] * (float)scale);
        out.px = {};
        return true;
    }

    bool readAll(std::string& error) override {
        for (size_t k = 0; k < e.tiles.size(); ++k)
            if (!readTile(e, k, error)) return false;
        return true;
    }

    bool draw(int tile, Image& out, std::string& error) override {
        if (out.px.empty()) out.px.resize((size_t)out.w * out.h);
        if (!drawing) drawing = std::make_unique<Drawing>(e, scale, shared), left = e.tiles.size();
        const bool right = readTile(e, (size_t)tile, error);
        if (!right) e.tiles[(size_t)tile] = e.tiles[0], e.recolour[(size_t)tile] = e.recolour[0];
        drawing->tile((size_t)tile, out);
        if (e.recolour[(size_t)tile]) drawing->recolour((size_t)tile);
        if (--left == 0) drawing = nullptr, e.tiles.clear();
        return right;
    }

private:
    double scale;
    Shared& shared;
    size_t left = 0;
    std::unique_ptr<Drawing> drawing;
};

} // namespace

bool draw(const Files& files, const std::string& name, double scale, Image& out, Shared* shared, std::string* error) {
    Shared alone;
    if (!shared) shared = &alone;
    Image img;
    const auto e = read(files, name, scale, img, *shared, error);
    std::string wrong;
    if (!e || !e->readAll(wrong)) {
        if (error && e) *error = wrong;
        return false;
    }
    for (int k = 0; k < img.tiles; ++k) e->draw(k, img, wrong);
    out = std::move(img);
    return true;
}

std::shared_ptr<Strip> read(const Files& files, const std::string& name, double scale, Image& out, Shared& shared, std::string* error) {
    auto t = std::make_shared<Tiles>(scale, shared);
    std::string wrong;
    const bool found = readElement(files, name, scale, shared, t->e, wrong);
    if (error) *error = wrong;
    return found && t->measure(out) ? t : nullptr;
}

} // namespace hollow::paint
