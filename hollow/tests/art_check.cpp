// Checks how elements (art/<name>.json) are read and drawn: tiles, states, what a mistake says, a file's own materials, and one Shared for many.
#include "core/light.h"
#include "core/outline.h"
#include "core/paint.h"
#include "embedded_skin.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <tuple>
#include <functional>
#include <thread>

namespace hollow {
const EmbeddedFile kSkinFiles[] = {{"", nullptr, 0}};
const size_t kSkinFileCount = 0;
const Info& pluginInfo() { static const Info i{"", "", "", "", "", ""}; return i; }
}

using namespace hollow;

int main() {
    int bad = 0;
    auto check = [&](bool ok, const char* what) { if (!ok) std::printf("FAIL %s\n", what), ++bad; };
    paint::Files files{
        {"art/lights.json", R"({"l": {"sky": {"low": [0.5, 0.5, 0.5], "high": [0.5, 0.5, 0.5]}, "suns": [{"dir": [0, -1, 1], "power": [1, 1, 1], "angle": 10}]}})"},
        {"art/materials.json", R"({"grey": {"colour": [0.5, 0.5, 0.5], "noise": 0.01}, "dark": {"like": "grey", "colour": [0.1, 0.1, 0.1]}})"},
        {"art/parts/dot.json", R"({"values": {"face": "grey"}, "parts": [{"circle": [10, 10, 6], "edge": [[0, 0], [2, 2]], "material": "$face", "shadow": 0.5}]})"}};
    auto element = [&](const std::string& extra) {
        files["art/e.json"] = R"({"size": [20, 20], "light": "l", "values": {"face": "grey"}, "states": [{}, {"face": "dark"}, {}], "parts": [
            {"rect": [0, 0, 20, 20], "material": "grey"}, {"rect": [2, 2, 16, 16], "radius": 3, "edge": [[0, 0], [2, -2]], "material": "dark"}, {"use": "dot", "set": {"face": "$face"}})" + extra + "]}";
    };
    Image one, two;
    std::string wrong;
    element("");
    check(paint::draw(files, "e", 2, one, nullptr, &wrong), wrong.c_str());
    check(one.tiles == 3 && one.w == 40 && one.h == 120, "three tiles of 40 x 40, one below the other");
    const auto tile = [&](int k) { return std::vector<uint32_t>(one.px.begin() + k * 1600, one.px.begin() + (k + 1) * 1600); };
    if (!bad) check(tile(0) == tile(2) && tile(0) != tile(1), "the first and third state are alike, the second is not");

    paint::Shared shared;
    check(paint::draw(files, "e", 2, two, &shared) && paint::draw(files, "e", 2, two, &shared) && one.px == two.px, "the same with a Shared, and again with it used");

    // What a mistake says: the file, the part and the field.
    auto says = [&](const std::string& part, const std::string& message) {
        element(", " + part);
        wrong.clear();
        const bool drawn = paint::draw(files, "e", 1, two, nullptr, &wrong);
        check(!drawn && wrong == message, (part + "\n     says: " + wrong + "\n     not:  " + message).c_str());
    };
    says(R"({"rect": [1, 1, 2, 2], "colour": "red"})", R"(art/e.json: part 4: unknown field "colour")");
    says(R"({"rect": [1, 1, 2, 2], "material": "gold"})", R"(art/e.json: part 4: material: no material called "gold" in this file or in art/materials.json)");
    says(R"({"material": "grey"})", "art/e.json: part 4: should have one of rect, circle, line, polygon, path, parts and use");
    says(R"({"parts": [{"rect": [1, 1, 2, 2]}, {"rect": [1, 1, 2, 2], "height": "3"}]})", "art/e.json: part 4: part 2: height: should be a number");
    says(R"({"rect": [1, 1, 2, 2], "material": "$skin"})", "art/e.json: part 4: material: no value called skin");
    says(R"({"circle": [5, 5, 2], "width": 2})", "art/e.json: part 4: width: does nothing on a circle");
    says(R"({"parts": [], "material": "grey"})", "art/e.json: part 4: material: does nothing on a group: give it to the parts in it");
    says(R"({"use": "dot", "height": 2})", "art/e.json: part 4: height: does nothing on a use: give it to the parts in that file");
    says(R"({"rect": [1, 1, 2, 2], "about": [2, 2]})", "art/e.json: part 4: about: does nothing without turn");
    says(R"({"path": "M0 0 L10 0 L10 oops", "fit": [1, 1, 5, 5]})", "art/e.json: part 4: path: isn't SVG path data, or has nothing in it to fill");
    says(R"({"rect": [1, 1, 2, 2], "edges": ["grey"]})", "art/e.json: part 4: edges: has more materials than the edge has stretches");

    says(R"({"rect": [1, 1, 2, 2], "height": 2, "tilt": [1, 0]})", "art/e.json: part 4: tilt: does nothing but on a cut");
    says(R"({"rect": [1, 1, 2, 2], "height": 2, "mirrors": true})", "art/e.json: part 4: mirrors: does nothing but on a cut");
    says(R"({"rect": [1, 1, 2, 2], "shadow": {"along": "out", "stops": [[0, 1]]}})", R"(art/e.json: part 4: shadow: along: should be "in", "x" or "y")");
    says(R"({"rect": [1, 1, 2, 2], "shadow": {"along": "in"}})", "art/e.json: part 4: shadow: needs stops");
    says(R"({"rect": [1, 1, 2, 2], "shadow": {"along": "in", "stops": [[0, 1]], "by": 2}})", R"(art/e.json: part 4: shadow: unknown field "by")");
    says(R"({"rect": [1, 1, 2, 2], "scale": 0})", "art/e.json: part 4: scale: has to be more than 0");

    // A scale does what stating every length that much larger does, in a group in a group too.
    const std::string shapes[2] = {
        R"({"rect": [1, 1, 5, 4], "radius": 1, "edge": [[0, 0], [0.5, 1]], "material": "dark", "repeat": {"count": [2, 1], "step": [6, 0]}}, {"line": [[2, 7], [7, 8]], "width": 1, "height": 0.5, "material": "dark", "turn": 20, "about": [4, 7]},
           {"circle": [3, 3, 1], "height": 0.5, "material": "dark", "opacity": [{"along": "in", "stops": [[0, 0], [1, 1]]}], "repeat": {"count": 3, "turn": 40, "about": [5, 5]}})",
        R"({"rect": [1.5, 1.5, 7.5, 6], "radius": 1.5, "edge": [[0, 0], [0.75, 1.5]], "material": "dark", "repeat": {"count": [2, 1], "step": [9, 0]}}, {"line": [[3, 10.5], [10.5, 12]], "width": 1.5, "height": 0.75, "material": "dark", "turn": 20, "about": [6, 10.5]},
           {"circle": [4.5, 4.5, 1.5], "height": 0.75, "material": "dark", "opacity": [{"along": "in", "stops": [[0, 0], [1.5, 1]]}], "repeat": {"count": 3, "turn": 40, "about": [7.5, 7.5]}})"};
    element(R"(, {"scale": 0.75, "parts": [{"scale": 2, "parts": [)" + shapes[0] + "]}]}");
    check(paint::draw(files, "e", 2, one, nullptr, &wrong), wrong.c_str());
    element(", " + shapes[1]);
    check(paint::draw(files, "e", 2, two, nullptr, &wrong) && !one.px.empty() && one.px == two.px, "a scale is the same as every length multiplied");

    // A height below 0 is a cut with upright walls.
    element(R"(, {"rect": [12, 2, 6, 6], "height": -4, "material": "dark"})");
    paint::draw(files, "e", 2, one);
    element(R"(, {"rect": [12, 2, 6, 6], "edge": [[0, 0], [0, -4]], "material": "dark"})");
    paint::draw(files, "e", 2, two);
    check(!one.px.empty() && one.px == two.px, "height -4 is the cut [[0, 0], [0, -4]]");

    // Materials of a file's own: "lamp" is another one in each of these, whatever is drawn first and with whatever Shared.
    files["art/parts/lit.json"] = R"({"values": {"face": "lamp"}, "materials": {"lamp": {"colour": "#00ff00", "glow": true}},
        "parts": [{"rect": [0, 0, 4, 4], "material": "lamp"}, {"rect": [4, 0, 4, 4], "material": "$face"}]})";
    auto lamps = [&](const std::string& colour) {
        return R"({"size": [16, 4], "light": "l", "values": {"on": "lamp"}, "materials": {"lamp": {"colour": ")" + colour + R"(", "glow": true}, "grey": {"like": "grey", "glow": true}},
            "parts": [{"use": "lit", "set": {"face": "$on"}}, {"rect": [8, 0, 4, 4], "material": "lamp"}, {"rect": [12, 0, 4, 4], "material": "grey"}]})";
    };
    files["art/red.json"] = lamps("#ff0000"), files["art/blue.json"] = lamps("#0000ff");
    files["art/plain.json"] = R"({"size": [8, 4], "parts": [{"use": "lit"}]})";
    paint::Shared both;
    for (int round = 0; round < 2; ++round)
        for (const auto& [name, colour] : {std::pair<const char*, uint32_t>{"red", 0xffff0000u}, {"blue", 0xff0000ffu}, {"plain", 0xff00ff00u}}) {
            wrong.clear();
            const bool drawn = paint::draw(files, name, 1, two, &both, &wrong) && paint::draw(files, name, 1, one, nullptr, &wrong);
            check(drawn && one.px == two.px, (std::string(name) + " alone and with a Shared: " + wrong).c_str());
            if (!drawn) continue;
            check(two.px[(size_t)two.w + 1] == 0xff00ff00u, "a shared file's own lamp");
            check(two.px[(size_t)two.w + 6] == colour, (std::string(name) + ": the lamp a value names is the one of the file that set it").c_str());
        }
    files["art/materials.json"] = R"({"lamp": {"colour": "#ffffff", "glow": true}, "grey": {}})";
    paint::draw(files, "red", 1, two);
    check(two.px[(size_t)two.w + 10] == 0xffff0000u, "a file's own material goes before the shared one of that name");

    wrong.clear();
    check(!paint::draw(files, "none", 1, two, nullptr, &wrong) && wrong.empty(), "an image without a file is left to its PNG, without an error");

    // Something of everything that is kept from row to row, big enough for several threads.
    files["art/materials.json"] = R"({"grey": {"colour": [0.5, 0.5, 0.5], "noise": 0.01}, "clear": {"colour": [0.2, 0.3, 0.4], "opacity": 0.6},
        "brushed": {"colour": [0.4, 0.5, 0.5], "metallic": 0.8, "textures": {"streaks": {"angle": 30, "width": 1.4, "length": 90, "strength": 0.02}}},
        "patched": {"textures": {"flecks": {"count": 300, "length": 2, "width": 1, "angle": 45, "scatter": 30, "strength": 0.05, "tile": 64, "soft": 0.01},
            "patches": {"ramp": [[90, "#406060"], [230, "#c0f0f0"]], "gradient": [[0, 200], [300, 120]], "clip": [100, 220], "bend": 5, "hue": [10, -5, 0], "patches": [[150, 90, 60, 40, 20, 30, 9, 9, 0.3, 40, 0.7]]}}}})";
    files["art/big.json"] = R"({"size": [421, 303], "light": "l", "parts": [{"rect": [0, 0, 421, 303], "edge": [[0, -1], [2, 0]], "material": "patched"},
        {"rect": [20.3, 30.7, 300, 200], "radius": [0, 9, 9, 9], "edge": [[0, 0], [1.2, -0.4], [6, -6]], "edges": ["patched"], "material": "brushed", "tone": [1.1, 1, 0.9, 1.2]},
        {"rect": [30, 12, 40, 30], "radius": [4, 4, 0, 0], "sides": [1, 1, 0, 1], "edge": [[0, 1], [3, 5]], "material": "patched", "shadow": 0.6, "repeat": {"count": [5, 6], "step": [57.3, 41]}},
        {"circle": [350, 200, 40], "height": 6, "bevel": 4, "material": "clear"}, {"line": [[330, 60], [400, 90], [340, 110]], "width": 7, "edge": [[0, 0], [2, -3]]}]})";
    for (double scale : {1.0, 1.5, 2.0, 3.0}) {
        paint::Shared single, several;
        single.threads = 1;
        wrong.clear();
        check(paint::draw(files, "big", scale, one, &single, &wrong), wrong.c_str());
        for (several.threads = 2; several.threads <= 4; ++several.threads)
            check(paint::draw(files, "big", scale, two, &several) && one.px == two.px, "the same picture whatever the number of threads");
    }

    // `stretch` draws what the same file draws whose places somebody has worked out for that scale, with a Shared or without one,
    // also where another element uses the same parts and stretches them differently: the first of them begins at the tile's edge,
    // so in each tile it lies alike among the pixels and only its width differs.
    const auto places = [&](const std::string& name, const std::string& head, double kx, double ky, double ax, double ay) {
        const auto text = [](double v) { return formatNumber("%.17g", v); };
        const auto x = [&](float v) { return text(v * kx + ax); };
        const auto y = [&](float v) { return text(v * ky + ay); };
        const auto w = [&](float v) { return text(v * kx); };
        const auto h = [&](float v) { return text(v * ky); };
        const auto at = [&](float u, float v) { return "[" + x(u) + ", " + y(v) + "]"; };
        files["art/parts/" + name + "_parts.json"] = R"({"values": {"face": "grey"}, "parts": [
            {"rect": [)" + x(20) + ", " + y(14) + ", " + w(12.5f) + ", " + h(30) + R"(], "radius": 3, "height": 3, "bevel": 1.5, "material": "$face"},
            {"circle": [)" + x(40) + ", " + y(20) + R"(, 4], "height": 2, "material": "brushed", "repeat": {"count": [2, 3], "step": [)" + w(6) + ", " + h(9.5f) + "]}}]}";
        files["art/" + name + ".json"] = "{" + head + R"("light": "l", "values": {"face": "grey"}, "states": [{}, {"face": "patched"}], "parts": [
            {"rect": [)" + x(10) + ", " + y(0) + ", " + w(60) + ", " + h(80) + R"(], "material": "grey", "blend": {"material": "patched", "by": [
                {"along": "x", "stops": [[)" + x(22) + ", 0], [" + x(44) + R"(, 0.5]]}, {"along": "y", "stops": [[)" + y(12) + ", 0], [" + y(55) + R"(, 0.5]]}]}},
            {"use": ")" + name + R"(_parts", "set": {"face": "$face"}},
            {"line": [)" + at(22, 50) + ", " + at(30, 56) + ", " + at(46, 49) + R"(], "width": 2, "edge": [[0, 0], [1, -2]], "material": "brushed"},
            {"polygon": [)" + at(24, 40) + ", " + at(34, 38) + ", " + at(31, 48) + R"(], "height": 2, "material": "patched", "opacity": {"along": "in", "stops": [[0, 0.2], [3, 1]]}},
            {"path": "M0 0L8 0L4 6Z", "fit": [)" + x(40) + ", " + y(40) + ", " + w(8) + ", " + h(7) + R"(], "material": "$face"},
            {"rect": [)" + x(36) + ", " + y(30) + ", " + w(9) + ", " + h(4) + R"(], "height": 2, "material": "grey", "turn": 25, "about": )" + at(38, 31) + R"(},
            {"turn": -8, "about": )" + at(26, 16) + R"(, "parts": [{"circle": [)" + x(26) + ", " + y(12) + R"(, 1.5], "height": 1, "material": "patched", "repeat": {"count": 5, "turn": 72, "about": )" + at(26, 16) + "}}]}]}";
    };
    const std::array<float, 4> piece{20, 10, 30, 50};
    for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
        const std::string at = ", " + std::to_string(scale) + "x";
        paint::Shared some;
        for (const auto& [left, wide] : {std::pair<double, double>{0, 28.5}, {28.5, 28.5}, {57, 27}}) {   // three that meet, 1x widths of 29, 28 and 27
            const std::string head = "\"size\": [" + formatNumber("%g", wide) + ", 40.3], \"view\": [" + formatNumber("%g", left) + ", 3], ";
            const double x0 = (double)std::lround(left * scale), y0 = (double)std::lround(3 * scale);
            const double kx = ((double)std::lround((left + wide) * scale) - x0) / (piece[2] * scale), ky = ((double)std::lround(43.3f * scale) - y0) / (piece[3] * scale);
            places("whole", head + R"("stretch": [20, 10, 30, 50], )", 1, 1, 0, 0);
            places("hand", head, kx, ky, x0 / scale - piece[0] * kx, y0 / scale - piece[1] * ky);
            wrong.clear();
            check(paint::draw(files, "whole", scale, one, nullptr, &wrong) && paint::draw(files, "hand", scale, two, nullptr, &wrong) && one.px == two.px, ("stretch is what places worked out by hand give" + at + ", from " + std::to_string(left) + " " + wrong).c_str());
            files["art/one" + std::to_string((int)left) + ".json"] = files["art/whole.json"];
        }
        for (const char* name : {"one0", "one28", "one57", "one0"})
            check(paint::draw(files, name, scale, one, &some) && paint::draw(files, name, scale, two) && one.px == two.px, (std::string(name) + ": the same with a Shared that other stretches have used" + at).c_str());
        places("whole", R"("size": [40, 56], "view": [16, 8], "stretch": [16, 8, 40, 56], )", 1, 1, 0, 0);
        places("hand", R"("size": [40, 56], "view": [16, 8], )", 1, 1, 0, 0);
        check(paint::draw(files, "whole", scale, one) && paint::draw(files, "hand", scale, two) && one.px == two.px, ("a stretch to the size it has changes nothing" + at).c_str());
    }
    // A part's `scale` comes before the stretch: the same as stating every length that much larger, where the stretch also shifts.
    const auto scaled = [](const std::string& open, double k, const std::string& close) {
        const auto n = [k](double v) { return formatNumber("%.17g", v * k); };
        return R"({"size": [28.5, 40.3], "view": [28.5, 3], "stretch": [20, 10, 30, 50], "light": "l", "parts": [)" + open +
            R"({"rect": [)" + n(12) + ", " + n(7) + ", " + n(10) + ", " + n(20) + R"(], "radius": )" + n(2) + R"(, "height": )" + n(1) + R"(, "bevel": )" + n(0.75) + R"(, "material": "grey", "opacity": [
                {"along": "x", "stops": [[)" + n(12) + ", 0], [" + n(20) + R"(, 0.5]]}, {"along": "y", "stops": [[)" + n(8) + ", 0], [" + n(25) + R"(, 0.5]]}]},
            {"polygon": [[)" + n(13) + ", " + n(15) + "], [" + n(18) + ", " + n(14) + "], [" + n(16) + ", " + n(20) + R"(]], "radius": )" + n(1) + R"(, "height": )" + n(1) + R"(, "material": "patched"},
            {"path": "M0 0L8 0L4 6Z", "fit": [)" + n(14) + ", " + n(21) + ", " + n(5) + ", " + n(4) + R"(], "material": "patched"},
            {"line": [[)" + n(12) + ", " + n(10) + "], [" + n(19) + ", " + n(12) + R"(]], "width": )" + n(1) + R"(, "height": )" + n(0.5) + R"(, "material": "brushed", "turn": 20, "about": [)" + n(14) + ", " + n(11) + R"(], "repeat": {"count": [1, 3], "step": [0, )" + n(4) + R"(]}},
            {"circle": [)" + n(20) + ", " + n(9) + ", " + n(1) + R"(], "height": )" + n(0.5) + R"(, "material": "patched", "repeat": {"count": 5, "turn": 72, "about": [)" + n(18) + ", " + n(12) + "]}}" + close + "]}";
    };
    files["art/whole.json"] = scaled(R"({"scale": 2, "parts": [)", 1, "]}"), files["art/hand.json"] = scaled("", 2, "");
    for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
        wrong.clear();
        check(paint::draw(files, "whole", scale, one, nullptr, &wrong) && paint::draw(files, "hand", scale, two, nullptr, &wrong) && one.px == two.px, ("a scaled part in a stretched drawing, " + std::to_string(scale) + "x " + wrong).c_str());
    }
    for (const char* s : {"[0, 0, 0, 5]", "[0, 0, 5, -1]"}) {
        files["art/whole.json"] = R"({"size": [9, 9], "stretch": )" + std::string(s) + R"(, "parts": []})";
        wrong.clear();
        check(!paint::draw(files, "whole", 1, one, nullptr, &wrong) && wrong == "art/whole.json: stretch: should have a width and a height", (std::string("stretch ") + s + " says: " + wrong).c_str());
    }

    // Nothing shows through where parts with an open or a narrow side lie on a solid ground.
    for (const char* edge : {"[[0, 1], [3, 5]]", "[[0, 0], [3, -5]]"})
        for (const char* narrow : {"0", "0.4"}) {
            std::string parts = R"({"rect": [-8, -8, 816, 716], "material": "grey"})";
            for (int side = 0; side < 4; ++side) {
                std::string sides;
                for (int i = 0; i < 4; ++i) sides += (i ? ", " : "") + std::string(i == side ? narrow : "1");
                parts += R"(, {"rect": [)" + std::to_string(20.3 + 190 * side) + R"(, 30.6, 150.5, 120.7], "radius": 4, "sides": [)" + sides + R"(], "edge": )" + edge +
                         R"(, "material": "brushed", "repeat": {"count": [1, 4], "step": [0, 160.3]}})";
            }
            files["art/open.json"] = R"({"size": [800, 700], "light": "l", "parts": [)" + parts + "]}";
            for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0})
                for (int threads : {1, 4}) {
                    paint::Shared some;
                    some.threads = threads;
                    wrong.clear();
                    check(paint::draw(files, "open", scale, one, &some, &wrong), wrong.c_str());
                    const auto holes = std::count_if(one.px.begin(), one.px.end(), [](uint32_t p) { return p >> 24 != 255; });
                    check(!holes, ("a side of " + std::string(narrow) + ", edge " + edge + ", " + std::to_string(scale) + "x, threads " + std::to_string(threads) + ": pixels that aren't solid: " + std::to_string(holes)).c_str());
                }
        }

    // Where a cut isn't deeper than what is there, that stays exactly as it is without the cut.
    struct Cut { const char* under; const char* edge; float level; };   // px from the outline up to which it isn't the deeper
    struct Form { const char* json; paint::Shape shape; };
    std::vector<Form> forms(5);
    forms[0].json = R"("rect": [60.3, 70.6, 200, 170], "radius": 9)", forms[0].shape.radius = {9, 9, 9, 9};
    forms[1].json = R"("rect": [60.3, 70.6, 200, 170], "radius": 30, "sides": [1, 0.4, 2, 0.7])", forms[1].shape.radius = {30, 30, 30, 30}, forms[1].shape.sides = {1, 0.4f, 2, 0.7f};
    forms[2].json = R"("rect": [60.3, 70.6, 200, 170], "sides": [1, 1, 0, 1])", forms[2].shape.sides = {1, 1, 0, 1};
    for (int i = 0; i < 3; ++i) forms[(size_t)i].shape.x = 60.3f, forms[(size_t)i].shape.y = 70.6f, forms[(size_t)i].shape.w = 200, forms[(size_t)i].shape.h = 170;
    forms[3].json = R"("circle": [160.2, 150.7, 90])", forms[3].shape.kind = paint::Shape::Circle, forms[3].shape.x = 160.2f, forms[3].shape.y = 150.7f, forms[3].shape.w = 90;
    forms[4].json = R"("polygon": [[70, 80], [250, 100], [160, 240]])", forms[4].shape.kind = paint::Shape::Polygon, forms[4].shape.points = {{70, 80}, {250, 100}, {160, 240}};
    for (const Cut& cut : {Cut{"", "[[0, 0], [4, 0], [7, -5]]", 4},
                           Cut{R"(, {"rect": [30, 30, 300, 260], "edge": [[0, 0], [2, -2]], "material": "grey"})", "[[0, 0], [2, -2], [6, -2], [9, -5]]", 6},
                           Cut{R"(, {"rect": [30, 30, 300, 260], "height": 5, "material": "grey"})", "[[0, 5], [4, 5], [7, 1]]", 4},
                           Cut{R"(, {"rect": [30, 30, 150, 260], "height": 5, "material": "grey"})", "[[0, 5], [4, 5], [9, -4]]", 4}})
        for (const Form& form : forms) {
            const std::string without = R"({"size": [800, 700], "light": "l", "parts": [{"rect": [-8, -8, 816, 716], "material": "grey"})" + std::string(cut.under);
            files["art/without.json"] = without + "]}";
            files["art/with.json"] = without + ", {" + form.json + R"(, "edge": )" + cut.edge + R"(, "material": "brushed"}]})";
            const paint::Outline outline(form.shape, {});
            for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
                paint::draw(files, "without", scale, one);
                for (int threads : {1, 4}) {
                    paint::Shared some;
                    some.threads = threads;
                    wrong.clear();
                    const bool drawn = paint::draw(files, "with", scale, two, &some, &wrong);
                    check(drawn, wrong.c_str());
                    if (!drawn) continue;
                    int holes = 0, other = 0, kept = 0, deeper = 0;
                    for (size_t i = 0; i < two.px.size(); ++i) {
                        const float x = ((float)(i % (size_t)two.w) + 0.5f) / (float)scale, y = ((float)(i / (size_t)two.w) + 0.5f) / (float)scale;
                        holes += two.px[i] >> 24 != 255;
                        const paint::Spot at = outline.at(x, y);   // an open side's last pixel is soft, half of it outside
                        if (at.in > 0 && at.open * (float)scale > -1 && at.in + 1 / (float)scale > cut.level * outline.wide(at.facing)) deeper += two.px[i] != one.px[i];
                        else ++kept, other += two.px[i] != one.px[i];
                    }
                    check(!holes && !other && kept && deeper, (std::string(form.json) + ", edge " + cut.edge + ", " + std::to_string(scale) + "x, threads " + std::to_string(threads) + ": not solid " + std::to_string(holes) +
                                                               ", ground changed " + std::to_string(other) + ", cut drawn " + std::to_string(deeper)).c_str());
                }
            }
        }

    // A shadow has run out where its reach ends, all round the part and at every scale: a pixel before that under half a level is left.
    files["art/lights.json"] = R"({"l": {"sky": {"low": [0.1, 0.1, 0.1], "high": [0.8, 0.8, 0.8]}, "suns": [{"dir": [0, -0.42, 0.91], "power": [2.8, 2.8, 2.8], "angle": 20}, {"dir": [0.44, 0.76, 0.47], "power": [0.5, 0.5, 0.5], "angle": 30}]}})";
    files["art/materials.json"] = R"({"plain": {"colour": [0.7, 0.7, 0.7]}})";
    paint::Light light;
    light.sky = {{0.1f, 0.1f, 0.1f}, {0.8f, 0.8f, 0.8f}};
    light.suns = {{paint::unit({0, -0.42f, 0.91f}), {2.8f, 2.8f, 2.8f}, 20}, {paint::unit({0.44f, 0.76f, 0.47f}), {0.5f, 0.5f, 0.5f}, 30}};
    forms.resize(3);
    forms[0] = {R"("rect": [70, 80, 60, 40])", {}}, forms[1] = {R"("rect": [70, 80, 60, 40], "sides": [1, 0, 1, 1])", {}}, forms[2] = {R"("circle": [100, 100, 25])", {}};
    for (int i = 0; i < 2; ++i) forms[(size_t)i].shape.x = 70, forms[(size_t)i].shape.y = 80, forms[(size_t)i].shape.w = 60, forms[(size_t)i].shape.h = 40;
    forms[1].shape.sides = {1, 0, 1, 1};
    forms[2].shape.kind = paint::Shape::Circle, forms[2].shape.x = forms[2].shape.y = 100, forms[2].shape.w = 25;
    files["art/without.json"] = R"({"size": [200, 200], "light": "l", "parts": [{"rect": [-2, -2, 204, 204], "material": "plain"}]})";
    for (const Form& form : forms)
        for (int high : {3, 6}) {
            files["art/with.json"] = R"({"size": [200, 200], "light": "l", "parts": [{"rect": [-2, -2, 204, 204], "material": "plain"}, {)" + std::string(form.json) + R"(, "edge": [[0, )" + std::to_string(high) + R"(]], "material": "plain"}]})";
            const paint::Outline outline(form.shape, {});
            const paint::Profile profile({{0, (float)high}}, false);
            const float reach = paint::shadowReach(light, profile, 0);
            const auto away = [&](float x, float y) { const paint::Spot at = outline.at(x, y); return std::hypot(std::min(at.in, 0.0f), std::min(at.open, 0.0f)); };
            for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
                wrong.clear();
                const bool drawn = paint::draw(files, "without", scale, one) && paint::draw(files, "with", scale, two, nullptr, &wrong);
                check(drawn, wrong.c_str());
                if (!drawn) continue;
                int past = 0, near = 0;
                float left = 0;
                for (size_t i = 0; i < two.px.size(); ++i) {
                    const float x = ((float)(i % (size_t)two.w) + 0.5f) / (float)scale, y = ((float)(i / (size_t)two.w) + 0.5f) / (float)scale, d = away(x, y);
                    if (d >= reach) past += two.px[i] != one.px[i];
                    else if (d > 0 && d < reach / 2) near += two.px[i] != one.px[i];
                    if (d < reach && d > reach - 1 / (float)scale) left = std::max(left, 255 * (1 - std::pow(paint::shadowed(light, outline, profile, x, y, 0, reach, 0, 0), 1 / 2.4f)));
                }
                check(!past && near && left < 0.5f, (std::string(form.json) + ", height " + std::to_string(high) + ", " + std::to_string(scale) + "x: past the shadow's reach " + std::to_string(past) + " pixels changed, " +
                                                     std::to_string(left) + " levels left before it").c_str());
            }
        }
    // However small it is drawn, a picture sends out as much light, and covers as much, as it does when it is large: parts
    // narrower than a pixel, an opacity that climbs along the edge, a wall of short stretches of two materials, a rim more solid
    // than its face, the shadow of low plates close together.
    files["art/materials.json"] = R"({"plain": {"colour": [0.7, 0.7, 0.7]}, "dark": {"colour": [0.02, 0.02, 0.02]}, "pane": {"like": "plain", "opacity": 0.2}})";
    const auto sums = [&](double scale) {
        const float* light = paint::linearTable();
        std::array<double, 2> sum{};
        wrong.clear();
        check(paint::draw(files, "small", scale, one, nullptr, &wrong), wrong.c_str());
        for (uint32_t p : one.px) sum[0] += (p >> 24) / 255.0 / (scale * scale), sum[1] += (p >> 24) / 255.0 * light[p >> 8 & 255] / (scale * scale);
        return sum;
    };
    for (const char* part : {R"("rect": [20, 20, 1, 9], "material": "plain", "shadow": 0, "repeat": {"count": [8, 1], "step": [7.3, 0.4]})", R"("rect": [30, 48, 40, 0.8], "material": "plain", "shadow": 0, "turn": 30, "about": [50, 50])",
                             R"("line": [[20, 30], [70, 60], [75, 20]], "width": 1.2, "material": "plain", "shadow": 0)", R"("circle": [50, 50, 28.56], "material": "plain", "shadow": 0, "opacity": [{"along": "in", "stops": [[0, 0.06], [0.4, 0.3], [8, 0]]}])",
                             R"("rect": [20, 20, 60, 60], "edge": [[0, 0], [1.1, -0.3], [1.9, -1], [6, -5], [7, -5.6]], "edges": ["plain"], "material": "dark")",
                             R"("rect": [5.1, 5.2, 3, 90], "height": 0.4, "bevel": 0.4, "edges": ["plain"], "material": "pane", "shadow": 0, "repeat": {"count": [18, 1], "step": [5.2, 0]})",
                             R"("rect": [-2, -2, 104, 104], "material": "plain"}, {"rect": [5.1, 5.2, 3, 90], "height": 0.4, "bevel": 0.4, "material": "dark", "repeat": {"count": [18, 1], "step": [4.6, 0]})"}) {
        files["art/small.json"] = R"({"size": [100, 100], "light": "l", "parts": [{)" + std::string(part) + "}]}";
        const auto large = sums(8);
        for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
            const auto small = sums(scale);
            for (int i = 0; i < 2; ++i)
                check(std::fabs(small[(size_t)i] / large[(size_t)i] - 1) < 0.05, (std::string(part) + ", " + std::to_string(scale) + (i ? "x: light " : "x: cover ") + std::to_string(small[(size_t)i] / large[(size_t)i]) + " of what it is when large").c_str());
        }
    }
    // A round edge covers as much of each pixel as the same drawn eight times as large and filtered, to what the soft edge's
    // own curve is off.
    files["art/lights.json"] = R"({"l": {"filter": 1, "sky": {"low": [0.1, 0.1, 0.1], "high": [0.8, 0.8, 0.8]}}, "w": {"filter": 1.5, "sky": {"low": [0.1, 0.1, 0.1], "high": [0.8, 0.8, 0.8]}}, "v": {"filter": 2, "sky": {"low": [0.1, 0.1, 0.1], "high": [0.8, 0.8, 0.8]}}})";
    for (const char* form : {R"("circle": [10.3, 10.2, 1])", R"("circle": [10.3, 10.2, 2])", R"("circle": [10.3, 10.2, 4])", R"("line": [[6.2, 7.1], [13.4, 11.6]], "width": 2)", R"("line": [[6.2, 7.1], [13.4, 11.6]], "width": 4)",
                             R"("rect": [5.2, 4.3, 10.4, 11.3], "radius": 1)", R"("rect": [5.2, 4.3, 10.4, 11.3], "radius": 2)", R"("rect": [5.2, 4.3, 10.4, 11.3], "radius": 4)"})
        for (const char* light : {"l", "w"}) {
            files["art/small.json"] = R"({"size": [20, 20], "light": ")" + std::string(light) + R"(", "parts": [{)" + form + R"(, "material": "plain", "shadow": 0}]})";
            for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
                wrong.clear();
                check(paint::draw(files, "small", scale, one, nullptr, &wrong) && paint::draw(files, "small", 8 * scale, two), wrong.c_str());
                const int wide = light[0] == 'w' ? 24 : 16;   // Cycles' filter: a Blackman-Harris window, twice the light's filter wide
                std::vector<double> bell;
                double sum = 0;
                for (int i = 0; i < wide; ++i) {
                    const double t = 2 * 3.14159265358979 * (i + 0.5) / wide;
                    bell.push_back(0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2 * t) - 0.01168 * std::cos(3 * t)), sum += bell.back();
                }
                double most = 0, wx = 0, wy = 0;
                for (int y = 1; y + 1 < one.h; ++y)
                    for (int x = 1; x + 1 < one.w; ++x) {
                        double a = 0;
                        for (int j = 0; j < wide; ++j)
                            for (int i = 0; i < wide; ++i) a += bell[(size_t)i] * bell[(size_t)j] * (two.px[(size_t)(y * 8 + 4 - wide / 2 + j) * (size_t)two.w + (size_t)(x * 8 + 4 - wide / 2 + i)] >> 24);
                        const double d = (one.px[(size_t)y * (size_t)one.w + (size_t)x] >> 24) - a / sum / sum;
                        if (std::fabs(d) > std::fabs(most)) most = d, wx = x, wy = y;
                    }
                check(std::fabs(most) < 16, (std::string(form) + ", light " + light + ", " + std::to_string(scale) + "x: alpha " + std::to_string(most) + " from the filtered at " + std::to_string(wx) + ", " + std::to_string(wy)).c_str());
            }
        }
    // A path covers as much of each pixel as the same drawn sixteen times as large and brought down by the filter whose step a soft
    // edge is, also where its strokes meet, are narrower than a pixel, or overlap and so leave a hole.
    for (const auto& [what, form] : std::vector<std::pair<std::string, std::string>>{
             {"strokes that meet", R"("path": "M0 0H16L20 4V20H0ZM1.2 1.2V18.8H4V11H16V18.8H18.8V4.5L15.5 1.2H14V8H5V1.2ZM6.2 1.2V6.8H12.8V1.2ZM5.2 12.2V18.8H14.8V12.2Z", "fit": [3.3, 3.6, 13.3, 13.3])"},
             {"the same, turned", R"("path": "M0 0H16L20 4V20H0ZM1.2 1.2V18.8H4V11H16V18.8H18.8V4.5L15.5 1.2H14V8H5V1.2ZM6.2 1.2V6.8H12.8V1.2ZM5.2 12.2V18.8H14.8V12.2Z", "fit": [3.3, 3.6, 13.3, 13.3], "turn": 17, "about": [10, 10])"},
             {"two bars and a ring that cross", R"("path": "M0 8H20V10H0ZM9 0L12 1L10 20L8 20ZM10 3A7 7 0 1 1 9.9 3ZM10 4.5A5.5 5.5 0 1 0 10.1 4.5Z", "fit": [2.6, 3.1, 14.2, 14.2])"}})
        for (const char* light : {"l", "w"}) {
            files["art/small.json"] = R"({"size": [20, 20], "light": ")" + std::string(light) + R"(", "parts": [{)" + form + R"(, "material": "plain", "shadow": 0}]})";
            for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
                wrong.clear();
                check(paint::draw(files, "small", scale, one, nullptr, &wrong) && paint::draw(files, "small", 16 * scale, two), wrong.c_str());
                const double soft = 1.24 * (light[0] == 'w' ? 1.5 : 1);
                double most = 0, wx = 0, wy = 0;
                for (int y = 1; y + 1 < one.h; ++y)
                    for (int x = 1; x + 1 < one.w; ++x) {
                        double a = 0, all = 0;
                        for (int j = -8; j < 24; ++j)
                            for (int i = -8; i < 24; ++i) {
                                const double u = (i + 0.5) / 16 - 0.5, v = (j + 0.5) / 16 - 0.5, k = std::max(0.25 - u * u / soft / soft, 0.0) * std::max(0.25 - v * v / soft / soft, 0.0);
                                a += k * (two.px[(size_t)(y * 16 + j) * (size_t)two.w + (size_t)(x * 16 + i)] >> 24), all += k;
                            }
                        const double d = (one.px[(size_t)y * (size_t)one.w + (size_t)x] >> 24) - a / all;
                        if (std::fabs(d) > std::fabs(most)) most = d, wx = x, wy = y;
                    }
                check(std::fabs(most) < 3, (what + ", light " + light + ", " + std::to_string(scale) + "x: alpha " + std::to_string(most) + " from the filtered at " + std::to_string(wx) + ", " + std::to_string(wy)).c_str());
            }
        }
    // A pixel that counts as whole by its depth lets nothing through in a round part either: the last such pixel, in the middle of a
    // disc or a corner whose radius is hardly more than half the soft edge.
    for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0})
        for (double radius : {1.25, 1.27, 1.3, 1.4}) {
            const std::string mid = std::to_string(10.5 / scale), r = std::to_string(radius / scale), side = std::to_string((10.5 - radius) / scale), size = std::to_string(12 / scale);
            for (const std::string& form : {"\"circle\": [" + mid + ", " + mid + ", " + r + "]", "\"rect\": [" + side + ", " + side + ", " + size + ", " + size + "], \"radius\": " + r}) {
                files["art/ground.json"] = R"({"size": [60, 60], "light": "v", "parts": [{"rect": [-4, -4, 68, 68], "material": "dark"}, {)" + form + R"(, "material": "plain", "shadow": 0}]})";
                wrong.clear();
                check(paint::draw(files, "ground", scale, one, nullptr, &wrong) && std::all_of(one.px.begin(), one.px.end(), [](uint32_t p) { return p >> 24 == 255; }), (form + ", " + std::to_string(scale) + "x: see-through on solid ground " + wrong).c_str());
            }
        }

    // Two cuts of one depth that meet look like one cut of the joined shape, whichever comes first and on whichever side they
    // meet: nothing is left of the wall between them, nor of the ground at the open end. Along the outline itself both
    // are soft, and where the closed one's walls meet in a corner a pixel shows the one or the other.
    files["art/lights.json"] = R"({"l": {"sky": {"low": [0.1, 0.1, 0.1], "high": [0.8, 0.8, 0.8]}, "suns": [{"dir": [0, -0.42, 0.91], "power": [2.8, 2.8, 2.8], "angle": 20}]}})";
    for (int side = 0; side < 4; ++side) {   // of the closed cut, which the other one opens
        const auto cut = [&](float from, float to, int open) {
            if (side == 0 || side == 3) std::swap(from, to), from = 300 - from, to = 300 - to;
            const std::string a = std::to_string(from), b = std::to_string(to - from);
            std::string sides;
            for (int i = 0; i < 4; ++i) sides += std::string(i ? ", " : "") + (i == open ? "0" : "1");
            return R"({"rect": [)" + (side % 2 ? a + ", 90.4, " + b + ", 120" : "90.4, " + a + ", 120, " + b) + R"(], "sides": [)" + sides + R"(], "edge": [[0, 0], [2, -0.7], [8.3, -6]], "material": "dark"})";
        };
        const std::string sheet = R"({"size": [300, 300], "light": "l", "parts": [{"rect": [-2, -2, 304, 304], "material": "plain"}, )", closed = cut(40.3f, 170.6f, -1), opens = cut(150.2f, 260.7f, (side + 2) % 4);
        files["art/without.json"] = sheet + cut(40.3f, 260.7f, -1) + "]}";
        for (int order : {0, 1}) {
            files["art/with.json"] = sheet + (order ? opens + ", " + closed : closed + ", " + opens) + "]}";
            for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
                wrong.clear();
                check(paint::draw(files, "without", scale, one) && paint::draw(files, "with", scale, two, nullptr, &wrong), wrong.c_str());
                int most = 0;
                double wx = 0, wy = 0;
                for (size_t i = 0; i < two.px.size(); ++i) {
                    const double x = ((double)(i % (size_t)two.w) + 0.5) / scale, y = ((double)(i / (size_t)two.w) + 0.5) / scale, in = std::min((side % 2 ? y : x) - 90.4, 210.4 - (side % 2 ? y : x));
                    const double along = side == 1 ? 170.6 - x : side == 2 ? 170.6 - y : side == 0 ? y - 129.4 : x - 129.4;   // px inside the wall that has to go
                    const int d = std::abs((int)(two.px[i] >> 8 & 255) - (int)(one.px[i] >> 8 & 255)) - (std::fabs(in - along) * scale < 2 ? 12 : 0);
                    if (in * scale > 1 && d > most) most = d, wx = x, wy = y;
                }
                check(most <= 4, ("two cuts, side " + std::to_string(side) + ", order " + std::to_string(order) + ", " + std::to_string(scale) + "x: " + std::to_string(most) + " levels too far from one cut at " + std::to_string(wx) + ", " + std::to_string(wy)).c_str());
            }
        }
    }

    // A tile doesn't depend on the others: each is what its state is alone. The shadow leaves the part on every side but the tile's.
    for (const char* rect : {"[20, 20, 80, 60]", "[-9, 20, 80, 60]", "[20, -9, 80, 60]", "[20, 45, 80, 60]"}) {
        const std::string head = R"({"size": [100, 100], "light": "l", "values": {"face": )", tail = R"("parts": [{"rect": [-2, -2, 104, 104], "material": "plain"}, {"rect": [10, 10, 85, 85], "edge": [[0, 0], [9, -6]], "material": "plain"}, {"rect": )" + std::string(rect) + R"(, "height": 3, "material": "$face"}]})";
        files["art/strip.json"] = head + R"("plain"}, "states": [{}, {"face": "dark"}, {}], )" + tail;
        for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
            wrong.clear();
            check(paint::draw(files, "strip", scale, one, nullptr, &wrong), wrong.c_str());
            for (size_t k = 0; k < 3; ++k) {
                files["art/alone.json"] = head + (k == 1 ? R"("dark"}, )" : R"("plain"}, )") + tail;
                paint::draw(files, "alone", scale, two);
                check(std::equal(two.px.begin(), two.px.end(), one.px.begin() + (ptrdiff_t)(k * two.px.size())), ("tile " + std::to_string(k) + " of a strip is what its state is alone, " + rect + ", " + std::to_string(scale) + "x").c_str());
            }
        }
    }
    // A thin flat part of the ground's own material can't be seen, lit by a lamp or glowing: no side's crease leaves a dark line along its middle.
    {
        paint::Files own;
        own["art/lights.json"] = R"({"l": {"filter": 1.5, "sky": {"low": [0.3, 0.3, 0.3], "high": [0.3, 0.3, 0.3]}, "areas": [{"at": [-1, -2, 3], "dir": [0.3, 0.6, -1], "w": 1, "h": 0.6, "power": [30, 30, 30], "reflected": true}]}})";
        own["art/materials.json"] = R"({"lit": {"colour": [0.4, 0.4, 0.4], "roughness": 0.6}, "glows": {"colour": [0.4, 0.4, 0.4], "glow": true}})";
        for (const std::string what : {"lit", "glows"})
            for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
                const std::string start = R"({"size": [40, 40], "light": "l", "parts": [{"rect": [-20, -20, 80, 80], "material": ")" + what + "\"}";
                own["art/bare.json"] = start + "]}";
                own["art/thin.json"] = start + R"(, {"rect": [18.99, 6, 2.02, 9], "material": ")" + what + R"(", "shadow": 0, "repeat": {"count": 3, "turn": 135, "about": [20, 20]}}]})";
                wrong.clear();
                check(paint::draw(own, "bare", scale, one, nullptr, &wrong) && paint::draw(own, "thin", scale, two, nullptr, &wrong), wrong.c_str());
                int most = 0;
                for (size_t i = 0; i < one.px.size() && i < two.px.size(); ++i) most = std::max(most, std::abs((int)(one.px[i] >> 8 & 255) - (int)(two.px[i] >> 8 & 255)));
                check(most <= 1, ("a thin part that is as its ground shows by " + std::to_string(most) + " levels, " + what + ", " + std::to_string(scale) + "x").c_str());
            }
    }
    // A skin's drawn image has its size when the skin has loaded, and its pixels when somebody first asks, once however many
    // ask together. What is wrong with a description, as far as its first tile shows it, is said at load, shown or not.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("art_check_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        const auto put = [&](const std::string& name, const std::string& text) { fs::create_directories((dir / name).parent_path()), std::ofstream(dir / name) << text; };
        paint::Files own;
        for (const char* name : {"art/lights.json", "art/materials.json", "art/big.json"}) put(name, own[name] = files[name]);
        own["art/big.json"] = R"({"size": [300, 200], "light": "l", "states": [{}, {}], "slice": [1, 2, 3, 4], "parts": [{"rect": [-2, -2, 304, 204], "material": "plain"}, {"rect": [20, 20, 200, 120], "edge": [[0, 0], [9, -6]], "material": "dark"}]})";
        put("art/big.json", own["art/big.json"]);
        put("art/broken.json", R"({"size": [10, 10], "light": "l", "parts": [{"rect": [1, 1, 5, 5], "colour": "red"}]})");
        put("skin.json", R"({"name": "x", "scales": [1, 2]})");
        put("views/main.json", R"({"size": [300, 200], "widgets": [{"type": "plate", "rect": [0, 0, 300, 200], "fill": {"image": "big"}}, {"type": "plate", "rect": [0, 0, 9, 9], "fill": {"image": "broken"}}]})");
        std::string said, again;
        const auto skin = loadSkinDir(dir.string(), &said);
        const auto twice = skin ? scaledSkin(*skin, 2, &again) : nullptr;
        fs::remove_all(dir);
        check(skin && twice && !skin->images.empty() && !twice->images.empty(), ("a skin with a drawn image loads: " + said).c_str());
        check(said.find("unknown field \"colour\"") != std::string::npos && again.find("unknown field \"colour\"") != std::string::npos, "a mistake is reported at load");
        if (skin && twice && !skin->images.empty() && !twice->images.empty()) {
            const Image& img = twice->images[0];
            check(img.w == 600 && img.h == 800 && img.tiles == 2 && img.sliced && img.slice[3] == 8 && img.px.empty() && img.late, "a drawn image has its size at load, and no pixels");
            std::vector<std::thread> all;
            std::array<size_t, 4> sizes{};
            for (size_t i = 0; i < 4; ++i) all.emplace_back([&, i] { img.ready(), sizes[i] = img.px.size(); });
            for (auto& t : all) t.join();
            check(std::all_of(sizes.begin(), sizes.end(), [](size_t n) { return n == 600 * 800; }), "whoever asks gets the whole picture");
            check(paint::draw(own, "big", 2, two) && two.px == img.px && !img.late->draw, "drawn when shown, it is the same picture, and lets go of what it needed");
            check(skin->images[0].px.empty(), "the 1x image that nothing shows isn't drawn");
        }
    }
    // Another scale of a skin starts from what the first load has read, and draws what it would draw from nothing, also while the
    // first is drawing. What was read belongs to those files: a folder that has changed is read anew, and so is a skin given others.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("known_check_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        const std::vector<std::string> names{"states", "frames", "stretched"};
        paint::Files own;
        const auto put = [&](const std::string& name, const std::string& text) { own[name] = text, fs::create_directories((dir / name).parent_path()), std::ofstream(dir / name) << text; };
        const auto write = [&](const std::string& height, const std::string& colour, const std::string& width) {
            put("art/lights.json", files["art/lights.json"]);
            put("art/materials.json", R"({"grey": {"colour": ")" + colour + R"(", "noise": 0.01}, "dark": {"like": "grey", "colour": "#222222"}})");
            put("art/parts/knob.json", R"({"values": {"face": "grey", "edge": [[0, 0], [2, )" + height + R"(]], "at": 0, "fade": [{"along": "y", "stops": [[2, 1], [18, 0.5]]}]}, "parts": [
                {"circle": [10, 10, 6], "edge": "$edge", "material": "$face", "opacity": "$fade"}, {"rect": [9, 3, 2, 5], "height": 1, "material": "dark", "turn": "$at", "about": [10, 10]}]})");
            const std::string head = R"({"size": [20, 20], "light": "l", "materials": {"mine": {"like": "grey", "metallic": 1}}, "values": {"face": "grey", "at": 0}, )";
            const std::string parts = R"("parts": [{"rect": [1, 1, )" + width + R"(, 17], "radius": 3, "height": 1, "material": "mine"}, {"use": "knob", "set": {"face": "$face", "at": "$at"}}]})";
            put("art/states.json", head + R"("states": [{}, {"face": "dark"}, {"face": "mine", "at": 40}], )" + parts);
            put("art/frames.json", head + R"("frames": {"count": 5, "set": {"at": [-60, 60]}}, )" + parts);
            put("art/stretched.json", head + R"("view": [0.5, 0], "stretch": [0, 0, 20, 21], "states": [{}, {"face": "dark"}], )" + parts);
        };
        const auto right = [&](const std::shared_ptr<Skin>& skin, double scale, const std::string& what) {
            check(skin && skin->images.size() == names.size(), (what + ": it loads").c_str());
            for (size_t i = 0; skin && i < skin->images.size(); ++i) {
                const Image& img = skin->images[i];
                for (int t = img.tiles; t--;) img.ready(t);
                check(paint::draw(own, skin->imageNames[i], scale, two, nullptr, &wrong) && !two.px.empty() && img.px == two.px, (what + ": " + skin->imageNames[i] + " at " + std::to_string(scale) + "x " + wrong).c_str());
            }
        };
        std::string said, widgets;
        for (const auto& n : names) widgets += (widgets.empty() ? "" : ", ") + (R"({"type": "plate", "rect": [0, 0, 20, 20], "fill": {"image": ")" + n + "\"}}");
        put("skin.json", R"({"name": "x", "scales": [1, 2]})");
        put("views/main.json", R"({"size": [20, 20], "widgets": [)" + widgets + "]}");
        write("2", "#808890", "18");
        const auto before = loadSkinDir(dir.string(), &said);
        check(before && before->known && said.empty(), ("what a load has read is kept: " + said).c_str());
        if (before) {
            std::vector<std::shared_ptr<Skin>> all{before};
            const std::vector<double> scales{1, 0.5, 1.37, 2};
            for (size_t i = 1; i < scales.size(); ++i) all.push_back(scaledSkin(*before, scales[i], &said)), check(all[i] && all[i]->known == before->known, "another scale starts from it");
            std::vector<std::thread> at;
            for (const auto& skin : all) at.emplace_back([&skin] { for (const Image& img : skin->images) img.ready(); });
            for (auto& t : at) t.join();
            for (size_t i = 0; i < all.size(); ++i) right(all[i], scales[i], "beside other scales");
            right(scaledSkin(*before, 1.5, &said), 1.5, "after the first was drawn");
            // Drawn ahead of time an image is the same. Only frames move, and a run that was stopped leaves nothing behind.
            const auto ahead = scaledSkin(*before, 2, &said);
            check(!ahead->images[0].moves && ahead->images[1].moves && !ahead->images[2].moves, "only an image with frames moves");
            std::atomic<bool> stop{true};
            drawAhead(*ahead, {0, 2}, stop);
            check(!ahead->images[0].late->there[0], "stopped, nothing is drawn ahead");
            stop = false;
            drawAhead(*ahead, {0, 2}, stop);
            check(ahead->images[0].late->there[2] && ahead->images[2].late->there[1] && ahead->images[0].px.empty(), "every state is drawn ahead, beside the image");
            const auto& own = ahead->images[0].late->draw;
            ahead->images[1].letGo(), check((bool)ahead->images[1].late->draw, "an image with tiles still to draw keeps what draws them");
            ahead->images[0].letGo(), ahead->images[2].letGo();
            check(!own && !ahead->images[2].late->draw, "with every tile ready, what draws them goes");
            right(ahead, 2, "drawn ahead");

            write("-3", "#c08040", "12");
            const auto after = loadSkinDir(dir.string(), &said);
            right(after, 1, "a changed folder"), right(after ? scaledSkin(*after, 2, &said) : nullptr, 2, "a changed folder");
            Skin other = *before;
            other.files = after ? after->files : nullptr;
            right(scaledSkin(other, 2, &said), 2, "a skin given other files");
            check(said.empty(), said.c_str());
        }
        fs::remove_all(dir);
    }
    // A picture font at a scale without a strip: from the nearest larger strip, else the largest, a text as long as the scale says and
    // no glyph with a neighbour's pixels. Glyphs are red and green by turns, blue 255 in the 1x strip and 0 in the 2x one.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("font_check_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        const auto wide = [](bool marked, int i) { return marked ? 1 + i % 7 : 5; };
        const auto strip = [&](const char* name, bool marked, int k) {
            const int top = marked, h = 9 * k + top;
            int w = 0, x = 0;
            for (int i = 0; i < 256; ++i) w += wide(marked, i) * k;
            std::vector<uint32_t> px((size_t)(w * h));   // R, G, B, A in memory
            for (int i = 0; i < 256; x += wide(marked, i++) * k) {
                if (marked) px[(size_t)x] = 0xffffffff;
                for (int y = top; y < h; ++y)
                    for (int u = 0; u < wide(marked, i) * k; ++u) px[(size_t)(y * w + x + u)] = 0xff000000 | (k == 1 ? 0xff0000 : 0) | (i % 2 ? 0xff00 : 0xff);
            }
            fs::create_directories((dir / name).parent_path());
            std::ofstream out(dir / name, std::ios::binary);
            stbi_write_png_to_func([](void* to, void* data, int n) { ((std::ofstream*)to)->write((const char*)data, n); }, &out, w, h, 4, px.data(), w * 4);
        };
        for (bool marked : {true, false}) strip(marked ? "fonts/marked.png" : "fonts/even.png", marked, 1), strip(marked ? "scales/2/fonts/marked.png" : "scales/2/fonts/even.png", marked, 2);
        fs::create_directories(dir / "views");
        std::ofstream(dir / "skin.json") << R"({"name": "x", "scales": [1, 2], "fonts": {"marked": {}, "even": {}}})";
        std::ofstream(dir / "views/main.json") << R"({"size": [10, 10], "widgets": []})";
        std::string said, text;
        const auto skin = loadSkinDir(dir.string(), &said);
        fs::remove_all(dir);
        check(skin && skin->fonts.size() == 2 && said.empty(), ("a skin with picture fonts loads: " + said).c_str());
        for (char c = ' '; c <= '~'; ++c) text += c;   // an advance is up to 1/128 px off, so a far longer text may be more than 1 px off
        for (double scale : {1.0, 2.0, 0.37, 0.6, 1.25, 1.37, 1.75, 2.5}) {
            const auto at = skin ? scaledSkin(*skin, scale, &said) : nullptr;
            for (size_t n = 0; at && n < at->fonts.size(); ++n) {
                const bool marked = at->fontNames[n] == "marked";
                const Font& f = at->fonts[n];
                const std::string where = at->fontNames[n] + " at " + std::to_string(scale) + "x: ";
                const int own = scale <= 1 ? 1 : 2;
                double length = 0;
                for (char c : text) length += wide(marked, c) * scale;
                check(std::abs(f.width(text) - length) <= 1, (where + "a text " + std::to_string(f.width(text)) + " px long, not " + std::to_string(length)).c_str());
                check(f.height == std::lround(9 * scale), (where + "the box's height").c_str());
                bool clean = true, whole = true, right = true;
                for (int i = 0; i < 256; ++i)
                    for (int y = f.top; y < f.img.h; ++y)
                        for (int x = 0; x < f.w[i]; ++x) {
                            const uint32_t p = f.img.px[(size_t)(y * f.img.w + f.x[i] + x)];
                            const double covered = std::clamp(wide(marked, i) * scale - x, 0.0, 1.0);   // of this pixel, by the glyph
                            if (p >> 24) clean &= (p >> (i % 2 ? 16 : 8) & 255) == 0 && (p >> (i % 2 ? 8 : 16) & 255) == 255, right &= (int)(p & 255) == (own == 1 ? 255 : 0);
                            whole &= std::abs((p >> 24) / 255.0 - covered) <= 0.13;   // four samples across
                        }
                check(clean, (where + "a neighbour's pixels in a glyph").c_str());
                check(whole, (where + "a glyph that doesn't fill its cell").c_str());
                check(right, (where + "another strip than the nearest larger, else the largest").c_str());
                int marks = 0;
                for (int x = 0; marked && x < f.img.w; ++x) marks += f.img.px[(size_t)x] >> 24 != 0;
                check(!marked || (marks == 256 && f.top == 1), (where + "its marker row").c_str());
                if (scale == own) check(std::all_of(f.adv, f.adv + 256, [](int a) { return a % 64 == 0; }) && f.img.h == 9 * own + marked, (where + "the strip as it is").c_str());
            }
        }
    }
    // A picture at a scale without a file for it: from the nearest larger file, else the largest, each tile by itself, the 1x picture's size
    // times the scale, its bands too. The tiles are red and green by turns, blue tells the file, and a file's size is rounded for itself.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("picture_check_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        constexpr int kTiles = 3, kW = 7, kH = 5;
        const auto save = [&](const std::string& name, double k, bool across) {
            const int tw = (int)std::lround(kW * k), th = (int)std::lround(kH * k), w = across ? tw * kTiles : tw, h = across ? th : th * kTiles;
            std::vector<uint32_t> px((size_t)(w * h));   // R, G, B, A in memory
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) px[(size_t)(y * w + x)] = 0xff000000 | (uint32_t)std::lround(k * 100) << 16 | ((across ? x / tw : y / th) % 2 ? 0xff00 : 0xff);
            const fs::path to = dir / (k == 1 ? "images" : k == 2 ? "scales/2" : "scales/1.5") / (name + ".png");
            fs::create_directories(to.parent_path());
            std::ofstream out(to, std::ios::binary);
            stbi_write_png_to_func([](void* f, void* data, int n) { ((std::ofstream*)f)->write((const char*)data, n); }, &out, w, h, 4, px.data(), w * 4);
        };
        for (double k : {1.0, 1.5, 2.0}) save("down", k, false), save("across", k, true);
        save("alone", 1, false);
        fs::create_directories(dir / "views");
        std::ofstream(dir / "skin.json") << R"({"name": "x", "scales": [1, 1.5, 2], "images": {"down": {"tiles": 3, "slice": [1, 2, 1, 2]}, "across": {"tiles": 3, "axis": "x"}, "alone": {"tiles": 3}}})";
        std::ofstream(dir / "views/main.json") << R"({"size": [10, 10], "widgets": [{"type": "plate", "name": "a", "rect": [0, 0, 7, 5], "fill": {"image": "down"}}, {"type": "plate", "name": "b", "rect": [0, 0, 7, 5], "fill": {"image": "across"}}, {"type": "plate", "name": "c", "rect": [0, 0, 7, 5], "fill": {"image": "alone"}}]})";
        std::string said;
        const auto skin = loadSkinDir(dir.string(), &said);
        fs::remove_all(dir);
        check(skin && skin->images.size() == 3 && said.empty(), ("a skin with pictures loads: " + said).c_str());
        for (double scale : {1.0, 1.5, 2.0, 0.6, 1.25, 1.75, 2.5}) {
            const auto at = skin ? scaledSkin(*skin, scale, &said) : nullptr;
            for (size_t n = 0; at && n < at->images.size(); ++n) {
                const Image& i = at->images[n];
                const std::string where = at->imageNames[n] + " at " + std::to_string(scale) + "x: ";
                const double from = at->imageNames[n] == "alone" || scale <= 1 ? 1 : scale <= 1.5 ? 1.5 : 2;
                const Rect t = i.tile(0);
                check(i.tiles == kTiles && t.w == std::lround(kW * scale) && t.h == std::lround(kH * scale) && i.w == t.w * (i.axisX ? kTiles : 1) && i.h == t.h * (i.axisX ? 1 : kTiles), (where + "the 1x picture's size times the scale").c_str());
                bool whole = true, right = true;
                for (int k = 0; k < i.tiles; ++k) {
                    const Rect r = i.tile(k);
                    for (int y = r.y; y < r.y + r.h; ++y)
                        for (int x = r.x; x < r.x + r.w; ++x) {
                            const uint32_t p = i.px[(size_t)(y * i.w + x)];
                            whole &= p >> 8 == (k % 2 ? 0xff00ffu : 0xffff00u), right &= (int)(p & 255) == std::lround(from * 100);
                        }
                }
                check(whole, (where + "a tile with another's pixels, or a clear one").c_str());
                check(right, (where + "another file than the nearest larger, else the largest").c_str());
                if (at->imageNames[n] == "down") check(i.sliced && i.slice[0] == std::lround(scale) && i.slice[1] == std::lround(2 * scale), (where + "its bands").c_str());
            }
        }
    }
    // Deep inside a part its pixels are drawn in runs. A gradient of nothing across it has them drawn one by one: the same picture.
    files["art/lights.json"] = R"({"l": {"sky": {"low": [0.1, 0.1, 0.1], "high": [0.8, 0.8, 0.8]}, "suns": [{"dir": [0, -1, 2], "power": [2, 2, 2], "angle": 20}, {"dir": [2, 3, 2], "power": [0.4, 0.4, 0.4], "angle": 30}]}})";
    files["art/materials.json"] = R"({"plain": {"colour": [0.4, 0.4, 0.4]}, "pane": {"colour": [0.8, 0.9, 1], "opacity": 0.4, "opacityNoise": 0.04}, "grainy": {"colour": [0.3, 0.5, 0.4], "opacity": 0.7, "noise": 0.05}, "rim": {"colour": [0.5, 0.6, 0.5], "opacity": 0.6}})";
    for (const char* shape : {R"("rect": [6, 5, 60, 40], "radius": 5)", R"("rect": [6.3, 5.2, 60, 40], "sides": [1, 2, 0, 1])", R"("circle": [36, 25, 20])", R"("polygon": [[5, 5], [66, 9], [40, 24], [30, 46]])", R"("path": "M6 5H66V25Q36 25 36 46H6Z", "fit": [6, 5, 60, 41])", R"("rect": [16, 5, 40, 40], "turn": 20, "about": [36, 25])"})
        for (const char* edge : {R"("height": 1.2, "bevel": 0.6, "smooth": true, "edges": ["rim"])", R"("height": -2, "bevel": 2, "edges": ["rim"])", R"("height": -1)", R"("height": 0)"})
            for (const char* material : {"pane", "grainy", "plain"})
                for (const char* fade : {R"({"along": "in", "stops": [[0, 0.7]]})", R"({"along": "in", "stops": [[0, 0.76], [1, 0.9], [3.5, 1]]}, {"along": "in", "facing": 90, "stops": [[0, 0.24], [1.5, 0]]})", R"({"along": "in", "stops": [[0, 0.3], [2, 0.6]]}, {"along": "in", "facing": 180, "stops": [[0, 0.3], [2, 0.2]]})"})
                    for (double scale : {0.6, 1.37, 2.0}) {
                        const auto drawn = [&](const std::string& extra, Image& to) {
                            files["art/run.json"] = std::string(R"({"size": [72, 50], "light": "l", "parts": [{"rect": [-9, -9, 90, 40], "material": "plain"}, {"rect": [20, -9, 9, 90], "height": -1.5, "bevel": 1, "material": "rim"}, {)") + shape + ", " + edge + R"(, "shadow": 0.5, "material": ")" + material + R"(", "opacity": [)" + fade + extra + "]}]}";
                            wrong.clear();
                            return paint::draw(files, "run", scale, to, nullptr, &wrong);
                        };
                        const bool both = drawn("", one) && drawn(R"(, {"along": "x", "stops": [[0, 0]]})", two);
                        check(both && one.px == two.px, (std::string("a run deep inside a part isn't what its pixels are: ") + shape + ", " + edge + ", " + material + ", " + fade + ", " + std::to_string(scale) + "x " + wrong).c_str());
                    }
    // A shadow's sum leaves out the heights that can't change it. It comes out the very same as with all of them: on shapes and
    // bodies of every kind, under suns and under lamps, deep under the body, at its edge and out to where its shadow ends.
    {
        using paint::Shape;
        paint::Light suns, lamps;
        suns.sky = lamps.sky = {{0.1f, 0.1f, 0.1f}, {0.8f, 0.8f, 0.8f}};
        suns.suns = {{{0, -0.4226f, 0.9063f}, {2.85f, 2.85f, 2.85f}, 20}, {{0.4415f, 0.7648f, 0.4694f}, {0.45f, 0.45f, 0.45f}, 30}};
        lamps.areas = {{{0, -40, 60}, {0, 0.5547f, -0.83205f}, 30, 20, {9, 9, 9}, true, {}}, {{35, 30, 14}, {-0.69f, -0.62f, -0.37f}, 12, 12, {4, 4, 4}, true, {0.5f, 0, 0}}};
        std::vector<std::tuple<std::string, Shape, bool>> shapes;   // and whether the short ways are for it
        const auto add = [&](const char* name, Shape::Kind kind, bool regular, const std::function<void(Shape&)>& set) { Shape q; q.kind = kind, q.x = 3.3f, q.y = 4.1f, q.w = 26, q.h = 17, set(q), shapes.emplace_back(name, q, regular); };
        add("a rectangle", Shape::Rect, true, [](Shape&) {});
        add("a round rectangle", Shape::Rect, true, [](Shape& q) { q.radius = {0, 3, 8.5f, 5}; });
        add("a circle", Shape::Circle, true, [](Shape& q) { q.x = 15, q.y = 13, q.w = 9.7f; });
        add("a line", Shape::Line, true, [](Shape& q) { q.points = {{4, 5}, {20, 8}, {11, 19}}, q.width = 4; });
        add("a polygon with a hollow corner", Shape::Polygon, true, [](Shape& q) { q.points = {{3, 4}, {28, 4}, {28, 12}, {13, 12}, {13, 22}, {3, 22}}; });
        add("a round polygon", Shape::Polygon, true, [](Shape& q) { q.points = {{3, 4}, {33, 8}, {18, 18}, {9, 32}}, q.radius[0] = 3; });
        add("a path with a hollow corner", Shape::Path, true, [](Shape& q) { q.path = "M0 0H30V12Q14 12 14 24H0Z"; });
        add("a path with a hole", Shape::Path, true, [](Shape& q) { q.path = "M0 0H30V20H0ZM15 7V13H24V7Z"; });
        add("a rectangle with uneven sides", Shape::Rect, false, [](Shape& q) { q.sides = {1, 2, 1, 0.5f}, q.radius = {0, 3, 3, 3}; });
        add("a rectangle with an open side", Shape::Rect, false, [](Shape& q) { q.sides = {1, 1, 0, 1}; });
        for (const auto& [name, form, regular] : shapes)
            for (float turn : {0.0f, 0.4f}) {
                paint::Place place;
                if (turn != 0) place = {std::cos(turn), std::sin(turn), 6, -5};
                const paint::Outline outline(form, place), whole = outline.irregular();
                check(outline.length() > 0 && outline.regular() == regular, (name + " takes the other way to its shadow").c_str());
                size_t deep = 0, edge = 0, far = 0, all = 0, wrong_ = 0;
                float most = 0;
                for (float high : {0.4f, 1.5f, 9.0f})
                    for (const auto& profile : {paint::Profile({{0, high}}, false), paint::Profile({{0, high / 2}, {0.9f, high}}, false), paint::Profile({{0, 0}, {4, high}}, true), paint::Profile({{0, high}, {2, high * 0.6f}}, false)})
                        for (const paint::Light* light : {&suns, &lamps}) {
                            const float reach = paint::shadowReach(*light, profile, 0), scale = 1.37f, soft = 1.24f / scale;
                            const paint::Box b = outline.box();
                            const int step = high > 5 ? 3 : 1;
                            for (int y = (int)((b.y0 - reach) * scale) - 1; y < (int)((b.y1 + reach) * scale) + 2; y += step)
                                for (int x = (int)((b.x0 - reach) * scale) - 1; x < (int)((b.x1 + reach) * scale) + 2; x += step) {
                                    const float px = ((float)x + 0.5f) / scale, py = ((float)y + 0.5f) / scale, in = outline.in(px, py), ground = (x + y) % 5 ? 0 : -0.7f;
                                    const float a = paint::shadowed(*light, outline, profile, px, py, ground, reach, soft, 0.4f), c = paint::shadowed(*light, whole, profile, px, py, ground, reach, soft, 0.4f);
                                    if (a != c || in != outline.at(px, py).in) ++wrong_, most = std::max(most, std::abs(a - c));
                                    ++all, deep += in > 4, edge += std::abs(in) < soft / 2, far += in < -0.9f * reach && in > -reach;
                                }
                        }
                check(wrong_ == 0, (name + (turn != 0 ? ", turned: " : ": ") + std::to_string(wrong_) + " of " + std::to_string(all) + " points of its shadow come out otherwise the short way, by " + std::to_string(most)).c_str());
                check((form.kind == Shape::Line || deep > 500) && edge > 500 && far > 500, (name + ": too few points to tell").c_str());
            }
    }
    // An embed that fits itself to a page is as high as the picture that fills the page where rounding sets the two one pixel
    // apart: not where the picture has slices, where it is another size, or where there is none.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / ("fit_check_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        const auto put = [&](const std::string& name, const std::string& text) { fs::create_directories((dir / name).parent_path()), std::ofstream(dir / name) << text; };
        const std::vector<std::tuple<std::string, std::string, int>> pages{{"filled", R"("size": [30, 31], "view": [0, 3])", 46}, {"sliced", R"("size": [30, 31], "view": [0, 3], "slice": [1, 1, 1, 1])", 47}, {"other", R"("size": [30, 29], "view": [0, 3])", 47}, {"empty", "", 47}};
        for (const char* name : {"art/lights.json", "art/materials.json"}) put(name, files[name]);
        std::string views;
        for (const auto& [name, art, high] : pages) {
            if (!art.empty()) put("art/" + name + ".json", "{" + art + R"(, "light": "l", "parts": [{"rect": [-2, -2, 40, 40], "material": "plain"}]})");
            put("views/" + name + ".json", R"({"size": [30, 31])" + (art.empty() ? std::string() : R"(, "fill": {"image": ")" + name + "\"}") + R"(, "widgets": []})");
            put("views/main_" + name + ".json", R"({"size": [30, 99], "fit": true, "widgets": [{"type": "embed", "name": "page", "rect": [0, 0, 30, 31], "view": ")" + name + R"(", "fit": true}]})");
        }
        put("skin.json", R"({"name": "x", "root": "main_filled", "scales": [1, 1.5]})");
        std::string said;
        const auto skin = loadSkinDir(dir.string(), &said);
        const auto more = skin ? scaledSkin(*skin, 1.5, &said) : nullptr;
        fs::remove_all(dir);
        check(more && said.empty(), ("a skin with fitted pages loads: " + said).c_str());
        if (more)
            for (const auto& [name, art, high] : pages) {
                State state(more->params);
                Gui gui(more.get(), state, nullptr, "main_" + name);
                check(gui.height() == high && gui.width() == 45, ("a fitted page, " + name + ": " + std::to_string(gui.height()) + " px high, not " + std::to_string(high)).c_str());
            }
    }
    // Threads that share the shadows they work out draw what one alone does. The rows of parts are as far apart as the stretches
    // of rows a thread takes, so that all ask for the same places at once, and each shadow falls on the ground and on the next part.
    {
        paint::Files f{{"art/lights.json", R"({"l": {"sky": {"low": [0.2, 0.2, 0.2], "high": [0.6, 0.6, 0.6]}, "suns": [{"dir": [-0.4, -0.6, 0.8], "power": [2, 2, 2], "angle": 20}]}})"},
                       {"art/materials.json", R"({"grey": {"colour": [0.5, 0.5, 0.5]}})"},
                       {"art/many.json", R"({"size": [320, 400], "light": "l", "parts": [{"rect": [0, 0, 320, 400], "material": "grey"},
                           {"rect": [4, 4, 12, 6], "height": 2, "bevel": 0.5, "material": "grey", "repeat": {"count": [19, 48], "step": [16, 8]}}]})"}};
        paint::Shared alone, several;
        alone.threads = 1;
        Image a, b;
        std::string said;
        check(paint::draw(f, "many", 2, a, &alone, &said) && paint::draw(f, "many", 2, b, &several, &said) && !a.px.empty() && a.px == b.px, ("one thread and four draw the same shadows " + said).c_str());
    }
    // An image laid over the canvas, whole and as a nine-slice one, is what each pixel comes to by itself: every opacity over
    // opaque, partly clear and clear ground, alone and in runs, from any column on.
    {
        const auto over = [](uint32_t d, uint32_t s) {
            const uint32_t sa = s >> 24, da = d >> 24;
            if (sa == 0) return d;
            if (sa == 255) return s;
            uint32_t to = 0;
            if (da == 255) {
                for (int k = 0; k < 24; k += 8) to |= ((s >> k & 255) * sa + (d >> k & 255) * (255 - sa)) >> 8 << k;
                return to | 0xff000000u;
            }
            const uint32_t dw = da * (255 - sa) / 255, oa = sa + dw;
            for (int k = 0; k < 24; k += 8) to |= ((s >> k & 255) * sa + (d >> k & 255) * dw + oa / 2) / oa << k;
            return to | oa << 24;
        };
        uint32_t seed = 1;
        const auto random = [&] { return seed = seed * 1664525u + 1013904223u, (seed >> 8 & 0xffff) << 16 ^ seed >> 12; };
        Image art;
        art.w = 67, art.h = 256, art.px.resize(67 * 256);
        for (int y = 0; y < art.h; ++y)
            for (int x = 0; x < art.w; ++x) art.px[(size_t)(y * art.w + x)] = (random() & 0xffffff) | (uint32_t)(x < 20 ? y : x < 37 ? 255 : x < 54 ? 0 : random() & 255) << 24;
        int wrong = 0;
        for (const uint32_t ground : {255u, 0u, 1u})   // 1: any opacity
            for (const bool sliced : {false, true})
                for (int left = 0; left < 17; ++left) {
                    std::vector<uint32_t> was(120 * 260);
                    for (uint32_t& p : was) p = (random() & 0xffffff) | (ground == 1 ? random() & 255 : ground) << 24;
                    std::vector<uint32_t> to = was;
                    Canvas c{to.data(), 120, 260, {left / 2, 1, 110, 258}};
                    art.sliced = sliced, art.slice[0] = 3, art.slice[1] = 5, art.slice[2] = 4, art.slice[3] = 6;
                    const Rect at = sliced ? Rect{left, 0, 100, 260} : Rect{left, 2, 67, 256};
                    drawImage(c, art, 0, at);
                    for (int y = 0; y < 260; ++y)
                        for (int x = 0; x < 120; ++x) {
                            const int u = x - at.x, v = y - at.y;
                            uint32_t want = was[(size_t)(y * 120 + x)];
                            if (u >= 0 && v >= 0 && u < at.w && v < at.h && x >= left / 2 && x < left / 2 + 110 && y >= 1 && y < 259) {
                                const int sx = !sliced ? u : u < 6 ? u : u >= 95 ? u - 95 + 62 : 6 + (u - 6) % 56, sy = !sliced ? v : v < 3 ? v : v >= 256 ? v - 256 + 252 : 3 + (v - 3) % 249;
                                want = over(want, art.px[(size_t)(sy * art.w + sx)]);
                            }
                            wrong += to[(size_t)(y * 120 + x)] != want;
                        }
                }
        check(wrong == 0, ("an image over the canvas: " + std::to_string(wrong) + " pixels come out otherwise than by themselves").c_str());
    }
    // A shadow whose strength is gradients: the shadow of strength 1 times their value, worked out by hand at every pixel. Without a material only the shadow shows, as the picture's alpha.
    {
        paint::Files f{{"art/lights.json", R"({"sun": {"suns": [{"dir": [0.3, -0.5, 1], "power": [3, 3, 3], "angle": 30}]}, "lamp": {"areas": [{"at": [0.5, -1, 2], "dir": [-0.2, 0.4, -1], "w": 1, "h": 1, "power": [20, 20, 20]}]}})"}};
        auto drawn = [&](const std::string& light, const std::string& part, double scale) {
            Image to;
            std::string said;
            f["art/one.json"] = R"({"size": [40, 40], "light": ")" + light + R"(", "parts": [{)" + part + "}]}";
            check(paint::draw(f, "one", scale, to, nullptr, &said), said.c_str());
            return to;
        };
        const std::string puck = R"("circle": [20, 20, 8], "height": 4, "shadow": )";
        for (const char* light : {"sun", "lamp"})
            for (double scale : {0.75, 1.0, 2.0}) {
                const Image whole = drawn(light, puck + "1", scale);
                check(whole.px == drawn(light, puck + R"({"along": "in", "stops": [[0, 1]]})", scale).px, "a shadow with a gradient of 1 isn't the shadow of strength 1");
                struct Case { const char* by; float (*value)(float dx, float dy); };
                for (const Case& c : {Case{R"({"along": "in", "stops": [[-5, 0], [-1, 1]]})", [](float dx, float dy) { return (13 - std::hypot(dx, dy)) / 4; }},
                                      Case{R"({"along": "y", "stops": [[10, 0], [30, 1]]})", [](float, float dy) { return (dy + 10) / 20; }},
                                      Case{R"([{"along": "in", "stops": [[0, 0.2]]}, {"along": "in", "facing": 90, "stops": [[-8, 0], [-2, 0.8]]}])",
                                           [](float dx, float dy) { const float r = std::hypot(dx, dy); return 0.2f + std::max(0.0f, dx / r) * 0.8f * std::clamp((16 - r) / 6, 0.0f, 1.0f); }}}) {
                    const Image got = drawn(light, puck + c.by, scale);
                    int off = 0, most = 0;
                    for (int y = 0; y < got.h; ++y)
                        for (int x = 0; x < got.w; ++x) {
                            const size_t i = (size_t)(y * got.w + x);
                            const float want = (float)(whole.px[i] >> 24) * std::clamp(c.value(((float)x + 0.5f) / (float)scale - 20, ((float)y + 0.5f) / (float)scale - 20), 0.0f, 1.0f);
                            off += std::fabs((float)(got.px[i] >> 24) - want) > 1.1f, most = std::max(most, (int)(got.px[i] >> 24));
                        }
                    check(off == 0 && most > 20, (std::string("a shadow times ") + c.by + " under a " + light + " at " + std::to_string(scale) + "x: " + std::to_string(off) + " pixels off, " + std::to_string(most) + " at most").c_str());
                }
            }
        // By name, from a shared part's own values and set by the element.
        f["art/parts/puck.json"] = R"({"values": {"fade": [[-5, 0], [-1, 1]]}, "parts": [{)" + puck + R"({"along": "in", "stops": "$fade"}}]})";
        const std::string in = puck + R"({"along": "in", "stops": )";
        check(drawn("sun", R"("use": "puck")", 1).px == drawn("sun", in + "[[-5, 0], [-1, 1]]}", 1).px, "a shadow's gradient by name isn't the one it names");
        check(drawn("sun", R"("use": "puck", "set": {"fade": [[-3, 0], [0, 0.5]]})", 1).px == drawn("sun", in + "[[-3, 0], [0, 0.5]]}", 1).px, "a shadow's gradient that is set by name isn't the one it is set to");
    }
    // A round body and a cut on a slope under one sun, matt, against the sum by hand: a face shows the sun by the cosine between them.
    {
        paint::Files f{{"art/lights.json", R"({"side": {"filter": 1, "bounce": 0, "suns": [{"dir": [-1, 0, 1], "power": [3, 3, 3]}]}, "above": {"filter": 1, "suns": [{"dir": [0, 0, 1], "power": [2, 2, 2]}]}})"},
                       {"art/materials.json", R"({"matt": {"colour": [0.5, 0.5, 0.5], "roughness": 1}})"}};
        auto drawn = [&](const std::string& size, const std::string& light, const std::string& parts, double scale) {
            Image to;
            std::string said;
            f["art/one.json"] = R"({"size": )" + size + R"(, "light": ")" + light + R"(", "parts": [{"rect": [-9, -9, 120, 60], "material": "matt"})" + parts + "]}";
            check(paint::draw(f, "one", scale, to, nullptr, &said), said.c_str());
            return to;
        };
        auto light = [](const Image& m, float x, double scale) { return paint::linear((float)(m.px[(size_t)(m.h / 2 * m.w) + (size_t)(x * scale)] >> 8 & 255) / 255); };
        const float level = light(drawn("[96, 8]", "side", "", 1), 48, 1);
        const Image drum = drawn("[96, 8]", "side", R"(, {"rect": [0, -9, 96, 30], "sides": [0, 1, 0, 1], "edge": [[0, -48], [48, 0]], "smooth": true, "material": "matt"})", 1);
        for (float x : {10.5f, 20.5f, 34.5f, 48.5f, 62.5f, 76.5f}) {
            const float across = (x - 48) / 48, want = std::max(0.0f, std::sqrt(1 - across * across) - across), got = light(drum, x, 1) / level;
            check(std::fabs(got - want) < 0.02f, ("a cylinder at " + std::to_string(x) + " shows " + std::to_string(got) + " of a level face's light, not " + std::to_string(want)).c_str());
        }
        // Its floor starts 3 px under a rim that rises as it does, so the sun, 45 degrees up, comes down to it at 3 / 1.3 px, read between points 1.5 px apart. It rises out of the sheet at 30.
        const Image cut = drawn("[40, 12]", "side", R"(, {"rect": [0, -9, 40, 30], "sides": [0, 1, 0, 1], "edge": [[0, 0], [0, -3]], "tilt": [0.3, 0], "material": "matt"})", 4);
        for (const auto& [x, want] : {std::pair<float, float>{1.4f, 0}, {3.9f, 1.2452f}, {15, 1.2452f}, {29, 1.2452f}, {31, 1}, {38, 1}})
            check(std::fabs(light(cut, x, 4) / level - want) < 0.02f, ("a cut on a slope at " + std::to_string(x) + " shows " + std::to_string(light(cut, x, 4) / level) + ", not " + std::to_string(want)).c_str());
        // One that falls away from the sun keeps its shadow for longer: 3 / 0.5 px.
        const Image falls = drawn("[40, 12]", "side", R"(, {"rect": [0, -9, 40, 30], "sides": [0, 1, 0, 1], "edge": [[0, -10], [0, -13]], "tilt": [-0.5, 0], "material": "matt"})", 4);
        for (const auto& [x, want] : {std::pair<float, float>{2, 0}, {4.4f, 0}, {8, 0.4472f}, {20, 0.4472f}})
            check(std::fabs(light(falls, x, 4) / level - want) < 0.02f, ("a cut that falls at " + std::to_string(x) + " shows " + std::to_string(light(falls, x, 4) / level) + ", not " + std::to_string(want)).c_str());
        // One that rises down the page comes out of the sheet at 30 px down, though every row of it is as far from its walls.
        const Image rises = drawn("[12, 40]", "above", R"(, {"rect": [-9, -30, 32, 100], "edge": [[0, 0], [0, -3]], "tilt": [0, 0.3], "material": "matt"})", 2);
        auto row = [&](float y) { return paint::linear((float)(rises.px[(size_t)(y * 2) * (size_t)rises.w + 12] >> 8 & 255) / 255); };
        for (const auto& [y, want] : {std::pair<float, float>{10, 0.9578f}, {27, 0.9578f}, {33, 1}, {38, 1}})
            check(std::fabs(row(y) / row(39) - want) < 0.015f, ("a cut that rises down the page at " + std::to_string(y) + " shows " + std::to_string(row(y) / row(39)) + ", not " + std::to_string(want)).c_str());
        // One wall of this cut is 2 px wide and the other, which rises by 6 px on 18, far wider. The near rim's shadow ends 5 px in, past the middle as the wide wall counts.
        const Image lean = drawn("[40, 12]", "side", R"(, {"rect": [10, -9, 20, 30], "sides": [0, 18, 0, 2], "edge": [[0, 0], [1, -6]], "material": "matt"})", 4);
        for (const auto& [x, want] : {std::pair<float, float>{13.5f, 0}, {17, 1.2649f}, {25, 1.2649f}})
            check(std::fabs(light(lean, x, 4) / level - want) < 0.03f, ("a cut with a wide wall at " + std::to_string(x) + " shows " + std::to_string(light(lean, x, 4) / level) + ", not " + std::to_string(want)).c_str());
        // Two metal walls at right angles send what comes from above back up, so polished ones both show the sky's middle twice mirrored:
        // half of level ground. Rough ones also let sky in past the rim. Worked out without the engine, from 200,000 paths to each
        // place with every wall they meet, over level ground's.
        const auto had = f;
        f["art/lights.json"] = R"({"side": {"filter": 1, "bounce": 1, "sky": {"low": [0, 0, 0], "high": [2, 2, 2]}}})";
        for (const auto& [rough, want] : {std::pair<const char*, std::array<float, 4>>{"0.15", {0.502f, 0.503f, 0.504f, 0.508f}}, {"0.42", {0.496f, 0.508f, 0.584f, 0.669f}}}) {
            f["art/materials.json"] = std::string(R"({"matt": {"colour": [0.5, 0.5, 0.5], "metallic": 1, "roughness": )") + rough + "}}";
            const Image vee = drawn("[8, 40]", "side", R"(, {"rect": [-9, 10, 60, 20], "sides": [1, 0, 1, 0], "edge": [[0, 0], [10, -10]], "mirrors": true, "material": "matt"})", 2);
            auto down = [&, &vee = vee](float y) { return paint::linear((float)(vee.px[(size_t)(y * 2) * (size_t)vee.w + 8] >> 8 & 255) / 255); };
            const float at[4] = {15, 17, 23, 25};
            for (size_t i = 0; i < 4; ++i) check(std::fabs(down(at[i]) / down(4) - want[i]) < 0.04f, (std::string("a mirroring cut of roughness ") + rough + " at " + std::to_string(at[i]) + " shows " + std::to_string(down(at[i]) / down(4)) + " of level ground, not " + std::to_string(want[i])).c_str());
        }
        f = had;
        // A tilt turns with its part.
        const std::string well = R"(, {"rect": [10, 10, 20, 20], "edge": [[0, -1], [3, -6]], "material": "matt", "tilt": )";
        const Image a = drawn("[40, 40]", "above", well + R"([0.2, 0], "turn": 90, "about": [20, 20]})", 2), b = drawn("[40, 40]", "above", well + "[0, 0.2]}", 2), c = drawn("[40, 40]", "above", well + "[0, 0]}", 2);
        int off = 0;
        for (size_t i = 0; i < a.px.size(); ++i) off += std::abs((int)(a.px[i] & 255) - (int)(b.px[i] & 255)) > 1;
        check(off <= 4 && a.px != c.px, ("a tilt turns with its part: " + std::to_string(off) + " pixels off").c_str());   // where two walls meet, rounding says which is nearer
    }
    // A tile is the same drawn alone, in any order and by several threads at once: a cut that turns under a lamp, a part of one
    // body in several places, one that only some tiles show, one that slides and changes its colours, two tiles alike.
    {
        paint::Files own;
        own["art/lights.json"] = R"({"l": {"sky": {"low": [0.3, 0.3, 0.3], "high": [0.5, 0.5, 0.5]}, "areas": [{"at": [-1, -2, 3], "dir": [0.3, 0.6, -1], "w": 1, "h": 0.6, "power": [30, 30, 30], "reflected": true}]},
                                    "s": {"sky": {"low": [0.3, 0.3, 0.3], "high": [0.5, 0.5, 0.5]}, "suns": [{"dir": [0.4, -1, 1], "power": [2, 2, 2], "angle": 10}]}})";
        own["art/materials.json"] = R"({"body": {"colour": [0.3, 0.3, 0.35], "metallic": 0.4, "roughness": 0.35, "noise": 0.03}, "mark": {"colour": [0.7, 0.6, 0.5], "roughness": 0.4}, "low": {"colour": [0.1, 0.2, 0.3], "glow": true}, "high": {"colour": [0.8, 0.7, 0.5], "glow": true}})";
        const auto dial = [&](const std::string& light, const std::string& tiles) {
            own["art/" + light + ".json"] = R"({"size": [40, 40], "light": ")" + light + R"(", "values": {"turn": -135, "slide": 4, "shade": 0.2, "lit": 0, "hot": false, "face": "body"}, )" + tiles + R"(, "parts": [
                {"rect": [-2, -2, 44, 44], "material": "body"}, {"circle": [20, 20, 15], "edge": [[0, 1], [3, 5]], "material": "$face"},
                {"rect": [19, 6, 2, 7], "radius": 1, "edge": [[0, 5], [1, 3.5]], "material": "mark", "turn": "$turn", "about": [20, 20]},
                {"rect": [19, 1, 2, 3], "edge": [[0, 0], [1, 1]], "material": "mark", "repeat": {"count": 8, "turn": 30, "about": [20, 20]}, "only": ["$lit", "$lit"]},
                {"circle": [36, 36, 2], "height": 1, "material": "high", "show": "$hot"},
                {"rect": ["$slide", 36, 10, 3], "material": "low", "blend": {"material": "high", "by": {"along": "x", "stops": [[4, "$shade"], [30, 0.9]]}}}]})";
        };
        dial("l", R"("frames": {"count": 24, "set": {"turn": [-135, 135], "slide": [4, 20, 6], "shade": [0.2, 0.7], "lit": [0, 0, 7]}})"), dial("s", R"("states": [{}, {}, {"turn": 40, "hot": true, "lit": 3}, {"face": "mark"}, {"turn": 40, "lit": 3, "hot": true}])");
        for (const char* name : {"l", "s"})
            for (double scale : {0.5, 1.0, 1.5}) {
                wrong.clear();
                check(paint::draw(own, name, scale, one, nullptr, &wrong), wrong.c_str());
                if (!wrong.empty()) break;
                const int n = one.tiles;
                const size_t size = one.px.size() / (size_t)n;
                const auto off = [&](const Image& img, int t) { return !std::equal(one.px.begin() + (ptrdiff_t)(size * (size_t)t), one.px.begin() + (ptrdiff_t)(size * (size_t)(t + 1)), img.px.begin() + (ptrdiff_t)(size * (size_t)t)); };
                const std::string at = std::string(", ") + name + " at " + std::to_string(scale) + "x";
                int alone = 0, mixed = 0, together = 0, more = 0;
                for (int t = 0; t < n; ++t) {
                    paint::Shared some;
                    Image img;
                    const auto strip = paint::read(own, name, scale, img, some);
                    strip->draw(t, img, wrong), alone += off(img, t);
                    for (size_t i = 0; i < img.px.size(); ++i) more += (int)(i / size) != t && img.px[i];
                }
                for (int by : {5, 7, 11, n - 1}) {   // prime to both counts, or backwards
                    paint::Shared some;
                    Image img;
                    const auto strip = paint::read(own, name, scale, img, some);
                    for (int t = 0; t < n; ++t) strip->draw((t * by + n - 1) % n, img, wrong);
                    for (int t = 0; t < n && by % n; ++t) mixed += off(img, t);
                }
                paint::Shared some;
                Image img;
                const auto strip = paint::read(own, name, scale, img, some);
                img.late = std::make_shared<Image::Late>(n);
                img.late->draw = [&](Image& i, int t) { strip->draw(t, i, wrong); };
                std::vector<std::thread> all;
                std::array<int, 4> bads{};
                for (int k = 0; k < 4; ++k) all.emplace_back([&, k] { for (int t = 0; t < n; ++t) { const int own = (t * (2 * k + 1) + 5 * k) % n; img.ready(own), bads[(size_t)k] += off(img, own); } });
                for (auto& t : all) t.join();
                for (int k : bads) together += k;
                img.ready();
                for (int t = 0; t < n; ++t) together += off(img, t);
                check(!alone && !mixed && !together, ("a tile is the same whichever were drawn before: " + std::to_string(alone) + " differ alone, " + std::to_string(mixed) + " in another order, " + std::to_string(together) + " by four threads" + at).c_str());
                check(!more, ("one tile asked for, one tile drawn" + at).c_str());
                check(!img.late->draw, ("what the tiles needed goes with the last of them" + at).c_str());
            }
        // Only a later state is wrong: whoever reads them all is told. Drawn all the same, that state shows as the first.
        dial("s", R"("states": [{}, {"face": "gold"}, {"turn": 40}])");
        wrong.clear();
        check(!paint::draw(own, "s", 1, one, nullptr, &wrong) && wrong.find("no material called \"gold\"") != std::string::npos, ("a mistake in a later state is found where all are drawn: " + wrong).c_str());
        paint::Shared some;
        Image img;
        std::string said, right;
        const auto strip = paint::read(own, "s", 1, img, some, &said);
        check(strip && said.empty(), "and not where only the first is read");
        if (strip) {
            check(strip->draw(2, img, right) && !strip->draw(1, img, said) && strip->draw(0, img, right) && right.empty() && said == wrong, "the state that is wrong says so when it is drawn, the others are drawn");
            check(std::equal(img.px.begin(), img.px.begin() + 1600, img.px.begin() + 1600) && !std::equal(img.px.begin(), img.px.begin() + 1600, img.px.begin() + 3200), "and it shows as the first");
        }
    }
    // Noise in the opacity: as strong as it says, on every pixel but the soft ones, the colour even, and apart from the colour's own noise.
    files["art/glass.json"] = R"({"size": [60, 60], "light": "l", "values": {"pane": "even"}, "states": [{}, {"pane": "grainy"}, {"pane": "coloured"}, {"pane": "full"}],
        "materials": {"even": {"colour": [0.5, 0.5, 0.5], "opacity": 0.5}, "grainy": {"like": "even", "opacityNoise": 0.05}, "coloured": {"like": "even", "noise": 0.05}, "full": {"like": "grainy", "opacity": 1}},
        "parts": [{"rect": [5, 5, 50, 50], "radius": 8, "height": 2, "bevel": 1, "material": "$pane", "shadow": 0}]})";
    for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
        const std::string at = " at " + std::to_string(scale) + "x";
        wrong.clear();
        if (!paint::draw(files, "glass", scale, one, nullptr, &wrong)) { check(false, wrong.c_str()); break; }
        const size_t n = (size_t)one.w * (size_t)(one.h / one.tiles);
        double sum = 0, squares = 0, both = 0, tints = 0, count = 0, clear = 0;
        bool soft = true, even = true;
        for (size_t i = 0; i < n; ++i) {
            const uint32_t a = one.px[i], b = one.px[n + i], c = one.px[2 * n + i];
            const double x = ((double)(i % (size_t)one.w) + 0.5) / scale, y = ((double)(i / (size_t)one.w) + 0.5) / scale, in = std::min({x - 5, y - 5, 55 - x, 55 - y});
            if (in < 0) soft = soft && a == b;
            if (in < 10) continue;
            const double d = (double)(b >> 24) - (double)(a >> 24), t = (double)(c >> 8 & 255) - (double)(a >> 8 & 255);
            even = even && std::abs((int)(a >> 8 & 255) - (int)(b >> 8 & 255)) <= 1;
            sum += d, squares += d * d, both += d * t, tints += t * t, ++count, clear += one.px[3 * n + i] >> 24 < 255;
        }
        const double strays = std::sqrt(squares / count), alike = both / std::sqrt(squares * tints);
        check(strays > 5 && strays < 8 && std::fabs(sum / count) < 1.5, ("noise of 0.05 in an opacity of 0.5 strays by " + std::to_string(strays) + at).c_str());
        check(soft && even, ("only the opacity inside the outline has noise" + at).c_str());
        check(std::fabs(alike) < 0.25, ("the noise of the opacity and of the colour go together by " + std::to_string(alike) + at).c_str());
        check(clear > count / 4, ("what is under a part with noise in its opacity isn't left out" + at).c_str());
    }
    // A part that fills its tile throws the shadow it throws in a larger one: in the corners its round outline leaves free, and under it.
    for (const char* look : {"\"opacity\": 1", "\"opacity\": 0.4"}) {
        const std::string tail = R"("light": "l", "parts": [{"rect": [0, 0, 24, 24], "radius": 8, "height": 3, "bevel": 1, "material": "plain", )" + std::string(look) + "}]}";
        files["art/full.json"] = R"({"size": [24, 24], )" + tail, files["art/wide.json"] = R"({"size": [48, 48], "view": [-12, -12], )" + tail;
        for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
            wrong.clear();
            check(paint::draw(files, "full", scale, one, nullptr, &wrong) && paint::draw(files, "wide", scale, two, nullptr, &wrong), wrong.c_str());
            const int off = (int)(12 * scale);
            int most = 0;
            for (int y = 0; y < one.h; ++y)
                for (int x = 0; x < one.w; ++x)
                    for (int shift : {0, 8, 16, 24}) most = std::max(most, std::abs((int)(one.px[(size_t)(y * one.w + x)] >> shift & 255) - (int)(two.px[(size_t)((y + off) * two.w + x + off)] >> shift & 255)));
            check(most <= 1, ("the shadow of a part that fills its tile is " + std::to_string(most) + " levels off, " + look + ", " + std::to_string(scale) + "x").c_str());
        }
    }
    // Creases: a pixel where two slopes meet shows the mean of both, as in the same drawing made 8 times as large and brought down
    // by the pixel filter in linear light. It has no holes, and comes out the same by any number of threads and alone or in a strip.
    // Only the creases lie in the picture, not the walls' ends.
    const std::string cut = R"(, "edge": [[0, 0], [80, -50]], "material": "plain")";
    for (const auto& [what, parts] : std::vector<std::pair<std::string, std::string>>{
             {"two cuts that cross", R"({"rect": [-300, -5.7, 700, 700])" + cut + R"(}, {"rect": [2.2, -300, 700, 700], "turn": 20, "about": [30, 30])" + cut + "}"},
             {"a cut's square corner", R"({"rect": [-3.7, -2.4, 700, 700])" + cut + "}"},
             {"a square corner, turned", R"({"rect": [8.4, 2.6, 700, 700], "turn": 25, "about": [30, 30])" + cut + "}"},
             {"a cut over a corner, one wall the same", R"({"rect": [-3.7, -2.4, 700, 700])" + cut + R"(}, {"rect": [-3.7, -300, 700, 700])" + cut + "}"},
             {"a cut over a turned corner, one wall the same", R"({"rect": [-12, -12, 700, 700], "turn": 25, "about": [30, 30])" + cut + R"(}, {"rect": [-12, -300, 700, 1300], "turn": 25, "about": [30, 30])" + cut + "}"}}) {
        files["art/crease.json"] = R"({"size": [60, 60], "light": "l", "parts": [{"rect": [-9, -9, 78, 78], "material": "plain"}, )" + parts + "]}";
        files["art/creases.json"] = R"({"size": [60, 60], "light": "l", "values": {"n": -1}, "states": [{}, {"n": 0}], "parts": [{"rect": [-9, -9, 78, 78], "material": "plain"}, {"circle": [30, 30, 25], "edge": [[0, 0], [9, -6]], "only": ["$n", "$n"]}, )" + parts + "]}";
        for (double scale : {0.5, 0.75, 1.0, 1.5, 2.0}) {
            const std::string at = what + " at " + std::to_string(scale) + "x: ";
            constexpr int kTimes = 8;
            Image large, again;
            paint::Shared alone, many;
            alone.threads = 1, many.threads = 4;
            wrong.clear();
            if (!paint::draw(files, "crease", scale, one, nullptr, &wrong) || !paint::draw(files, "crease", scale * kTimes, large, &alone, &wrong) || !paint::draw(files, "crease", scale * kTimes, again, &many, &wrong)) { check(false, wrong.c_str()); break; }
            check(large.px == again.px, (at + "another picture by four threads").c_str());
            check(paint::draw(files, "creases", scale, two, nullptr, &wrong) && std::equal(one.px.begin(), one.px.end(), two.px.begin()), (at + "another picture in a strip").c_str());
            check(std::all_of(one.px.begin(), one.px.end(), [](uint32_t p) { return p >> 24 == 255; }), (at + "a hole").c_str());
            const float soft = 1.24f * 1.5f;   // the filter's width in pixels, as edge() has it
            int most = 0, wx = 0, wy = 0;
            double sum = 0, count = 0;
            for (int y = 2; y < one.h - 2; ++y)
                for (int x = 2; x < one.w - 2; ++x) {
                    float light = 0, all = 0;
                    for (int v = -kTimes / 2 - 4; v < kTimes * 3 / 2 - 4 + kTimes / 2; ++v)
                        for (int u = -kTimes / 2 - 4; u < kTimes * 3 / 2 - 4 + kTimes / 2; ++u) {
                            const float a = ((float)u + 0.5f) / kTimes - 0.5f, b = ((float)v + 0.5f) / kTimes - 0.5f, k = std::max(0.25f - a * a / (soft * soft), 0.0f) * std::max(0.25f - b * b / (soft * soft), 0.0f);
                            light += k * paint::linearTable()[large.px[(size_t)((y * kTimes + v) * large.w + x * kTimes + u)] >> 8 & 255], all += k;
                        }
                    const int want = (int)(paint::encode({light / all, light / all, light / all}, paint::srgbTable()) & 255), d = std::abs((int)(one.px[(size_t)(y * one.w + x)] >> 8 & 255) - want);
                    if (d > most) most = d, wx = x, wy = y;
                    sum += d * d, ++count;
                }
            if (most > 2) std::printf("%s%d levels off, rms %.2f, at %d, %d\n", at.c_str(), most, std::sqrt(sum / count), wx, wy);
            check(most <= 2, (at + "a crease is not the mean of its two slopes").c_str());
        }
    }
    // Where a shape has many edges only a few are tried for a point. The answer is the one that all of them give, to the last bit: inside, in a hole, on an
    // edge, on a corner, far out, and with several threads the first to ask.
    {
        std::string comb = "M0 0H40V20H0Z", flower = "M20 2";   // a sheet with holes, some of them touching; curves that cross themselves
        for (int i = 0; i < 9; ++i) comb += "M" + std::to_string(1 + 4 * i) + " 3V17H" + std::to_string(4 + 4 * i + i % 2) + "V3Z";
        for (int i = 1; i <= 7; ++i) flower += " Q" + std::to_string(20 + 25 * std::sin(i * 2.4)) + " " + std::to_string(20 - 25 * std::cos(i * 2.4)) + " " + std::to_string(20 + 18 * std::sin(i * 2.7)) + " " + std::to_string(20 - 18 * std::cos(i * 2.7));
        std::vector<std::pair<const char*, paint::Shape>> shapes(4);
        shapes[0].first = "a path with holes", shapes[1].first = "a path of curves", shapes[2].first = "a line", shapes[3].first = "a rounded polygon";
        for (size_t i : {0u, 1u}) shapes[i].second.kind = paint::Shape::Path, shapes[i].second.w = 30, shapes[i].second.h = 24, shapes[i].second.path = i ? flower + "Z" : comb;
        shapes[2].second.kind = paint::Shape::Line, shapes[2].second.width = 1.5f, shapes[3].second.kind = paint::Shape::Polygon, shapes[3].second.radius = {3, 3, 3, 3};
        for (int i = 0; i < 30; ++i) shapes[2].second.points.push_back({(float)i, 10 + 8 * std::sin((float)i)});
        shapes[3].second.points = {{0, 0}, {30, 2}, {22, 11}, {29, 24}, {3, 20}};
        for (const auto& [what, shape] : shapes)
            for (const paint::Place& place : {paint::Place{}, paint::Place{0.8f, 0.6f, 5.3f, -2.1f}}) {
                const paint::Outline few(shape, place), all = few.tried();
                const paint::Box b = few.box();
                std::vector<std::array<float, 2>> points;
                for (const auto& q : few.nodes(5, 0.7f)) points.push_back({q.x, q.y});   // on the outline, its corners too
                const paint::Noise noise{7};
                for (int i = 0; i < 40000; ++i) {
                    const float far = i % 8 ? 0.4f : 20, u = (float)noise.bits(i, 0) / 4294967296.0f, v = (float)noise.bits(i, 1) / 4294967296.0f, w = b.x1 - b.x0, h = b.y1 - b.y0;
                    points.push_back({b.x0 - far * w + (1 + 2 * far) * w * u, b.y0 - far * h + (1 + 2 * far) * h * v});
                    if (i < 2000) points.push_back({b.x0 + w * std::floor(u * 32) / 32, b.y0 + h * std::floor(v * 32) / 32});
                }
                std::array<int, 4> off{};
                std::vector<std::thread> ask;
                for (size_t k = 0; k < off.size(); ++k)
                    ask.emplace_back([&, k] {
                        for (const auto& q : points) {
                            const paint::Spot s = few.at(q[0], q[1]), t = all.at(q[0], q[1]);
                            off[k] += s.in != t.in || s.facing != t.facing || s.along != t.along || few.in(q[0], q[1]) != all.in(q[0], q[1]);
                        }
                    });
                for (auto& t : ask) t.join();
                check(!off[0] && !off[1] && !off[2] && !off[3], (std::string(what) + ": " + std::to_string(off[0]) + " of " + std::to_string(points.size()) + " points lie elsewhere when only the near edges are tried").c_str());
            }
    }
    // A recoloured tile has one colour, its soft edge and its shadow too, and the opacity it has without; the other tiles stay as they are, in any order.
    const auto sign = [&](const std::string& head, const std::string& colour) {
        files["art/sign.json"] = "{" + head + R"("size": [20, 20], "light": "l", "values": {"ink": "none", "high": 2}, "states": [{}, {"ink": ")" + colour + R"("}, {"high": 4}, {"high": 4, "ink": ")" + colour + R"("}],
            "parts": [{"circle": [9, 9, 4.3], "height": "$high", "material": "plain"}]})";
        wrong.clear();
        return paint::draw(files, "sign", 1.5, two, nullptr, &wrong);
    };
    check(sign("", "none"), wrong.c_str());
    one = two;
    check(sign(R"("recolour": "$ink", )", "#e8eef0"), wrong.c_str());
    const size_t each = std::max(one.px.size() / 4, (size_t)1);
    int soft = 0, dim = 0;
    bool plain = true, coloured = true;
    for (size_t i = 0; i < one.px.size(); ++i) {
        const bool on = i / each % 2;
        if (on) coloured = coloured && two.px[i] == ((one.px[i] & 0xff000000u) | 0xe8eef0u);
        else plain = plain && two.px[i] == one.px[i];
        const uint32_t a = one.px[i] >> 24;
        soft += a > 0 && a < 255, dim += a > 0 && a < 255 && (one.px[i] & 0xffffffu) == 0;
    }
    check(soft > 40 && dim > 20, "the sign has a soft edge and a shadow");
    check(coloured, "a recoloured tile has one colour and keeps its opacity");
    check(plain, "the tiles beside a recoloured one keep their colours");
    std::array<int, 4> order{0, 1, 2, 3};
    do {
        paint::Shared some;
        Image img;
        const auto strip = paint::read(files, "sign", 1.5, img, some);
        if (!strip) break;
        for (int t : order) strip->draw(t, img, wrong);
        check(img.px == two.px, "recoloured tiles come out the same in any order");
    } while (std::next_permutation(order.begin(), order.end()));
    check(!sign(R"("recolour": "$ink", )", "red") && wrong == R"(art/sign.json: recolour: no such colour: "red")", wrong.c_str());
    check(!sign(R"("recolour": "$paint", )", "none") && wrong == "art/sign.json: recolour: no value called paint", wrong.c_str());
    {   // Between two states a control shows both, mixed; at the ends the one alone, whatever the other is.
        std::vector<uint32_t> px(4, 0xff102030);
        Canvas c{px.data(), 2, 2, {0, 0, 2, 2}};
        const auto draw = [](Canvas& to, int tile) { fillRect(to, {0, 0, 1, 2}, tile ? 0xffc08040 : 0xff408000); };
        const auto shows = [&](double at) { std::fill(px.begin(), px.end(), 0xff102030); drawBetween(c, {0, 0, 1, 2}, at, draw); return px[0]; };
        check(shows(0) == 0xff408000 && shows(1) == 0xffc08040, "a state alone is drawn as it is");
        check(shows(0.5) == 0xff808020 && px[1] == 0xff102030 && px[2] == px[0], "halfway both are mixed, and nothing beside them changes");
        Image img;
        img.tiles = 2, img.fade[0] = 40, img.fade[1] = 80;
        const auto rest = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
        Fade f;
        check(!f.step(img, false, false) && !f.moving(), "a state that stays doesn't move");
        check(f.step(img, true, false) && f.at > 0.3 && f.at < 1, "the first look already shows it moving");
        double was = f.at;
        for (const auto t = std::chrono::steady_clock::now(); std::chrono::steady_clock::now() == t;) {}   // two looks within one tick of the clock show no movement
        check(f.step(img, false, false) && f.at < was && f.at > 0, "let go on the way it turns round from there");
        rest(90), f.step(img, false, false);
        check(f.at == 0 && !f.moving(), "and comes back to rest");
        f.step(img, false, true), rest(50), f.step(img, false, false);
        check(f.at == 1, "what was over before the first look still goes to the end");
        rest(20), f.step(img, false, false);
        check(f.at == 1 && f.whole, "and stays there until that has been painted");
        f.painted = true, f.step(img, false, false);
        check(f.at < 1 && f.at > 0, "and then back");
        was = f.at, f.step(img, true, true);
        check(f.at >= was && f.at < 1, "begun again on its way back it goes on from there");
        was = f.at, f.step(img, false, false);
        check(f.at >= was, "what began doesn't turn round before the end");
        rest(50), f.step(img, false, false);
        check(f.at == 1, "and gets there");
        rest(110), f.step(img, false, false);
        check(f.at < 1 && !f.whole, "never painted it turns round without");
        rest(90), f.step(img, false, false);
        check(f.at == 0 && !f.moving(), "and comes back to rest from there");
        img.fade[0] = img.fade[1] = 0;
        f.step(img, true, true), check(f.at == 1, "without a time it changes at once");
    }
    std::puts(bad ? "art: failed" : "art: ok");
    return bad ? 1 : 0;
}
