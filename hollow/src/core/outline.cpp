// The shapes: how far inside one a point lies, and which way its edge faces there.
#include "outline.h"
#include "paint.h"
#include <mutex>

namespace hollow::paint {
namespace {

using Points = std::vector<std::array<float, 2>>;
constexpr float kPi = 3.14159265f, kDegrees = 180 / kPi;
constexpr float kDeep = 1e6f;       // px inside, where no edge is near
constexpr float kFan = 1 / kPi;     // px along the outline that a sharp corner counts for each radian it turns

float facingOf(float x, float y) { return std::atan2(x, -y) * kDegrees; }   // of an outward direction, 0 at the top, clockwise
float between(float a, float b) {     // from direction a to direction b, radians, -pi to pi
    const float d = b - a;
    return d > kPi ? d - 2 * kPi : d < -kPi ? d + 2 * kPi : d;
}
float whole(float facing) { return facing - 360 * std::floor(facing / 360); }

// A polygon with each corner made an arc, or as much of one as half its shorter side leaves room for.
Points rounded(Points points, float radius) {
    if (points.size() > 1 && points.front() == points.back()) points.pop_back();
    Points round;
    const size_t n = points.size();
    for (size_t i = 0; i < n; ++i) {
        const auto &p = points[(i + n - 1) % n], &c = points[i], &q = points[(i + 1) % n];
        float ax = p[0] - c[0], ay = p[1] - c[1], bx = q[0] - c[0], by = q[1] - c[1];
        const float la = std::hypot(ax, ay), lb = std::hypot(bx, by);
        if (la < 1e-5f || lb < 1e-5f) continue;
        ax /= la, ay /= la, bx /= lb, by /= lb;
        const float half = std::acos(std::clamp(ax * bx + ay * by, -1.0f, 1.0f)) / 2;   // half the corner's angle
        const float back = radius > 0 ? std::min(radius / std::max(std::tan(half), 1e-3f), std::min(la, lb) / 2) : 0;
        if (back < 1e-3f || half > kPi / 2 - 1e-3f) { round.push_back(c); continue; }
        const float r = back * std::tan(half), mx = ax + bx, my = ay + by, ml = std::hypot(mx, my), far = r / std::sin(half);
        const float ox = c[0] + mx / ml * far, oy = c[1] + my / ml * far;
        const float from = std::atan2(c[1] + ay * back - oy, c[0] + ax * back - ox), sweep = between(from, std::atan2(c[1] + by * back - oy, c[0] + bx * back - ox));
        const int steps = std::max(2, (int)std::ceil(std::fabs(sweep) * kDegrees / 6));
        for (int k = 0; k <= steps; ++k) {
            const float a = from + sweep * (float)k / (float)steps;
            round.push_back({ox + r * std::cos(a), oy + r * std::sin(a)});
        }
    }
    return round;
}

// Reads path data into contours, each curve cut into pieces no further than `tolerance` from it.
struct PathReader {
    const char* p;
    float tolerance;
    std::vector<Points> contours;
    float x = 0, y = 0, hx = 0, hy = 0;   // the pen, and the last curve's handle

    bool number(float& v) {
        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\t' || *p == '\r') ++p;
        const char* q = p;
        double sign = 1, n = 0, unit = 1;
        if (*q == '-' || *q == '+') sign = *q++ == '-' ? -1 : 1;
        bool any = false;
        for (; *q >= '0' && *q <= '9'; ++q) n = n * 10 + (*q - '0'), any = true;
        if (*q == '.')
            for (++q; *q >= '0' && *q <= '9'; ++q) n += (*q - '0') * (unit /= 10), any = true;
        if (!any) return false;
        if (*q == 'e' || *q == 'E') {
            const char* r = q + 1;
            int down = 0, e = 0;
            if (*r == '-' || *r == '+') down = *r++ == '-';
            if (*r >= '0' && *r <= '9') {
                for (; *r >= '0' && *r <= '9'; ++r) e = std::min(e * 10 + (*r - '0'), 60);
                n *= std::pow(10.0, down ? -e : e), q = r;
            }
        }
        v = (float)(n * sign), p = q;
        return true;
    }
    bool flag(float& v) {   // an arc's flags may stand without a space after them
        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\t' || *p == '\r') ++p;
        if (*p != '0' && *p != '1') return false;
        v = (float)(*p++ - '0');
        return true;
    }
    void to(float nx, float ny) { contours.back().push_back({x = nx, y = ny}); }
    void cubic(float x1, float y1, float x2, float y2, float x3, float y3) {
        const float x0 = x, y0 = y;
        const float bend = std::max(std::hypot(x0 - 2 * x1 + x2, y0 - 2 * y1 + y2), std::hypot(x1 - 2 * x2 + x3, y1 - 2 * y2 + y3));
        const int n = std::clamp((int)std::ceil(std::sqrt(0.75f * bend / tolerance)), 1, 64);
        for (int i = 1; i <= n; ++i) {
            const float t = (float)i / (float)n, s = 1 - t, a = s * s * s, b = 3 * s * s * t, c = 3 * s * t * t, d = t * t * t;
            to(a * x0 + b * x1 + c * x2 + d * x3, a * y0 + b * y1 + c * y2 + d * y3);
        }
        hx = x2, hy = y2;
    }
    void arc(float rx, float ry, float tilt, bool large, bool sweep, float x1, float y1) {
        const float x0 = x, y0 = y;
        rx = std::fabs(rx), ry = std::fabs(ry);
        if (rx < 1e-6f || ry < 1e-6f || (x0 == x1 && y0 == y1)) return to(x1, y1);
        const float c = std::cos(tilt / kDegrees), s = std::sin(tilt / kDegrees);
        const float mx = (c * (x0 - x1) + s * (y0 - y1)) / 2 / rx, my = (c * (y0 - y1) - s * (x0 - x1)) / 2 / ry;   // on the unit circle
        const float l = mx * mx + my * my, grow = l > 1 ? std::sqrt(l) : 1;   // too small a radius grows to fit
        const float ux = mx / grow, uy = my / grow, q = std::sqrt(std::max(0.0f, 1 / std::max(ux * ux + uy * uy, 1e-12f) - 1)) * (large == sweep ? -1.0f : 1.0f);
        const float ox = q * uy, oy = -q * ux, from = std::atan2(uy - oy, ux - ox);
        float turn = between(from, std::atan2(-uy - oy, -ux - ox));
        if (sweep && turn < 0) turn += 2 * kPi;
        if (!sweep && turn > 0) turn -= 2 * kPi;
        rx *= grow, ry *= grow;
        const float cx = (x0 + x1) / 2 + c * ox * rx - s * oy * ry, cy = (y0 + y1) / 2 + s * ox * rx + c * oy * ry;
        const int n = std::clamp((int)std::ceil(std::fabs(turn) / std::sqrt(8 * tolerance / std::max(rx, ry))), 1, 128);
        for (int i = 1; i < n; ++i) {
            const float a = from + turn * (float)i / (float)n, px = rx * std::cos(a), py = ry * std::sin(a);
            to(cx + c * px - s * py, cy + s * px + c * py);
        }
        to(x1, y1);
    }
    bool read() {
        char command = 0, before = 0;
        while (true) {
            while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\t' || *p == '\r') ++p;
            if (!*p) return !contours.empty();
            const bool named = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z');
            if (named) command = *p++;
            else if (command == 'm') command = 'l';
            else if (command == 'M') command = 'L';
            else if (!command || command == 'z' || command == 'Z') return false;
            const char k = (char)(command & ~32);
            const bool relative = command != k;
            if (contours.empty() && k != 'M') return false;
            if (k == 'Z') {
                x = contours.back()[0][0], y = contours.back()[0][1];
                contours.push_back({{x, y}});   // what follows without a move starts there
                before = k;
                continue;
            }
            float v[7];
            const int count = k == 'H' || k == 'V' ? 1 : k == 'M' || k == 'L' || k == 'T' ? 2 : k == 'S' || k == 'Q' ? 4 : k == 'C' ? 6 : k == 'A' ? 7 : 0;
            if (!count) return false;
            for (int i = 0; i < count; ++i)
                if (!(k == 'A' && (i == 3 || i == 4) ? flag(v[i]) : number(v[i]))) return false;
            if (relative) {
                if (k == 'H') v[0] += x;
                else if (k == 'V') v[0] += y;
                else if (k == 'A') v[5] += x, v[6] += y;
                else for (int i = 0; i < count; ++i) v[i] += i & 1 ? y : x;
            }
            const float bx = x, by = y;
            switch (k) {
            case 'M': contours.push_back({{x = v[0], y = v[1]}}); break;
            case 'L': to(v[0], v[1]); break;
            case 'H': to(v[0], y); break;
            case 'V': to(x, v[0]); break;
            case 'C': cubic(v[0], v[1], v[2], v[3], v[4], v[5]); break;
            case 'S': {
                const bool joins = before == 'C' || before == 'S';
                cubic(joins ? 2 * x - hx : x, joins ? 2 * y - hy : y, v[0], v[1], v[2], v[3]);
                break;
            }
            case 'Q': case 'T': {
                const bool joins = before == 'Q' || before == 'T';
                const float qx = k == 'Q' ? v[0] : joins ? 2 * x - hx : x, qy = k == 'Q' ? v[1] : joins ? 2 * y - hy : y, *e = k == 'Q' ? v + 2 : v;
                cubic(bx + (qx - bx) * 2 / 3, by + (qy - by) * 2 / 3, e[0] + (qx - e[0]) * 2 / 3, e[1] + (qy - e[1]) * 2 / 3, e[0], e[1]);
                hx = qx, hy = qy;
                break;
            }
            case 'A': arc(v[0], v[1], v[2], v[3] != 0, v[4] != 0, v[5], v[6]); break;
            }
            before = k;
        }
    }
};

// Path data scaled evenly to fit [x, y, w, h], centred in it.
std::vector<Points> fitted(const Shape& sh) {
    PathReader rough{sh.path.c_str(), 1e9f, {}};   // once for its size, then as finely as that size asks for
    if (!rough.read()) return {};
    auto size = [](const std::vector<Points>& contours) {
        Box b{1e30f, 1e30f, -1e30f, -1e30f};
        for (const Points& c : contours)
            if (c.size() > 1)
                for (const auto& q : c) b = {std::min(b.x0, q[0]), std::min(b.y0, q[1]), std::max(b.x1, q[0]), std::max(b.y1, q[1])};
        return b;
    };
    auto scale = [&](const Box& b) { return std::min(sh.w / std::max(b.x1 - b.x0, 1e-6f), sh.h / std::max(b.y1 - b.y0, 1e-6f)); };
    Box b = size(rough.contours);
    if (b.x1 < b.x0 || sh.w <= 0 || sh.h <= 0) return {};
    PathReader fine{sh.path.c_str(), 0.02f / scale(b), {}};   // a fiftieth of a px
    fine.read();
    b = size(fine.contours);
    const float s = scale(b), x = sh.x + sh.w / 2 - s * (b.x0 + b.x1) / 2, y = sh.y + sh.h / 2 - s * (b.y0 + b.y1) / 2;
    for (Points& c : fine.contours)
        for (auto& q : c) q = {x + s * q[0], y + s * q[1]};
    return std::move(fine.contours);
}

} // namespace

// A grid over a shape and what lies round it. For each cell, in their order: the edges that are nearest to some point in it, and
// those that may or may not lie to the right of a point in it, on its row; odd: whether an odd number of the others does.
struct Outline::Cells {
    static constexpr int kHalvings = 5, kAcross = 1 << kHalvings;
    static constexpr float kSlack = 0.01f;   // px, more than rounding takes
    struct Cell { uint32_t first, middle, last; bool odd; };   // in `list`: the nearest ones, then the others
    std::once_flag once;                     // made by the first that asks: many an outline is never asked
    float x0 = 0, y0 = 0, w = 0, h = 0;      // the corner, and a cell's size
    std::vector<Cell> grid;
    std::vector<uint32_t> list;

    const Cell* at(const std::vector<Edge>& edges, float x, float y) {
        std::call_once(once, [&] { make(edges); });
        const float i = (x - x0) / w, j = (y - y0) / h;
        return i >= 0 && j >= 0 && i < kAcross && j < kAcross ? &grid[(size_t)j * kAcross + (size_t)i] : nullptr;
    }

private:
    std::vector<uint32_t> open;              // what is left to try in the squares that are being halved
    std::vector<float> far;

    void make(const std::vector<Edge>& edges) {
        Box b{1e30f, 1e30f, -1e30f, -1e30f};
        for (const Edge& e : edges)
            for (float t : {0.0f, e.length}) b = {std::min(b.x0, e.x + e.dx * t), std::min(b.y0, e.y + e.dy * t), std::max(b.x1, e.x + e.dx * t), std::max(b.y1, e.y + e.dy * t)};
        const float round = std::max(b.x1 - b.x0, b.y1 - b.y0) / 4;   // a shadow is asked for out there
        x0 = b.x0 - round, y0 = b.y0 - round, w = (b.x1 + round - x0) / kAcross, h = (b.y1 + round - y0) / kAcross;
        grid.resize(kAcross * kAcross);
        for (int twice = 0; twice < 2; ++twice)
            for (size_t i = 0; i < edges.size(); ++i) open.push_back((uint32_t)i);
        halve(edges, 0, 0, kAcross, 0, edges.size(), open.size(), false);
        open = {};
    }
    // A square of `size` cells: of open[first..middle) the ones that can be nearest there, of open[middle..last) the ones still in doubt.
    void halve(const std::vector<Edge>& edges, int i, int j, int size, size_t first, size_t middle, size_t last, bool odd) {
        const float l = x0 + (float)i * w, t = y0 + (float)j * h, r = l + (float)size * w, b = t + (float)size * h, x = (l + r) / 2, y = (t + b) / 2;
        const size_t from = open.size();
        float least = 1e30f;
        far.clear();
        for (size_t k = first; k < middle; ++k) {
            const Edge& e = edges[open[k]];
            const float px = x - e.x, py = y - e.y, s = std::min(std::max(px * e.dx + py * e.dy, 0.0f), e.length), qx = px - s * e.dx, qy = py - s * e.dy;
            far.push_back(std::sqrt(qx * qx + qy * qy)), least = std::min(least, far.back());
        }
        const float reach = least + std::sqrt((r - l) * (r - l) + (b - t) * (b - t)) + kSlack;   // to a point in a corner an edge is nearer by half of that at most, and the nearest farther
        for (size_t k = first; k < middle; ++k)
            if (far[k - first] <= reach) { const uint32_t e = open[k]; open.push_back(e); }
        const size_t half = open.size();
        for (size_t k = middle; k < last; ++k) {
            const uint32_t n = open[k];
            const Edge& e = edges[n];
            const float end = e.y + e.dy * e.length, up = std::min(e.y, end), down = std::max(e.y, end);
            if (down < t - kSlack || up > b + kSlack) continue;
            if (up < t - kSlack && down > b + kSlack) {   // it crosses every row: on one side of the whole square?
                const float lean = e.dx / e.dy, p = e.x + (t - e.y) * lean, q = e.x + (b - e.y) * lean, slack = kSlack * (1 + std::fabs(lean));
                if (std::max(p, q) < l - slack) continue;
                if (std::min(p, q) > r + slack) { odd = !odd; continue; }
            }
            open.push_back(n);
        }
        if (size == 1) {
            const uint32_t at = (uint32_t)list.size();
            list.insert(list.end(), open.begin() + (ptrdiff_t)from, open.end());
            grid[(size_t)j * kAcross + (size_t)i] = {at, at + (uint32_t)(half - from), (uint32_t)list.size(), odd};
        } else {
            const size_t to = open.size();
            for (int q = 0; q < 4; ++q) halve(edges, i + (q & 1) * size / 2, j + (q >> 1) * size / 2, size / 2, from, half, to, odd);
        }
        open.resize(from);
    }
};

// ---- the shapes -----------------------------------------------------------------------------------

Outline::Outline(const Shape& sh, const Place& pl) : shape(sh), place(pl), plain(sh.kind != Shape::Rect || sh.sides == std::array<float, 4>{1, 1, 1, 1}) {
    if (sh.kind == Shape::Circle) {
        middle = std::max(sh.w, 0.0f);
        perimeter = 2 * kPi * middle;
    } else if (sh.kind == Shape::Rect && sh.w > 0 && sh.h > 0) {
        for (float& r : shape.radius) r = std::clamp(r, 0.0f, std::min(sh.w, sh.h) / 2);
        for (float& s : shape.sides) s = std::max(s, 0.0f);
        perimeter = 2 * (sh.w + sh.h);
        for (int i = 0; i < 4; ++i) perimeter += corner(i) - 2 * shape.radius[(size_t)i];
        auto widest = [](float size, float a, float b) { return a > 0 && b > 0 ? size * (std::max(a, b) / (a + b)) : a > 0 || b > 0 ? size : kDeep; };
        middle = std::min(widest(sh.h, shape.sides[0], shape.sides[2]), widest(sh.w, shape.sides[1], shape.sides[3]));
    } else if (sh.kind == Shape::Line && sh.width > 0 && !sh.points.empty()) {
        middle = sh.width / 2;
        Points p = sh.points;
        loop = p.size() > 3 && p.front() == p.back();
        if (loop) p.pop_back();
        add(p, loop);
        if (edges.empty()) {   // a dot
            shape.kind = Shape::Circle, shape.x = p[0][0], shape.y = p[0][1], shape.w = middle;
            perimeter = 2 * kPi * middle;
        } else perimeter = 2 * perimeter + (loop ? 1 : 2 * kPi * middle);   // one side, an end, the other side back, an end; or two sides and a gap
    } else if (sh.kind == Shape::Polygon || sh.kind == Shape::Path) {
        for (const Points& p : sh.kind == Shape::Path ? fitted(sh) : std::vector<Points>{rounded(sh.points, sh.radius[0])})
            if (p.size() > 2) add(p, true);
    }
    if (edges.size() > 16) cells = std::make_shared<Cells>();   // fewer are as quickly tried
    bounds();
    if (sh.kind == Shape::Polygon || sh.kind == Shape::Path) middle = perimeter > 0 ? std::min(around.x1 - around.x0, around.y1 - around.y0) / 2 : 0;
}

float Outline::corner(int side) const {   // side 0 is the top one: the corner after it is the top right
    const float r = shape.radius[(size_t)(side + 1) % 4];
    return r > 0 ? r * kPi / 2 : kFan * kPi / 2;
}

void Outline::bounds() {
    lean = std::atan2(place.s, place.c) * kDegrees;
    around = {1e30f, 1e30f, -1e30f, -1e30f};
    auto grow = [&](float x, float y, float r) {
        const auto q = place(x, y);
        around = {std::min(around.x0, q[0] - r), std::min(around.y0, q[1] - r), std::max(around.x1, q[0] + r), std::max(around.y1, q[1] + r)};
    };
    if (perimeter <= 0) around = {};
    else if (shape.kind == Shape::Circle) grow(shape.x, shape.y, shape.w);
    else if (shape.kind == Shape::Rect)
        for (int i = 0; i < 4; ++i) grow(shape.x + (i & 1 ? shape.w : 0), shape.y + (i & 2 ? shape.h : 0), 0);
    else
        for (const Edge& e : edges)
            for (float t : {0.0f, e.length}) grow(e.x + e.dx * t, e.y + e.dy * t, shape.kind == Shape::Line ? middle : 0);
}

Outline Outline::moved(const Place& p) const {
    Outline o = *this;
    o.place = p;
    o.bounds();
    return o;
}

// A contour's edges, one after the other; `along` leaves room at each corner for what turns there.
void Outline::add(const Points& points, bool closed) {
    const size_t first = edges.size(), n = points.size();
    for (size_t i = 0; i + (closed ? 0 : 1) < n; ++i) {
        const auto &a = points[i], &b = points[(i + 1) % n];
        const float x = b[0] - a[0], y = b[1] - a[1], l = std::sqrt(x * x + y * y);
        if (l > 1e-5f) edges.push_back({a[0], a[1], x / l, y / l, l, 0, 0, (int)edges.size() + 1, (int)edges.size() - 1});
    }
    if (edges.size() == first) return;
    if (first) perimeter += 1;   // a gap, so that no place on one contour counts as one on the next
    edges.back().next = closed ? (int)first : -1;
    edges[first].before = closed ? (int)edges.size() - 1 : -1;
    for (size_t i = first; i < edges.size(); ++i) {
        Edge& e = edges[i];
        e.along = perimeter;
        if (e.next >= 0) {
            const Edge& q = edges[(size_t)e.next];
            e.bend = std::atan2(e.dx * q.dy - e.dy * q.dx, e.dx * q.dx + e.dy * q.dy);
        }
        perimeter += e.length + std::fabs(e.bend) * (shape.kind == Shape::Line ? middle : kFan);
    }
}

// ---- where a point lies ---------------------------------------------------------------------------

Spot Outline::at(float px, float py, float far) const {
    const auto [x, y] = place.back(px, py);
    Spot s{};
    if (perimeter <= 0) s.in = -kDeep;
    else if (shape.kind == Shape::Circle) {
        const float dx = x - shape.x, dy = y - shape.y;
        s.in = shape.w - std::sqrt(dx * dx + dy * dy);
        if (s.in < -far) return s;
        s.facing = whole(facingOf(dx, dy));
        s.along = s.facing / 360 * perimeter;
    } else if (shape.kind == Shape::Rect) {
        const auto& k = shape.sides;
        const float d[4] = {y - shape.y, shape.x + shape.w - x, shape.y + shape.h - y, x - shape.x};
        float best = kDeep;
        int side = 0;
        for (int i = 0; i < 4; ++i) {
            if (k[(size_t)i] <= 0) s.open = std::min(s.open, d[i]);
            else if (d[i] < best * k[(size_t)i]) best = d[i] / k[(size_t)i], side = i, s.in = d[i];
        }
        if (best == kDeep) s.in = kDeep;
        auto start = [&](int to) {   // where a side begins along the outline
            float a = 0;
            for (int i = 0; i < to; ++i) a += (i & 1 ? shape.h : shape.w) - shape.radius[(size_t)i] - shape.radius[(size_t)(i + 1) % 4] + corner(i);
            return a;
        };
        const int u = d[1] < d[3] ? 1 : 3, v = d[2] < d[0] ? 2 : 0, c = v == 0 ? (u == 1 ? 1 : 0) : (u == 1 ? 2 : 3);   // the nearest corner, from the top left
        const float r = shape.radius[(size_t)c], a = r - d[u], b = r - d[v];
        if (a > 0 && b > 0 && k[(size_t)u] > 0 && k[(size_t)v] > 0) {   // round the corner
            s.in = r - std::sqrt(a * a + b * b);
            s.facing = whole(facingOf(u == 1 ? a : -a, v == 2 ? b : -b));
            side = (c + 3) % 4;   // the side before it
            float past = s.facing - 90 * (float)side;
            if (past < -1) past += 360;
            s.along = start(side) + (side & 1 ? shape.h : shape.w) - shape.radius[(size_t)side] - r + corner(side) * std::clamp(past / 90, 0.0f, 1.0f);
        } else {
            s.facing = 90 * (float)side;
            const float run = side == 0 ? x - shape.x : side == 1 ? y - shape.y : side == 2 ? shape.x + shape.w - x : shape.y + shape.h - y;
            const float r0 = shape.radius[(size_t)side], r1 = shape.radius[(size_t)(side + 1) % 4], size = side & 1 ? shape.h : shape.w;
            s.along = start(side) + std::clamp(run - r0, 0.0f, std::max(size - r0 - r1, 0.0f));
        }
    } else s = nearest(x, y, far);
    if (s.in < -far) return s;
    if (lean != 0) s.facing = whole(s.facing + lean);
    return s;
}

float Outline::tight(float px, float py) const {
    const auto [x, y] = place.back(px, py);
    if (shape.kind == Shape::Circle) return 1 / std::max(shape.w, 1e-3f);
    if (shape.kind == Shape::Rect) {
        const float r = shape.w - (x - shape.x), l = x - shape.x, b = shape.h - (y - shape.y), t = y - shape.y, k = shape.radius[t < b ? (l < r ? 0 : 1) : (l < r ? 3 : 2)];
        return k > 0 && std::min(l, r) < k && std::min(t, b) < k ? 1 / k : 0;
    }
    if (shape.kind != Shape::Line || loop || shape.points.size() < 2) return 0;
    auto past = [&](const std::array<float, 2>& a, const std::array<float, 2>& b) { return (x - a[0]) * (a[0] - b[0]) + (y - a[1]) * (a[1] - b[1]) > 0; };
    const auto& q = shape.points;
    return past(q[0], q[1]) || past(q[q.size() - 1], q[q.size() - 2]) ? 1 / middle : 0;
}

float Outline::share(float x, float y, float soft, float shift) const {
    auto between = [&](float from, float size, float at) { return edge(at - from, soft) - edge(at - from - size, soft); };
    if (shape.kind == Shape::Rect && shape.radius == std::array<float, 4>{} && shape.sides == std::array<float, 4>{1, 1, 1, 1}) {
        const auto p = place.back(x, y);
        return between(shape.x, shape.w, p[0]) * between(shape.y, shape.h, p[1]);
    }
    return between(0, 2 * middle, in(x, y) - shift);   // to its far side straight across
}

// The filter is one across times one down. Summed over a shape that is, by its sides, the filter's step at each side's x times
// the filter at its y, along the side: exact, since a side's stretch within a pixel's reach makes a polynomial of the fifth degree.
Outline::Cover Outline::cover(float s, float soft) const {
    struct Side { float x0, y0, x1, y1, sign, from; };   // y0 < y1. sign: 1 where the shape ends to its right, -1 where it begins; from: where that holds from
    std::vector<Side> sides, pieces;
    std::vector<float> rows;                             // no two sides cross between two of these
    for (const Edge& e : edges) {
        auto a = place(e.x, e.y), b = place(e.x + e.dx * e.length, e.y + e.dy * e.length);
        if (a[1] > b[1]) std::swap(a, b);
        if (b[1] <= a[1]) continue;
        sides.push_back({a[0] * s - 0.5f, a[1] * s - 0.5f, b[0] * s - 0.5f, b[1] * s - 0.5f, 0, 0});   // a pixel's middle is a whole number
        rows.push_back(sides.back().y0), rows.push_back(sides.back().y1);
    }
    auto x = [](const Side& q, float y) { return q.x0 + (q.x1 - q.x0) * (y - q.y0) / (q.y1 - q.y0); };
    // shortcut: every side against every other one; sort them by row when a path has thousands
    for (size_t i = 0; i < sides.size(); ++i)
        for (size_t j = 0; j < i; ++j) {
            const Side &a = sides[i], &b = sides[j];
            const float top = std::max(a.y0, b.y0), bottom = std::min(a.y1, b.y1);
            if (top >= bottom) continue;
            const float d = x(a, top) - x(b, top), f = x(a, bottom) - x(b, bottom);
            if (d * f < 0) rows.push_back(top + (bottom - top) * d / (d - f));
        }
    std::sort(rows.begin(), rows.end());
    for (size_t r = 0; r + 1 < rows.size(); ++r) {
        const float y = (rows[r] + rows[r + 1]) / 2;
        if (y <= rows[r]) continue;
        for (size_t i = 0; i < sides.size(); ++i) {
            Side& a = sides[i];
            if (y <= a.y0 || y >= a.y1) continue;
            const float ax = x(a, y);
            float sign = -1;
            for (size_t j = 0; j < sides.size(); ++j)
                if (const Side& b = sides[j]; j != i && y > b.y0 && y < b.y1)
                    if (const float bx = x(b, y); bx < ax || (bx == ax && j < i)) sign = -sign;
            if (sign == a.sign) continue;
            if (a.sign != 0) pieces.push_back({x(a, a.from), a.from, x(a, rows[r]), rows[r], a.sign, 0});
            a.sign = sign, a.from = rows[r];
        }
    }
    for (const Side& a : sides)
        if (a.sign != 0) pieces.push_back({x(a, a.from), a.from, a.x1, a.y1, a.sign, 0});

    Cover c;
    c.x0 = (int)std::floor(around.x0 * s) - 1, c.y0 = (int)std::floor(around.y0 * s) - 1;
    c.w = (int)std::ceil(around.x1 * s) + 1 - c.x0, c.h = (int)std::ceil(around.y1 * s) + 1 - c.y0;
    const float half = soft / 2;
    std::vector<float> steps((size_t)(c.w + 1) * (size_t)c.h, 0);   // by how much a pixel differs from the one before it
    for (const Side& p : pieces) {
        if (p.y1 <= p.y0) continue;
        const float lean = (p.x1 - p.x0) / (p.y1 - p.y0);
        for (int y = std::max((int)std::ceil(p.y0 - half), c.y0); y < std::min((int)std::floor(p.y1 + half) + 1, c.y0 + c.h); ++y) {
            const float top = std::max(p.y0, (float)y - half), bottom = std::min(p.y1, (float)y + half);
            if (top >= bottom) continue;
            float* row = steps.data() + (size_t)(y - c.y0) * (size_t)(c.w + 1);
            auto down = [&](float a, float b) { return edge(b - (float)y, soft) - edge(a - (float)y, soft); };
            const float xa = p.x0 + lean * (top - p.y0), xb = p.x0 + lean * (bottom - p.y0), all = p.sign * down(top, bottom);
            const int first = std::clamp((int)std::floor(std::min(xa, xb) - half) + 1, c.x0, c.x0 + c.w), last = std::clamp((int)std::ceil(std::max(xa, xb) + half), first, c.x0 + c.w);
            row[0] += all, row[first - c.x0] -= all;   // wholly to the left of it
            for (int i = first; i < last; ++i) {
                float v = 0;
                if (std::fabs(xb - xa) < 1e-4f) v = all * edge(xa - (float)i, soft);
                else {
                    // From where to where the filter's step across is neither 0 nor 1; past the one end it is 1.
                    const float none = std::clamp(top + ((float)i - half - xa) / lean, top, bottom), one = std::clamp(top + ((float)i + half - xa) / lean, top, bottom);
                    const float mid = (none + one) / 2, reach = std::fabs(one - none) / 2;
                    for (const auto& [at, weight] : {std::pair{-0.7745967f, 5 / 9.0f}, {0.0f, 8 / 9.0f}, {0.7745967f, 5 / 9.0f}}) {
                        const float d = mid + reach * at, t = (d - (float)y) / soft;
                        v += weight * edge(xa + lean * (d - top) - (float)i, soft) * 6 * (0.25f - t * t) / soft;
                    }
                    v = p.sign * (v * reach + (lean > 0 ? down(one, bottom) : down(top, one)));
                }
                row[i - c.x0] += v, row[i - c.x0 + 1] -= v;
            }
        }
    }
    c.share.reserve((size_t)c.w * (size_t)c.h);
    for (int y = 0; y < c.h; ++y) {
        float sum = 0;
        for (int i = 0; i < c.w; ++i) sum += steps[(size_t)y * (size_t)(c.w + 1) + (size_t)i], c.share.push_back(sum < 1e-3f ? 0 : sum > 0.999f ? 1 : sum);
    }
    return c;
}

float Outline::in(float px, float py) const {
    if (perimeter <= 0) return -kDeep;
    const auto [x, y] = place.back(px, py);
    if (shape.kind == Shape::Rect && !plain) {   // as at() has it
        const auto& k = shape.sides;
        const float d[4] = {y - shape.y, shape.x + shape.w - x, shape.y + shape.h - y, x - shape.x};
        const int u = d[1] < d[3] ? 1 : 3, v = d[2] < d[0] ? 2 : 0, c = v == 0 ? (u == 1 ? 1 : 0) : (u == 1 ? 2 : 3);
        const float r = shape.radius[(size_t)c], a = r - d[u], b = r - d[v];
        if (a > 0 && b > 0 && k[(size_t)u] > 0 && k[(size_t)v] > 0) return r - std::sqrt(a * a + b * b);
        float best = kDeep, in = kDeep;
        for (size_t i = 0; i < 4; ++i)
            if (k[i] > 0 && d[i] < best * k[i]) best = d[i] / k[i], in = d[i];
        return in;
    }
    if (shape.kind == Shape::Rect) {
        const float top = y - shape.y, right = shape.x + shape.w - x, bottom = shape.y + shape.h - y, left = x - shape.x;
        const float u = std::min(left, right), v = std::min(top, bottom);
        const float r = shape.radius[bottom < top ? (right < left ? 2 : 3) : (right < left ? 1 : 0)], a = r - u, b = r - v;
        return a > 0 && b > 0 ? r - std::sqrt(a * a + b * b) : std::min(u, v);
    }
    if (shape.kind == Shape::Circle) return shape.w - std::sqrt((x - shape.x) * (x - shape.x) + (y - shape.y) * (y - shape.y));
    size_t k;
    float t;
    bool odd;
    const float far = std::sqrt(find(x, y, k, t, odd));
    return shape.kind == Shape::Line ? middle - far : odd ? far : -far;
}

float Outline::find(float x, float y, size_t& k, float& t, bool& odd) const {
    float best = 1e30f;
    k = 0, t = 0, odd = false;
    auto nearer = [&](size_t i) {
        const Edge& e = edges[i];
        const float px = x - e.x, py = y - e.y, s = std::min(std::max(px * e.dx + py * e.dy, 0.0f), e.length), qx = px - s * e.dx, qy = py - s * e.dy, d = qx * qx + qy * qy;
        if (d < best) best = d, t = s, k = i;
    };
    auto crosses = [&](size_t i) {
        const Edge& e = edges[i];
        if ((e.y > y) != (e.y + e.dy * e.length > y) && x - e.x < (y - e.y) / e.dy * e.dx) odd = !odd;
    };
    if (const Cells::Cell* c = cells ? cells->at(edges, x, y) : nullptr) {
        const uint32_t* i = cells->list.data();
        odd = c->odd;
        for (uint32_t n = c->first; n < c->middle; ++n) nearer(i[n]);
        for (uint32_t n = c->middle; n < c->last; ++n) crosses(i[n]);
    } else
        for (size_t i = 0; i < edges.size(); ++i) nearer(i), crosses(i);
    return best;
}

Spot Outline::nearest(float x, float y, float limit) const {
    const bool line = shape.kind == Shape::Line;
    size_t k;
    float t;
    bool odd;
    const float best = find(x, y, k, t, odd);
    const Edge* e = &edges[k];
    const float qx = x - e->x - t * e->dx, qy = y - e->y - t * e->dy, far = std::sqrt(best);
    float side = e->dx * qy - e->dy * qx;   // positive: to the right of the way the edge goes
    const bool inside = !line && odd;
    Spot s{};
    s.in = line ? middle - far : inside ? far : -far;
    if (s.in < -limit) return s;
    if (far > 1e-4f) s.facing = inside ? facingOf(-qx, -qy) : facingOf(qx, qy);
    else s.facing = inside == (side > 0) ? facingOf(e->dy, -e->dx) : facingOf(-e->dy, e->dx);
    s.facing = whole(s.facing);
    // Past an edge's end the corner is nearest: the way it faces runs from the one edge's side to the next one's.
    const bool first = t <= 0 && e->before < 0;   // the line's own start
    if (t <= 0 && !first) e = &edges[(size_t)e->before], t = e->length;
    const bool end = t >= e->length;
    float past = 0;   // how far round the corner, 0 to 1
    if (end && e->next >= 0 && std::fabs(e->bend) > 1e-4f) {
        const float out = e->bend > 0 ? 1.0f : -1.0f;   // the outer side of the bend: the left one where it turns right
        past = std::clamp(between(std::atan2(-out * e->dx, out * e->dy), std::atan2(qy, qx)) / e->bend, 0.0f, 1.0f);
        side = -out;
    }
    const float run = e->along + t + past * std::fabs(e->bend) * (line ? middle : kFan);
    s.along = run;
    if (!line) return s;
    const Edge& z = edges.back();
    const float once = z.along + z.length + (loop ? std::fabs(z.bend) * middle : 0), ending = loop ? 1 : kPi * middle;
    // Round an end from one side to the other; just past either side it counts as that side.
    auto turn = [&](float dx, float dy) {
        const float a = between(std::atan2(dy, dx), std::atan2(qy, qx));
        return middle * (a < -kPi / 2 ? kPi : std::max(a, 0.0f));
    };
    if (end && e->next < 0) s.along = once + turn(e->dy, -e->dx);
    else if (first) s.along = 2 * once + ending + turn(-e->dy, e->dx);
    else if (side > 0) s.along = 2 * once + ending - run;
    return s;
}

bool Outline::flat(float py, float in, float& from, float& to, float least) const {
    if (perimeter <= 0) return false;
    if (shape.kind == Shape::Circle) {
        const auto m = place(shape.x, shape.y);
        const float r = shape.w - std::max(in, least), dy = py - m[1];
        if (r <= std::fabs(dy)) return false;
        const float w = std::sqrt(r * r - dy * dy);
        return from = m[0] - w, to = m[0] + w, true;
    }
    if (shape.kind != Shape::Rect || std::fabs(place.s) > 1e-6f || place.c < 0) return false;
    const float y = py - place.dy, x = shape.x + place.dx;
    const auto& k = shape.sides;
    const float top = y - shape.y, bottom = shape.y + shape.h - y;
    auto off = [&](int side) { return std::max(in * k[(size_t)side], least); };
    if (top < off(0) || bottom < off(2)) return false;
    from = x + off(3), to = x + shape.w - off(1);
    auto round = [&](int c, float v) {   // how much further in a corner takes the row's end
        const float r = shape.radius[c];
        if (v >= r) return 0.0f;
        if (r <= in) return std::max(0.0f, r - in);
        const float b = r - v, a = (r - in) * (r - in) - b * b;
        return a > 0 ? r - std::sqrt(a) - in : r - in;
    };
    from += std::max(round(0, top), round(3, bottom));
    to -= std::max(round(1, top), round(2, bottom));
    return from < to;
}

bool Outline::even(float py, float& from, float& to, Spot& spot) const {
    if (shape.kind != Shape::Rect || perimeter <= 0 || std::fabs(place.s) > 1e-6f || place.c < 0) return false;
    const auto& k = shape.sides;
    const float y = py - place.dy, x = shape.x + place.dx, top = y - shape.y, bottom = shape.y + shape.h - y;
    const bool low = k[0] <= 0 || (k[2] > 0 && bottom / k[2] < top / k[0]);
    const int side = low ? 2 : 0;
    if (k[side] <= 0) return false;
    const float in = low ? bottom : top, share = std::max(in / k[side], 0.0f);
    const float l = std::max({k[3] * share, shape.radius[0], shape.radius[3]}), r = std::max({k[1] * share, shape.radius[1], shape.radius[2]});
    from = x + l, to = x + shape.w - r;
    spot = {in, low ? 180.0f : 0.0f, std::min(k[0] <= 0 ? top : 1e6f, k[2] <= 0 ? bottom : 1e6f)};
    if (k[1] <= 0 || k[3] <= 0) return false;   // shortcut: a row with an open end is worked out pixel by pixel; give the stretch when one is slow
    return from < to;
}

bool Outline::upright(float py, float in) const {
    if (shape.kind != Shape::Rect || lean != 0 || perimeter <= 0) return false;
    const auto &k = shape.sides, &r = shape.radius;
    const float y = place.back(0, py)[1], up = y - shape.y, down = shape.y + shape.h - y;
    float least = 1e9f;
    for (float side : {k[1], k[3]})
        if (side > 0) least = std::min(least, side);
    auto clear = [&](float d, float side, float round) { return d >= round && d >= in && (side <= 0 || d * least > in * side); };
    return clear(up, k[0], std::max(r[0], r[1])) && clear(down, k[2], std::max(r[2], r[3]));
}

float Outline::widened(float facing) const {
    float a = (facing - lean) / 90;
    a -= 4 * std::floor(a / 4);
    const int i = (int)a & 3;
    const float f = a - std::floor(a), p = shape.sides[i], q = shape.sides[(i + 1) & 3];
    return p <= 0 ? std::max(q, 1e-3f) : q <= 0 ? p : p + (q - p) * f;
}

std::vector<Outline::Node> Outline::nodes(float degrees, float px) const {
    std::vector<Node> out;
    if (perimeter <= 0) return out;
    bool read = true;
    auto put = [&](float along, float x, float y, float facing) {
        const auto q = place(x, y);
        out.push_back({along, q[0], q[1], whole(facing + lean), read});
    };
    auto straight = [&](float along, float x, float y, float dx, float dy, float length, float facing) {
        const int n = std::max(1, (int)std::ceil(length / px));
        for (int i = 0; i <= n; ++i) put(along + length * (float)i / (float)n, x + dx * length * (float)i / (float)n, y + dy * length * (float)i / (float)n, facing);
    };
    auto round = [&](float along, float length, float x, float y, float r, float from, float sweep) {   // degrees; without the first and the last
        const int n = std::max(1, (int)std::ceil(std::fabs(sweep) / degrees));
        for (int i = 1; i < n; ++i) {
            const float t = (float)i / (float)n, a = (from + sweep * t) / kDegrees;
            put(along + length * t, x + r * std::sin(a), y - r * std::cos(a), from + sweep * t);
        }
    };
    if (shape.kind == Shape::Circle) {
        put(0, shape.x, shape.y - shape.w, 0);
        round(0, perimeter, shape.x, shape.y, shape.w, 0, 360);
    } else if (shape.kind == Shape::Rect) {
        static const float kWay[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
        float a = 0;
        for (int i = 0; i < 4; ++i) {
            const float before = shape.radius[(size_t)i], after = shape.radius[(size_t)(i + 1) % 4], length = std::max((i & 1 ? shape.h : shape.w) - before - after, 0.0f), l = length + before;
            const float *d = kWay[i], *q = kWay[(i + 1) % 4], x = i == 0 || i == 3 ? shape.x : shape.x + shape.w, y = i < 2 ? shape.y : shape.y + shape.h;   // the side's first corner
            const bool shut = shape.sides[(size_t)i] > 0, next = shape.sides[(size_t)(i + 1) % 4] > 0;
            read = shut || shape.sides == std::array<float, 4>{};   // no point is nearest to an open side, nor to a corner beside one
            straight(a, x + d[0] * before, y + d[1] * before, d[0], d[1], length, 90 * (float)i);
            read = shut && next;
            round(a + length, corner(i), x + d[0] * l + q[0] * after, y + d[1] * l + q[1] * after, after, 90 * (float)i, 90);
            a += length + corner(i);
        }
    } else {
        const bool line = shape.kind == Shape::Line;
        const Edge &z = edges.back(), &b = edges.front();
        const float once = z.along + z.length + (line && loop ? std::fabs(z.bend) * middle : 0), ending = loop ? 1 : kPi * middle;
        auto side = [&](const Edge& e, float left) {   // one side of an edge, and the corner after it
            const float nx = left * e.dy, ny = -left * e.dx, f = facingOf(nx, ny), w = line ? middle : 0, bend = e.bend * kDegrees, room = std::fabs(e.bend) * (line ? middle : kFan);
            if (left > 0 || !line) {
                straight(e.along, e.x + nx * w, e.y + ny * w, e.dx, e.dy, e.length, f);
                round(e.along + e.length, room, e.x + e.dx * e.length, e.y + e.dy * e.length, w, f, bend);
            } else {   // the way back
                if (e.next >= 0) round(2 * once + ending - e.along - e.length - room, room, e.x + e.dx * e.length, e.y + e.dy * e.length, w, f + bend, -bend);
                straight(2 * once + ending - e.along - e.length, e.x + e.dx * e.length + nx * w, e.y + e.dy * e.length + ny * w, -e.dx, -e.dy, e.length, f);
            }
        };
        if (line) {
            for (const Edge& e : edges) side(e, 1);
            if (!loop) round(once, ending, z.x + z.dx * z.length, z.y + z.dy * z.length, middle, facingOf(z.dy, -z.dx), 180);
            else {   // each side closes on itself
                out.push_back(out.front());
                out.back().along = once;
            }
            const size_t back = out.size();
            for (size_t i = edges.size(); i-- > 0;) side(edges[i], -1);
            if (!loop) round(2 * once + ending, ending, b.x, b.y, middle, facingOf(-b.dy, b.dx), 180);
            else {
                out.push_back(out[back]);
                out.back().along = perimeter;
                return out;
            }
        } else {
            size_t first = 0;
            for (const Edge& e : edges) {   // outwards is the side of it that the even-odd rule leaves out
                const float mx = e.x + e.dx * e.length / 2, my = e.y + e.dy * e.length / 2, d = std::min(1e-2f, e.length / 8);
                side(e, nearest(mx + e.dy * d, my - e.dx * d, 1e9f).in < 0 ? 1.0f : -1.0f);
                if (e.next <= &e - edges.data()) {   // the contour closes
                    out.push_back(out[first]);
                    out.back().along = e.along + e.length + std::fabs(e.bend) * kFan;
                    first = out.size();
                }
            }
        }
    }
    if (shape.kind == Shape::Polygon || shape.kind == Shape::Path) return out;
    out.push_back(out.front());
    out.back().along = perimeter;
    return out;
}

// ---- the profile ----------------------------------------------------------------------------------

Profile::Profile(std::vector<std::array<float, 2>> p, bool bends) : points(std::move(p)), smooth(bends) {
    const size_t n = points.size();
    for (size_t i = 1; i < n; ++i) points[i][0] = std::max(points[i][0], points[i - 1][0]);
    std::vector<float> chord(n + 1, 0);   // the sine of each stretch's lean, 2 for a step; one before the first point
    for (size_t i = 0; i + 1 < n; ++i) {
        const float x = points[i + 1][0] - points[i][0], y = points[i + 1][1] - points[i][1];
        chord[i + 1] = x < 1e-4f ? 2 : y / std::sqrt(x * x + y * y);
    }
    lean.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const bool before = i > 0 && chord[i] != 2, after = i + 1 < n && chord[i + 1] != 2;
        lean[i] = {before ? chord[i] : 0, after ? chord[i + 1] : 0};
        if (smooth && before && after) lean[i][0] = lean[i][1] = std::sin((std::asin(chord[i]) + std::asin(chord[i + 1])) / 2);
        if (smooth && before && i + 1 == n) lean[i][0] = 0;
    }
    if (smooth)   // where a bend starts, it bends as it goes on
        for (size_t i = 0; i + 1 < n; ++i)
            if (chord[i + 1] != 2 && (i == 0 || chord[i] == 2)) lean[i][1] = std::clamp(2 * chord[i + 1] - lean[i + 1][0], -1.0f, 1.0f);
}

float Profile::at(float in, float& slope) const {
    slope = 0;
    if (points.empty()) return 0;
    if (points.size() == 1 || in >= points.back()[0]) return points.back()[1];
    size_t i = 0;
    while (i + 2 < points.size() && in >= points[i + 1][0]) ++i;
    const auto &a = points[i], &b = points[i + 1];
    const float t = std::clamp((in - a[0]) / (b[0] - a[0]), 0.0f, 1.0f), from = lean[i][1], to = lean[i + 1][0], s = from + (to - from) * t, c = std::sqrt(std::max(1 - s * s, 1e-6f));
    slope = s / c;
    // The height that goes with a lean whose sine runs straight from the one end to the other.
    const float ca = std::sqrt(1 - from * from), cb = std::sqrt(1 - to * to), share = std::fabs(ca - cb) < 1e-3f ? t : std::clamp((ca - c) / (ca - cb), 0.0f, 1.0f);
    return a[1] + (b[1] - a[1]) * share;
}

float Profile::highest() const {
    float h = points.empty() ? 0 : points[0][1];
    for (const auto& p : points) h = std::max(h, p[1]);
    return h;
}

int Profile::stretch(float in) const {
    int k = 0;
    for (size_t i = 0; i + 1 < points.size() && in >= points[i + 1][0]; ++i) k += points[i + 1][0] - points[i][0] >= 1e-4f;
    return k;
}

} // namespace hollow::paint
