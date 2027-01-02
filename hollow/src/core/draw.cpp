// Software renderer: alpha blending, tiles, nine-slice and picture-font text into a 32-bit canvas.
#include "core.h"
#include <algorithm>
#include <cctype>
#include <cstring>

namespace hollow {

// Over an opaque canvas the blends are integer ones: images
// and glyphs (s a + d (255 - a)) >> 8, fills and single pixels (s a + d (256 - a)) >> 8, both
// truncating, so a translucent edge comes out up to a level darker than an exact blend would.
template <uint32_t Rest> static inline void blend(uint32_t& d, uint32_t s) {
    uint32_t sa = s >> 24;
    if (sa == 0) return;
    if (sa == 255) { d = s; return; }
    uint32_t da = d >> 24;
    if (da == 255) {
        uint32_t ia = Rest - sa;
        uint32_t rb = ((s & 0xff00ff) * sa + (d & 0xff00ff) * ia) >> 8 & 0xff00ff;
        uint32_t g = ((s & 0xff00) * sa + (d & 0xff00) * ia) >> 8 & 0xff00;
        d = 0xff000000u | rb | g;
        return;
    }
    // straight alpha over a partly transparent canvas (offscreen renders)
    uint32_t dw = da * (255 - sa) / 255, oa = sa + dw;
    if (!oa) { d = 0; return; }
    uint32_t o = oa << 24;
    for (int sh = 0; sh < 24; sh += 8) {
        uint32_t c = ((s >> sh & 255) * sa + (d >> sh & 255) * dw + oa / 2) / oa;
        o |= c << sh;
    }
    d = o;
}

// blend<255> over n pixels. Sixteen at a time, since most runs are all solid, all clear, or over opaque pixels: there the
// compiler can work on several at once.
static void blendRow(uint32_t* d, const uint32_t* s, int n) {
    constexpr int kRun = 16;
    for (; n >= kRun; n -= kRun, d += kRun, s += kRun) {
        uint32_t all = ~0u, any = 0, under = ~0u;
        for (int i = 0; i < kRun; ++i) all &= s[i], any |= s[i], under &= d[i];
        if (any >> 24 == 0) continue;
        if (all >> 24 == 255) std::memcpy(d, s, kRun * sizeof *d);
        else if (under >> 24 == 255) {
            uint32_t to[kRun];
            for (int i = 0; i < kRun; ++i) {
                const uint32_t p = s[i], q = d[i], a = p >> 24, b = 255 - a;
                const uint32_t mixed = 0xff000000u | (((p & 0xff00ff) * a + (q & 0xff00ff) * b) >> 8 & 0xff00ff) | (((p & 0xff00) * a + (q & 0xff00) * b) >> 8 & 0xff00);
                to[i] = a == 0 ? q : a == 255 ? p : mixed;
            }
            std::memcpy(d, to, sizeof to);
        } else for (int i = 0; i < kRun; ++i) blend<255>(d[i], s[i]);
    }
    for (int i = 0; i < n; ++i) blend<255>(d[i], s[i]);
}

// A source pixel drawn at window point (x, y) through the surface: light grey pixels take the
// texture's colour there times their own lightness, blended by how light and how grey they are.
// With a reflecting surface the lookup moves by the image pixel's slope (sl) and the sheet's.
static inline uint32_t surfaced(const Surface* sf, uint32_t s, int x, int y, const int8_t* sl = nullptr) {
    if (!sf) return s;
    uint32_t r = s >> 16 & 255, g = s >> 8 & 255, b = s & 255;
    uint32_t hi = std::max({r, g, b}), lo = std::min({r, g, b}), l = (77 * r + 150 * g + 29 * b) >> 8;
    uint32_t w = (uint32_t)(sf->weight[l] * sf->chroma[hi - lo]) >> 8;
    if (!w) return s;
    const Image& t = *sf->tex;
    int ex = x, ey = y;
    if (sl) {
        ex += sl[0] * sf->relief / 128;
        ey += sl[1] * sf->relief / 128;
    }
    if (sf->normals) {
        const Image& n = *sf->normals;
        uint32_t q = n.px[(size_t)(y % n.h) * n.w + (size_t)(x % n.w)];
        ex += ((int)(q >> 16 & 255) - 128) * sf->dents / 128;
        ey += ((int)(q >> 8 & 255) - 128) * sf->dents / 128;
    }
    ex = (ex % t.w + t.w) % t.w;
    ey = (ey % t.h + t.h) % t.h;
    uint32_t p = t.px[(size_t)ey * t.w + (size_t)ex];
    uint32_t nr = (p >> 16 & 255) * l / 255, ng = (p >> 8 & 255) * l / 255, nb = (p & 255) * l / 255;
    r += (int)((int)nr - (int)r) * (int)w / 256;
    g += (int)((int)ng - (int)g) * (int)w / 256;
    b += (int)((int)nb - (int)b) * (int)w / 256;
    return (s & 0xff000000u) | r << 16 | g << 8 | b;
}

// A fill's "tint": each channel times the tint's over the art's lightness (Image::lightness), so a grey
// tile 0 takes the tint's colour where it is as light as on average, lighter and darker where the art is
// (and its other tiles in proportion). Alpha is the art's.
static inline uint32_t tinted(uint32_t s, uint32_t t, int lightness) {
    if (!t) return s;
    uint32_t o = s & 0xff000000u;
    for (int sh = 0; sh < 24; sh += 8) o |= std::min(255u, (s >> sh & 255) * (t >> sh & 255) / (uint32_t)lightness) << sh;
    return o;
}

void fillRect(Canvas& c, Rect r, uint32_t argb, const Surface* sf) {
    r = r & c.clip;
    for (int y = r.y; y < r.y + r.h; ++y) {
        uint32_t* row = c.px + (size_t)y * c.w;
        for (int x = r.x; x < r.x + r.w; ++x) blend<256>(row[x], surfaced(sf, argb, x, y));
    }
}

// The slope of image pixel (x, y), when the image has one.
static inline const int8_t* slopeAt(const Image& img, int x, int y) {
    return img.slope.empty() ? nullptr : &img.slope[2 * ((size_t)y * img.w + x)];
}

// Copies src (a rect of img) scaled to dst (nearest neighbour), clipped to clip.
static void blit(Canvas& c, const Image& img, Rect src, Rect dst, Rect clip, const Surface* sf = nullptr, uint32_t tint = 0) {
    if (src.empty() || dst.empty()) return;
    Rect r = dst & clip;
    const int light = tint ? img.lightness : 0;   // another thread may be drawing tile 0
    for (int y = r.y; y < r.y + r.h; ++y) {
        int sy = src.y + (int)((2LL * (y - dst.y) + 1) * src.h / (2LL * dst.h));
        const uint32_t* srow = img.px.data() + (size_t)sy * img.w;
        uint32_t* drow = c.px + (size_t)y * c.w;
        if (src.w == dst.w && !sf && !tint) {
            blendRow(drow + r.x, srow + src.x + (r.x - dst.x), r.w);
            continue;
        }
        for (int x = r.x; x < r.x + r.w; ++x) {
            int sx = src.w == dst.w ? src.x + (x - dst.x) : src.x + (int)((2LL * (x - dst.x) + 1) * src.w / (2LL * dst.w));
            uint32_t s = tinted(srow[sx], tint, light);
            blend<255>(drow[x], sf ? surfaced(sf, s, x, y, slopeAt(img, sx, sy)) : s);
        }
    }
}

// Fills dst with src repeated from dst's top-left, clipped to clip: the edges and
// the centre of a nine-slice image are drawn this way (corners come out 1:1 since their sizes match).
static void repeat(Canvas& c, const Image& img, Rect src, Rect dst, Rect clip, const Surface* sf, uint32_t tint) {
    if (src.empty() || dst.empty()) return;
    Rect r = dst & clip;
    const int light = tint ? img.lightness : 0;   // another thread may be drawing tile 0
    for (int y = r.y; y < r.y + r.h; ++y) {
        int sy = src.y + (y - dst.y) % src.h;
        const uint32_t* srow = img.px.data() + (size_t)sy * img.w + src.x;
        uint32_t* drow = c.px + (size_t)y * c.w;
        if (!sf && !tint) {
            for (int x = r.x, n; x < r.x + r.w; x += n) {
                const int sx = (x - dst.x) % src.w;
                n = std::min(src.w - sx, r.x + r.w - x);
                blendRow(drow + x, srow + sx, n);
            }
            continue;
        }
        for (int x = r.x; x < r.x + r.w; ++x) {
            int sx = (x - dst.x) % src.w;
            uint32_t s = tinted(srow[sx], tint, light);
            blend<255>(drow[x], sf ? surfaced(sf, s, x, y, slopeAt(img, src.x + sx, sy)) : s);
        }
    }
}

void drawBetween(Canvas& c, Rect r, double at, const std::function<void(Canvas&, int)>& draw) {
    const uint32_t k = (uint32_t)std::lround(std::clamp(at, 0.0, 1.0) * 256);
    if (k == 0 || k == 256) return draw(c, k != 0);
    r = r & c.clip & Rect{0, 0, c.w, c.h};
    if (r.empty()) return;
    std::vector<uint32_t, Blank<uint32_t>> under((size_t)r.w * r.h), first(under.size());   // what lies there, and the first state on it
    const auto row = [&](int y) { return c.px + (size_t)(r.y + y) * c.w + r.x; };
    const auto kept = [&](auto& v, int y) { return v.data() + (size_t)y * r.w; };
    for (int y = 0; y < r.h; ++y) std::copy_n(row(y), r.w, kept(under, y));
    draw(c, 0);
    for (int y = 0; y < r.h; ++y) std::copy_n(row(y), r.w, kept(first, y)), std::copy_n(kept(under, y), r.w, row(y));
    draw(c, 1);
    for (int y = 0; y < r.h; ++y) {
        uint32_t* to = row(y);
        const uint32_t* from = kept(first, y);
        for (int x = 0; x < r.w; ++x) {
            const uint32_t a = from[x], b = to[x];
            to[x] = (((a & 0xff00ff) * (256 - k) + (b & 0xff00ff) * k) >> 8 & 0xff00ff) | (((a >> 8 & 0xff00ff) * (256 - k) + (b >> 8 & 0xff00ff) * k) & 0xff00ff00);
        }
    }
}

bool Fade::step(const Image& img, bool now, bool began) {
    using namespace std::chrono;
    const auto time = steady_clock::now();
    const double was = at;
    if (at >= 1 && (painted || time - there >= milliseconds(100))) whole = false;
    if (began) whole = true;
    const bool to = now || whole;
    if (to != on && !moving()) last = time - microseconds(16667);   // it starts: the first frame shows it moving
    on = to;
    const double ms = img.fade[on ? 0 : 1], part = duration<double, std::milli>(time - last).count() / std::max(ms, 1.0);
    last = time;
    if (ms <= 0 || !img.drawn(on)) at = on;   // not drawn yet: as it changed without a fade
    else at = std::clamp(at + (on ? part : -part), 0.0, 1.0);
    if (at < 1) painted = false;
    else if (was < 1) there = time;
    return at != was;
}

// "passes": art composited more than once (the same pixels blended again).
void drawImage(Canvas& c, const Image& img, int tile, Rect dst, bool stretch, const Surface* surface, uint32_t tint, const bool* same) {
    Rect clip = c.clip & dst;
    if (clip.empty()) return;
    img.ready(tile);
    if (tint) img.ready(0);   // its lightness
    if (img.px.empty()) return;
    const Surface* sf = surface && surface->tex && img.surface ? surface : nullptr;
    Rect t = img.tile(tile);
    for (int pass = 0; pass < std::max(img.passes, 1); ++pass) {
    if (!img.sliced || (t.w == dst.w && t.h == dst.h)) {
        blit(c, img, t, stretch ? dst : Rect{dst.x, dst.y, t.w, t.h}, clip, sf, tint);
        continue;
    }
    int top = std::min(img.slice[0], t.h), right = std::min(img.slice[1], t.w);
    int bottom = std::min(img.slice[2], t.h - top), left = std::min(img.slice[3], t.w - right);
    // Without bands, a rect that is a pixel off by rounding alone keeps both ends: the middle row or column is left out or drawn twice.
    if (same && same[0] && !left && !right && std::abs(dst.w - t.w) == 1) left = t.w / 2, right = t.w - left - 1;
    if (same && same[1] && !top && !bottom && std::abs(dst.h - t.h) == 1) top = t.h / 2, bottom = t.h - top - 1;
    int sx[4] = {0, left, t.w - right, t.w}, sy[4] = {0, top, t.h - bottom, t.h};
    int dx[4] = {0, left, dst.w - right, dst.w}, dy[4] = {0, top, dst.h - bottom, dst.h};
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i)
            repeat(c, img, {t.x + sx[i], t.y + sy[j], sx[i + 1] - sx[i], sy[j + 1] - sy[j]},
                   {dst.x + dx[i], dst.y + dy[j], dx[i + 1] - dx[i], dy[j + 1] - dy[j]}, clip, sf, tint);
    }
}

void bakeSurface(Image& img, int x, int y, const Surface& sf) {
    if (!sf.tex || img.px.empty()) return;
    for (int t = 0; t < std::max(img.tiles, 1); ++t) {
        const Rect tr = img.tile(t);
        for (int py = tr.y; py < tr.y + tr.h; ++py)
            for (int px = tr.x; px < tr.x + tr.w; ++px) {
                uint32_t& p = img.px[(size_t)py * img.w + px];
                p = surfaced(&sf, p, x + px - tr.x, y + py - tr.y, slopeAt(img, px, py));
            }
    }
}

static unsigned nextCode(const std::string& s, size_t& i) {   // a UTF-8 code point; Font::glyph gives its cell
    unsigned char c = (unsigned char)s[i];
    int len = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    unsigned cp = len == 1 ? c : c & (0x3f >> (len - 1));
    for (int k = 1; k < len && i + k < s.size(); ++k) cp = cp << 6 | ((unsigned char)s[i + k] & 63);
    i += len;
    return cp;
}

// One run of text in one font from the pen at x, its glyphs' tops at y.
static void drawRun(Canvas& c, const Font& f, const std::string& s, int x0, int y) {
    int pen = 0;   // in 1/64 px, so fractional advances add up
    for (size_t i = 0; i < s.size() && x0 + (pen >> 6) < c.clip.x + c.clip.w;) {
        const unsigned g = f.glyph(nextCode(s, i));
        blit(c, f.img, {f.x[g], f.top, f.w[g], f.height}, {x0 + ((pen + 32) >> 6) + f.ox[g], y, f.w[g], f.height}, c.clip);
        pen += f.adv[g];
    }
}

int textTop(const Font& f, int h, int lines) {
    int top = f.ink0, bottom = f.height * (lines - 1) + f.ink1;   // the block's first and last ink row
    return (h - 1 - top - bottom) / 2;
}

std::vector<std::string> textLines(const Font& f, const std::string& s, int width, bool multiline, bool wrap) {
    std::vector<std::string> lines(1);
    for (size_t i = 0; i < s.size(); ++i) {
        bool br = s[i] == '\n' || (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == 'n');
        if (!br) { lines.back() += s[i]; continue; }
        if (s[i] == '\\') ++i;
        if (!multiline) break;
        lines.emplace_back();
    }
    if (!wrap) return lines;
    // each line broken at its spaces where the next word would run past the width; a longer word keeps a line of its own
    std::vector<std::string> out;
    for (auto& line : lines) {
        std::string cur;
        for (size_t i = 0; i <= line.size();) {
            const size_t e = std::min(line.find(' ', i), line.size());
            const std::string word = line.substr(i, e - i), longer = cur.empty() ? word : cur + ' ' + word;
            if (!cur.empty() && f.width(longer) > width) {
                out.push_back(cur);
                cur = word;
            } else {
                cur = longer;
            }
            i = e + 1;
        }
        out.push_back(cur);
    }
    return out;
}

void drawText(Canvas& c, const Font& f, const std::string& s, Rect r, int align, int valign, bool multiline, bool wrap) {
    const std::vector<std::string> lines = textLines(f, s, r.w, multiline, wrap);
    // Middle and bottom go by the cap band rather than the glyph box: a picture font's blank rows
    // above the capitals and below the descenders are lopsided, and centring the box hands that
    // lopsidedness to every dropdown and value field. Top is left alone, since a skin that aligns to
    // the top of a rect is placing the box itself.
    int n = (int)lines.size();
    int dy = valign == 1 ? textTop(f, r.h, n) : valign == 2 ? r.h - 1 - (f.height * (n - 1) + f.ink1) : 0;
    // Lines are clipped to r's bottom, so that text too tall for its rect is cut rather than drawn
    // over its neighbours - but never so tightly that the first line loses its own descenders, which
    // sit below the band the rect was sized around.
    int ymax = std::max(r.y + r.h, r.y + dy + f.height);
    Rect saved = c.clip;
    for (auto& line : lines) {
        int tw = f.width(line);
        int dx = align == 1 ? (r.w - tw) / 2 : align == 2 ? r.w - tw : 0;
        c.clip = saved & Rect{r.x + dx, r.y + dy, r.w - dx, ymax - r.y - dy};
        drawRun(c, f, line, r.x + dx, r.y + dy);
        dy += f.height;
    }
    c.clip = saved;
}

// ---- markdown --------------------------------------------------------------------------------------

namespace {
struct MdPiece { std::string text; bool bold = false; };

bool mdWordChar(const std::string& s, size_t i) { return i < s.size() && (std::isalnum((unsigned char)s[i]) || (unsigned char)s[i] >= 0x80); }

// A line's inline markdown as pieces, bold or not: **bold** and __bold__; *italic* and _italic_ (a marker at a
// word's edge, not inside one: snake_case and 2*3 keep theirs) as plain text; [text](url) as its text; ![alt](src)
// left out; `code` without its backticks; a backslash escapes the mark after it.
std::vector<MdPiece> mdInline(const std::string& s) {
    std::vector<MdPiece> out(1);
    bool bold = false;
    size_t linkEnd = std::string::npos, skipTo = 0;
    auto put = [&](const std::string& t) {
        if (out.back().bold != bold && !out.back().text.empty()) out.emplace_back();
        out.back().bold = bold;
        out.back().text += t;
    };
    for (size_t i = 0; i < s.size();) {
        if (i == linkEnd) { i = skipTo, linkEnd = std::string::npos; continue; }   // a link's "](url)"
        const char ch = s[i];
        if (ch == '\\' && i + 1 < s.size() && std::strchr("\\`*_{}[]()#+-.!>|", s[i + 1])) { put(std::string(1, s[i + 1])); i += 2; continue; }
        if ((ch == '*' || ch == '_') && i + 1 < s.size() && s[i + 1] == ch) { bold = !bold; i += 2; continue; }
        if ((ch == '*' || ch == '_') && mdWordChar(s, i + 1) != (i > 0 && mdWordChar(s, i - 1))) { ++i; continue; }
        if (ch == '`') { ++i; continue; }
        if ((ch == '[' || (ch == '!' && i + 1 < s.size() && s[i + 1] == '[')) && linkEnd == std::string::npos) {
            const size_t open = ch == '!' ? i + 1 : i, close = s.find("](", open + 1), end = close == std::string::npos ? close : s.find(')', close + 2);
            if (end != std::string::npos) {
                if (ch == '!') { i = end + 1; continue; }   // a picture: nothing to show
                linkEnd = close, skipTo = end + 1;
                ++i;
                continue;
            }
        }
        size_t n = 1;   // the whole UTF-8 sequence
        while (i + n < s.size() && ((unsigned char)s[i + n] & 0xc0) == 0x80) ++n;
        put(s.substr(i, n));
        i += n;
    }
    return out;
}
}   // namespace

std::vector<MdLine> markdownLines(const std::vector<Font>& fonts, const std::string& s, int width, int body, int heading, int bold) {
    if (heading < 0) heading = body;
    if (bold < 0) bold = body;
    enum { Text, Heading, Bullet, Gap, Code };
    struct Block { int kind; std::string text; };
    std::vector<Block> blocks;
    bool fence = false;
    for (size_t p = 0; p <= s.size();) {
        const size_t e = std::min(s.find('\n', p), s.size());
        std::string t = s.substr(p, e - p);
        p = e + 1;
        while (!t.empty() && (t.back() == '\r' || t.back() == ' ' || t.back() == '\t')) t.pop_back();
        const size_t lead = t.find_first_not_of(" \t");
        if (lead != std::string::npos && t.compare(lead, 3, "```") == 0) { fence = !fence; continue; }
        if (fence) { blocks.push_back({Code, t}); continue; }
        if (lead == std::string::npos) {   // a blank line: one gap between paragraphs, none leading
            if (!blocks.empty() && blocks.back().kind != Gap) blocks.push_back({Gap, ""});
            continue;
        }
        std::string b = t.substr(lead);
        const size_t h = b.find_first_not_of('#');
        if (h >= 1 && h <= 6 && h < b.size() && b[h] == ' ') {
            std::string text = b.substr(h + 1);
            while (!text.empty() && (text.back() == '#' || text.back() == ' ')) text.pop_back();
            blocks.push_back({Heading, text});
            continue;
        }
        if (b.size() >= 3 && (b[0] == '-' || b[0] == '*' || b[0] == '_') && b.find_first_not_of(std::string(1, b[0]) + " ") == std::string::npos) {
            if (!blocks.empty() && blocks.back().kind != Gap) blocks.push_back({Gap, ""});   // a rule: a gap
            continue;
        }
        if ((b[0] == '-' || b[0] == '*' || b[0] == '+') && b.size() > 1 && b[1] == ' ') {
            blocks.push_back({Bullet, b.substr(2)});
            continue;
        }
        if (b[0] == '>') b = b.substr(b.find_first_not_of("> "));
        if (lead >= 2 && !blocks.empty() && blocks.back().kind == Bullet) {   // a bullet's own next line
            blocks.back().text += " " + b;
            continue;
        }
        blocks.push_back({Text, b});
    }
    while (!blocks.empty() && blocks.back().kind == Gap) blocks.pop_back();

    std::vector<MdLine> out;
    const Font& fb = fonts[(size_t)body];
    const std::string dot = "\xE2\x80\xA2";   // a bullet
    for (const Block& b : blocks) {
        if (b.kind == Gap) { out.push_back({{}, std::max(1, fb.height / 2)}); continue; }
        const int base = b.kind == Heading ? heading : body;
        struct Word { std::vector<MdRun> runs; int w = 0; };
        std::vector<Word> words(1);
        const std::vector<MdPiece> pieces = b.kind == Code ? std::vector<MdPiece>{{b.text, false}} : mdInline(b.text);
        for (const MdPiece& piece : pieces) {
            const int f = b.kind == Heading ? heading : piece.bold ? bold : body;
            for (char ch : piece.text) {
                if (ch == ' ' || ch == '\t') {
                    if (!words.back().runs.empty()) words.emplace_back();
                    continue;
                }
                if (words.back().runs.empty() || words.back().runs.back().font != f) words.back().runs.push_back({"", f, 0});
                words.back().runs.back().text += ch;
            }
        }
        if (words.back().runs.empty()) words.pop_back();
        for (Word& w : words)
            for (MdRun& r : w.runs) r.x = w.w, w.w += fonts[(size_t)r.font].width(r.text);
        const int indent = b.kind == Bullet ? fb.width(dot + " ") : 0, space = fonts[(size_t)base].width(" ");
        MdLine line;
        if (b.kind == Bullet) line.runs.push_back({dot, body, 0});
        int x = indent;
        bool any = false;   // a word on the line yet
        auto close = [&] {
            line.height = fonts[(size_t)base].height;
            for (const MdRun& r : line.runs) line.height = std::max(line.height, fonts[(size_t)r.font].height);
            out.push_back(std::move(line));
            line = MdLine();
        };
        for (const Word& w : words) {
            int at = any ? x + space : x;
            if (any && at + w.w > width) {   // on to the next line; a word too long keeps a line of its own
                close();
                at = indent;
            }
            for (const MdRun& r : w.runs) line.runs.push_back({r.text, r.font, at + r.x});
            x = at + w.w;
            any = true;
        }
        close();
    }
    return out;
}

int markdownHeight(const std::vector<MdLine>& lines) {
    int h = 0;
    for (const MdLine& l : lines) h += l.height;
    return h;
}

void drawMarkdown(Canvas& c, const std::vector<Font>& fonts, const std::vector<MdLine>& lines, Rect r) {
    const Rect saved = c.clip;
    c.clip = saved & r;
    int y = r.y;
    for (const MdLine& l : lines) {
        if (y >= c.clip.y + c.clip.h) break;
        if (y + l.height > c.clip.y)
            for (const MdRun& run : l.runs) {
                const Font& f = fonts[(size_t)run.font];
                drawRun(c, f, run.text, r.x + run.x, y + l.height - f.height);   // the line's fonts share their bottom
            }
        y += l.height;
    }
    c.clip = saved;
}

} // namespace hollow
