// What a face shows from straight above under a light, and what stands in the light's way. Lengths are in px, an area
// lamp's place, size and power too: its power is what it sends out as watts per square metre times w * h * pi.
#pragma once
#include "outline.h"
#include "paint.h"

namespace hollow::paint {

// What a face shows is `plain` plus `tint` times its colour, whatever that colour is.
struct Lit { Rgb plain, tint; };
inline Lit operator+(Lit a, Lit b) { return {a.plain + b.plain, a.tint + b.tint}; }
inline Lit operator*(Lit a, float k) { return {a.plain * k, a.tint * k}; }

// How much of the light gets to a point: of the sky, of each sun, and of each area; of the sky and an area to the matt
// surface, its rough reflection and the coat apart. What is kept out comes back as what the walls of the same material pass on.
struct Open {
    std::array<float, 3> sky{1, 1, 1};
    std::array<float, 4> suns{1, 1, 1, 1};
    std::array<std::array<float, 3>, 4> areas{{{1, 1, 1}, {1, 1, 1}, {1, 1, 1}, {1, 1, 1}}};
    float y = 2;   // where the sky that gets into the rough reflection lies, its directions' mean y; 2: not asked, round the mirror's
};

// spread: the deviation of the surface's slope round the point, which blurs a lamp's reflection as roughness does.
Lit shine(const Light&, const Material&, Vec normal, Vec at, const Open& open = {}, float spread = 0);

// The light on one part's surface, for its pixels to be read from. Near the outline it depends on how far inside a point
// lies and, under suns and sky alone, on the way the edge faces, or, where lamps are near or walls face each other closely,
// on the place along the outline. A small shape that is all edge has a grid of its own instead. A cut's rim keeps light off
// its walls and floor.
struct Rim;
struct Lamp;
class Surface {
public:
    // looks: a material for each of the profile's stretches and one for the level middle, none of them null; the last goes on
    // for those left out. scale: pixels to a px.
    Surface(const Light&, const Shape&, const Place&, const Profile&, std::vector<const Material*> looks, const std::array<float, 4>& tone, float scale);
    void stand(const Place&);                      // the shape turned or moved there; the light stays
    bool prepare();                                // works out what at() and level() read, for where it stands; false: nothing to do

    // From this many px inside the outline inwards the surface is level() and `looks`' last material; up to there ask at().
    // Under lamps a surface that is nowhere so deep has no level middle, nor has a tilted one; a crease asks for one past its own middle.
    float band() const { return even() || outline.deepest() > deep ? deep : 1e9f; }
    const std::vector<const Material*>& materials() const { return mats; }
    // What materials()[m] adds to a pixel there, under the pixel filter; the materials' shares add up.
    Lit at(size_t m, const Spot&, float x, float y) const;
    bool even() const { return light.areas.empty() && !outline.tilts(); }   // level() is the same everywhere
    Lit level(float x, float y) const;

private:
    using Table = std::vector<Lit>;                // by material, node and depth
    Light light;
    Outline outline;
    Place place, born, lit;                        // now; where it first stood; where a table by Facing was made
    Profile profile;
    std::vector<const Material*> looks, mats;
    std::array<float, 4> tone;
    float steepest = 1e-3f;
    float scale, deep = 0, step = 1, stride = 1;   // the depths: `fine` of them a step apart, then a stride apart
    size_t fine = 0, depths = 0;
    enum { Facing, Along, Grid } by = Facing;      // what the tables go by, besides the depth
    Box own{};                                     // a grid's corner and its size in cells, in the shape's own coordinates
    size_t across = 0, down = 0;
    std::array<float, 2> cell{};                   // px, across and down
    struct Read { size_t at; float d, u; };        // a place between four entries of a table, `at` the first
    std::vector<Read> cells;                       // where each point of the grid lies in the table by outline and depth; past its end: outside
    std::shared_ptr<std::vector<std::array<float, 3>>> skies;   // what the rim leaves of the sky at each point: it turns with the shape. Worked out where it was born, for its copies too
    float facing = 7.5f;                           // degrees from one node to the next, at most
    std::vector<float> places;                     // the nodes' `along`
    std::vector<int> finder;                       // the last node at or before each even part of the outline
    size_t nodes = 0;
    Table now, top;                                // top: level() on a grid over the shape's box
    std::map<int, Table> turns;                    // for a shape that turns: at even turns, read between
    std::array<float, 2> about{};
    Place begin;                                   // where it stood at turn 0
    bool pivots = false, turning = false;          // whether `about` is known; whether it stands turned about it
    bool stale = true;                             // it has moved since prepare()
    bool plain = false;                            // one material that glows: there is no light to work out

    float depth(size_t i) const { return i < fine ? ((float)i + 0.5f) * step : ((float)fine - 0.5f) * step + (float)(i + 1 - fine) * stride; }
    Table make(const Outline&) const;
    Read find(const Spot&) const;
    Lit face(const Outline&, const std::vector<Lamp>&, const Rim&, float in, float size, float facing, float x, float y, std::array<float, 3>& sky, size_t& which) const;
    Lit wall(const Outline&, const std::vector<Lamp>&, const Rim&, const Material&, Vec normal, Vec at, const Open&, Vec kept) const;
    void levels();
};

// The share of its light that a level ground keeps in the shadow of a part standing on it, at a point outside or under the part.
// It fades out to nothing at `reach` px from the outline. In a pixel on the outline, whose soft edge is `soft` px wide, it is the light
// where the ground shows: beside the part, and under it by the share `through` that the part lets through.
float shadowed(const Light&, const Outline&, const Profile&, float x, float y, float ground, float reach, float soft, float through);
// How far outside the part's outline that shadow reaches, px.
float shadowReach(const Light&, const Profile&, float ground);

} // namespace hollow::paint
