// Elements as their files describe them (art/<image name>.json; hollow/docs/skin-format.md), read into flat lists of
// parts, one list for each tile, with values, groups, shared files, repeats and turns worked out.
#pragma once
#include "light.h"
#include "outline.h"
#include "paint.h"

namespace hollow::paint {

struct Gradient {
    enum Along { In, X, Y } along = In;            // px inside the outline, or the shape's own x or y
    std::vector<std::array<float, 2>> stops;       // [at, value]
    bool facing = false;                           // whether it counts on one side only
    float angle = 0;                               // the side, degrees clockwise from the top
};

struct Part {
    Part(const Shape& s, const Place& p, Profile q) : shape(s), place(p), outline(s, p), profile(std::move(q)) {}
    std::string body;                                  // the same for parts that differ only in their place
    Shape shape;
    Place place;                                   // where the shape's own coordinates lie in the element's
    Outline outline;
    Profile profile;
    const Material* material = nullptr;            // null: none named
    std::vector<const Material*> edges;            // for the profile's stretches, from the outline inwards
    float opacity = 1;
    std::vector<Gradient> fade;                    // the opacity as gradients, added up; empty: `opacity`
    const Material* blend = nullptr;               // laid over the material, by the gradients
    std::vector<Gradient> blendBy;
    float shadow = 1;
    std::vector<Gradient> shadowBy;                // its strength as gradients, added up; empty: `shadow`
    std::array<float, 4> tone{1, 1, 1, 1};         // factors on the light of the faces leaning up, right, down and left
};

struct Element {
    float w = 0, h = 0, x = 0, y = 0;              // a tile's size, and where its corner lies among the parts
    Light light;                                   // its places in px, for this element's size
    bool axisX = false, sliced = false;
    bool moves = false;                            // its tiles are "frames", not states
    std::array<float, 4> slice{};
    // For each tile that has been read (`has`) the parts in order. The lists line up: null where a tile doesn't show a part,
    // and the same pointer where two tiles show the same part.
    std::vector<std::vector<std::shared_ptr<const Part>>> tiles;
    std::vector<bool> has;
    std::vector<uint32_t> recolour;                // 0xAARRGGBB, the one colour of all its pixels; 0: they keep their own
    std::shared_ptr<struct Reading> rest;          // what reads the other tiles; null once all are read
    // A tile at this scale, in pixels: where its corner lies, and its size. Rounded by its edges.
    std::array<int, 4> pixels(double scale) const {
        const int left = (int)std::lround(x * scale), top = (int)std::lround(y * scale);
        return {left, top, (int)std::lround((x + w) * scale) - left, (int)std::lround((y + h) * scale) - top};
    }
};

// Reads an element to be drawn at this scale, of its tiles only the first; false when there is no such file, or with `error`
// saying which file and field is wrong. Files and Shared have to stay until every tile is read.
bool readElement(const Files&, const std::string& name, double scale, Shared&, Element& out, std::string& error);
// Reads one more tile, unless it has been.
bool readTile(Element&, size_t tile, std::string& error);

} // namespace hollow::paint
