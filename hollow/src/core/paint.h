// Artwork drawn, each tile when it is first shown, instead of decoded, from files that describe it (art/<image name>.json;
// hollow/docs/skin-format.md). This has the words every part of the engine shares, and the way in, draw().
//   art      reads the files into parts
//   outline  the shapes, and how a surface runs from its edge inwards
//   light    what a face shows, and what stands in the light's way
//   texture  noise, flecks, brushing, patches of light
//   paint    goes through the parts and fills the pixels
#pragma once
#include "core.h"
#include <array>

namespace hollow::paint {

using Files = std::map<std::string, std::string>;

struct Rgb { float r = 0, g = 0, b = 0; };   // linear light
struct Vec { float x = 0, y = 0, z = 0; };   // x right, y down the window, z towards the viewer

inline Rgb operator+(Rgb a, Rgb b) { return {a.r + b.r, a.g + b.g, a.b + b.b}; }
inline Rgb operator*(Rgb a, Rgb b) { return {a.r * b.r, a.g * b.g, a.b * b.b}; }
inline Rgb operator*(Rgb a, float k) { return {a.r * k, a.g * k, a.b * k}; }
inline Rgb mix(Rgb a, Rgb b, float t) { return a * (1 - t) + b * t; }
inline Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec operator*(Vec a, float k) { return {a.x * k, a.y * k, a.z * k}; }
inline float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec unit(Vec v) {
    const float n = std::sqrt(dot(v, v));
    return n > 0 ? v * (1 / n) : Vec{0, 0, 1};
}

// ---- lights and materials, as their files give them --------------------------------------------------

struct Sky { Rgb low, high; };                          // radiance from the window's bottom and top, linear between
struct Sun { Vec dir; Rgb power; float angle = 0; };    // dir points to the lamp; W/m2 on a face turned to it; angle: how wide it stands, degrees. No reflection
struct Area {                                           // a rectangle, w lying level, shining along dir
    Vec at, dir;
    float w = 0, h = 0;
    Rgb power;
    bool reflected = false;
    std::array<float, 3> through{};                     // what a rim lets past that should block it: matt light, rough reflection, coat
};
struct Light {   // at most four suns and four areas
    Sky sky;
    std::vector<Sun> suns;
    std::vector<Area> areas;
    float bounce = 0.5f;                                // of the light a cut's rim keeps out, the share that its walls get to pass on
    float filter = 1.5f;                                // pixels its pictures' edges are softened over, as Blender's filter width
};

struct Flecks;
struct Streaks;
struct Patches;

struct Material {
    Rgb colour{1, 1, 1};
    float metallic = 0, roughness = 0.5f, coat = 0, coatRoughness = 0, opacity = 1;
    bool glow = false;                                  // shows its colour as it is, unlit
    float noise = 0;                                    // deviation of its fine noise, as a share of its brightness
    float opacityNoise = 0;                             // the same in its opacity, as a share of that
    std::shared_ptr<const Flecks> flecks;
    std::shared_ptr<const Streaks> streaks;
    std::shared_ptr<const Patches> patches;             // colours for every point, times the one above
    bool solid() const { return opacity >= 1 && opacityNoise <= 0; }
};

// ---- colour, edges, noise ----------------------------------------------------------------------------

// Linear light to an sRGB byte, by 4096ths.
const uint8_t* srgbTable();
// An sRGB byte to linear light.
const float* linearTable();
inline float linear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }   // 0 to 1
// 0xAARRGGBB, opaque. For a loop, which asks for the table once.
inline uint32_t encode(Rgb c, const uint8_t* table) {
    auto ch = [table](float v) { return (uint32_t)table[(int)(std::min(std::max(v, 0.0f), 1.0f) * 4096 + 0.5f)]; };
    return 0xff000000u | ch(c.r) << 16 | ch(c.g) << 8 | ch(c.b);
}
// 0xAARRGGBB, straight alpha.
inline uint32_t encode(Rgb c, float alpha) {
    return (uint32_t)(std::clamp(alpha, 0.0f, 1.0f) * 255 + 0.5f) << 24 | (encode(c, srgbTable()) & 0xffffff);
}

// How much of a pixel lies inside an edge, d px inside it (negative: outside), the edge soft px wide.
inline float edge(float d, float soft) {
    const float t = std::min(std::max(d / soft + 0.5f, 0.0f), 1.0f);
    return t * t * (3 - 2 * t);
}

// White noise from a seed, mean 0 and deviation 1: the same on every machine, and value(x, y) alone gives any point.
struct Noise {
    uint32_t seed;
    uint32_t bits(int x, int y) const {
        uint32_t h = seed ^ (uint32_t)x * 0x9e3779b1u ^ (uint32_t)y * 0x85ebca77u;
        h = (h ^ h >> 15) * 0x2c1b3c6du;
        h = (h ^ h >> 12) * 0x297a2d39u;
        return h ^ h >> 15;
    }
    float value(int x, int y) const {   // four bytes summed: near enough to a normal distribution
        const uint32_t h = bits(x, y);
        return ((float)((h & 255) + (h >> 8 & 255) + (h >> 16 & 255) + (h >> 24)) - 510.0f) * (1 / 147.8f);
    }
};

// ---- drawing -----------------------------------------------------------------------------------------

// An element's or a shared file's value, settled, with its text: parts that are made of the same texts are the same.
struct Value {
    Json json;
    std::string text;
};
using Values = std::map<std::string, std::shared_ptr<const Value>>;

// What has been read from a skin's files, the same at every scale. Nothing in it changes once it is there, so that another load of
// the same files can start with a copy.
struct Known {
    std::map<std::string, std::shared_ptr<const Json>> files;           // by path; null: missing or broken
    std::map<std::string, std::shared_ptr<const Material>> materials;   // by name
    std::map<std::string, Values> values;                               // a shared file's own, by its name
    std::map<std::string, std::shared_ptr<const struct Start>> starts;  // elements with their first tile, by name
    std::shared_ptr<const Files> of;                                    // the files, for a copy that a skin keeps
};

// What the images of one load have in common, worked out by the first that needs it. An image comes out the same without it.
class Shared {
public:
    std::map<std::string, std::string> palette;                         // the skin's colours, for "@name"
    Known known;
    const std::atomic<bool>* stop = nullptr;                            // once true drawing gives up, and its tile is worth nothing
    int threads = 4;                                                    // that share the rows of a big picture, at most
    std::map<std::string, std::shared_ptr<void>> kept;                  // tables, under a name that says all they depend on
};

// Draws the image when the skin describes it (art/<name>.json), with its tiles, axis and slice; false when it doesn't, or
// when the description is wrong, which `error` then says.
bool draw(const Files&, const std::string& name, double scale, Image& out, Shared* shared = nullptr, std::string* error = nullptr);

// The same a tile at a time, in any order. read() gives `out` all but its pixels, and finds the mistakes that show in the first
// tile; null where draw() is false. What the tiles have in common is kept from the first one that is drawn to the last.
// Files and Shared have to outlive it.
class Strip {
public:
    virtual ~Strip() = default;
    // Draws one tile, once. False, with `error` saying why, when it is described wrongly: then it shows what the first does.
    virtual bool draw(int tile, Image& out, std::string& error) = 0;
    virtual bool readAll(std::string& error) = 0;
};
std::shared_ptr<Strip> read(const Files&, const std::string& name, double scale, Image& out, Shared& shared, std::string* error = nullptr);

} // namespace hollow::paint
