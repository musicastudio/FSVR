// The light on a face, and the tables that a part's pixels are read from.
#include "light.h"

namespace hollow::paint {
namespace {

constexpr float kPi = 3.14159265f, kDegrees = 180 / kPi;
constexpr float kPlain = 0.04f;                 // what a non-metal reflects head on
constexpr float kPixel = 0.277f;                // the pixel filter's deviation, pixels to one of its width (Blackman-Harris, as Cycles has it)
constexpr float kStep = 0.24f;                  // pixels from one point of a table to the next, at most, to one of the filter's width
constexpr int kPoints = 7;                      // points across a profile, at least
constexpr float kFacing = 7.5f, kTurn = 27.0f;  // degrees from one node to the next, and from one turn of a turning shape to the next
constexpr float kFade = 0.5f;                   // from this share of its reach on a shadow fades out
constexpr int kSky = 64, kGrid = 8;             // directions the sky is asked in; cells across a level middle

float fifth(float v) { return v * v * v * v * v; }
float mixed(float a, float b, float t) { return a + (b - a) * t; }
Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

} // namespace

// A lamp as it lies, and four points on it (Gauss's two a side) as they look from a place: what the shading and the rim both ask for.
struct Lamp {
    Vec x, y;               // half sides
    explicit Lamp(const Area& l) {
        const Vec u = l.dir.x * l.dir.x + l.dir.y * l.dir.y > 1e-12f ? unit({-l.dir.y, l.dir.x, 0}) : Vec{1, 0, 0};
        x = u * (l.w / 2), y = cross(l.dir, u) * (l.h / 2);
    }
};

namespace {

struct View {
    float x[4], y[4], z[4], away[4];   // directions, and one over the distances
    View(const Area& l, const Lamp& f, Vec at) {
        const Vec m = l.at - at, a = f.x * 0.57735f, b = f.y * 0.57735f;
        const float s[4] = {-1, 1, -1, 1}, t[4] = {-1, -1, 1, 1};
        for (int i = 0; i < 4; ++i) x[i] = m.x + a.x * s[i] + b.x * t[i], y[i] = m.y + a.y * s[i] + b.y * t[i], z[i] = m.z + a.z * s[i] + b.z * t[i];
        for (int i = 0; i < 4; ++i) away[i] = 1 / std::sqrt(x[i] * x[i] + y[i] * y[i] + z[i] * z[i]);
        for (int i = 0; i < 4; ++i) x[i] *= away[i], y[i] *= away[i], z[i] *= away[i];
    }
};

// The share of a rough mirror's facets (GGX, a2 its roughness to the fourth) whose slopes lie inside a four-sided figure,
// given by its sides: how far each passes from the origin, where along it that is, and its length. It is exact, side by
// side, so a lamp's reflection gets the soft outline its roughness gives it, with nothing sampled.
struct Figure { float off[4], from[4], length[4]; };
float facets(const Figure& q, float a2) {
    float part[4];
    for (int i = 0; i < 4; ++i) {
        const float r2 = q.off[i] * q.off[i] + a2, r = std::sqrt(r2);
        const float y = q.length[i] * r, x = r2 + q.from[i] * (q.from[i] + q.length[i]), ax = std::fabs(x);   // the angle of (x, y), to 0.0004
        const float t = (ax < y ? ax : y) / (ax < y ? y : ax), s = t * t;
        float a = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * t + t;
        a = y > ax ? kPi / 2 - a : a;
        a = x < 0 ? kPi - a : a;
        part[i] = q.off[i] / r * a;
    }
    return std::fabs(part[0] + part[1] + part[2] + part[3]) / (2 * kPi);
}

Lit areaShine(const Area& l, const Lamp& f, const View& v, const Material& m, Vec n, Vec at, const std::array<float, 3>& open, float spread, Vec eye) {
    float lands = 0, facing = 0;   // the light on the surface over the lamp's radiance; how squarely the surface faces it
    for (int i = 0; i < 4; ++i) {
        const float c = std::max(0.0f, n.x * v.x[i] + n.y * v.y[i] + n.z * v.z[i]);
        lands += c * std::max(0.0f, -(l.dir.x * v.x[i] + l.dir.y * v.y[i] + l.dir.z * v.z[i])) * v.away[i] * v.away[i];
        facing += c / 4;
    }
    if (facing <= 0) return {};
    const Vec half = unit(unit(l.at - at) + eye);   // the facet that mirrors the lamp's middle to the eye
    const float across = dot(half, eye), graze = fifth(1 - across), plain = kPlain + (1 - kPlain) * graze, under = 1 - m.coat * kPlain;
    float tint = (1 - m.metallic) * (1 - kPlain) * open[0] * lands * l.w * l.h / 4 / kPi, white = 0, coat = 0;
    if (l.reflected) {
        const Vec t = unit(std::fabs(n.x) < 0.9f ? Vec{0, n.z, -n.y} : Vec{-n.z, 0, n.x}), b = cross(n, t);
        const Vec c = l.at - at;
        const float side[4] = {-1, 1, 1, -1}, end[4] = {-1, -1, 1, 1};
        float u[5], w[5];   // the slopes of the facets that mirror the lamp's corners
        for (int i = 0; i < 4; ++i) {
            const float x = c.x + f.x.x * side[i] + f.y.x * end[i], y = c.y + f.x.y * side[i] + f.y.y * end[i], z = c.z + f.x.z * side[i] + f.y.z * end[i];
            const float k = 1 / std::sqrt(x * x + y * y + z * z), hx = x * k + eye.x, hy = y * k + eye.y, hz = z * k + eye.z, g = 1 / std::max(0.02f, hx * n.x + hy * n.y + hz * n.z);
            u[i] = (hx * t.x + hy * t.y + hz * t.z) * g, w[i] = (hx * b.x + hy * b.y + hz * b.z) * g;
        }
        u[4] = u[0], w[4] = w[0];
        Figure s;
        for (int i = 0; i < 4; ++i) {
            const float ex = u[i + 1] - u[i], ey = w[i + 1] - w[i], len = std::sqrt(ex * ex + ey * ey) + 1e-9f, one = 1 / len;
            s.off[i] = (u[i] * w[i + 1] - w[i] * u[i + 1]) * one, s.from[i] = (u[i] * ex + w[i] * ey) * one, s.length[i] = len;
        }
        const float nv = std::max(0.05f, dot(n, eye)), bend = across / (nv * std::max(0.05f, dot(n, half)));
        auto lobe = [&](float roughness) {   // with Smith's shadowing, both ways together
            const float a2 = roughness * roughness * roughness * roughness + 2 * spread * spread;
            auto lambda = [&](float c) { return std::sqrt(1 + a2 * (1 - c * c) / (c * c)); };
            return facets(s, a2) * bend * 2 / (lambda(nv) + lambda(std::min(facing, 1.0f)));
        };
        const float rough = open[1] * lobe(m.roughness);
        tint += m.metallic * (1 - graze) * rough;
        white = (m.metallic * graze + (1 - m.metallic) * plain) * rough;
        if (m.coat > 0) coat = open[2] * m.coat * plain * lobe(m.coatRoughness);
    }
    const Rgb radiance = l.power * (1 / (kPi * l.w * l.h));
    return {radiance * (white * under + coat), radiance * (tint * under)};
}

// eye: where it is seen from. bounce: the share of the light kept out that the walls get to pass on.
Lit shineOn(const Light& l, const std::vector<Lamp>& lamps, const View* views, const Material& m, Vec n, Vec at, const Open& open, float spread, Vec eye, float bounce) {
    if (m.glow) return {{}, {1, 1, 1}};
    // Of the light that is kept out, what the walls round the point pass on: the share that the material reflects, of the
    // part of it that reaches a wall.
    const float own = (m.metallic + (1 - m.metallic) * (1 - kPlain)) * bounce, plainly = (kPlain * (1 - m.metallic) + kPlain * m.coat) * bounce;
    const Rgb walls = m.colour * own + Rgb{plainly, plainly, plainly};
    auto got = [&](float share) { return walls * (1 - share) + Rgb{share, share, share}; };
    // shortcut: what walls pass on of an area lamp has no colour of theirs, until a deep bright cut under lamps looks wrong
    auto grey = [&](float share) { return mixed((walls.r + walls.g + walls.b) / 3, 1, share); };
    // The sky's radiance towards y is middle - slope * y. Its light on a matt face keeps 2/3 of the slope.
    const Rgb middle = (l.sky.high + l.sky.low) * 0.5f, slope = (l.sky.high + l.sky.low * -1) * 0.5f;
    Rgb light = (middle + slope * (-2.0f / 3 * n.y)) * got(open.sky[0]);
    for (size_t i = 0; i < l.suns.size(); ++i) light = light + l.suns[i].power * got(open.suns[i]) * (std::max(0.0f, dot(n, l.suns[i].dir)) / kPi);
    // The mirror direction's y, and how much of the slope a rough mirror keeps (fitted to GGX seen from above).
    const float a = m.roughness * m.roughness, keep = 1 - 1.507f * a * a / (a + 0.1107f);
    const float nv = dot(n, eye);
    const Rgb mirrored = middle + slope * ((-2 * nv * n.y + eye.y) * keep), rough = (open.y > 1 ? mirrored : middle + slope * -open.y) * got(open.sky[1]);
    // At a glancing angle everything mirrors more, a rough face less so.
    const float graze = fifth(1 - std::clamp(nv, 0.0f, 1.0f)) * (1 - m.roughness) * (1 - m.roughness), plain = kPlain + (1 - kPlain) * graze, under = 1 - m.coat * plain;
    Lit out{rough * ((graze * m.metallic + plain * (1 - m.metallic)) * under) + mirrored * got(open.sky[2]) * (m.coat * plain),
            rough * ((1 - graze) * m.metallic * under) + light * ((1 - plain) * (1 - m.metallic) * under)};
    for (size_t i = 0; i < l.areas.size(); ++i) {
        const auto& o = open.areas[i];
        out = out + areaShine(l.areas[i], lamps[i], views[i], m, n, at, {grey(o[0]), grey(o[1]), grey(o[2])}, spread, eye);
    }
    return out;
}

constexpr size_t kLamps = 4;   // as many as Open has room for
struct Views {                 // of all lamps from one place
    alignas(View) unsigned char room[kLamps * sizeof(View)] = {};
    Views(const Light& l, const std::vector<Lamp>& lamps, Vec at) { for (size_t i = 0; i < l.areas.size(); ++i) new (room + i * sizeof(View)) View(l.areas[i], lamps[i], at); }
    const View* all() const { return reinterpret_cast<const View*>(room); }
};

constexpr Vec kAbove{0, 0, 1};

} // namespace

Lit shine(const Light& l, const Material& m, Vec n, Vec at, const Open& open, float spread) {
    const std::vector<Lamp> lamps(l.areas.begin(), l.areas.end());
    return shineOn(l, lamps, Views(l, lamps, at).all(), m, n, at, open, spread, kAbove, l.bounce);
}

// ---- what a rim keeps out -------------------------------------------------------------------------

// The rim of a cut: its outline at the height of what it is cut into, or, by itself, a long straight edge.
struct Rim {
    const Outline* outline;
    float height;
    Vec out{};           // the straight edge: which way it faces, and how far inside it (0, 0) lies
    float in = 0;
    std::array<float, 2> tilt{};   // of a rim that isn't level

    float over(Vec at) const { return height + (tilt[0] != 0 || tilt[1] != 0 ? outline->lift(at.x, at.y) : 0) - at.z; }

    // The share of the light from direction d that gets past it to a point; wide: how far apart, in radians, the light's edges stand.
    float open(Vec at, Vec d, float wide) const { return open(at, over(at), d, wide); }
    float open(Vec at, float down, Vec d, float wide) const {   // down: over(at)
        const float rise = d.z - (tilt[0] * d.x + tilt[1] * d.y);   // how fast the ray gets away from the rim's plane
        if (down <= 0) return 1;
        if (rise <= 1e-3f) return 0;
        const float t = down / rise, x = at.x + d.x * t, y = at.y + d.y * t;
        const float inside = outline ? outline->in(x, y) : in - out.x * x - out.y * y;
        return std::clamp(inside / std::max(wide * t / rise, 1e-3f) + 0.5f, 0.0f, 1.0f);
    }
};

namespace {

// How strongly light from direction d is mirrored to the eye, by the facets (GGX) that lie half way between, for two deviations of their slopes.
std::array<float, 2> facet(Vec n, Vec d, float a, float b) {
    const float z = d.z + 1, one = 1 / std::sqrt(std::max(2 * z, 1e-6f)), c = (d.x * n.x + d.y * n.y + z * n.z) * one;   // |d + up| squared is 2 + 2 d.z
    if (c <= 0) return {};
    const float k = c * c * (a * a - 1) + 1, q = c * c * (b * b - 1) + 1, by = c / std::max(z * one, 0.05f);
    return {a * a * by / (k * k), b * b * by / (q * q)};
}

// How much of the light gets past the rim to a point of the cut's surface. Each kind of light is asked for where it comes
// from: a matt surface gathers it from everywhere, a reflection from round the mirror's direction, the wider the rougher.
// sky: what it leaves of the sky, when that is known already (its first is negative when it isn't, and is then set).
// kept: gets the middle of what is kept out of a reflection, when the sky isn't known.
Open past(const Light& l, const std::vector<Lamp>& lamps, const View* views, const Material& m, const Rim& rim, Vec at, Vec n, std::array<float, 3>& sky, Vec* kept = nullptr) {
    static const std::array<Vec, kSky> around = [] {   // evenly over the whole sphere
        std::array<Vec, kSky> d;
        for (int i = 0; i < kSky; ++i) {
            const float z = 1 - (2 * (float)i + 1) / kSky, r = std::sqrt(1 - z * z), a = 2.39996323f * (float)i;
            d[(size_t)i] = {r * std::cos(a), r * std::sin(a), z};
        }
        return d;
    }();
    const float gap = std::sqrt(4 * kPi / kSky);       // between two of them, radians
    Open o;
    const float below = rim.over(at);
    if (below <= 0) return o;
    const Vec mirror{2 * n.z * n.x, 2 * n.z * n.y, 2 * n.z * n.z - 1};
    const float rough = m.roughness * m.roughness, coat = m.coatRoughness * m.coatRoughness;   // the deviation of the facets' slopes; a reflection turns twice as far
    if (sky[0] < 0) {
        float all[2] = {}, got[2] = {};
        const bool faces = rim.out.x != 0 || rim.out.y != 0;
        for (const Vec& q : around) {   // turned with the edge, so that it comes out the same whichever way that faces
            const Vec d = faces ? Vec{rim.out.x * q.x - rim.out.y * q.y, rim.out.y * q.x + rim.out.x * q.y, q.z} : q;
            const float c = dot(d, n);
            if (c <= 0) continue;
            const float w = facet(n, d, rough, rough)[0], s = rim.open(at, below, d, gap);
            all[0] += c, got[0] += c * s, all[1] += w, got[1] += w * s;
        }
        if (kept) {
            // Walls that show each other ask round the mirror's direction only, by facets drawn from the material's own spread, so that
            // each counts alike; the rim is as soft as they stand apart there.
            const float a = std::max(rough, 1e-3f);
            const Vec out = faces ? rim.out : Vec{1, 0, 0}, x = unit(out + n * -dot(out, n)), y = cross(n, x);
            all[1] = got[1] = 0;
            float toward = 0;
            for (int i = 0; i < kSky; ++i) {
                const float u = ((float)i + 0.5f) / kSky, c = std::sqrt((1 - u) / (1 + (a * a - 1) * u)), r = std::sqrt(1 - c * c), t = 2.39996323f * (float)i;
                const Vec h = x * (r * std::cos(t)) + y * (r * std::sin(t)) + n * c, d = h * (2 * h.z) + Vec{0, 0, -1};
                if (h.z <= 0 || dot(d, n) <= 0) continue;
                const float s = rim.open(at, below, d, gap / std::sqrt(facet(n, d, a, a)[0]));
                all[1] += 1, got[1] += s, *kept = *kept + d * (1 - s), toward += d.y * s;
            }
            o.y = got[1] > 0 ? toward / got[1] : 0;
        }
        sky = {got[0] / all[0], all[1] > 0 ? got[1] / all[1] : 1, rim.open(at, mirror, std::max(2 * coat, 0.02f))};
    }
    o.sky = sky;
    for (size_t i = 0; i < l.suns.size(); ++i) o.suns[i] = rim.open(at, l.suns[i].dir, std::max(l.suns[i].angle / kDegrees, 0.02f));
    for (size_t i = 0; i < l.areas.size(); ++i) {
        const Area& a = l.areas[i];
        const Lamp& f = lamps[i];
        const View& v = views[i];
        const float half = (a.w + a.h) / 4 * (v.away[0] + v.away[1] + v.away[2] + v.away[3]) / 4;   // half as wide as it looks, radians
        float sum[3] = {1e-9f, 1e-9f, 1e-9f}, gets[3] = {};   // over the lamp's points, each as much as the surface sends of it to the eye
        bool any = false;
        for (int k = 0; k < 4; ++k) {
            const Vec d{v.x[k], v.y[k], v.z[k]};
            const float c = dot(d, n);
            if (c <= 0) continue;
            any = true;
            const auto w = facet(n, d, rough, coat);
            const float s = rim.open(at, below, d, half);
            sum[0] += c, sum[1] += w[0], sum[2] += w[1], gets[0] += c * s, gets[1] += w[0] * s, gets[2] += w[1] * s;
        }
        if (!any) continue;   // the surface faces away from it
        // What a mirror shows is the lamp's point nearest to its ray; the wider the reflection, the more of the lamp it takes in.
        Vec aim = a.at;
        const float down = dot(mirror, a.dir);
        if (down < -1e-3f) {
            const Vec d = at + mirror * (dot(a.at - at, a.dir) / down) - a.at;
            for (const Vec& s : {f.x, f.y}) aim = aim + s * std::clamp(dot(d, s) / dot(s, s), -1.0f, 1.0f);
        }
        const Vec to = unit(aim - at);
        // A coat's reflection, sharper than the lamp, shows a patch of it, round the point the mirror aims at.
        const float wide = 2 * coat, sharp = half * half / (half * half + wide * wide), patch = rim.open(at, to, wide * std::sqrt(sharp));
        const float got[3] = {gets[0] / sum[0], gets[1] / sum[1], mixed(gets[2] / sum[2], patch, sharp)};
        for (size_t k = 0; k < 3; ++k) o.areas[i][k] = mixed(got[k], 1, a.through[k]);
    }
    return o;
}

bool alike(const Place& a, const Place& b) { return a.c == b.c && a.s == b.s && a.dx == b.dx && a.dy == b.dy; }
float turnOf(const Place& p) { return std::atan2(p.s, p.c) * kDegrees; }
Place turnedTo(float degrees, std::array<float, 2> about) {
    const float c = std::cos(degrees / kDegrees), s = std::sin(degrees / kDegrees), x = about[0], y = about[1];
    return {c, s, x - c * x + s * y, y - s * x - c * y};
}

} // namespace

// ---- the tables -----------------------------------------------------------------------------------

Surface::Surface(const Light& l, const Shape& sh, const Place& p, const Profile& pr, std::vector<const Material*> lk, const std::array<float, 4>& t, float s)
    : light(l), outline(sh, p), place(p), born(p), profile(pr), looks(std::move(lk)), tone(t), scale(s) {
    for (const Material* m : looks)
        if (std::find(mats.begin(), mats.end(), m) == mats.end()) mats.push_back(m);
    float wide = 1;
    if (sh.kind == Shape::Rect) wide = *std::max_element(sh.sides.begin(), sh.sides.end());
    const float reach = profile.reach() * wide, low = profile.cuts() ? profile.points.front()[1] - profile.last() : 0;
    // A wall still takes 1/40 of a level floor's sky three times its height away.
    const float far = reach + 3 * low, edge = reach + 3 * kPixel * light.filter / scale;
    step = kStep * light.filter / scale;
    if (reach > 0) step = std::max(std::min(step, reach / kPoints), step / 3);
    for (float in = step / 2, slope; in < profile.reach(); in += step) profile.at(in, slope), steepest = std::max(steepest, 1 - 1 / std::sqrt(1 + slope * slope));
    deep = std::min(std::max(outline.tilts() ? 1e9f : far, edge), outline.deepest() + step);
    fine = (size_t)std::max(2, (int)std::ceil(std::min(edge, deep) / step));
    stride = std::max(low / 2, step);
    depths = fine + (size_t)std::max(0, (int)std::ceil((deep - (float)fine * step) / stride)) + 1;
    while (fine > 2 && depth(depths - 2) > outline.deepest()) --depths, fine = std::min(fine, depths);
    if (outline.length() <= 0) return;
    if (!even() || (profile.cuts() && outline.deepest() < far)) {
        by = Along;
        facing = std::clamp(step / std::max(outline.deepest(), 1e-3f) * kDegrees * 2, kFacing, 3 * kFacing);   // round a small end two points across it apart
        for (const auto& q : outline.nodes(facing, std::max(outline.length() / 16, step))) places.push_back(q.along);
        finder.resize(places.size() * 2 + 1);
        for (size_t i = 0, k = 0; i < finder.size(); ++i) {
            while (k + 2 < places.size() && places[k + 1] <= outline.length() * (float)i / (float)(finder.size() - 1)) ++k;
            finder[i] = (int)k;
        }
        nodes = places.size();
        own = outline.own();
        const float w = own.x1 - own.x0 + 4 * step, h = own.y1 - own.y0 + 4 * step;
        if (outline.deepest() < deep && w / step * h / step < 16 * (float)(nodes * depths)) {   // its points are only read into, so many are cheap
            by = Grid;
            across = (size_t)std::ceil(w / step) + 1, down = (size_t)std::ceil(h / step) + 1;
            cell = {step, step};
            if (outline.through(0)) across = std::clamp(across, (size_t)2, (size_t)16), cell[0] = (own.x1 - own.x0) / (float)across;
            if (outline.through(1)) down = std::clamp(down, (size_t)2, (size_t)16), cell[1] = (own.y1 - own.y0) / (float)down;
            own.x0 -= ((float)across * cell[0] - (own.x1 - own.x0)) / 2, own.y0 -= ((float)down * cell[1] - (own.y1 - own.y0)) / 2;
            for (size_t c = 0; c < across * down; ++c) {
                const auto q = p(own.x0 + ((float)(c % across) + 0.5f) * cell[0], own.y0 + ((float)(c / across) + 0.5f) * cell[1]);
                const Spot at = outline.at(q[0], q[1]);
                cells.push_back(at.in > 0 && at.open > 0 ? find(at) : Read{nodes * depths, 0, 0});
            }
        }
    } else nodes = (size_t)(360 / kFacing) + 1;
    skies = std::make_shared<std::vector<std::array<float, 3>>>();
    plain = mats.size() == 1 && mats[0]->glow && tone == std::array<float, 4>{1, 1, 1, 1};
}

// What the surface shows at one point, `in` px inside the nearest edge, which faces that way, for a piece `size` px deep.
Lit Surface::face(const Outline& o, const std::vector<Lamp>& lamps, const Rim& rim, float in, float size, float facing, float x, float y, std::array<float, 3>& sky, size_t& which) const {
    const float a = facing / kDegrees, wide = o.wide(facing), share = in / wide;
    const Vec out{std::sin(a), -std::cos(a), 0};
    float slope, side[2];
    const float h = profile.at(share, slope) + (o.tilts() ? o.lift(x, y) : 0);
    const auto tilt = o.tilt();
    slope /= wide;
    const Vec n = unit({out.x * slope - tilt[0], out.y * slope - tilt[1], 1}), p{x, y, h};
    const Material* m = looks[std::min((size_t)profile.stretch(share), looks.size() - 1)];
    which = (size_t)(std::find(mats.begin(), mats.end(), m) - mats.begin());
    for (int k = 0; k < 2; ++k) profile.at((in + (k ? 0.5f : -0.5f) * size) / wide, side[k]);
    const float spread = 0.3f * std::fabs(side[1] - side[0]) / wide / (1 + slope * slope);   // of an even run from one point to the next, the deviation is 0.29 of it
    const Views v(light, lamps, p);
    const bool mirrors = o.mirrors() && !m->glow;
    Vec kept{0, 0, 0};
    if (mirrors) sky[0] = -1;
    const Open open = profile.cuts() && !m->glow ? past(light, lamps, v.all(), *m, rim, p, n, sky, mirrors ? &kept : nullptr) : Open{};
    Lit l = shineOn(light, lamps, v.all(), *m, n, p, open, spread, kAbove, mirrors ? 0 : light.bounce);
    if (mirrors) l = l + wall(o, lamps, rim, *m, n, p, open, kept);
    if (slope != 0) {
        const float u = n.x * n.x, v = n.y * n.y, f = (tone[n.x > 0 ? 1 : 3] * u + tone[n.y > 0 ? 2 : 0] * v) / std::max(u + v, 1e-12f);
        l = l * (1 + (f - 1) * std::min((1 - n.z) / steepest, 1.0f));
    }
    return l;
}

// What a cut's other walls send to a point of it and on to the eye: what the wall shows that lies in the middle of the part of
// the point's reflection that the rim keeps out. `kept` points there.
Lit Surface::wall(const Outline& o, const std::vector<Lamp>& lamps, const Rim& rim, const Material& m, Vec n, Vec p, const Open& open, Vec kept) const {
    if (dot(kept, kept) <= 0 || dot(kept, n) <= 0) return {};
    const Vec d = unit(kept);
    const float low = profile.points.front()[1] - profile.last();
    float slope = 0;
    Spot s;
    auto over = [&](float t) {   // how far over the cut's surface the ray is there
        const Vec q = p + d * t;
        s = o.at(q.x, q.y);
        return q.z - profile.at(std::max(s.in, 0.0f) / o.wide(s.facing), slope) - (o.tilts() ? o.lift(q.x, q.y) : 0);
    };
    float from = 0, to = low / 32;
    for (int i = 0; i < 16 && over(to) > 0; ++i) from = to, to *= 1.4f;
    for (int i = 0; i < 5; ++i) (over((from + to) / 2) > 0 ? from : to) = (from + to) / 2;
    if (over(to) > low / 16) return {};   // it met nothing
    const float a = s.facing / kDegrees, wide = o.wide(s.facing);
    const auto tilt = o.tilt();
    const Vec q = p + d * to, back = d * -1, face = unit({std::sin(a) * slope / wide - tilt[0], -std::cos(a) * slope / wide - tilt[1], 1});
    if (dot(face, back) <= 0) return {};
    const Material& w = *looks[std::min((size_t)profile.stretch(std::max(s.in, 0.0f) / wide), looks.size() - 1)];
    const Views v(light, lamps, q);
    Open there;
    there.sky.fill(rim.open(q, face * (2 * dot(face, back)) - back, 2 * w.roughness * w.roughness));
    for (size_t i = 0; i < light.areas.size(); ++i) {
        const Area& l = light.areas[i];
        const float seen = rim.open(q, unit(l.at - q), (l.w + l.h) / 4 * v.all()[i].away[0]);
        for (size_t k = 0; k < 3; ++k) there.areas[i][k] = mixed(seen, 1, l.through[k]);
    }
    for (size_t i = 0; i < light.suns.size(); ++i) there.suns[i] = rim.open(q, light.suns[i].dir, std::max(light.suns[i].angle / kDegrees, 0.02f));
    const Lit shown = shineOn(light, lamps, v.all(), w, face, q, there, 0.7071f * m.roughness * m.roughness, back, 0);   // the point's own roughness blurs it once more
    const Rgb sent = (shown.plain + shown.tint * w.colour) * light.bounce;
    const float graze = fifth(1 - dot(unit(d + kAbove), kAbove)), plain = kPlain + (1 - kPlain) * graze, under = 1 - m.coat * kPlain;
    const float matt = 1 - open.sky[0], rough = 1 - open.sky[1], coat = 1 - open.sky[2];
    return {sent * ((m.metallic * graze + (1 - m.metallic) * plain) * rough * under + m.coat * plain * coat),
            sent * ((m.metallic * (1 - graze) * rough + (1 - m.metallic) * (1 - kPlain) * matt) * under)};
}

Surface::Table Surface::make(const Outline& o) const {
    const float rim = profile.points.empty() ? 0 : profile.points.front()[1];
    // The pixel filter, its deviation less what a point's own depth and reading between two of them add; a grid is read into and from.
    const float px = step * scale / light.filter, bell = std::sqrt(kPixel * kPixel - px * px * (by == Grid ? 5 : 3) / 12) / px;
    std::array<float, 14> taps;
    const int wing = std::min((int)std::ceil(2.7f * bell), (int)taps.size() - 1);
    for (int i = 0; i <= wing; ++i) taps[(size_t)i] = std::exp(-0.5f * (float)(i * i) / (bell * bell));
    const size_t all = nodes * depths;
    const size_t pieces = depths + profile.points.size();   // of a node, at most
    if (skies->empty()) skies->assign(profile.cuts() ? nodes * pieces : 1, {-1, 0, 0});
    std::vector<Outline::Node> at;
    if (by != Facing) at = o.nodes(facing, std::max(outline.length() / 16, step));
    else
        for (size_t i = 0; i < nodes; ++i) at.push_back({0, 0, 0, kFacing * (float)i});
    const std::vector<Lamp> lamps(light.areas.begin(), light.areas.end());
    Table raw(mats.size() * all);   // each material's share of a point
    for (size_t j = 0; j < nodes; ++j) {
        if (!at[j].read) continue;
        const float a = at[j].facing / kDegrees, dx = std::sin(a), dy = -std::cos(a);
        const Rim edge{by != Facing ? &o : nullptr, rim, {dx, dy, 0}, 0, o.tilt()};
        const bool like = by == Facing && j && profile.cuts() && o.wide(at[j].facing) == o.wide(at[0].facing);   // a straight edge: the same whichever way it faces
        const float wide = o.wide(at[j].facing);
        for (size_t i = 0, piece = 0, k = 0; i < depths; ++i) {
            // Where the profile has a corner or its material changes inside a point's depth, each piece counts by its length.
            const float half = i < fine ? step / 2 : 0, to = depth(i) + half;
            for (float from = depth(i) - half, end; from < to || !half; from = end, ++piece) {
                while (k < profile.points.size() && (profile.points[k][0] * wide <= from + step / 64 || (profile.smooth && mats.size() < 2))) ++k;
                end = half && k < profile.points.size() ? std::min(profile.points[k][0] * wide, to) : to;
                const float in = (from + end) / 2;
                auto& sky = (*skies)[profile.cuts() ? j * pieces + piece : 0];
                if (like) sky = (*skies)[piece];
                size_t which;
                const Lit l = face(o, lamps, edge, in, half ? end - from : step, at[j].facing, at[j].x - dx * in, at[j].y - dy * in, sky, which);
                Lit& t = raw[which * all + j * depths + i];
                t = t + l * (half ? (end - from) / step : 1);
                if (!half) { ++piece; break; }
            }
        }
    }
    if (by == Grid) {   // filtered both ways, over the points that lie inside
        const size_t count = across * down;
        Table out(mats.size() * count);
        std::vector<float> in(count, 0);
        for (size_t c = 0; c < count; ++c) {
            const Read& q = cells[c];
            if (q.at >= all) continue;
            for (size_t m = 0; m < mats.size(); ++m) {
                const Lit *a = &raw[m * all + q.at], *b = a + depths;
                out[m * count + c] = (a[0] * (1 - q.d) + a[1] * q.d) * (1 - q.u) + (b[0] * (1 - q.d) + b[1] * q.d) * q.u;
            }
            in[c] = 1;
        }
        auto blur = [&](auto* v, size_t stride, size_t n, size_t lines, size_t next) {
            std::vector<std::remove_reference_t<decltype(*v)>> line(n);
            for (size_t l = 0; l < lines; ++l) {
                auto* p = v + l * next;
                for (size_t i = 0; i < n; ++i) {
                    line[i] = {};
                    for (int k = std::max(-wing, -(int)i), last = std::min(wing, (int)(n - 1 - i)); k <= last; ++k)
                        line[i] = line[i] + p[(size_t)((int)i + k) * stride] * taps[(size_t)std::abs(k)];
                }
                for (size_t i = 0; i < n; ++i) p[i * stride] = line[i];
            }
        };
        auto both = [&](auto* v) {
            if (!outline.through(0)) blur(v, 1, across, down, across);
            if (!outline.through(1)) blur(v, across, down, across, 1);
        };
        both(in.data());
        for (size_t m = 0; m < mats.size(); ++m) {
            both(&out[m * count]);
            for (size_t c = 0; c < count; ++c) out[m * count + c] = out[m * count + c] * (in[c] > 1e-6f ? 1 / in[c] : 0);
        }
        return out;
    }
    Table out(mats.size() * all);
    for (size_t j = 0; j < nodes; ++j)
        for (size_t i = 0; i < depths; ++i) {
            const int reach = i < fine ? wing : 0, from = std::max(-reach, -(int)i), to = std::min(reach, (int)(depths - 1 - i));
            float sum = 0;
            for (int k = from; k <= to; ++k) sum += taps[(size_t)std::abs(k)];
            for (size_t m = 0; m < mats.size(); ++m) {
                const size_t q = m * all + j * depths + i;
                for (int k = from; k <= to; ++k) out[q] = out[q] + raw[(size_t)((ptrdiff_t)q + k)] * (taps[(size_t)std::abs(k)] / sum);
            }
        }
    return out;
}

// Where a point lies in the table by outline and depth.
Surface::Read Surface::find(const Spot& s) const {
    float d = s.in / step - 0.5f, u;
    if (d > (float)(fine - 1)) d = (float)(fine - 1) + (d - (float)(fine - 1)) * step / stride;
    d = std::clamp(d, 0.0f, (float)(depths - 1));
    size_t j;
    if (by != Facing) {
        j = (size_t)finder[(size_t)(std::clamp(s.along / outline.length(), 0.0f, 1.0f) * (float)(finder.size() - 1))];
        while (j + 2 < nodes && places[j + 1] < s.along) ++j;
        u = std::clamp((s.along - places[j]) / std::max(places[j + 1] - places[j], 1e-6f), 0.0f, 1.0f);
    } else {
        u = s.facing / kFacing;
        j = std::min((size_t)u, nodes - 2), u -= (float)j;
    }
    const size_t i = std::min((size_t)d, depths - 2);
    return {j * depths + i, d - (float)i, u};
}

Lit Surface::at(size_t m, const Spot& s, float x, float y) const {
    if (plain && !stale) return {{}, {1, 1, 1}};
    if (now.empty()) return {};
    Read r;
    size_t row = depths, start = m * nodes * depths;
    if (by == Grid) {
        const auto q = place.back(x, y);
        const float d = std::clamp((q[0] - own.x0) / cell[0] - 0.5f, 0.0f, (float)(across - 1)), u = std::clamp((q[1] - own.y0) / cell[1] - 0.5f, 0.0f, (float)(down - 1));
        const size_t i = std::min((size_t)d, across - 2), j = std::min((size_t)u, down - 2);
        r = {j * across + i, d - (float)i, u - (float)j}, row = across, start = m * across * down;
    } else r = find(s);
    const Lit *a = &now[start + r.at], *b = a + row;
    return (a[0] * (1 - r.d) + a[1] * r.d) * (1 - r.u) + (b[0] * (1 - r.d) + b[1] * r.d) * r.u;
}

void Surface::levels() {
    const float h = profile.last();
    const Material& m = *looks.back();
    if (light.areas.empty() || plain) { top = {shine(light, m, {0, 0, 1}, {0, 0, h})}; return; }
    top.clear();
    if (outline.deepest() <= deep) return;   // no part of it is level
    const Box b = outline.box();
    for (int y = 0; y <= kGrid; ++y)
        for (int x = 0; x <= kGrid; ++x) top.push_back(shine(light, m, {0, 0, 1}, {b.x0 + (b.x1 - b.x0) * (float)x / kGrid, b.y0 + (b.y1 - b.y0) * (float)y / kGrid, h}));
}

Lit Surface::level(float x, float y) const {
    if (top.size() < 2) return top.empty() ? Lit{} : top[0];
    const Box b = outline.box();
    const float u = std::clamp((x - b.x0) / (b.x1 - b.x0) * kGrid, 0.0f, (float)kGrid), v = std::clamp((y - b.y0) / (b.y1 - b.y0) * kGrid, 0.0f, (float)kGrid);
    const int i = std::min((int)u, kGrid - 1), j = std::min((int)v, kGrid - 1);
    const Lit* p = &top[(size_t)(j * (kGrid + 1) + i)];
    const float f = u - (float)i, g = v - (float)j;
    return (p[0] * (1 - f) + p[1] * f) * (1 - g) + (p[kGrid + 1] * (1 - f) + p[kGrid + 2] * f) * g;
}

void Surface::stand(const Place& p) {
    if (alike(p, place)) return;
    const Place before = place;
    place = p, stale = true;
    outline = outline.moved(p);
    if (by == Facing) return;
    // A shape that turns about one place comes back to the same few turns: they are lit once, and read between.
    auto same = [&](const Place& q) { const Place t = turnedTo(turnOf(q), about); return std::fabs(t.dx - q.dx) + std::fabs(t.dy - q.dy) < 0.01f; };
    if (!pivots) {
        const Place& q = std::fabs(p.s) + 1 - p.c > std::fabs(before.s) + 1 - before.c ? p : before;   // the one further round tells the place best
        const float det = 2 - 2 * q.c;
        if (det > 1e-6f) about = {(q.dx * (1 - q.c) - q.dy * q.s) / det, (q.dy * (1 - q.c) + q.dx * q.s) / det};
        pivots = det > 1e-6f && same(p) && same(before);
        if (pivots) begin = before;
    }
    turning = pivots && same(p);
}

bool Surface::prepare() {
    if (!stale) return false;
    stale = false;
    if (outline.length() <= 0) return false;
    if (plain) return levels(), false;
    if (skies->empty() && profile.cuts()) {   // whatever is asked for first, they come out the same
        Table t = make(outline.moved(born));
        if (by == Facing) now = std::move(t), lit = born;
        else if (pivots && alike(begin, born)) turns[0] = std::move(t);
        else if (!turning && alike(place, born)) return now = std::move(t), levels(), true;
    }
    if (by == Facing) {
        if (now.empty() || std::fabs(turnOf(lit) - turnOf(place)) > 1e-3f) now = make(outline), lit = place;
    } else if (!turning) now = make(outline);
    else {
        const float first = turnOf(begin), turn = turnOf(place), k = (turn - first - 360 * std::floor((turn - first) / 360 + 1e-5f)) / kTurn;
        const int from = (int)std::floor(k + 1e-3f);
        const float f = std::max(k - (float)from, 0.0f);
        auto get = [&](int i) -> const Table& {
            auto t = turns.find(i);
            if (t == turns.end()) t = turns.emplace(i, make(outline.moved(i ? turnedTo(first + (float)i * kTurn, about) : begin))).first;
            return t->second;
        };
        const Table& a = get(from);
        if (f < 1e-3f) now = a;
        else {
            const Table& b = get(from + 1);
            now.resize(a.size());
            for (size_t i = 0; i < now.size(); ++i) now[i] = a[i] * (1 - f) + b[i] * f;
        }
    }
    levels();
    return true;
}

// ---- shadows --------------------------------------------------------------------------------------

namespace {
// How much of the light from direction d the part keeps from a point on the ground, `inside` px inside its outline.
float blocked(const Outline& o, const Profile& p, Vec at, Vec d, float wide, float inside) {
    if (d.z <= 1e-3f) return 0;
    constexpr int kSteps = 6;   // heights it is looked for at
    const float high = p.highest() - at.z;
    const float aside = std::sqrt(d.x * d.x + d.y * d.y), level = p.last() >= p.highest() ? p.reach() : 1e30f;   // px inside from which on nothing is lower
    float most = 0, asked = 0;   // asked: how far off it was last looked, `inside` px inside
    for (int i = 0; i < kSteps && most < 1; ++i) {
        const float h = high * ((float)i + 0.5f) / kSteps, t = h / d.z, soft = std::max(wide * t / d.z, 0.3f);
        if (o.regular()) {   // often the way there tells enough: so far out it adds nothing, so far in it blocks all
            const float way = aside * t - asked + 0.004f;   // and more than rounding takes
            if (inside + way < (most - 0.5f) * soft) continue;
            if (inside - way > std::max(level, 0.5f * soft)) return 1;
        }
        const Spot s = o.regular() ? Spot{o.in(at.x + d.x * t, at.y + d.y * t), 0} : o.at(at.x + d.x * t, at.y + d.y * t);
        inside = s.in, asked = aside * t;
        // The edge that counts is the one at this height, a little inside the outline where the side leans.
        float in = std::min(s.in, s.open), slope;
        const float side = p.at(std::max(s.in, 0.0f) / o.wide(s.facing), slope);
        if (side < at.z + h) in = std::min(in, 0.0f) - (slope > 0 ? (at.z + h - side) / std::max(slope, 0.05f) : 0);
        most = std::max(most, std::clamp(in / soft + 0.5f, 0.0f, 1.0f));
    }
    return most;
}
} // namespace

namespace {
float shadowAt(const Light& l, const Outline& o, const Profile& p, float x, float y, const Spot& s, float ground, float reach) {
    const float high = p.highest() - ground;
    if (high <= 0) return 1;
    const Vec at{x, y, ground};
    // The part as a long wall hides this share of a level ground's sky.
    const float d = std::max(-std::min(s.in, s.open), 0.0f), away = std::hypot(std::min(s.in, 0.0f), std::min(s.open, 0.0f));
    if (away >= reach) return 1;
    auto grey = [](Rgb c) { return (c.r + c.g + c.b) / 3; };
    const float sky = grey(l.sky.low + l.sky.high) / 2;
    float all = sky, got = sky * (1 - (1 - d / std::sqrt(d * d + high * high)) / 2);
    for (const Sun& u : l.suns) {
        const float e = grey(u.power) * std::max(u.dir.z, 0.0f) / kPi;
        all += e, got += e * (1 - blocked(o, p, at, u.dir, std::max(u.angle / kDegrees, 0.02f), s.in));
    }
    for (const Area& a : l.areas) {
        const View v(a, Lamp(a), at);
        for (int i = 0; i < 4; ++i) {
            const Vec to{v.x[i], v.y[i], v.z[i]};
            const float e = grey(a.power) / (kPi * kPi) / 4 * std::max(to.z, 0.0f) * std::max(-dot(a.dir, to), 0.0f) * v.away[i] * v.away[i];
            all += e, got += e * mixed(1 - blocked(o, p, at, to, (a.w + a.h) / 4 * v.away[i], s.in), 1, a.through[0]);
        }
    }
    const float t = std::max(away / reach - kFade, 0.0f) / (1 - kFade), shows = 1 - t * t * (3 - 2 * t);
    return all > 0 ? 1 - (1 - got / all) * shows : 1;
}
} // namespace

float shadowed(const Light& l, const Outline& o, const Profile& p, float x, float y, float ground, float reach, float soft, float through) {
    Spot s = o.regular() ? Spot{o.in(x, y), 0} : o.at(x, y);
    const float open = 1 - edge(s.in, soft);   // the pixel's share beside the part
    if (s.in <= -soft / 2 || s.open < s.in || open < 1e-4f) return shadowAt(l, o, p, x, y, s, ground, reach);
    if (o.regular()) s = o.at(x, y);   // which way it faces, too
    constexpr int kTaps = 3;   // across that share, each for what the soft edge's curve gives it
    const float a = s.facing / kDegrees, wide = (soft / 2 - s.in) / kTaps;
    float beside = 0;
    for (int i = 0; i < kTaps; ++i) {
        const float in = s.in + wide * (float)i, out = in + wide / 2, bx = x + std::sin(a) * out, by = y - std::cos(a) * out;
        beside += (edge(in + wide, soft) - edge(in, soft)) / open * shadowAt(l, o, p, bx, by, o.at(bx, by), ground, reach);
    }
    const float under = (1 - open) * through;
    return under <= 0 ? beside : (beside * open + shadowAt(l, o, p, x, y, s, ground, reach) * under) / (open + under);
}

float shadowReach(const Light& l, const Profile& p, float ground) {
    const float high = std::max(p.highest() - ground, 0.0f);
    float far = 3 * high;   // past it the sky loses under 1/40
    for (const Sun& u : l.suns)
        if (u.dir.z > 0.05f) far = std::max(far, high * (std::sqrt(1 - u.dir.z * u.dir.z) / u.dir.z + u.angle / kDegrees / (u.dir.z * u.dir.z)));
    for (const Area& a : l.areas) {
        const float z = a.at.z - ground, off = std::hypot(a.at.x, a.at.y) + (a.w + a.h) / 2;   // at worst from the far side of the element
        if (z > high && a.through[0] < 1) far = std::max(far, std::min(high * off / (z - high), 8 * high));
    }
    return far;
}

} // namespace hollow::paint
