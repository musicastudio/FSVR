// Reads elements from their files. People write these by hand, so whatever isn't known is an error that says where it is.
#include "art.h"
#include "texture.h"
#include <set>
#include <utility>

namespace hollow::paint {

// An element as it is once its first tile has been read: what reading the others starts from.
struct Start {
    Element e;
    const Json* json = nullptr;
    Values base;                                                // the element's values
    std::vector<Values> states;                                 // and what they are in each of its states
    std::map<std::string, std::shared_ptr<const Part>> parts;   // the first tile's, as in Reader
};

namespace {

constexpr float kDegrees = 3.14159265f / 180;
constexpr int kDeepest = 16;        // files using files, groups in groups
constexpr size_t kMostEdges = 7;     // with the part's own, what Drawing has room for
constexpr char kOf = '\1';            // between a file and its own material's name
constexpr int kMostCopies = 4096, kMostTiles = 1024;

struct Reader {
    const Files& files;
    Shared& shared;
    std::string* error;
    std::string file;                                                       // the one being read
    std::string here = {};                                                  // the part being read, "part 2: "
    const Values* values = nullptr;
    std::array<double, 2> by{1, 1}, shift{};                                // `stretch`, across and down: a place p comes to lie at p * by + shift
    std::map<const Json*, std::vector<std::string>> mentions = {};          // the values a part's own fields mention
    std::map<std::string, std::shared_ptr<const Part>> parts = {};          // read, by all that shapes them and their place
    std::set<const Json*> checked = {};                                     // parts whose fields are known to belong there
    std::shared_ptr<const Start> start = {};

    void fail(const std::string& where, const std::string& what) {
        if (error->empty()) *error = "art/" + file + ".json: " + here + (where.empty() ? "" : where + ": ") + what;
    }

    // ---- values ----

    // A "$name" as its value; anything else as it is.
    const Json& at(const Json& j, const std::string& where) {
        static const Json none;
        if (j.type != Json::String || j.s.empty() || j.s[0] != '$') return j;
        const auto v = values ? values->find(j.s.substr(1)) : Values::const_iterator{};
        if (values && v != values->end()) return v->second->json;
        fail(where, "no value called " + j.s.substr(1));
        return none;
    }
    // What a value is set to: "$names" in it as their values, and a material of this file's own marked with the file, so that
    // it is still found where a shared file uses the value, and isn't taken for another file's of the same name.
    Json resolved(const Json& from, const std::string& where) {
        Json j = at(from, where);
        if (j.type == Json::String && j.s.find(kOf) == std::string::npos && own(file).has(j.s)) j.s = file + kOf + j.s;
        for (Json& i : j.items) i = resolved(i, where);
        return j;
    }
    static std::shared_ptr<const Value> kept(Json j) {
        std::string text = writeJson(j) + '\n';
        return std::make_shared<const Value>(Value{std::move(j), std::move(text)});
    }
    std::shared_ptr<const Value> settled(const Json& from, const std::string& where) {
        if (values && from.type == Json::String && !from.s.empty() && from.s[0] == '$' && own(file).type == Json::Null)   // another value, and no material here to mark in it
            if (const auto v = values->find(from.s.substr(1)); v != values->end()) return v->second;
        return kept(resolved(from, where));
    }
    static std::string plain(const std::string& name) { return name.substr(name.find(kOf) + 1); }   // without the file
    const std::vector<Json>& items(const Json& j, const std::string& where) {
        if (j.type != Json::Null && j.type != Json::Array) fail(where, "should be a list");
        return j.items;
    }
    const auto& members(const Json& j, const std::string& where) {
        if (j.type != Json::Null && j.type != Json::Object) fail(where, "should be an object");
        return j.members;
    }
    float number(const Json& from, const char* field, float def) {
        const Json& j = at(from[field], field);
        if (j.type == Json::Null) return def;
        if (j.type != Json::Number) fail(field, "should be a number");
        return (float)j.num(def);
    }
    bool flag(const Json& from, const char* field, bool def) {
        const Json& j = at(from[field], field);
        if (j.type == Json::Null) return def;
        if (j.type != Json::Bool) fail(field, "should be true or false");
        return j.flag(def);
    }
    std::string name(const Json& from, const char* field) {   // of a material, with its file where a value has marked it
        const Json& j = at(from[field], field);
        if (j.type != Json::Null && j.type != Json::String) fail(field, "should be text");
        return j.str();
    }
    std::string text(const Json& from, const char* field) { return plain(name(from, field)); }
    // A list of N numbers; false when there is none.
    template <size_t N> bool list(const Json& from, const std::string& where, std::array<float, N>& out) {
        const Json& j = at(from, where);
        if (j.type == Json::Null) return false;
        if (j.type != Json::Array || j.size() != N) return fail(where, "should be a list of " + std::to_string(N) + " numbers"), false;
        for (size_t i = 0; i < N; ++i) {
            const Json& v = at(j[i], where);
            if (v.type != Json::Number) return fail(where, "should be a list of " + std::to_string(N) + " numbers"), false;
            out[i] = (float)v.n;
        }
        return true;
    }
    template <size_t N> std::vector<std::array<float, N>> rows(const Json& from, const std::string& where) {
        const Json& j = at(from, where);
        std::vector<std::array<float, N>> out;
        if (j.type != Json::Null && j.type != Json::Array) fail(where, "should be a list");
        for (const Json& r : j.items) {
            std::array<float, N> a{};
            if (!list(r, where, a)) fail(where, "should be a list of lists of numbers");
            out.push_back(a);
        }
        return out;
    }
    std::array<float, 4> four(const Json& from, const char* field, float def) {   // one number for all, or four
        std::array<float, 4> out;
        const Json& j = at(from[field], field);
        out.fill(j.type == Json::Number ? (float)j.n : def);
        if (j.type != Json::Null && j.type != Json::Number) list(j, field, out);
        return out;
    }
    void known(const Json& j, const std::string& where, std::initializer_list<const char*> fields) {
        if (j.type != Json::Object) return fail(where, "should be an object");
        for (const auto& m : j.members)
            if (std::none_of(fields.begin(), fields.end(), [&](const char* f) { return m.first == f; })) fail(where, "unknown field \"" + m.first + "\"");
    }
    Rgb colour(const Json& from, const std::string& where) {
        const Json& j = at(from, where);
        if (std::array<float, 3> c{}; j.type == Json::Array) return list(j, where, c) ? Rgb{c[0], c[1], c[2]} : Rgb{};
        const std::string s = !j.s.empty() && j.s[0] == '@' ? paletteColour(shared.palette, j.s) : j.s;
        if (s.empty() || parseColour(s, 1) == 1) return fail(where, "no such colour: \"" + j.s + "\""), Rgb{};
        const uint32_t c = parseColour(s, 0);
        const float* t = linearTable();
        return {t[c >> 16 & 255], t[c >> 8 & 255], t[c & 255]};
    }

    // ---- files, materials, lights ----

    const Json* load(const std::string& name) {   // null: no such file
        auto [slot, fresh] = shared.known.files.try_emplace(name);
        if (fresh) {
            const auto f = files.find("art/" + name + ".json");
            if (f == files.end()) return nullptr;
            Json j;
            std::string wrong;
            if (!parseJson(f->second, j, &wrong)) *error = "art/" + name + ".json: " + wrong;
            slot->second = std::make_shared<const Json>(std::move(j));
        }
        return slot->second.get();
    }

    // A file's own materials.
    const Json& own(const std::string& name) {
        static const Json none;
        const Json* f = name == "materials" ? nullptr : load(name);
        return f ? (*f)["materials"] : none;
    }

    // By name: one of the file's that names it, else one of art/materials.json.
    const Material* material(const std::string& called, const std::string& where, int nested = 0, bool shares = false) {
        if (called.empty()) return nullptr;
        const std::string name = plain(called), from = called == name ? file : called.substr(0, called.find(kOf));
        const bool mine = !shares && own(from).has(name);
        const std::string key = mine ? from + kOf + name : name;
        if (const auto had = shared.known.materials.find(key); had != shared.known.materials.end()) return had->second.get();
        const Json* all = mine ? &own(from) : load("materials");
        if (!all || !all->has(name)) return fail(where, "no material called \"" + name + "\" in this file or in art/materials.json"), nullptr;
        Reader r{files, shared, error, mine ? from : "materials"};
        if (mine) r.here = "materials: ";
        const Json& j = (*all)[name];
        r.known(j, name, {"like", "colour", "metallic", "roughness", "coat", "coatRoughness", "opacity", "glow", "noise", "opacityNoise", "textures"});
        auto m = std::make_shared<Material>();
        if (const std::string like = r.text(j, "like"); !like.empty()) {   // another one, but for what is named here
            if (++nested > kDeepest) return r.fail(name + ": like", "goes round in a circle"), nullptr;
            if (const Material* other = r.material(like, name + ": like", nested, like == name)) *m = *other;   // its own name: the shared one
        }
        if (j.has("colour")) m->colour = r.colour(j["colour"], name + ": colour");
        m->metallic = r.number(j, "metallic", m->metallic), m->roughness = r.number(j, "roughness", m->roughness);
        m->coat = r.number(j, "coat", m->coat), m->coatRoughness = r.number(j, "coatRoughness", m->coatRoughness);
        m->opacity = r.number(j, "opacity", m->opacity), m->glow = r.flag(j, "glow", m->glow), m->noise = r.number(j, "noise", m->noise), m->opacityNoise = r.number(j, "opacityNoise", m->opacityNoise);
        if (const Json& t = j["textures"]; t.type != Json::Null) {
            r.known(t, name + ": textures", {"flecks", "streaks", "patches"});
            if (t.has("flecks")) m->flecks = r.flecks(t["flecks"], name + ": flecks");
            if (t.has("streaks")) m->streaks = r.streaks(t["streaks"], name + ": streaks");
            if (t.has("patches")) m->patches = r.patches(t["patches"], name + ": patches");
        }
        if (!error->empty()) return nullptr;   // not kept, or whoever asks next would hear of no mistake
        return (shared.known.materials[key] = m).get();
    }
    std::shared_ptr<const Flecks> flecks(const Json& j, const std::string& where) {
        known(j, where, {"count", "length", "width", "angle", "scatter", "strength", "tile", "soft"});
        auto f = std::make_shared<Flecks>();
        f->count = (int)number(j, "count", 0), f->length = number(j, "length", 1), f->width = number(j, "width", 1), f->angle = number(j, "angle", 0);
        f->scatter = number(j, "scatter", 0), f->strength = number(j, "strength", 0), f->tile = std::clamp(number(j, "tile", 256), 16.0f, 1024.0f), f->soft = number(j, "soft", 0);
        if (f->length <= 0 || f->width <= 0) fail(where, "length and width should be over 0");
        return f;
    }
    std::shared_ptr<const Streaks> streaks(const Json& j, const std::string& where) {
        known(j, where, {"angle", "width", "length", "strength"});
        auto s = std::make_shared<Streaks>();
        s->angle = number(j, "angle", 0), s->width = number(j, "width", 1), s->length = number(j, "length", 100), s->strength = number(j, "strength", 0);
        if (s->length <= 0 || s->width <= 0) fail(where, "length and width should be over 0");
        return s;
    }
    std::shared_ptr<const Patches> patches(const Json& j, const std::string& where) {
        known(j, where, {"ramp", "gradient", "clip", "patches", "hue", "bend"});
        auto p = std::make_shared<Patches>();
        for (const Json& r : items(j["ramp"], where + ": ramp")) {
            const uint32_t c = parseColour(r[1].str(), 1);
            if (c == 1 || r[0].type != Json::Number) fail(where + ": ramp", "should be a list of [lightness, \"#rrggbb\"]");
            p->ramp.push_back({(float)r[0].num(), {(float)(c >> 16 & 255), (float)(c >> 8 & 255), (float)(c & 255)}});
        }
        p->gradient = rows<2>(j["gradient"], where + ": gradient");
        if (p->ramp.size() < 2 || p->gradient.size() < 2) fail(where, "ramp and gradient should have two entries or more");
        list(j["clip"], where + ": clip", p->clip);
        for (const Json& r : items(j["patches"], where + ": patches")) {
            std::array<float, 11> v{};
            Json whole = r;
            if (whole.size() == 10) whole.items.emplace_back(), whole.items.back().type = Json::Number;   // no hue
            if (!list(whole, where + ": patches", v)) return p;
            for (size_t i = 4; i < 8; ++i) v[i] = std::max(v[i], 0.1f);
            p->patches.push_back({v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10]});
        }
        if (std::array<float, 3> h{}; list(j["hue"], where + ": hue", h)) p->hue = {h[0], h[1], h[2]};
        p->bend = number(j, "bend", 0);
        return p;
    }

    // A light, with its places in px for an element with this middle and half width.
    Light light(const std::string& name, float mx, float my, float half) {
        const Json* all = load("lights");
        Light l;
        if (!all || !all->has(name)) return fail("light", "no light called \"" + name + "\" in art/lights.json"), l;
        Reader r{files, shared, error, "lights"};
        const Json& j = (*all)[name];
        r.known(j, name, {"sky", "suns", "areas", "filter", "bounce"});
        l.filter = r.number(j, "filter", l.filter);
        l.bounce = r.number(j, "bounce", l.bounce);
        if (l.bounce < 0 || l.bounce > 1) r.fail(name + ": bounce", "has to be from 0 to 1");
        if (l.filter <= 0) r.fail(name + ": filter", "has to be more than 0");
        auto vec = [&](const Json& v, const char* field) {
            std::array<float, 3> a{0, 0, 1};
            if (!r.list(v, name + ": " + field, a)) r.fail(name + ": " + field, "is missing");
            return Vec{a[0], a[1], a[2]};
        };
        if (j.has("sky")) {
            r.known(j["sky"], name + ": sky", {"low", "high"});
            l.sky = {r.colour(j["sky"]["low"], name + ": sky"), r.colour(j["sky"]["high"], name + ": sky")};
        }
        for (const Json& s : r.items(j["suns"], name + ": suns")) {
            r.known(s, name + ": suns", {"dir", "power", "angle"});
            l.suns.push_back({unit(vec(s["dir"], "suns: dir")), r.colour(s["power"], name + ": suns: power"), r.number(s, "angle", 0)});
        }
        for (const Json& a : r.items(j["areas"], name + ": areas")) {
            r.known(a, name + ": areas", {"at", "dir", "w", "h", "power", "reflected", "through"});
            Area area;
            const Vec p = vec(a["at"], "areas: at");
            area.at = {mx + p.x * half, my + p.y * half, p.z * half}, area.dir = unit(vec(a["dir"], "areas: dir"));
            area.w = r.number(a, "w", 1) * half, area.h = r.number(a, "h", 1) * half;
            area.power = r.colour(a["power"], name + ": areas: power") * (half * half);   // the same light on an element of any size
            area.reflected = r.flag(a, "reflected", false);
            if (const Json& t = a["through"]; t.type == Json::Number) area.through.fill((float)t.n);
            else r.list(t, name + ": areas: through", area.through);
            l.areas.push_back(area);
        }
        if (l.suns.size() > 4 || l.areas.size() > 4) r.fail(name, "has more than four suns or areas"), l.suns.resize(std::min<size_t>(l.suns.size(), 4)), l.areas.resize(std::min<size_t>(l.areas.size(), 4));
        return l;
    }

    // ---- parts ----

    float across(float x) const { return (float)(x * by[0] + shift[0]); }
    float down(float y) const { return (float)(y * by[1] + shift[1]); }

    static Place turned(float degrees, std::array<float, 2> about) {
        const float c = std::cos(degrees * kDegrees), s = std::sin(degrees * kDegrees);
        return {c, s, about[0] - about[0] * c + about[1] * s, about[1] - about[0] * s - about[1] * c};
    }

    // The values a part's own fields mention, but for those that only place it: where they are alike, so is the part.
    const std::vector<std::string>& mentioned(const Json& part) {
        auto [slot, fresh] = mentions.try_emplace(&part);
        if (fresh) {
            std::vector<std::string>& to = slot->second;
            auto walk = [&to](auto&& self, const Json& j) -> void {
                if (j.type == Json::String && !j.s.empty() && j.s[0] == '$') to.push_back(j.s.substr(1));
                for (const Json& i : j.items) self(self, i);
                for (const auto& m : j.members) self(self, m.second);
            };
            for (const auto& m : part.members)
                if (m.first != "repeat" && m.first != "only" && m.first != "skip" && m.first != "show" && m.first != "turn" && m.first != "about" && m.first != "scale") walk(walk, m.second);
        }
        return slot->second;
    }

    std::vector<Gradient> gradients(const Json& from, const std::string& where, float k) {
        const Json& j = at(from, where);
        std::vector<Gradient> out;
        auto one = [&](const Json& g) {
            known(g, where, {"along", "stops", "facing"});
            Gradient to;
            const std::string along = text(g, "along");
            if (along != "in" && along != "x" && along != "y") fail(where + ": along", "should be \"in\", \"x\" or \"y\"");
            to.along = along == "x" ? Gradient::X : along == "y" ? Gradient::Y : Gradient::In;
            to.stops = rows<2>(g["stops"], where + ": stops");
            if (to.stops.empty()) fail(where, "needs stops");
            for (auto& s : to.stops) s[0] = to.along == Gradient::X ? across(s[0] * k) : to.along == Gradient::Y ? down(s[0] * k) : s[0] * k;
            to.facing = g.has("facing"), to.angle = number(g, "facing", 0);
            out.push_back(std::move(to));
        };
        if (j.type == Json::Array) for (const Json& g : j.items) one(at(g, where));
        else one(j);
        return out;
    }

    void box(Shape& s, const std::array<float, 4>& r, float k) const {
        s.x = across(r[0] * k), s.y = down(r[1] * k), s.w = (float)(r[2] * k * by[0]), s.h = (float)(r[3] * k * by[1]);
    }

    // k: how many times the size it states a part is drawn, heights and all. `stretch` comes after it.
    Shape shape(const Json& p, float k) {
        Shape s;
        std::array<float, 4> r{};
        const float round = p["radius"].type == Json::Array ? 0 : number(p, "radius", 0);
        s.radius = p["radius"].type == Json::Array ? four(p, "radius", 0) : std::array<float, 4>{round, round, round, round};
        s.sides = four(p, "sides", 1);
        if (p.has("rect")) {
            list(p["rect"], "rect", r);
            box(s, r, k);
            for (float& q : s.radius) q = std::clamp(q * k, 0.0f, std::max(0.0f, std::min(s.w, s.h) / 2));
        } else if (p.has("circle")) {
            std::array<float, 3> c{};
            list(p["circle"], "circle", c);
            s.kind = Shape::Circle, s.x = across(c[0] * k), s.y = down(c[1] * k), s.w = c[2] * k;
        } else if (p.has("line")) {
            s.kind = Shape::Line, s.points = rows<2>(p["line"], "line"), s.width = number(p, "width", 1);
            if (s.points.size() < 2) fail("line", "needs two points or more");
        } else if (p.has("polygon")) {
            s.kind = Shape::Polygon, s.radius[0] = number(p, "radius", 0) * k, s.points = rows<2>(p["polygon"], "polygon");
            if (s.points.size() < 3) fail("polygon", "needs three points or more");
        } else {
            s.kind = Shape::Path, s.path = text(p, "path");
            if (!list(p["fit"], "fit", r)) fail("fit", "is missing");
            if (r[2] <= 0 || r[3] <= 0) fail("fit", "should have a width and a height");
            box(s, r, k);
        }
        s.width *= k;
        for (auto& q : s.points) q = {across(q[0] * k), down(q[1] * k)};
        return s;
    }

    std::shared_ptr<const Part> part(const Json& p, const Place& place, float k) {
        const Json* self = &p;
        std::string key((const char*)&self, sizeof self);
        if (by != std::array<double, 2>{1, 1} || shift != std::array<double, 2>{}) key += std::string((const char*)&by, sizeof by) + std::string((const char*)&shift, sizeof shift);   // elements that share a file may stretch it differently
        for (const std::string& name : mentioned(p))
            if (const auto v = values->find(name); v != values->end()) key += v->second->text;
        key.append((const char*)&k, sizeof k);
        const std::string whole = key + std::string((const char*)&place, sizeof place);
        if (const auto first = start->parts.find(whole); first != start->parts.end()) return first->second;
        auto& had = parts[whole];
        if (had) return had;

        Shape s = shape(p, k);
        if (std::array<float, 2> t{}; list(p["tilt"], "tilt", t)) {   // heights aren't stretched
            const Box b = Outline(s, Place{}).box();
            t = {(float)(t[0] / by[0]), (float)(t[1] / by[1])};
            s.tilt = {t[0], t[1], (t[0] * (b.x0 + b.x1) + t[1] * (b.y0 + b.y1)) / 2};
        }
        s.mirrors = flag(p, "mirrors", false);
        std::vector<std::array<float, 2>> edge = rows<2>(p["edge"], "edge");
        if (edge.empty()) {
            const float height = number(p, "height", 0), bevel = number(p, "bevel", 0);
            if (bevel > 0) edge = {{0, height < 0 ? 0 : height - bevel}, {bevel, height}};
            else if (height < 0) edge = {{0, 0}, {0, height}};
            else edge = {{0, height}};
        } else if (p.has("height") || p.has("bevel")) fail("edge", "stands in place of height and bevel");
        for (size_t i = 1; i < edge.size(); ++i)
            if (edge[i][0] < edge[i - 1][0]) fail("edge", "should run inwards from one entry to the next");
        for (auto& q : edge) q[0] *= k, q[1] *= k;
        auto to = std::make_shared<Part>(s, place, Profile(edge, flag(p, "smooth", false)));
        if (s.kind == Shape::Path && to->outline.length() <= 0) fail("path", "isn't SVG path data, or has nothing in it to fill");
        for (const char* k : {"tilt", "mirrors"})
            if (p.has(k) && !to->profile.cuts()) fail(k, "does nothing but on a cut");
        to->body = key;
        to->material = material(name(p, "material"), "material");
        for (const Json& e : items(at(p["edges"], "edges"), "edges")) to->edges.push_back(material(at(e, "edges").str(), "edges"));
        if (to->edges.size() > kMostEdges) fail("edges", "has more than " + std::to_string(kMostEdges) + " materials");
        if (to->edges.size() >= edge.size() && !to->edges.empty()) fail("edges", "has more materials than the edge has stretches");
        if (const Json& o = at(p["opacity"], "opacity"); o.type == Json::Number || o.type == Json::Null) to->opacity = (float)o.num(1);
        else to->fade = gradients(o, "opacity", k);
        if (const Json& b = p["blend"]; b.type != Json::Null) {
            known(b, "blend", {"material", "by"});
            to->blend = material(name(b, "material"), "blend: material");
            to->blendBy = gradients(b["by"], "blend: by", k);
        }
        if (const Json& o = at(p["shadow"], "shadow"); o.type == Json::Number || o.type == Json::Null) to->shadow = (float)o.num(1);
        else to->shadowBy = gradients(o, "shadow", k);
        to->tone = four(p, "tone", 1);
        if (error->empty()) had = to;   // as with a material
        return to;
    }

    // Whether a part has one outline, and only fields that do something there.
    void belongs(const Json& p) {
        known(p, "", {"rect", "circle", "line", "polygon", "path", "parts", "use", "set", "radius", "sides", "width", "fit", "edge", "smooth", "height",
                      "bevel", "tilt", "mirrors", "turn", "about", "scale", "repeat", "only", "skip", "show", "material", "edges", "opacity", "blend", "shadow", "tone"});
        std::string kind;
        for (const char* k : {"rect", "circle", "line", "polygon", "path", "parts", "use"})
            if (p.has(k)) kind = kind.empty() ? k : "two";
        if (kind.empty() || kind == "two") return fail("", "should have one of rect, circle, line, polygon, path, parts and use");
        const bool shape = kind != "parts" && kind != "use";
        const std::map<std::string, bool> only{{"radius", kind == "rect" || kind == "polygon"}, {"sides", kind == "rect"}, {"width", kind == "line"}, {"fit", kind == "path"}, {"set", kind == "use"},
                                               {"edge", shape}, {"smooth", shape}, {"height", shape}, {"bevel", shape}, {"tilt", shape}, {"mirrors", shape}, {"material", shape}, {"edges", shape}, {"opacity", shape}, {"blend", shape}, {"shadow", shape}, {"tone", shape}};
        for (const auto& m : p.members)
            if (const auto o = only.find(m.first); o != only.end() && !o->second)
                fail(m.first, "does nothing on " + std::string(kind == "parts" ? "a group: give it to the parts in it" : kind == "use" ? "a use: give it to the parts in that file" : "a " + kind));
        if (p.has("about") && !p.has("turn")) fail("about", "does nothing without turn");
    }

    // Reads a list of parts into `out`; not shown, it only keeps their places.
    void read(const Json& list, const Place& under, float size, bool shown, int depth, std::vector<std::shared_ptr<const Part>>& out) {
        if (list.type != Json::Array) return fail("parts", "should be a list");
        if (depth > kDeepest) return fail("parts", "are nested too deep");
        const std::string outer = here;
        for (size_t n = 0; n < list.size(); ++n) {
            const Json& p = list[n];
            here = outer + "part " + std::to_string(n + 1) + ": ";
            if (checked.insert(&p).second) belongs(p);
            if (!error->empty()) return;

            Place own;
            std::array<float, 2> about{};
            const float k = size * number(p, "scale", 1);
            if (!(k > 0)) fail("scale", "has to be more than 0");
            this->list(p["about"], "about", about);
            if (p.has("turn")) own = turned(number(p, "turn", 0), {across(about[0] * k), down(about[1] * k)});

            std::vector<Place> copies{own};
            if (const Json& r = p["repeat"]; r.type != Json::Null) {
                known(r, "repeat", {"count", "step", "turn", "about"});
                copies.clear();
                const Json& count = at(r["count"], "repeat: count");
                std::array<float, 2> many{1, 1}, step{}, centre{};
                if (count.type == Json::Number) many[0] = (float)count.n;
                else this->list(count, "repeat: count", many);
                this->list(r["step"], "repeat: step", step);
                this->list(r["about"], "repeat: about", centre);
                const float turn = number(r, "turn", 0);
                if (r.has("about") && !r.has("turn")) fail("repeat: about", "does nothing without turn");
                if (many[0] * many[1] > kMostCopies) return fail("repeat", "makes too many copies");
                for (int y = 0; y < (int)many[1]; ++y)
                    for (int x = 0; x < (int)many[0]; ++x) {
                        Place c = r.has("turn") ? own.then(turned(turn * (float)x, {across(centre[0] * k), down(centre[1] * k)})) : own;
                        c.dx += (float)(step[0] * k * by[0]) * (float)x, c.dy += (float)(step[1] * k * by[1]) * (float)y;
                        copies.push_back(c);
                    }
            }
            std::array<float, 2> only{0, 1e6f}, skip{1, 0};
            this->list(p["only"], "only", only);
            this->list(p["skip"], "skip", skip);
            const bool on = shown && flag(p, "show", true);
            for (size_t i = 0; i < copies.size(); ++i) {
                const float nth = (float)i;
                const bool in = on && nth >= only[0] && nth <= only[1] && !(nth >= skip[0] && nth <= skip[1]);
                const Place place = copies[i].then(under);
                if (p.has("parts")) read(p["parts"], place, k, in, depth + 1, out);
                else if (p.has("use")) use(p, place, k, in, depth, out);
                else out.push_back(in ? part(p, place, k) : nullptr);
                if (!error->empty()) return;
            }
        }
        here = outer;
    }

    void use(const Json& p, const Place& place, float size, bool shown, int depth, std::vector<std::shared_ptr<const Part>>& out) {
        const std::string name = "parts/" + text(p, "use");
        const Json* f = load(name);
        if (!f) return fail("use", "there is no art/" + name + ".json");
        Values set;
        for (const auto& v : members(p["set"], "set")) {
            if (!(*f)["values"].has(v.first)) fail("set", "art/" + name + ".json has no value called " + v.first);
            set[v.first] = settled(v.second, "set: " + v.first);
        }
        const std::string outer = std::exchange(file, name), outside = std::exchange(here, "");
        const Values* before = std::exchange(values, nullptr);
        auto had = shared.known.values.find(name);
        if (had == shared.known.values.end()) {
            known(*f, "", {"values", "materials", "parts"});
            members((*f)["materials"], "materials");
            Values to;
            for (const auto& v : members((*f)["values"], "values")) to[v.first] = settled(v.second, "values: " + v.first);
            if (error->empty()) had = shared.known.values.emplace(name, std::move(to)).first;   // as with a material
        }
        if (error->empty()) {
            Values inner = had->second;
            for (auto& v : set) inner[v.first] = std::move(v.second);
            values = &inner;
            read((*f)["parts"], place, size, shown, depth + 1, out);
        }
        values = before, file = outer, here = outside;
    }

    // ---- the element ----

    void element(const Json& j, double scale, Start& to) {
        Element& e = to.e;
        Values& base = to.base;
        std::vector<Values>& states = to.states;
        known(j, "", {"size", "view", "stretch", "light", "values", "materials", "states", "frames", "axis", "slice", "recolour", "parts"});
        std::array<float, 2> size{}, view{};
        if (!list(j["size"], "size", size) || size[0] <= 0 || size[1] <= 0) fail("size", "should be [width, height]");
        list(j["view"], "view", view);
        e.w = size[0], e.h = size[1], e.x = view[0], e.y = view[1];
        if (std::array<float, 4> s{}; list(j["stretch"], "stretch", s)) {
            if (s[2] <= 0 || s[3] <= 0) fail("stretch", "should have a width and a height");
            const std::array<int, 4> tile = e.pixels(scale);
            for (size_t i = 0; i < 2; ++i) by[i] = tile[i + 2] / (s[i + 2] * scale), shift[i] = tile[i] / scale - s[i] * by[i];
        }
        if (j.has("light")) e.light = light(text(j, "light"), e.x + e.w / 2, e.y + e.h / 2, e.w / 2);
        const std::string axis = text(j, "axis");
        if (!axis.empty() && axis != "x" && axis != "y") fail("axis", "should be \"x\" or \"y\"");
        e.axisX = axis == "x";
        e.sliced = list(j["slice"], "slice", e.slice);

        members(j["materials"], "materials");
        for (const auto& v : members(j["values"], "values")) base[v.first] = settled(v.second, "values: " + v.first);
        auto exists = [&](const std::string& name, const std::string& where) {
            if (!base.count(name)) fail(where, "no value called " + name);
        };
        size_t count = 1;
        if (j.has("states") && j.has("frames")) fail("frames", "an element has states or frames, not both");
        for (const Json& s : items(j["states"], "states")) {
            const std::string where = "state " + std::to_string(states.size() + 1);
            if (s.type != Json::Object) fail(where, "should be an object");
            states.push_back(base);
            for (const auto& v : s.members) exists(v.first, where), states.back()[v.first] = settled(v.second, where + ": " + v.first);
        }
        if (!states.empty()) count = states.size();
        if (const Json& f = j["frames"]; f.type != Json::Null) {
            known(f, "frames", {"count", "set"});
            const int n = f["count"].integer();
            if (n < 1 || n > kMostTiles) return fail("frames: count", "should be 1 to " + std::to_string(kMostTiles));
            for (const auto& v : members(f["set"], "frames: set")) {
                const auto& l = v.second.items;
                if (l.empty() || std::any_of(l.begin(), l.end(), [](const Json& q) { return q.type != Json::Number; })) return fail("frames: set: " + v.first, "should be a list of numbers");
                exists(v.first, "frames: set");
            }
            count = (size_t)n, e.moves = true;
        }
        if (count > (size_t)kMostTiles) return fail("states", "are too many");
        e.tiles.resize(count), e.has.resize(count), e.recolour.resize(count);
        tile(j, 0, e);
        if (count > 1) to.parts = std::move(parts), parts.clear();
    }

    // The values of one tile: a state's, or what a frame's lists come to there.
    Values valuesOf(const Json& j, size_t k, size_t count) const {
        if (!start->states.empty()) return start->states[k];
        Values to = start->base;
        for (const auto& v : j["frames"]["set"].members) {
            const auto& l = v.second.items;
            const double t = count > 1 ? (double)k / (double)(count - 1) * (double)(l.size() - 1) : 0;
            const size_t i = std::min((size_t)t, l.size() - 1), next = std::min(i + 1, l.size() - 1);
            Json n;
            n.type = Json::Number;
            n.n = l[i].num() + (l[next].num() - l[i].num()) * (t - (double)i);
            to[v.first] = kept(std::move(n));
        }
        return to;
    }

    void tile(const Json& j, size_t k, Element& e) {
        if (!error->empty()) return;
        const Values own = valuesOf(j, k, e.tiles.size());
        values = &own, here.clear();
        read(j["parts"], {}, 1, true, 0, e.tiles[k]);
        if (const Json& c = at(j["recolour"], "recolour"); c.type != Json::Null && plain(c.str()) != "none") e.recolour[k] = encode(colour(c, "recolour"), srgbTable());
        values = nullptr, e.has[k] = error->empty();
    }
};

} // namespace

// An element's reader, kept for the tiles that are still to be read.
struct Reading {
    Reader reader;
    size_t left;
};

bool readElement(const Files& files, const std::string& name, double scale, Shared& shared, Element& out, std::string& error) {
    auto r = std::make_shared<Reading>(Reading{{files, shared, &error, name}, 0});
    if (const auto had = shared.known.starts.find(name); had != shared.known.starts.end()) r->reader.start = had->second;
    else {
        const auto to = std::make_shared<Start>();
        r->reader.start = to, to->json = r->reader.load(name);
        if (!to->json) return false;
        if (error.empty()) r->reader.element(*to->json, scale, *to);
        if (!error.empty()) return false;
        if (!to->json->has("stretch")) shared.known.starts[name] = to;   // stretched, its places depend on the scale
    }
    out = r->reader.start->e;
    r->left = out.tiles.size() - 1;
    if (r->left) out.rest = r;
    return true;
}

bool readTile(Element& e, size_t k, std::string& error) {
    if (e.has[k]) return true;
    if (!e.rest) return false;   // tried, and found wrong
    Reading& r = *e.rest;
    std::string wrong;
    r.reader.error = &wrong;
    r.reader.tile(*r.reader.start->json, k, e);
    r.reader.error = nullptr;
    if (!wrong.empty()) return e.tiles[k].clear(), error = wrong, false;
    if (--r.left == 0) e.rest = nullptr;
    return true;
}

} // namespace hollow::paint
