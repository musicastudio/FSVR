// Shapes and the way their surface runs from the edge inwards. Everything is in px at 1x.
#pragma once
#include "core.h"
#include <array>

namespace hollow::paint {

// A shape as an element's file gives it, in its own coordinates.
struct Shape {
    enum Kind { Rect, Circle, Line, Polygon, Path } kind = Rect;
    float x = 0, y = 0, w = 0, h = 0;            // Rect; Circle: middle and w its radius; Path: what it is fitted into
    std::array<float, 4> radius{};               // Rect: from the top left clockwise; Polygon: the first for every corner
    std::array<float, 3> tilt{};                   // px its heights gain for each px to the right and down, and less this: 0 at its middle
    bool mirrors = false;                        // of a cut: its walls show each other
    std::array<float, 4> sides{1, 1, 1, 1};      // Rect: top, right, bottom, left; 0 leaves that side open
    float width = 0;                             // Line
    std::vector<std::array<float, 2>> points;    // Line, Polygon
    std::string path;                            // Path: SVG path data
};

// A turn and a move: where a shape's own point (x, y) lies in the element.
struct Place {
    float c = 1, s = 0, dx = 0, dy = 0;
    std::array<float, 2> operator()(float x, float y) const { return {x * c - y * s + dx, x * s + y * c + dy}; }
    std::array<float, 2> back(float x, float y) const { return {(x - dx) * c + (y - dy) * s, (y - dy) * c - (x - dx) * s}; }
    Place then(const Place& o) const { return {o.c * c - o.s * s, o.s * c + o.c * s, o.c * dx - o.s * dy + o.dx, o.s * dx + o.c * dy + o.dy}; }
};

struct Box { float x0, y0, x1, y1; };

// A point against an outline.
struct Spot {
    float in;            // px inside the nearest side that isn't open (negative: outside)
    float facing;        // which way that side faces, degrees clockwise from the top
    float open = 1e6f;   // px inside the nearest open side
    float along = 0;     // px along the outline to the nearest point of it, from a fixed start; a sharp corner has a little length too
};

// A shape, placed.
class Outline {
public:
    Outline(const Shape&, const Place&);
    // far: farther out than this only `in` is worked out.
    Spot at(float x, float y, float far = 1e9f) const;
    float in(float x, float y) const;              // the same, only how far inside
    // Whether the nearest side changes less than `reach` px from there, at a sharp corner of a rect. other: the place by the
    // side that is nearest past that crease; off: px to the crease.
    // shortcut: no creases in a polygon or a path; they want the second nearest edge once one with wide slopes shows steps
    bool crease(float x, float y, float reach, Spot& other, float& off) const;
    float share(float x, float y, float soft, float shift = 0) const;   // how much of a pixel there it covers when it may be narrower than its edge is soft, both px
    float tight(float x, float y) const;   // how round the outline is there: 1 to the radius, 0 where it is straight
    // How much of each pixel a path covers at s pixels to a px: its real area under the filter whose step edge() is, `soft`
    // pixels wide. The nearest side alone doesn't tell where strokes are narrow or meet.
    struct Cover {
        int x0 = 0, y0 = 0, w = 0, h = 0;   // in pixels from the coordinates' corner
        std::vector<float> share;
        float at(int x, int y) const { return x < x0 || y < y0 || x >= x0 + w || y >= y0 + h ? 0 : share[(size_t)(y - y0) * (size_t)w + (size_t)(x - x0)]; }
    };
    Cover cover(float s, float soft) const;
    // The stretch of the row at y that lies deeper than `in` px inside every side; false: none, or none worth finding.
    // least: px from every side at least, an open or a narrow one too.
    bool flat(float y, float in, float& from, float& to, float least = 0) const;
    // The stretch of the row at y over which at() gives one and the same answer but for `along`, as along a level side; false: none.
    bool even(float y, float& from, float& to, Spot& spot) const;
    // How many times the profile's width the edge is on the side that faces this way.
    // Whether every point of a row that is less than `in` px deep lies by an upright side, so that its Spot is that of its column.
    bool upright(float y, float in) const;
    // Whether its edge is as wide on every side: then none is open, and `in` changes by no more than the way from point to point.
    bool regular() const { return plain; }
    Outline tried() const { Outline o = *this; o.cells = nullptr; return o; }               // the same outline that tries every edge for every point: what the grid is checked against
    Outline irregular() const { Outline o = *this; o.plain = false; return o; }   // the same outline with nothing taken from that: what the short ways are checked against
    float wide(float facing) const { return plain ? 1 : widened(facing); }
    // Whether a rect is open at both its ends across (0) or down (1): along it nothing but the lamps' distance changes.
    bool through(size_t k) const { const auto& s = shape.sides; return shape.kind == Shape::Rect && s[1 - k] <= 0 && s[3 - k] <= 0 && s[k] > 0 && s[k + 2] > 0; }
    bool mirrors() const { return shape.mirrors; }
    bool tilts() const { return shape.tilt[0] != 0 || shape.tilt[1] != 0; }
    float lift(float px, float py) const {         // what the tilt adds to a height there
        const auto [x, y] = place.back(px, py);
        return shape.tilt[0] * x + shape.tilt[1] * y - shape.tilt[2];
    }
    std::array<float, 2> tilt() const { return {place.c * shape.tilt[0] - place.s * shape.tilt[1], place.s * shape.tilt[0] + place.c * shape.tilt[1]}; }   // as it stands
    Box box() const { return around; }
    Box own() const { return Outline(shape, Place{}).around; }   // in the shape's own coordinates

    float length() const { return perimeter; }     // round the outline, as `along` counts it; 0: nothing to draw
    float deepest() const { return middle; }       // px inside the outline at its middle, or a little more
    // Points of the outline in order, close enough together that it turns at most `degrees` and runs at most `px` from one
    // to the next; a sharp corner has two at one place.
    struct Node { float along, x, y, facing; bool read = true; };   // read: whether at() ever answers with a place there
    std::vector<Node> nodes(float degrees, float px) const;
    Outline moved(const Place& p) const;           // the same shape, placed elsewhere

private:
    struct Edge { float x, y, dx, dy, length, along, bend; int next, before; };   // from (x, y) in direction (dx, dy); bend: how far the next one turns, radians
    using Points = std::vector<std::array<float, 2>>;
    Shape shape;
    Place place;
    Box around{};
    std::vector<Edge> edges;                       // a line's, a polygon's or a path's
    struct Cells;
    std::shared_ptr<Cells> cells;                  // which of many edges find() has to try, and where; the same for every place
    bool loop = false;                             // a line that closes
    bool plain = true;                             // its edge is as wide on every side
    float perimeter = 0, middle = 0, lean = 0;     // lean: the place's turn, degrees

    void add(const Points& contour, bool closed);
    float corner(int side) const;                  // the length of the corner after a rect's side
    float widened(float facing) const;
    Spot nearest(float x, float y, float far) const;          // to the edges
    float find(float x, float y, size_t& edge, float& t, bool& odd) const;   // how far the nearest edge is, squared
    void bounds();
};

// The height of a part's surface by px inside its outline: straight from point to point, or, smooth, bending evenly from
// point to point and arriving level, so that two points make a quarter of a round. Two points at one place are a step.
class Profile {
public:
    Profile() = default;
    Profile(std::vector<std::array<float, 2>> points, bool smooth);
    float at(float in, float& slope) const;   // slope: height gained per px inwards
    float reach() const { return points.empty() ? 0 : points.back()[0]; }   // from here inwards it is level
    float last() const { return points.empty() ? 0 : points.back()[1]; }
    float highest() const;
    bool cuts() const { return !points.empty() && points.back()[1] < points.front()[1]; }
    int stretch(float in) const;              // which stretch between two points that is, steps not counted; past the last one its next
    std::vector<std::array<float, 2>> points;
    bool smooth = false;

private:
    std::vector<std::array<float, 2>> lean;   // for each point the sine of the surface's lean as it arrives there and as it leaves
};

} // namespace hollow::paint
