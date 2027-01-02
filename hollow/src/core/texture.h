// Textures made from noise and numbers, laid over the window so that parts with one material match where they meet.
#pragma once
#include "paint.h"

namespace hollow::paint {

// A hammered or grainy look: small leaning flecks, most of them faint and a few bright, over a soft unevenness.
struct Flecks { int count = 0; float length = 1, width = 1, angle = 0, scatter = 0, strength = 0, tile = 256, soft = 0; };
// Brushing along `angle`: lines `width` px fine and about `length` px long. strength: their deviation, as a share of the brightness.
struct Streaks { float angle = 0, width = 1, length = 100, strength = 0; };
// A lightness for every point of the window, and the colour that goes with it.
struct Patches {
    struct Patch { float x, y, w, h, left, right, top, bottom, slant, level, hue; };   // a box by its middle and half sizes, how soft each side is, how far right it runs per px down
    std::vector<std::pair<float, Rgb>> ramp;       // lightness (0 to 255) to colour (sRGB, 0 to 255)
    std::vector<std::array<float, 2>> gradient;    // y to lightness
    std::vector<Patch> patches;
    std::array<float, 2> clip{0, 255};
    Rgb hue;                                       // what a patch's hue of 1 adds to the colour (sRGB, 0 to 255)
    float bend = 0;                                // how many px up its lean a face tilted right over looks the patches up
};

// A material's colour over the pixels of one element. Each pixel has a level, a step into a table of colours.
class Look {
public:
    static constexpr int kSteps = 2048;
    // The element's corner lies at pixel (x0, y0) of the window; it is w x h pixels.
    Look(const Material&, float scale, int x0, int y0, int w, int h, bool keepRows, Shared&);

    const Rgb* colours(int hue = 0) const { return table->light[hue].data(); }   // in linear light, by level; 1: with the hue moved all the way
    bool plain() const { return !textured; }                                     // one level everywhere
    int middle() const { return even; }                                          // that level, or the middle one
    // The levels of pixels [from, to) of a row, at out[from] on. Returns how far each one's hue is moved, or null for not at all.
    // On a face with this normal, here and for one pixel.
    const float* row(int y, int from, int to, int* out, Vec normal = {0, 0, 1});
    int at(int x, int y, Vec normal, float& hue);

private:
    struct Table { std::vector<Rgb> light[2]; };
    struct Live { const Patches::Patch* patch; float add, left, right; };        // a patch in one row: what it adds, and its sides
    struct Row { int y = INT_MIN; std::vector<std::pair<int, int>> done; std::vector<float> level, hue; std::vector<Live> light, hued; float base = 0; };

    void makeFlecks(const Flecks&, Shared&);
    void makeStreaks(const Streaks&, Shared&);
    static void reaching(const std::vector<Patches::Patch>&, float Patches::Patch::*what, float wy, std::vector<Live>&);
    void lay(const std::vector<Live>&, int from, int to, float* out) const;
    const Row& patchRow(int y, int from, int to);
    float streak(int x, int y) const;

    const Material& m;
    float s;
    int x0, y0, w, h, pad = 0, even = 0;
    float low = 0, perLevel = 1;                   // the level of step 0, and steps to a level
    bool textured = false;
    std::shared_ptr<const Table> table;
    std::vector<Patches::Patch> light, hued;       // the patches that reach the element: by lightness, by hue
    std::vector<Row> rows;                         // of the patches, the last ones asked for
    std::shared_ptr<const std::vector<float>> noise, flecks;
    uint32_t places = 1;
    int tile = 0, fleckWidth = 0, fleckLeft = 0, fleckTop = 0;
    std::shared_ptr<const std::vector<float>> streaks;   // at a strength of 1: rows of `across` values, one row every `stroke` steps along the brushing
    int across = 0, stroke = 1, firstAcross = 0, firstRow = 0;
    float ux = 0, uy = 0, vx = 0, vy = 0;          // steps across and along the brushing for a pixel right and a pixel down
};

} // namespace hollow::paint
