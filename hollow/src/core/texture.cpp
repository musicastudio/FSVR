// Noise, flecks, brushing and patches of light, worked out for the pixels of one element. All of it depends only on the
// place in the window and the scale, so elements that meet in the window match.
#include "texture.h"
#include <cstring>

namespace hollow::paint {
namespace {

constexpr float kDegrees = 3.14159265f / 180, kRoot2 = 1.41421356f;
constexpr float kTop = 288;              // sRGB levels the table of a material with patches reaches: white, and noise on it
constexpr float kSwing = 0.25f;          // either side of 1, the levels of any other material
constexpr float kGamma = 2.3f;           // a share of the brightness as shown is this many times that share of the light
constexpr uint32_t kSeed = 7;
constexpr int kOctaves = 3;              // of the brushing, each twice as fine, all alike
constexpr float kBroad = 0.2f;           // how much of the brushing is bands, not lines
constexpr float kLineDeviation = 0.40f;  // of three octaves of it together, before their strength

template <class T> std::string bytes(const T& v) { return std::string((const char*)&v, sizeof v); }

} // namespace

Look::Look(const Material& m, float scale, int x0, int y0, int w, int h, bool keepRows, Shared& shared) : m(m), s(scale), x0(x0), y0(y0), w(w), h(h) {
    textured = m.noise > 0 || m.flecks || m.streaks || m.patches;
    if (m.patches) perLevel = kSteps / kTop;
    else low = 1 - kSwing, perLevel = kSteps / (2 * kSwing);
    const Material* key = &m;
    auto& slot = shared.kept["colours " + bytes(key)];
    if (!slot) {
        auto t = std::make_shared<Table>();
        for (int i = 0; i < 2 && (i == 0 || m.patches); ++i) {
            t->light[i].resize(kSteps);
            size_t k = 0;
            for (int n = 0; n < kSteps; ++n) {
                const float level = low + ((float)n + 0.5f) / perLevel;
                if (!m.patches) {
                    t->light[i][(size_t)n] = m.colour * std::pow(level, kGamma);
                    continue;
                }
                const auto& ramp = m.patches->ramp;
                while (k + 2 < ramp.size() && level > ramp[k + 1].first) ++k;
                const float f = (level - ramp[k].first) / (ramp[k + 1].first - ramp[k].first);
                const Rgb c = mix(ramp[k].second, ramp[k + 1].second, f) + m.patches->hue * (float)i;
                t->light[i][(size_t)n] = Rgb{linear(std::max(c.r, 0.0f) / 255), linear(std::max(c.g, 0.0f) / 255), linear(std::max(c.b, 0.0f) / 255)} * m.colour;
            }
        }
        slot = t;
    }
    table = std::static_pointer_cast<const Table>(slot);
    even = std::clamp((int)((1 - low) * perLevel), 0, kSteps - 1);

    if (textured) {
        places = (uint32_t)std::clamp(4 * w, 4096, 1 << 14);   // each row reads it from a place of its own
        const size_t want = places + (size_t)w;
        auto& kept = shared.kept["noise"];
        auto had = std::static_pointer_cast<const std::vector<float>>(kept);
        if (!had || had->size() < want) {
            auto n = std::make_shared<std::vector<float>>(had ? *had : std::vector<float>{});
            for (size_t i = n->size(); i < want; ++i) n->push_back(Noise{kSeed}.value((int)i, -1));
            kept = n, had = n;
        }
        noise = had;
    }
    if (m.flecks) makeFlecks(*m.flecks, shared);
    if (m.streaks) makeStreaks(*m.streaks, shared);
    if (m.patches) {
        pad = (int)std::ceil(m.patches->bend * s) + 1;
        const float px = 1 / s, l = (float)(x0 - pad) * px, r = (float)(x0 + w + pad) * px, t = (float)(y0 - pad) * px, b = (float)(y0 + h + pad) * px;
        for (const auto& p : m.patches->patches) {
            const float tall = p.h + std::max(p.top, p.bottom) / 2, wide = p.w + std::max(p.left, p.right) / 2 + std::fabs(p.slant) * tall;
            if (p.x + wide < l || p.x - wide > r || p.y + tall < t || p.y - tall > b) continue;
            if (p.level != 0) light.push_back(p);
            if (p.hue != 0) hued.push_back(p);
        }
        rows.resize((size_t)(keepRows ? h + 2 * pad : 2 * pad + 8));
    }
}

// ---- flecks ---------------------------------------------------------------------------------------

void Look::makeFlecks(const Flecks& f, Shared& shared) {
    // They repeat every `tile` pixels of the window. Only what the element shows of that is made, unless it is all there already.
    tile = std::max(16, (int)std::lround(f.tile * s));
    const int left = (x0 % tile + tile) % tile, top = (y0 % tile + tile) % tile;
    auto& kept = shared.kept["flecks " + bytes(f) + bytes(s)];
    if (kept) {
        flecks = std::static_pointer_cast<const std::vector<float>>(kept);
        fleckWidth = tile, fleckLeft = left, fleckTop = top;
        return;
    }
    const int gw = std::min(tile, w), gh = std::min(tile, h);
    auto made = std::make_shared<std::vector<float>>((size_t)gw * gh, 0.0f);
    const Noise seed{kSeed};
    // Where a fleck ends, in pixels. A pixel is an average, which spreads a fleck and dims it alike.
    const float full = (float)tile, l0 = 2 * f.length * s, w0 = 2 * f.width * s, len = std::sqrt(l0 * l0 + 1), wid = std::sqrt(w0 * w0 + 1);
    const float strength = f.strength * (l0 * w0) / (len * wid);
    const int reach = std::min((int)std::ceil(std::max(len, wid)), tile / 2 - 1);
    for (int i = 0; i < f.count; ++i) {
        const uint32_t a = seed.bits(i, 1);
        const float px = (float)(a >> 16) / 65536 * full, py = (float)(a & 0xffff) / 65536 * full;
        const int cx = ((int)px - left + tile) % tile, cy = ((int)py - top + tile) % tile;
        if ((cx - reach >= gw && cx + reach < tile) || (cy - reach >= gh && cy + reach < tile)) continue;
        const uint32_t b = seed.bits(i, 2);
        const float u = (float)(b >> 16) / 65536, amp = strength * u * u * u;   // most are faint and a few bright
        const float turn = (f.angle + ((float)(b & 0xffff) / 32768 - 1) * f.scatter) * kDegrees;
        const float lx = std::sin(turn) / len, ly = -std::cos(turn) / len, tx = std::cos(turn) / wid, ty = std::sin(turn) / wid;
        const float ox = std::floor(px) + 0.5f - px, oy = std::floor(py) + 0.5f - py;
        for (int y = -reach; y <= reach; ++y) {
            const int gy = (cy + y + tile) % tile;
            if (gy >= gh) continue;
            float* row = made->data() + (size_t)gy * gw;
            const float dy = oy + (float)y;
            for (int x = -reach; x <= reach; ++x) {
                const float dx = ox + (float)x, p = dx * lx + dy * ly, q = dx * tx + dy * ty, in = 1 - p * p - q * q;
                if (in <= 0) continue;
                if (const int gx = (cx + x + tile) % tile; gx < gw) row[gx] += amp * in * in * in;
            }
        }
    }
    // A fleck of strength 1 covers pi/4 * length * width, and u cubed averages 1/4.
    const float mean = (float)f.count * strength * 0.25f * 0.78539816f * len * wid / (full * full);
    const int cells = std::max(4, (int)std::lround(f.tile / (2 * f.width)));   // the unevenness: a value to a fleck's breadth, smoothed between
    auto place = [&](int i, int from, int& cell) {
        const float u = ((float)((from + i) % tile) + 0.5f) * (float)cells / full;
        cell = std::min((int)u, cells - 1);
        return edge(u - (float)cell - 0.5f, 1);
    };
    std::vector<int> cell((size_t)gw);
    std::vector<float> part((size_t)gw), lines[2];
    for (int x = 0; x < gw; ++x) part[(size_t)x] = place(x, left, cell[(size_t)x]);
    for (int y = 0, had = -1; y < gh; ++y) {
        int cy;
        const float g = place(y, top, cy);
        if (cy != had)
            for (int e = 0; e < 2; ++e) {
                lines[e].resize((size_t)cells + 1);
                for (int c = 0; c <= cells; ++c) lines[e][(size_t)c] = f.soft * seed.value(4096 + c % cells, (cy + e) % cells);
            }
        had = cy;
        float* row = made->data() + (size_t)y * gw;
        for (int x = 0; x < gw; ++x) {
            const size_t c = (size_t)cell[(size_t)x];
            const float g0 = lines[0][c] + (lines[1][c] - lines[0][c]) * g, g1 = lines[0][c + 1] + (lines[1][c + 1] - lines[0][c + 1]) * g;
            row[x] += g0 + (g1 - g0) * part[(size_t)x] - mean;
        }
    }
    if (gw == tile && gh == tile && !left && !top) kept = made;
    flecks = made, fleckWidth = gw;
}

// ---- brushing -------------------------------------------------------------------------------------

// Lines of fine noise across the stroke, far apart along it and blended between, in octaves. A step is 1/sqrt(2) px,
// fine enough for a stroke at any angle, and whole pixels for one at 45 degrees.
void Look::makeStreaks(const Streaks& b, Shared& shared) {
    const float c = std::cos(b.angle * kDegrees) * kRoot2, n = std::sin(b.angle * kDegrees) * kRoot2;
    ux = c, uy = n, vx = n, vy = -c;
    auto span = [&](float x, float y, float& lo, float& hi) {
        lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < 4; ++i) {
            const float v = (float)(x0 + (i & 1 ? w : -1)) * x + (float)(y0 + (i & 2 ? h : -1)) * y;
            lo = std::min(lo, v), hi = std::max(hi, v);
        }
    };
    float lo, hi;
    span(ux, uy, lo, hi);
    firstAcross = (int)std::floor(lo) - 1, across = (int)std::ceil(hi) + 2 - firstAcross;
    stroke = std::max(16, (int)std::lround(32 * s));
    span(vx, vy, lo, hi);
    firstRow = (int)std::floor(lo / (float)stroke) - 1;
    const int count = (int)std::ceil(hi / (float)stroke) + 2 - firstRow;
    auto& kept = shared.kept["streaks " + bytes(b.angle) + bytes(b.width) + bytes(b.length) + bytes(s) + bytes(x0) + bytes(y0) + bytes(w) + bytes(h)];
    if (!kept) kept = std::make_shared<std::weak_ptr<const std::vector<float>>>();
    auto& had = *std::static_pointer_cast<std::weak_ptr<const std::vector<float>>>(kept);   // it is large: freed with the last that reads it
    if ((streaks = had.lock())) return;
    auto made = std::make_shared<std::vector<float>>((size_t)count * across, 0.0f);
    streaks = made, had = made;
    std::vector<float> lines[2], slopes;
    for (int octave = 0; octave < kOctaves; ++octave) {
        const float k = (float)(1 << octave), fine = k / (b.width * kRoot2 * s), slow = k / (b.length * kRoot2 * s), blur = 1.2f * fine;
        const float gain = 1 / kLineDeviation / std::sqrt(1 + blur * blur);   // a pixel averages what is finer than itself
        const Noise seed{kSeed + 77u + (uint32_t)octave};
        const int first = (int)std::floor((float)firstAcross * fine), cells = (int)((float)across * fine) + 3;
        auto line = [&](int at, std::vector<float>& out) {
            out.resize((size_t)across);
            slopes.resize((size_t)cells);
            for (int i = 0; i < cells; ++i) slopes[(size_t)i] = gain * seed.value(first + i, at);
            for (int i = 0; i < across; ++i) {
                const float u = (float)(firstAcross + i) * fine - (float)first;
                const int j = (int)u;
                const float t = u - (float)j, a = slopes[(size_t)j] * (t + kBroad), z = slopes[(size_t)j + 1] * (t - 1 + kBroad);
                out[(size_t)i] = a + t * t * (3 - 2 * t) * (z - a);
            }
        };
        int last = INT_MIN;
        for (int j = 0; j < count; ++j) {
            const float v = (float)((firstRow + j) * stroke) * slow, f = v - std::floor(v), mixed = f * f * (3 - 2 * f);
            const int at = (int)std::floor(v);
            if (at == last + 1 && last != INT_MIN) std::swap(lines[0], lines[1]);
            else if (at != last) line(at, lines[0]);
            if (at != last) line(at + 1, lines[1]);
            last = at;
            float* out = made->data() + (size_t)j * across;
            const float *p = lines[0].data(), *q = lines[1].data();
            for (int i = 0; i < across; ++i) out[i] += p[i] + (q[i] - p[i]) * mixed;
        }
    }
}

float Look::streak(int x, int y) const {
    const float wx = (float)(x0 + x), wy = (float)(y0 + y), v = wx * vx + wy * vy - (float)(firstRow * stroke);
    const int j = (int)(v / (float)stroke);
    const float* a = streaks->data() + (size_t)j * across + (int)(wx * ux + wy * uy - (float)firstAcross + 0.5f);
    return m.streaks->strength * (a[0] + (a[across] - a[0]) * (v / (float)stroke - (float)j));
}

// ---- patches --------------------------------------------------------------------------------------

// Those of the patches that show in a row.
void Look::reaching(const std::vector<Patches::Patch>& list, float Patches::Patch::*what, float wy, std::vector<Live>& out) {
    out.clear();
    for (const auto& p : list) {
        if (std::fabs(wy - p.y) > p.h + std::max(p.top, p.bottom) / 2) continue;
        const float row = edge(wy - p.y + p.h, p.top) * edge(p.h - wy + p.y, p.bottom) * p.*what;
        if (row == 0) continue;
        const float cx = p.x + p.slant * (wy - p.y);
        out.push_back({&p, row, cx - p.w, cx + p.w});
    }
}

void Look::lay(const std::vector<Live>& list, int from, int to, float* out) const {
    const float px = 1 / s, first = ((float)x0 + 0.5f) * px;
    for (const Live& q : list) {
        const auto& p = *q.patch;
        const float row = q.add, l = q.left, r = q.right, byLeft = 1 / p.left, byRight = 1 / p.right;
        auto pixel = [&](float x) { return (int)std::ceil(std::clamp(x * s - 0.5f - (float)x0, -1e6f, 1e6f)); };
        const int a = std::clamp(pixel(l - p.left / 2), from, to), z = std::clamp(pixel(r + p.right / 2), a, to);
        const int a1 = std::clamp(pixel(l + p.left / 2), a, z), z1 = std::clamp(pixel(r - p.right / 2), a1, z);
        auto side = [&](int i, int end) {
            for (; i < end; ++i) {
                const float x = first + (float)i * px;
                const float t = std::min(std::max((x - l) * byLeft + 0.5f, 0.0f), 1.0f), u = std::min(std::max((r - x) * byRight + 0.5f, 0.0f), 1.0f);
                out[i] += row * (t * t * (3 - 2 * t)) * (u * u * (3 - 2 * u));
            }
        };
        side(a, a1);
        for (int i = a1; i < z1; ++i) out[i] += row;
        side(z1, z);
    }
}

// A row of the patches, worked out over [from, to) at least: level[i + pad] for pixel i.
const Look::Row& Look::patchRow(int y, int from, int to) {
    const int n = (int)rows.size();
    Row& r = rows[(size_t)((y % n + n) % n)];
    const Patches& p = *m.patches;
    if (r.y != y) {
        r.y = y, r.done.clear();
        const float wy = ((float)(y0 + y) + 0.5f) / s;
        size_t k = 0;
        while (k + 2 < p.gradient.size() && wy > p.gradient[k + 1][0]) ++k;
        const auto &a = p.gradient[k], &b = p.gradient[k + 1];
        r.base = a[1] + (b[1] - a[1]) * (wy - a[0]) / (b[0] - a[0]);
        reaching(light, &Patches::Patch::level, wy, r.light);
        reaching(hued, &Patches::Patch::hue, wy, r.hued);
    }
    for (const auto& d : r.done)
        if (from >= d.first && to <= d.second) return r;
    r.level.resize((size_t)(w + 2 * pad));
    r.done.push_back({from, to});
    float* out = r.level.data() + pad;
    std::fill(out + from, out + to, r.base);
    lay(r.light, from, to, out);
    const float lo = p.clip[0], hi = p.clip[1];
    for (int i = from; i < to; ++i) out[i] = std::min(std::max(out[i], lo + 0.02f * (out[i] - lo)), hi + 0.02f * (out[i] - hi));
    if (!hued.empty()) {
        r.hue.resize(r.level.size());
        std::fill(r.hue.data() + pad + from, r.hue.data() + pad + to, 0.0f);
        lay(r.hued, from, to, r.hue.data() + pad);
        for (int i = from; i < to; ++i) r.hue[(size_t)(i + pad)] = std::min(std::max(r.hue[(size_t)(i + pad)], 0.0f), 1.0f);
    }
    return r;
}

// ---- together ------------------------------------------------------------------------------------

const float* Look::row(int y, int from, int to, int* out, Vec normal) {
    if (!textured) {
        std::fill(out + from, out + to, even);
        return nullptr;
    }
    const float *level = nullptr, *hue = nullptr;
    if (m.patches) {
        const int bx = (int)std::lround(normal.x * m.patches->bend * s), by = (int)std::lround(normal.y * m.patches->bend * s);
        const Row& r = patchRow(y + by, from + bx, to + bx);
        level = r.level.data() + pad + bx, hue = r.hue.empty() ? nullptr : r.hue.data() + pad + bx;
    }
    const float* n = noise->data() + Noise{77}.bits(y0 + y, 0) % places;
    const float* g = m.flecks ? flecks->data() + (size_t)((y + fleckTop) % tile) * fleckWidth : nullptr;
    const float white = m.noise, k = perLevel, less = low * perLevel, last = (float)(kSteps - 1);
    for (int i = from; i < to;) {
        int count = std::min(to - i, 256);
        float share[256];
        for (int c = 0; c < count; ++c) share[c] = 1 + white * n[i + c];
        if (g) {
            const int gx = (i + fleckLeft) % tile;
            count = std::min(count, tile - gx);
            for (int c = 0; c < count; ++c) share[c] += g[gx + c];
        }
        if (m.streaks) {
            const float wx = (float)(x0 + i), wy = (float)(y0 + y), v = (wx * vx + wy * vy) / (float)stroke - (float)firstRow, dv = vx / (float)stroke;
            const int j = (int)v;
            const float to0 = dv > 0 ? ((float)(j + 1) - v) / dv : dv < 0 ? (v - (float)j) / -dv : 1e9f;   // pixels until the next pair of rows
            count = std::min(count, std::max(1, (int)std::min(std::ceil(to0), 1e6f)));
            const float strength = m.streaks->strength, *a = streaks->data() + (size_t)j * across, *b = a + across, u = wx * ux + wy * uy - (float)firstAcross + 0.5f, f = v - (float)j;
            if (std::fabs(ux - 1) * (float)count < 0.1f && std::fabs(u - std::floor(u) - 0.5f) < 0.3f) {   // a step to a pixel: side by side
                a += (int)u, b += (int)u;
                for (int c = 0; c < count; ++c) share[c] += strength * (a[c] + (b[c] - a[c]) * (f + (float)c * dv));
            } else for (int c = 0; c < count; ++c) {
                const int q = (int)(u + (float)c * ux);
                share[c] += strength * (a[q] + (b[q] - a[q]) * (f + (float)c * dv));
            }
        }
        if (level) for (int c = 0; c < count; ++c) out[i + c] = (int)std::min(std::max(level[i + c] * share[c] * k, 0.0f), last);
        else for (int c = 0; c < count; ++c) out[i + c] = (int)std::min(std::max(share[c] * k - less, 0.0f), last);
        i += count;
    }
    return hue;
}

int Look::at(int x, int y, Vec normal, float& hue) {
    hue = 0;
    if (!textured) return even;
    float level = 1, share = 1 + m.noise * (*noise)[Noise{77}.bits(y0 + y, 0) % places + (size_t)x];
    if (m.flecks) share += (*flecks)[(size_t)((y + fleckTop) % tile) * fleckWidth + (size_t)((x + fleckLeft) % tile)];
    if (m.streaks) share += streak(x, y);
    if (m.patches) {
        const int bx = std::clamp(x + (int)std::lround(normal.x * m.patches->bend * s), -pad, w + pad - 1), by = y + (int)std::lround(normal.y * m.patches->bend * s);
        const int from = std::max(bx & ~31, -pad);
        const Row& r = patchRow(by, from, std::min((bx & ~31) + 32, w + pad));
        level = r.level[(size_t)(bx + pad)];
        if (!r.hue.empty()) hue = r.hue[(size_t)(bx + pad)];
    }
    return (int)std::min(std::max((level * share - low) * perLevel, 0.0f), (float)(kSteps - 1));
}

} // namespace hollow::paint
