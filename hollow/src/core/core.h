// Internal to the core and the platform layers: the loaded skin, the software renderer and the
// platform-independent GUI (widget tree, input, actions). Nothing here is public API.
#pragma once
#include "hollow/hollow.h"
#include <algorithm>
#include <atomic>
#include <climits>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace hollow {

namespace paint { struct Known; }

// ---- JSON: only what a skin and the GUI state need ------------------------------------------

struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> items;                             // Array
    std::vector<std::pair<std::string, Json>> members;   // Object, in file order

    const Json& operator[](const std::string& key) const; // Null when missing
    const Json& operator[](size_t i) const;
    size_t size() const { return type == Array ? items.size() : members.size(); }
    bool has(const std::string& key) const { return (*this)[key].type != Null; }
    double num(double def = 0) const { return type == Number ? n : type == Bool ? (b ? 1 : 0) : def; }
    int integer(int def = 0) const { return type == Number || type == Bool ? (int)num() : def; }
    bool flag(bool def = false) const { return type == Bool ? b : type == Number ? n != 0 : def; }
    std::string str(const std::string& def = "") const { return type == String ? s : def; }
};
bool parseJson(const std::string& text, Json& out, std::string* error = nullptr);
std::string jsonQuote(const std::string& s);
std::string menuLine(std::string label);   // a label as one plain line of a dropdown's "itemsData"
std::string writeJson(const Json& j);                              // compact, members in order
bool parseNumber(const char*& p, const char* end, double& out);   // locale-independent
std::string formatNumber(const char* fmt, double v);               // printf, always '.' decimal
bool safeFormat(const std::string& fmt);                           // one conversion, for a double
std::string formatInt(const std::string& fmt, int v);              // one %d/%i conversion, else plain digits
uint32_t parseColour(const std::string& s, uint32_t def);          // "#rrggbb" or "#rrggbbaa" to 0xAARRGGBB
// "@name" or "@name/aa" from a skin's "colours" (aa: two hex digits, the alpha in place of the colour's own) as
// "#rrggbbaa"; "" when the palette has no such name
std::string paletteColour(const std::map<std::string, std::string>& palette, const std::string& ref);
// A value as the skin shows it: the label, else format (or the param's), else %.0f / %.2f. No unit.
std::string displayText(const ParamDef& d, double plain, const std::string& format);

// ---- skin -----------------------------------------------------------------------------------

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool empty() const { return w <= 0 || h <= 0; }
    bool contains(int px, int py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    Rect operator&(const Rect& o) const;
    Rect operator|(const Rect& o) const;   // bounding box; an empty side is ignored
};

// Memory for pixels: new, it is all 0 and takes up nothing until it is written, so that a strip of which few tiles are ever
// shown costs those few.
template <class T> struct Blank {
    using value_type = T;
    Blank() = default;
    template <class U> Blank(const Blank<U>&) {}
    T* allocate(size_t n) {
        if (void* p = std::calloc(n, sizeof(T))) return static_cast<T*>(p);
        throw std::bad_alloc();
    }
    void deallocate(T* p, size_t) { std::free(p); }
    template <class U> void construct(U*) {}   // it is 0 already
    template <class U, class... A> void construct(U* p, A&&... a) { ::new ((void*)p) U(std::forward<A>(a)...); }
    template <class U> bool operator==(const Blank<U>&) const { return true; }
    template <class U> bool operator!=(const Blank<U>&) const { return false; }
};

struct Image {
    int w = 0, h = 0;
    std::vector<uint32_t, Blank<uint32_t>> px;   // 0xAARRGGBB, straight alpha, row-major
    int tiles = 1, passes = 1;   // passes: times the image is composited (skin.json "passes")
    bool axisX = false;
    bool sliced = false;
    bool moves = false;          // its tiles are the frames of a movement (art/ "frames"), not states
    int slice[4] = {0, 0, 0, 0}; // top, right, bottom, left
    float size[2] = {0, 0};      // a sliced tile's width and height at 1x, in the skin's files
    bool surface = true;         // skin.json "surface": false keeps the skin's surface off this image
    int lightness = 128;         // tile 0's mean lightness (opaque pixels): what a fill's "tint" maps to its colour
    std::vector<int8_t> slope;   // with a reflecting surface: the slope of its shading, x and y per pixel (-127..127)
    Rect tile(int i) const;
    int fade[2] = {0, 0};        // skin.json "fade": ms from tile 0 to tile 1 and back where a control moves between them; 0: at once

    // An image that art/ describes is drawn a tile at a time, each when it is first shown. Until then it has its size, tiles
    // and slice, but a tile's pixels only after ready(tile), and lightness after ready(0). Any thread may call it.
    struct Late {
        explicit Late(int n) : tiles(n), left(n), done(new std::atomic<bool>[(size_t)n]()), there(new std::atomic<bool>[(size_t)n]()) {}
        std::mutex lock;
        const int tiles;
        std::atomic<int> left;
        std::unique_ptr<std::atomic<bool>[]> done;   // by tile
        std::function<void(Image&, int tile)> draw;
        std::function<void(Image&)> last;            // needs the whole image, so that no tile is ready before all are
        // A second copy, drawn ahead of time (drawAhead). Once a tile is `there` it is taken from it, else drawn: whoever shows
        // it never waits for the other thread.
        std::atomic<bool> begun{false};
        std::shared_ptr<Image> spare;
        std::unique_ptr<std::atomic<bool>[]> there;  // by tile
    };
    std::shared_ptr<Late> late;
    void ready(int tile) const {
        if (!late) return;
        tile = std::clamp(tile, 0, late->tiles - 1);
        if (!late->done[(size_t)tile].load(std::memory_order_acquire)) make(tile, tile);
    }
    bool drawn(int tile) const {   // whether ready(tile) would have nothing to draw
        return !late || late->done[(size_t)tile].load(std::memory_order_acquire) || late->there[(size_t)tile].load(std::memory_order_acquire);
    }
    void ready() const {   // all of it
        if (late && late->left.load(std::memory_order_acquire)) make(0, late->tiles - 1);
    }
    // Lets go of what draws the tiles once each is either shown or ready in the second copy. Never waits: while another thread
    // has the lock it does nothing.
    void letGo() const;

private:
    void make(int first, int last) const;
};

// skin.json "surface": a texture laid over the window through the light, grey pixels of the artwork
// and colour fills (not text). Such a pixel becomes the texture's colour at its window point times
// the pixel's own lightness, blended in by weight[lightness] * chroma[max - min] (0..256 each). A
// reflecting surface (relief) looks the texture up where the pixel's slope points instead: the
// artwork's own slope times relief, plus the sheet's (normals, R and G around 128) times dents.
struct Surface {
    const Image* tex = nullptr;      // tiled from the window's top-left
    const Image* normals = nullptr;  // the sheet's slope, in window pixels
    int relief = 0, dents = 0;       // pixels a full slope moves the lookup
    int weight[256] = {}, chroma[256] = {};
};

// A picture font's strip, or a TrueType font (skin.json "fonts") rasterized into one at the skin's scale.
struct Font {
    Image img;
    int top = 0, height = 0;     // glyph rows in img
    int ink0 = 0, ink1 = 0;      // the cap band: glyph box rows from the cap tops down to the baseline
    int x[256] = {}, w[256] = {}; // each glyph's cell in img
    int ox[256] = {};            // where the cell is drawn from the pen (a TrueType glyph's overhang to the left)
    int adv[256] = {};           // how far the pen moves, in 1/64 px
    uint32_t colour = 0xffffffff; // average colour of its opaque pixels
    uint32_t caret = 0, selection = 0x803c78d8;   // text entry; caret 0 = colour (skin.json "fonts")
    bool cp1252 = false;         // its cells 0x80 to 0x9F hold Windows-1252's characters (a TrueType font's do)
    int width(const std::string& utf8) const;
    // The cell a code point draws from: Latin-1's own; a Windows-1252 character (• – — ‘ ’ “ ” … €) the cell from 0x80
    // to 0x9F that holds it, where the font has it (cp1252); else '?'.
    unsigned glyph(unsigned cp) const;
};

using Vars = std::vector<std::pair<std::string, std::string>>;

enum class Kind { Plate, Button, Dropdown, Dial, Number, Textbox, Meter, Plot, Veil, List, Tree, Embed, Custom };
enum Press { PressDown, PressMomentary, PressRepeat, PressUp };
enum Drag { DragLinear, DragAbsolute, DragRotary };

struct Fill {
    int image = -1, tile = -1;   // image index in Skin::images; tile -1 = chosen by the widget
    bool same[2] = {false, false};   // the widget is as wide, as high as the tile at 1x, so that they differ only by rounding
    bool hasColour = false;
    uint32_t colour = 0;
    uint32_t tint = 0;           // "tint": the colour the image's tile 0 takes at its mean lightness; 0 none
    std::string tintRef;         // a tint naming a {var} or {value}, resolved where it is drawn
};
struct Text {
    std::string text;
    int font = -1;               // index in Skin::fonts
    int onFont = -1;             // "onFont": the font while a button draws lit (a plate: while its onIf holds)
    int align = 0, valign = 0;   // 0 left/top, 1 center/middle, 2 right/bottom
    bool wrap = false;           // "wrap": lines broken at spaces to fit the rect's width
    bool markdown = false;       // a textbox's "markdown": its text read as markdown (markdownLines), wrapped
    int headingFont = -1, boldFont = -1;   // and the fonts of its headings and its **bold**, else the text's
};
struct Action {
    enum Type { None, Goto, Set, Cycle, Toggle, Url, Step, MidiMap, Presets, Sequence, Data, File, Value, Standalone, Scale, Modal, Focus } type = None;
    std::string target, stack;   // Goto: view and stack; Toggle: widget name; Url: the URL; MidiMap: remove / reset;
                                 // Presets: the data table; Cycle: the var it steps; Focus: where it moves the focus to
    std::vector<std::string> values;   // Cycle: the var's values in order, wrapping past the last
    Vars vars;                   // Goto and Set; Data and Modal: text key (may hold {vars}) to text
    Vars set;                    // Goto and Value: skin-wide vars it sets before it shows the view
    double amount = 0;           // Step; Value: the value it sets; Scale: the scale it sets (0: the menu)
    bool wrap = false;           // Step: wrap at the param's bounds instead of stopping
    std::string key, nameKey;    // Presets: the envelope data key, the text key of the name field
    bool save = false;           // Presets: store into the chosen slot instead of loading it
    int perColumn = 0;           // Presets: items per menu column
    std::string prefix, index;   // Sequence: param prefix, step number (may hold {vars}); target insert / delete / reset / random
    std::string leaf;            // Sequence reset / random: the row
    int count = 0;               // Sequence: steps
    std::string title;           // File: the dialog's title (target: open / save, key: the text data key, nameKey:
                                 // a save's file name, vars: file types, name to extensions)
    bool multiple = false;       // File: an open takes several files, their paths one per line
};
struct Cond {                    // showIf / enableIf
    enum Op { None, Set, Equals, NotEquals, AtLeast, AtMost, Shows, All, Any, Not } op = None;   // Set: the param is above its minimum
    std::string param, var;      // one of them; param may hold {vars}
    std::string text;            // Equals / NotEquals on a var
    double value = 0;            // the value compared: a param's plain value, or a var read as a number
    std::string stack, view;     // Shows: the embed `stack` shows `view` (and vars)
    Vars vars;
    std::vector<Cond> parts;     // All, Any; Not: the one it negates
};
// skin.json "keys": a chord and what it does. `ch` is the physical key as an uppercase ASCII letter,
// a digit, or '-', '=' (the + key too), '.', ',' or ' ', 0 when the chord names one of the Key commands
// instead. The action is any a button can carry, so a binding reaches a page, a var or a modal without the
// skin repeating itself. `when` holds it to where it applies (a view showing, a param's value): elsewhere
// the key is not the binding's, and goes on to the next one or to the host.
struct Binding {
    Key key = KeyNone;
    unsigned ch = 0;
    bool shift = false, ctrl = false, alt = false;
    Action action;
    Cond when;
};
struct Item {                    // dropdown and context menu entries
    std::string label, shortLabel;
    double value = 0;
    bool separator = false, check = false, columnBreak = false;
    bool disabled = false;       // shown, never chosen (a heading)
    bool optional = false;       // a context menu's: left out when a {cell:} of its label comes out empty
    std::vector<Binding> keys;   // "key": chords that choose it while its widget has the focus (their action unused)
    Action action;               // run when chosen, instead of setting the value
    int icon = -1, tile = 0;     // menus: an image's tile drawn where a check mark goes
    Cond show;                   // "showIf": left out of the menu while it does not hold
    std::vector<Item> items;     // a submenu
};
struct Scroll {
    int track = -1, thumb = -1;  // images
    int width = 0;               // 0 = the embed does not scroll
    bool always = false, follow = false, reveal = false;
};
struct FixedRow {                // midi_map list rows: a param (its CC or -1), or a label whose CC cell is ccParam
    std::string param, label, ccParam;
};
struct Column {                  // list columns
    int width = 0, align = 0;
    bool editInt = false;
    int image = -1;              // an icon column: this image, centred, for each non-empty cell
    bool tileCell = false;       // "tileCell": the cell's number is the tile to draw (a lamp per row)
    // "lookup": the cell is the number a text data key gives the row's first cell, on lines "first<TAB>number",
    // 0 for a row it does not name (a rating). The text filter does not search it.
    std::string lookup;
    // "click": a press on the cell's image writes "first<TAB>step<TAB>count" to this data key instead of choosing the
    // row, step 1.."steps" by where across the image it lands (a star of five), a double-click step 0, and count new
    // with every press, so whoever reads the key knows a press it has not seen without having to clear it.
    std::string click;
    int steps = 0;
    std::string min;             // "min": a param; rows whose cell is under its value are left out
    int font = -1;               // "font": its cells' font, unless the row's "rowFont" names one; a width of 0 draws nothing
    int selectFont = -1;         // "selectFont": their font on the selected row, in place of the "selectRow" one
    bool hideZero = false;       // "hideZero": a cell of 0 draws no image and takes no press
    bool hasAt = false;          // "at": [x, y, w, h], where its cell goes in a grid's cell (its width then unused)
    Rect at;
};

class Gui;
struct Canvas;
struct Hit;
// A custom widget kind (kinds.cpp): its drawing (after the fill) and input. Rects are canvas
// pixels. down returns true to capture the pointer, so drag and up follow; dbl, when set, takes
// the second press of a double-click instead of down. hover gets a point outside r when the
// pointer leaves. right gets right presses and releases over the widget. tick runs about 30
// times a second while the widget is shown (redraws when what it shows changed). wheel takes the
// mouse wheel over the widget (notches up positive). Hooks left null do nothing.
struct KindOps {
    void (*draw)(Gui&, Canvas&, const Hit&, Rect r);
    bool (*down)(Gui&, const Hit&, Rect r, int x, int y, bool shift);
    void (*drag)(Gui&, const Hit&, Rect r, int x, int y, bool shift);
    void (*up)(Gui&, const Hit&, Rect r, int x, int y);
    void (*dbl)(Gui&, const Hit&, Rect r, int x, int y);
    void (*hover)(Gui&, const Hit&, Rect r, int x, int y);
    void (*right)(Gui&, const Hit&, Rect r, int x, int y, bool shift, bool up);
    void (*tick)(Gui&, const Hit&, Rect r);
    void (*wheel)(Gui&, const Hit&, Rect r, int x, int y, double notches, bool shift);
};
const KindOps* findKind(const std::string& kind);   // null: an unknown kind, drawn as its fill
struct KindState {                                   // what one custom widget keeps between events
    virtual ~KindState() = default;
};
void kindsLoaded(Gui& g);                            // the host loaded a state (kinds that refit)
void presetMenu(Gui& g, const Hit& h, const Action& a); // the "presets" action (kinds.cpp)
// Scope buffers (plot and the scope kinds): one height per column from the bottom, -1 = a gap.
// mode 0 trace, 1 bars, 2 bars then trace, 3 bars from the centre then trace.
void drawScope(Canvas& c, Rect r, const std::vector<int>& v, int mode, uint32_t c1, uint32_t c2, int thick = 1);
// An antialiased polyline, width px wide, through points in canvas pixels (a pixel's centre at .5).
void drawPolyline(Canvas& c, const std::vector<std::pair<double, double>>& pts, uint32_t col, double width);

struct Widget {
    Kind kind = Kind::Plate;
    std::string name, param, customKind, view, format, tip;
    std::string rowTip;          // a list's: the tooltip over a row, its {cell:n} that row's (the tip elsewhere)
    Rect rect;
    int layer = 3;
    bool hidden = false, disabled = false;
    Cond showIf, enableIf;
    Cond onIf;                   // button: drawn lit while this holds, instead of by its action; plate: tile 1 while it holds
    bool stepper = true;         // number: false keeps the skin's "steppers" off this box
    double value = 0;
    Fill fill;
    Text text, header, row, selectRow;   // selectRow: the selected row of a list, when it has a font
    int pad[4] = {0, 0, 0, 0};   // left, top, right, bottom
    std::string key;             // textbox, custom: text data key (may hold {vars})
    bool editable = false, status = false, editOnClick = false;
    enum Source { NoSource, Cpu, MidiIn, Modified, Voices, MidiMap, Scope, LevelL, LevelR, Scale } source = NoSource;
    // button, dropdown, context menus
    bool toggle = false, hoverTiles = false, pressedTiles = false, disabledTile = false, captionFromItem = false;
    Press press = PressDown;
    int pressOffset[2] = {0, 0};
    Action action;
    std::vector<Item> items, context;
    std::string itemsData;       // dropdown "itemsData": its items are this text data's lines (with {vars})
    int perColumn = 0;           // dropdown with "itemsData": most items in a menu column, in each menu and submenu
    std::string menuStyle;       // a skin.json menu style name, "native", or "" for the default
    bool hasMenuAt = false;      // "menuAt": the menu opens with its top-left at this point of the view
    int menuAt[2] = {0, 0};
    // dial, number, meter
    int image = -1;
    Drag drag = DragLinear;
    bool vertical = true, slider = false, floorFrames = false;
    double sensitivity = 1, fine = 0.1, rangeMin = 0, rangeMax = 1, def = 0, wheel = 0;
    bool hasRange = false;       // a number bound to a param: "range" also bounds what a drag sets
    bool clampShown = false;     // number: shows its value clamped to its "range"
    struct ValueText {           // number "valueText": the text from a data table's cell, or value * scale
        std::string table, rowParam, colParam, format;
        int row = -1, col = -1;  // a fixed row or column; -1: the param named, else the widget's value less first
        double first = 0, scale = 0;
        struct Alt {             // "alt": another reading of the same number while "if" holds
            Cond when;
            double reciprocal = 0, multiply = 0;   // k / x, or x * k, of the number shown otherwise
            std::string format;
        } alt;
    } valueText;
    enum Reset { ResetDefault, ResetZero, ResetNone } reset = ResetDefault;
    int margin = 0, steps = 0;
    int midi = -1;               // dial: -1 none, 0..127 that controller, 128 pitch bend
    double spring = -1;          // dial: normalized value it returns to on release, -1 = stays
    bool hasZeroText = false;    // number: zeroText replaces the value while it is exactly 0
    std::string zeroText;
    bool dragOn = true;          // number: "drag": false
    std::vector<double> zones;   // number: sensitivityZones, value units per pixel per column
    std::vector<std::string> mirror;   // params written with every edit of the bound one
    // textbox, plot, list
    bool multiline = false;
    bool commitTyping = false;   // textbox: "commit": "typing" stores the text at every keystroke, not at Enter
    bool clear = false;          // textbox: a cross at its right end empties the text
    std::string filter;          // list: a row shows when this is, in any case, part of one of its cells; {vars} and {data:key} fill in
    uint32_t line = 0xffffffff, line2 = 0xffffffff;
    int drawMode = 0;            // plot: 0 trace, 1 bars, 2 bars and trace, 3 centre bars and trace
    int rowHeight = 0, rowGap = 0, colGap = 0;
    int wheelRows = 1;           // list: rows a wheel notch scrolls (lines of cells in a grid)
    // list "grid": {"cell": [w, h], "gap": g}: the rows as cells of w x h, g apart, down each column and then
    // the next, as many columns as fit beside the scroll bar's width; 0 for one row to a line
    int gridW = 0, gridH = 0, gridGap = 0;
    std::string gridParam;       // "param": a grid only while this param is on, else a list
    std::string gridTip;         // "rowTip": the tooltip over a cell, in place of the list's
    std::string listClick;       // list "click": a press on a row writes "first<TAB>1<TAB>count" there and chooses nothing
    std::string picked;          // list "picked": the rows Ctrl, Shift and Ctrl+A pick, their first cells a line each, there
    std::string chosen;          // list "chosen": a row the user chooses (a press, a key) writes "<the value it sets>\t<count>" there
    std::string empty;           // list, textbox "empty": what it says while it has no rows or no text; {data:key} fills in
    bool hasPickFill = false;    // list "pickFill": a picked row's fill
    uint32_t pickFill = 0;
    std::string dragLabel;       // list "drag": its rows drag (the picks, pressed on one), the ghost captioned so
    int dragFixedCell = -1;      // list "dragFixed": the cell (from 0) that holds text on a row that cannot move
    // "drop": {"key", "cell", "id", "label", "action"}: a drag of rows lands here and writes to key. A list's row takes
    // it when its cell (from 0) holds text, which says what the drop does; any other widget always, as id and label
    std::string dropKey, dropId, dropLabel;
    int dropCell = -1;
    Action dropAction;           // run after the drop, on a row whose drop cell starts with "+"
    int rowFontCell = -1;        // list "rowFont": the cell (from 0) whose text names the row's font in rowFonts
    // list "tree": {"cell", "spaces", "indent", "image", "tiles": [folded, open, and both on the selected row]}: rows
    // nest by the spaces that lead their cell (from 0 here, {1} in the skin), "spaces" of them a level; a row with
    // deeper rows after it holds them, folded until it is opened. The cell draws "indent" px a level in, the image's
    // tile for a row that holds others, then its text without the spaces. A press on the tile, a double-click on the
    // row, Right and Left open and fold it.
    int treeCell = -1, treeSpaces = 2, treeIndent = 0, treeImage = -1, treeFolded[2] = {0, 0}, treeOpen[2] = {1, 1};   // [1] on the selected row
    std::map<std::string, int> rowFonts;
    std::vector<Column> columns;
    std::vector<std::vector<std::string>> rows;
    std::vector<FixedRow> fixed;
    bool hasGapFill = false, hasRowFill = false, hasSelectFill = false;
    uint32_t gapFill = 0, rowFill = 0, selectFill = 0;
    // embed, custom
    Vars vars;
    Scroll scroll;               // embeds and lists
    bool fit = false;            // embed: takes the size of the view it shows
    std::vector<std::string> params;
    const KindOps* ops = nullptr;
    int first = 36, count = 61;  // piano: MIDI note of the first key, number of keys
    int velocity = 0;            // piano: a fixed velocity, 0 = from the height on the key
    bool glide = true;           // piano: dragging across keys plays them
    int keyImages[10] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1};   // piano: c d e f g a b black top low
    bool surface = true;         // false keeps the skin's surface off all it draws (an embed: its whole view)
    Json json;                   // the whole widget object, for fields only a custom kind reads
};

struct View {
    std::string name;
    int w = 0, h = 0;
    bool flow = false;           // "flow": "column"
    bool fit = false;            // root view: the window shrinks to its visible widgets
    int gap = 0, animate = 0;    // flow: gap, and px per frame that appearing widgets grow by
    std::string enter;           // a modal's default button: the widget Enter presses
    std::string focus;           // a modal's first focus: the widget that has the keyboard when it opens
    Fill fill;
    std::vector<Widget> widgets;
    std::vector<int> order;      // draw order: by layer, then file order
};

struct MenuStyle {               // skin.json "menu", or one of its "styles"; off = native menus
    bool on = false;
    int font = -1, hoverFont = -1, disabledFont = -1, check = -1, arrow = -1;
    uint32_t fill = 0xffffffff, border = 0, hoverFill = 0xff3060a0, separator = 0xff808080, shadow = 0, hoverBand = 0;
    int rowHeight = 16, separatorHeight = 3, pad[4] = {16, 2, 8, 2};
    bool over = false;           // place "over" the widget, else below it
    bool escapeOnly = false;     // keys "escape": no arrows or Enter
    int releaseGuard = 0;        // ms after opening in which a mouse-up is ignored
};
struct TipStyle {                // skin.json "tooltip"; off = native tooltips
    bool on = false;
    int font = -1, delay = 700;
    uint32_t fill = 0xffffffe1, border = 0xff000000;
    int pad[4] = {3, 2, 3, 2};
};

class Skin {
public:
    std::string name, root, dir;  // dir: folder it came from (live reload), empty when embedded
    // skin.json "density": pixels per unit of the runtime's own geometry (the custom kinds' drawings,
    // menu and tooltip chrome, defaults of pixel fields, drag rates). 1.5 for a skin drawn at 1.5x.
    double density = 1;
    int dp(double v) const { return (int)std::lround(v * density); }   // built-in geometry at this density
    // skin.json "scales": the window scales the skin is drawn at, each a load of the skin with its geometry,
    // fonts and density multiplied and its artwork from scales/<scale>/ (or the nearest there is, resampled). Empty:
    // the window is the 1x canvas repeated pixel for pixel at 1x to 4x.
    std::vector<double> scales;
    double scale = 1;             // the scale this load is at
    std::shared_ptr<const std::map<std::string, std::string>> files;   // what it was loaded from, for another scale
    std::shared_ptr<const paint::Known> known;                         // and what its drawn images have read there; null: read it again
    int lw() const { return std::max(1, dp(1)); }                     // line width of built-in drawings
    Vars vars;
    std::vector<ParamDef> params;
    std::vector<Image> images;
    bool fades = true;            // skin.json "fades": false, and no image's "fade" counts
    std::vector<std::string> imageNames, fontNames;   // parallel to images and fonts
    std::vector<Font> fonts;
    std::map<std::string, View> views;
    MenuStyle menu;
    std::map<std::string, MenuStyle> menuStyles;   // "styles": the default with overrides
    Surface surface;                               // skin.json "surface"; off while surface.tex is null
    TipStyle tooltip;
    std::string editAllParam, editAllVar;          // skin.json "editAll": while the param is on, edits of params
    std::vector<std::string> editAllValues;        // whose template holds {var} write every value's param
    std::string learnParam;       // skin.json "learn": the internal param that arms MIDI learn
    uint32_t learnOutline = 0xff000099;
    std::vector<std::pair<int, std::string>> learnDefaults;   // CC and param id of a fresh instance
    uint32_t focusOutline = 0xc03c78d8;            // skin.json "focus": the ring on the control that has the keyboard,
    std::vector<int> focusGroups;                  // and the images of the plates that box a group of controls
    float disabledOpacity = 1.f;                   // skin.json "disabled": how much of a disabled control shows over what lies under it
    std::map<std::string, Json> tables;            // data/<name>.json
    std::map<std::string, std::string> colours;    // skin.json "colours": the palette a view's "@name" colours name
    uint32_t modalVeil = 0x80000000;               // skin.json "modal": the veil over the window behind a modal
    std::string closeModal;                        // skin.json "close": the standalone's close asks this modal
    Cond closeIf;                                  // first, while this holds
    std::string settingsView;                      // skin.json "standalone": its audio and MIDI settings as a modal
    int icon = -1;                                 // and the app window's icon, where the platform sets one (Linux)
    std::vector<Binding> keys;                     // skin.json "keys": keyboard shortcuts, in the order given
    // skin.json "drop": a file dropped on the window goes to the text data key of the first rule naming its
    // extension (lower case, no dot), or "*" for any file or folder, as a File action's chosen path does.
    // None: the window takes no drops.
    struct DropRule { std::vector<std::string> types; std::string key; };
    std::vector<DropRule> drops;
    // skin.json "steppers": a number drawn on one of these plates gets a down button at its left end and an
    // up button at its right, each `width` px wide; the images are two tiles, at rest and held.
    struct Stepper { int down = -1, up = -1, width = 0; };
    std::map<int, Stepper> steppers;               // by the plate's image index
    const View* view(const std::string& name) const;
    const Json& table(const std::string& name) const;   // Null when missing
};

// Loads a skin folder; null (and *error) on failure. loadSkin() uses it for HOLLOW_SKIN_DIR.
std::shared_ptr<Skin> loadSkinDir(const std::string& dir, std::string* error = nullptr);
// The same skin loaded again at another of its scales.
std::shared_ptr<Skin> scaledSkin(const Skin& base, double scale, std::string* error = nullptr);
// Draws these images of the skin, all of them late ones, into their `spare`: first each one's first tile, then the others. It
// shares nothing that another thread could wait for. Returns early on `stop`; the skin has to stay until it has returned.
void drawAhead(const Skin& skin, const std::vector<size_t>& images, const std::atomic<bool>& stop);
// Signature of every file's name and modification time under dir, for live reload polling.
uint64_t skinDirStamp(const std::string& dir);

// ---- software renderer -------------------------------------------------------------------------

struct Canvas {
    uint32_t* px;
    int w, h;
    Rect clip;
};
// With a surface (skin artwork and fills; never text or drawings), light grey pixels take its texture.
void fillRect(Canvas& c, Rect r, uint32_t argb, const Surface* surface = nullptr);
// Unsliced images draw 1:1 at dst's top-left, or scaled to dst with stretch.
void drawImage(Canvas& c, const Image& img, int tile, Rect dst, bool stretch = false, const Surface* surface = nullptr, uint32_t tint = 0,
               const bool* same = nullptr);   // same: Fill::same
// What lies between two states: draw(c, 0) and draw(c, 1), which touch only r, mixed; at 0 and 1 the one alone.
void drawBetween(Canvas& c, Rect r, double at, const std::function<void(Canvas&, int)>& draw);
// A control on its way between the first two tiles of an image with "fade".
struct Fade {
    double at = 0;         // 0: tile 0, 1: tile 1
    bool on = false;       // where it is going
    bool whole = false;    // what began goes to the end before it turns, however short it was
    bool painted = false;  // the end has been painted: whoever paints it says so, and what began turns only then, or after 100 ms where nobody paints
    std::chrono::steady_clock::time_point last, there;   // the last step, and when it got to the end
    bool moving() const { return at != (on ? 1.0 : 0.0); }
    // now: the state; began: it was on since the last look, however short. True when there is something new to draw.
    bool step(const Image& img, bool now, bool began);
};
bool decodePng(const std::string& bytes, Image& img);   // a PNG file's bytes; false when they do not decode
Image resampled(const Image& src, double s);            // drawn at s times its size, tile by tile
// The surface burnt into an image drawn with its top-left at window point (x, y) >= 0, every tile at
// that place: the pixels the runtime shows there, now in the artwork (tools/bake.cpp).
void bakeSurface(Image& img, int x, int y, const Surface& sf);
// Text layout: lines stacked from valign, each aligned in r and clipped to r's right/bottom.
void drawText(Canvas& c, const Font& f, const std::string& s, Rect r, int align, int valign, bool multiline, bool wrap = false);
// Markdown as a textbox with "markdown" shows it, laid out to a width: lines of runs, each in one font. A heading
// (# to ######) in the heading font; **bold** and __bold__ in the bold font; *italic* and _italic_ as plain text; a
// link as its text, a picture left out, `code` as it is; a bullet (-, * or +) as "• " with its lines set in under it;
// a line break as a line break, and a blank line as half a line's gap between paragraphs.
struct MdRun { std::string text; int font = 0, x = 0; };   // x: from the line's left
struct MdLine { std::vector<MdRun> runs; int height = 0; };
std::vector<MdLine> markdownLines(const std::vector<Font>& fonts, const std::string& s, int width, int body, int heading, int bold);
int markdownHeight(const std::vector<MdLine>& lines);
void drawMarkdown(Canvas& c, const std::vector<Font>& fonts, const std::vector<MdLine>& lines, Rect r);
// The lines drawText draws: s split at its line breaks (with multiline; else its first line), and with wrap each
// broken at its spaces where the next word would run past width.
std::vector<std::string> textLines(const Font& f, const std::string& s, int width, bool multiline, bool wrap);
// Where the first line's glyph box goes in a rect of height h so that the text reads as vertically
// centred: it is the cap band that is centred, not the glyph box, whose blank rows above the caps and
// below the descenders differ from font to font. Callers that place rows themselves (menus, lists)
// use this to agree with drawText's "middle".
int textTop(const Font& f, int h, int lines = 1);

// ---- platform window (platform/win32.cpp, platform/mac.mm) ---------------------------------------

class Gui;
struct PlatformWindow;
struct MenuEntry {
    std::string label;
    int id = -1;                  // what the pick reports
    bool separator = false;
    bool checked = false;         // draws the check mark (check items, and the current item of native menus)
    bool check = false;           // a check item: the menu indents its labels
    bool current = false;         // highlighted when the menu opens
    bool columnBreak = false;     // native menus: starts a new column
    bool disabled = false;        // shown, never highlighted or chosen
    int icon = -1, tile = 0;      // skinned menus: an image's tile where the check mark goes
    std::string shortcut;         // the chord that runs it, drawn at the right ("F2", "Ctrl+S")
    std::vector<MenuEntry> items; // a submenu
};
PlatformWindow* platformOpen(void* parent, Gui* gui);
// A window of its own for a modal the editor's window cannot hold: top-level, owned by owner's window and
// centred over it, holding gui (its view's size); platformClose closes it. Null where the platform has none,
// and the editor grows around the modal instead.
PlatformWindow* platformPopup(PlatformWindow* owner, Gui* gui);
void platformClose(PlatformWindow* w);
// Editor holds the GUI while it calls into it from the host's thread; only Linux runs the GUI on a
// thread of its own, so elsewhere this does nothing.
void platformHold(PlatformWindow* w, bool hold);
void platformLowPriority();   // for the calling thread
void platformInvalidate(PlatformWindow* w, Rect r);                 // canvas pixels
void platformFrames(PlatformWindow* w, bool on);                    // the frame clock: Gui::frame about 60 Hz while on
void platformSize(PlatformWindow* w, int width, int height);        // window pixels
// The host did not resize its frame: resize the windows around ours that closely fit it.
void platformResizeParents(PlatformWindow* w, int width, int height);
int platformMenu(PlatformWindow* w, const std::vector<MenuEntry>& items, int x, int y);  // canvas pixels; the id or -1
extern const bool kNativeMenus;   // false: the platform has none, and a "native" menu is drawn in the skin's style
void platformTip(PlatformWindow* w, const std::string& text);        // tooltip of the whole window, "" = none
void platformFocus(PlatformWindow* w, bool on);   // take the keyboard (text entry, menus, lists), or hand it back
void platformOpenUrl(const std::string& url);
// The key that types this character on the current layout, as an uppercase ASCII letter or digit, or the
// '-', '=' or '.' a chord names those keys by, 0 when that is not known, and in *shift whether typing it
// needs Shift held. A host's plug-in API hands over the character a key produced rather than the key, so
// this is how a chord gets back to the key the window itself would have reported: Shift+2 types a quote
// on some layouts, and only the layout knows both that the quote came off the 2 key and that Shift was
// held to get it. The second half matters because a host
// may report no modifiers at all on the character, Shift having been spent producing it.
// Windows only, since its hosts are the ones that keep the keyboard; elsewhere 0, and the character is read
// as the key as before.
unsigned platformKeyChar(unsigned codepoint, bool* shift);
// The standalone's window asks Gui::closeRequested before it closes; platformCloseApp closes it without asking.
void platformWatchClose(PlatformWindow* w);
void platformCloseApp(PlatformWindow* w);
// A native open or save dialog; types: (name, "ext;ext"). False when cancelled; path in UTF-8, and with
// multiple (an open) each chosen file's on a line of its own.
bool platformFileDialog(PlatformWindow* w, bool save, bool multiple, const std::string& title, const Vars& types, const std::string& name, std::string& path);

// ---- the GUI: one shown view tree, its input handling and painting --------------------------------

struct Node;
struct ListCache;                // a list's rows as Gui::listModel last built them (editor.cpp)
struct Inst {                    // one widget of one shown view
    bool hidden = false, toggled = false;   // hidden: its "hidden" field, flipped by toggle actions
    bool shown = true, enabled = true;      // showIf, enableIf
    bool hiding = false;          // animated flow: shrinking before it hides
    double local = 0, local2 = 0;
    int param = -1, param2 = -1;  // resolved State indices
    std::vector<int> mirror;      // resolved mirror params
    int cond[2] = {-1, -1};       // resolved showIf / enableIf params
    int cell[2] = {-1, -1};       // resolved "valueText" row / col params
    Rect r;                       // its rect in the view, after flow, fit and animation
    int animH = -1;               // animated flow: current height, -1 = not animating
    int scroll = 0;               // embeds, lists and scrolling textboxes: pixels scrolled
    int sent = -1;                // dials with midi: the last value sent or received
    int row = -1;                 // lists: the selected row
    int revealed = -2;            // bound lists: the selected row when it was last scrolled into view
    int lit = -1;                 // widgets with onIf: whether it held at the last look, to repaint when it turns
    int context = -1;             // lists: the row a right-click is for, lit while its menu or modal is open
    int anchor = -1, cursor = -1; // lists with "picked": the row a Shift range runs from, and where Shift+arrows have taken it
    mutable uint64_t pickedRev = ~0ull;   // and their picked rows as last read, by the key's revision
    mutable std::shared_ptr<const std::set<std::string>> pickedSet;
    std::string caption;          // a caption's "{data:}" text at the last look, to repaint when it changes
    std::string scrolled;         // scrolling textboxes: the text scrolled, so another starts from its top
    std::string filter;           // lists: the filter at the last look, to repaint and start from the top when it changes
    std::string looked;           // lists: their "lookup" columns' data at the last look, to repaint when it changes
    std::set<std::string> open;   // tree lists: the rows opened, by their keys (ListRow::treeKey); every other is folded
    std::string least;            // lists: their "min" params at the last look, to repaint and start from the top
    mutable std::shared_ptr<ListCache> list;   // lists: their rows, kept until what they are made of changes
    mutable int textHeight = -1, textWidth = -1;   // scrolling textboxes: their text's height laid out at that width,
    mutable uint64_t textRev = 0;                  // and the revision of the key's data it was laid out from
    std::string text;             // text.text with {vars} resolved
    std::string key, data;        // resolved text data key, and its text (or source value) at the last paint
    bool stored = false;          // whether the key held data at the last paint
    double drawn = -1e300, drawn2 = -1e300;   // bound values at the last paint
    double drawnCell[2] = {-1e300, -1e300};   // the cell params' values at the last paint
    std::unique_ptr<Fade> fade;   // plates and buttons whose image has "fade": how far it has come, from the first look on
    std::unique_ptr<Node> child;  // embeds
    std::unique_ptr<KindState> ks;// custom kinds
};
struct Node {
    const View* view = nullptr;
    std::string viewName, path;   // path: embed names from the root, '/' separated
    Vars vars;
    Node* parent = nullptr;
    int x = 0, y = 0;             // origin in the canvas
    int h = 0;                    // content height: the view's, or the flow total
    bool enabled = true;          // false inside a disabled embed
    Rect clip;
    std::vector<Inst> w;
};
struct Hit {
    Node* node = nullptr;
    int i = -1;
    unsigned gen = 0;
    explicit operator bool() const { return node != nullptr; }
    bool operator==(const Hit& o) const { return node == o.node && i == o.i; }
};

class Gui {
public:
    Gui(const Skin* skin, State& state, Editor::Host* host, const std::string& root = "");
    ~Gui();
    void setSkin(const Skin* skin);              // live reload: rebuild, keeping the GUI state
    int width() const { return w_; }             // canvas size (root view, at the skin's scale)
    int height() const { return h_; }
    int scale() const { return scale_; }         // pixel repeats from canvas to window (1 for a skin with "scales")
    double zoom() const { return zoom_; }        // the skin's scale the canvas is drawn at
    double picked() const { return chosenScale_; }      // the scale chosen, before the display's factor
    void setDisplayScale(double f);
    void setScale(double s);                     // one of the skin's "scales", else 1 to 4 pixel repeats
    // Runs hollow::drawAhead on a thread of its own at low priority. The window starts it once it has been painted.
    void drawAhead();
    void stopAhead();                            // and waits until it has ended; before the skin goes
    std::string uiJson() const;
    void applyUi(const std::string& json, bool withScale = true);   // withScale: its "scale" too
    const std::vector<uint32_t>& pixels();       // repaints what is dirty, then returns the canvas
    void invalidate(Rect r);
    void invalidateAll() { invalidate({0, 0, w_, h_}); }

    // ctrl: Ctrl held (Cmd on a Mac), which a list with "picked" takes to pick a row more or less
    void mouseDown(int x, int y, bool right, bool dbl, bool shift, bool ctrl = false);
    void mouseMove(int x, int y, bool shift);
    void mouseUp(int x, int y, bool shift);
    void rightUp(int x, int y, bool shift);
    void mouseLeave();
    void wheel(int x, int y, double notches, bool shift);
    // True when the editor used the key: text entry, a menu or a modal has them, the focused control has a use
    // for it, or the key matched one of the skin's "keys" bindings. False means the key is the host's, and the platform
    // hands it on. `ch` is the physical key as an uppercase ASCII letter or digit, 0 for anything else.
    // fromHost marks a key the host delivered through its plug-in API rather than to the window, which is
    // what tells a chord that arrived by both routes from two real presses.
    bool keyDown(Key k, bool shift = false, bool ctrl = false, bool alt = false, unsigned ch = 0, bool fromHost = false);
    void keyChar(unsigned codepoint);
    bool wantsKeys() const;
    bool typing() const { return editing_on_; }   // text entry is on: every key is its own, and characters go to keyChar
    // After keyDown, whether the character that key types is still to come, so the platform has to let it
    // through rather than take it along with the key. True for a printable key while text entry has the
    // keyboard: the character is the whole of such a key, keyDown does nothing with it on its own, and it
    // still says the key was used so that the host never sees it. A named key (Enter, Escape, an arrow) is
    // used by the entry itself and spends the character its key would have typed.
    bool charPending() const;
    void releaseKeys();                          // hands the keyboard back, unless the skin has shortcuts
    void focusLost();                            // commits text entry, closes menus, drops the focus
    void tick();                                 // about 30 Hz: automation, repeats, tooltips, caret, animation
    void frame();                                // about 60 Hz while something is dragged or a kind asks: redraws what changed since
    void wantFrames();                           // from a kind's draw or tick: frames until a tick finds nobody asking
    bool framing() const { return framesOn_; }

    void watch(std::shared_ptr<Skin> skin);     // Editor: keep this skin, reload it when Skin::dir changes
    PlatformWindow* window = nullptr;

    // For the custom kinds (kinds.cpp).
    const Skin& skin() const { return *skin_; }
    State& state() { return state_; }
    const Widget& wid(const Hit& h) const { return h.node->view->widgets[h.i]; }
    Inst& inst(const Hit& h) const { return h.node->w[h.i]; }
    Rect rectOf(const Node& n, int i) const;
    bool pressed(const Hit& h) const { return live(press_) && press_ == h; }
    bool live(const Hit& h) const { return h.node && h.gen == gen_; }
    bool standalone() const { return host_ && host_->standalone(); }   // the app's settings are ours to open (Editor::Host::devices)
    bool closeRequested();                       // the standalone's window is closing: false when a modal asks first
    void dismiss();                              // closes the modal, as Escape would: a popup's window closing
    void closePopup();                           // a modal's own window goes (the editor's window is closing)
    // Files dragged over the window (skin.json "drop"): whether a path would be taken, which the platform
    // shows as the drag's cursor, and the drop itself, each rule's key getting the paths it takes, one a
    // line. Nothing is taken while a modal is open. False when nothing was.
    bool dropAccepts(const std::string& path) const;
    bool drop(const std::vector<std::string>& paths);
    // For tests that drive the GUI without a window (tools/check_gui.cpp).
    bool widgetRect(const std::string& path, Rect& r);   // a visible widget's rect, by embed path and name
    std::string tipOf(const std::string& path);           // the tooltip it would show, its shortcut included
    std::string textOf(const std::string& path);          // the text it shows: a number's value as formatted
    std::vector<std::string> menuLabels() const;          // the open (deepest) menu's items, "-" a separator
    Rect menuItemRect(size_t level, int row) const;       // an open menu's row, or with row < 0 the menu; empty when not open
    std::vector<std::string> menuShortcuts() const;       // and the chord each shows at its right, "" for none
    bool chooseMenu(const std::string& label);           // picks an item of the open menu, as a click would
    const std::string& modal() const { return modalShown_; }
    std::string focusPath() const;                        // the focused control, by embed path and name; "" when none
    struct Probe { std::string path; const Widget* w; Rect r; int param; };
    std::vector<Probe> probes();                          // every visible, enabled widget, embeds' contents too
    const std::string& rowDragText() const { return rowDrag_.text; }   // the ghost's text, while rows are dragged
    int listBuilds(const std::string& key) const {        // how many times the rows of the lists showing the text data under key were read from it
        auto f = listBuildsOf_.find(key);
        return f == listBuildsOf_.end() ? 0 : f->second;
    }
    std::string subst(const Node& n, const std::string& s) const;   // {var} and {var:upper}
    uint32_t colour(const Node& n, const std::string& s, uint32_t def) const;   // "#..." or "@name" (palette, {vars})
    std::string withData(const Node& n, const std::string& s) const;   // "{data:key|default}" filled in
    int paramOf(const Hit& h, const std::string& id) const;         // a param id with {vars}, -1 if unknown
    double plain(const Node& n, int i, int which = 0) const;        // bound widgets read State, others their local value
    double norm(const Node& n, int i, int which = 0) const;
    void setPlain(const Hit& h, double v, int which = 0);
    void setNorm(const Hit& h, double t, int which = 0);
    void setParam(int p, double plain);          // a whole gesture on one param (kinds, menus)
    void setParams(const std::vector<std::pair<int, double>>& values);   // one gesture over several
    // For kinds that edit params themselves: beginParams starts one host gesture, which ends when the press does.
    // editParam writes inside it, so a whole drag is one gesture.
    void beginParams(const std::vector<int>& ps);
    void editParam(int p, double plain);
    // A param template's params: the one for the current vars, or with "editAll" on and its var in
    // the template, one per listed value.
    std::vector<int> paramsFor(const Node& n, const std::string& tpl) const;
    double defaultOf(const Hit& h, int which = 0) const;
    void begin(const Hit& h);                    // host gestures for the widget's host params
    void end();                                  // ends every open gesture
    // Runs an action for the widget at n, i; may rebuild part of the tree, so callers must not use
    // their Hit afterwards.
    void runAction(Node& n, int i, const Action& a);
    void openMenu(std::vector<MenuEntry> items, Rect at, const std::string& style, std::function<void(int)> pick);
    Rect menuAnchor(const Hit& h) const;         // where the widget's menu opens (its rect, or "menuAt")
    int held = -1;                               // what the current press holds (the piano's key)
    // The params the pointer is on, lit wherever else they show: a plot's dot under the pointer or held names those it
    // sets, a number field or dial its own. A number field draws a lit one's outline in the palette's "lit" colour, the
    // plot kinds a lit dot with its halo, and everything is redrawn when they change.
    void light(std::vector<int> ps);
    bool isLit(int p) const { return p >= 0 && std::find(lit_.begin(), lit_.end(), p) != lit_.end(); }
    std::map<std::string, double> kindData;      // values kinds share across widgets and pages (a selection by data key)
    bool loaded = false;                         // during the tick in which the host loaded a state
    bool altShown(const Node& n, int i) const;   // "valueText" "alt": its "if" holds

private:
    struct Menu {                                // one open skinned menu (a submenu follows its parent)
        std::vector<MenuEntry> items;
        const MenuStyle* style = nullptr;
        Rect r;
        int sel = -1, indent = 0;
        int colW = 0;                            // columns (an item's columnBreak starts one): their width,
        std::vector<int> col;                    // and each item's column
    };
    struct Edit {                                // text entry: a number, a textbox or a list cell
        Hit h;
        Rect r;                                  // the field in canvas pixels
        Text style;
        int pad[4] = {0, 0, 0, 0};
        bool multiline = false;
        bool live = false;                       // commit at every change, not only when the entry ends
        std::string text;
        size_t caret = 0, anchor = 0;            // byte offsets; the selection runs between them
        std::function<void(const std::string&)> commit;
    };
    const Skin* skin_;                           // what is drawn: base_, or zoomed_ at another scale
    const Skin* base_;                           // the skin at 1x
    std::shared_ptr<Skin> zoomed_;
    double zoom_ = 1;
    double chosenScale_ = 1;                     // the scale chosen (GUI Scale), what is saved and shown; drawn is the nearest to
    double display_ = 1;                         // it times the display's own factor, which only the standalone passes on
    State& state_;
    Editor::Host* host_;
    std::shared_ptr<Skin> owned_;
    std::thread ahead_;
    std::atomic<bool> aheadStop_{false};
    std::string rootName_, savedUi_, tip_;
    Node root_;
    Vars vars_;
    int w_ = 0, h_ = 0, scale_ = 1, ticks_ = 0;
    uint64_t stamp_ = 0;
    std::vector<uint32_t> canvas_;
    Rect dirty_;
    unsigned gen_ = 1;                           // bumped whenever nodes may die; stale Hits are dead
    Hit hover_, press_;
    std::vector<int> lit_;                       // light(): sorted, no -1
    std::vector<int> editing_;                   // params inside a begin/endEdit gesture
    int anchorPos_ = 0, anchorScroll_ = 0, mouseX_ = 0, mouseY_ = 0;
    // A drag of a list's rows ("drag"): armed by a press on a row, under way after 4 px, dropped on a "drop".
    struct RowDrag {
        Hit from, target;
        int x = 0, y = 0, row = -1;     // where the press was; the target row's number, -1 a widget
        bool on = false, deferred = false, takes = false, runs = false;
        bool fixed = false;             // every row dragged is one that cannot move ("dragFixed"): Shift does not count
        std::vector<std::string> ids;   // the rows dragged, by their first cells
        std::string label, text, id;    // the ghost's caption; it with what a drop there does; the target's id
        Rect ghost, mark;               // the ghost, and the row or control it would land on
    } rowDrag_;
    void dragOver(int x, int y, bool shift);
    void endRowDrag();
    void paintBox(Canvas& c, Rect r, const std::string& text);
    const Font& boxFont() const;
    void boxSize(const std::string& text, int& w, int& h) const;
    // A label for rows: "{cell:n}" the first row's n-th cell, "{cell:n.k}" the k-th of the "|"-separated parts of the
    // rows' n-th cells, each part once; "{picked:A|B}" A when picks (its # their number), else B; "{shift:A|B}" A with
    // Shift held. emptied: a {cell:} came out empty.
    std::string rowLabel(const std::string& tpl, const std::vector<std::vector<std::string>>& rows, int picks, bool shift,
                         bool* emptied = nullptr) const;
    double anchorNorm_ = 0, wheelAcc_ = 0, zone_ = 0;   // zone_: a number drag's units per pixel from its zone, 0 = none
    using Time = std::chrono::steady_clock::time_point;
    Time nextRepeat_, tipStill_, statusUntil_, menuOpened_, blinkStart_, midiUntil_;
    // A key a host sends through its API and also lets reach the window arrives twice (seen with
    // Shift+digit). The last one acted on, so the second copy can be dropped: same key, other route,
    // close enough in time. Two presses by the same route are two presses and always act.
    Time lastChordAt_;
    unsigned lastChordCh_ = 0;
    int lastChordKey_ = 0, lastChordMods_ = -1;
    bool lastChordFromHost_ = false;
    std::vector<Menu> menus_;                    // open skinned menus, the root first
    std::function<void(int)> pick_;
    bool menuPressed_ = false;                   // a press on the open menu cancels the release guard
    Hit tipHit_;                                 // skinned tooltips: the widget under the pointer
    int tipRow_ = -1;                            // and the row under it, for a list with a rowTip
    bool tipBlocked_ = false;                    // a press hid it until the pointer leaves the widget
    std::string tipShown_, status_;
    Rect tipRect_;
    int statusParam_ = -1;
    Edit edit_;
    bool editing_on_ = false, caretOn_ = true, editDrag_ = false;
    bool charPending_ = false;                   // the last key's character is still to come (charPending)
    // The control that has the keyboard: a list, a number, a dial, a dropdown or a text box, by a press on it
    // or by Tab from the one before. It takes the keys it has a use for and no others.
    Hit focus_;
    struct Spot { std::string path, view; int i = -1; };   // a widget by where it stands, to find after the tree changed
    Spot behind_;                                // the focus a modal opened over, back when it closes
    Spot spotOf(const Hit& h) const;
    Hit hitAt(const Spot& s);
    bool reachable(const Hit& h) const;          // shown and enabled, like every embed around it
    bool focusable(const Hit& h) const;
    Hit focusFor(const Hit& h) const;            // what a press on the widget focuses: a dial's value field, else itself
    void setFocus(const Hit& h);
    std::vector<Hit> focusOrder();               // what Tab visits: the skin's order, a modal's own controls while it is up
    void tabFocus(int dir, const Hit& from);
    int groupBox(const Hit& h) const;            // the innermost group box around the control, -1 for none
    bool focusMenu(const Hit& h, bool open);     // Shift+F10: the control's menu, or its box's
    bool itemKey(const Hit& h, Key k, unsigned ch, int mods, bool fromHost);   // a chord of one of its menu's items
    std::vector<Item> listRowItems(const Hit& h, int row);   // a list's menu for a row, the row given to it as text data
    void focusStep(const std::string& where);    // the Focus action: to the next or previous group or pane
    Node* modalNode();                           // the node a modal shows in: the modal's embed, or a popup's root
    Hit defaultButton();                         // the modal's "enter" button, when it is in sight and enabled
    void focusModal();                           // the modal's "focus" widget takes the keyboard
    bool focusKey(Key k, bool shift, bool fromHost);
    bool secondCopy(Key k, unsigned ch, int mods, bool fromHost);
    void stepDropdown(const Hit& h, int dir);
    void listKey(const Hit& h, Key k, bool shift = false);
    int listSelected(const Node& n, int i, int total) const;   // the row a list shows lit, by its number before any filter
    unsigned clickCount_ = 0;                    // a "click" column's presses, counted into what each writes
    Hit learnTarget_;                            // MIDI learn: the widget whose param learns
    bool learnOn_ = false;
    unsigned midiSeen_ = 0;
    bool animating_ = false;
    bool framesAsked_ = false, framesOn_ = false;   // someone asked since the last tick began; the clock runs
    uint32_t taus_[3] = {0, 0, 0};               // the random rows' generator (three-component Tausworthe)
    bool contextLit_ = false;                    // a list row lit by a right-click (Inst::context)
    int modalVeil_ = -1, modalBox_ = -1;         // the root's veil and embed for a modal (skin.cpp adds them)
    std::string modalShown_;                     // the view it shows, "" when closed
    // A modal the window cannot hold shows in a window of its own (platformPopup) where the platform has one:
    // a Gui of the modal's view, sharing this one's skin, which never writes the session's GUI state.
    std::unique_ptr<Gui> popup_;
    PlatformWindow* popupWin_ = nullptr;
    bool isPopup_ = false;                       // this Gui is such a window's
    bool closing_ = false;                       // the standalone closes without asking
    double deviceSent_[6] = {-1, -1, -1, -1, -1, -1};   // the settings view: each device param as last read
    bool devicesShown_ = false;                          // the settings view was in sight at the last tick
    Time devicesRead_{};                                 // and when it was last read
    int stepDir_ = 0;                            // a number's stepper held: -1 down, 1 up
    const Skin::Stepper* stepperOf(const Node& n, int i) const;
    void stepNumber(const Hit& h, int dir);      // one step of the param (or a hundredth of a continuous one)

    void rebuild();
    void build(Node& n, const std::string& view, Node* parent, const std::string& path, int depth);
    void show(Node& p, int k, const std::string& view, const Vars& vars);
    void resolve(Node& n);
    bool test(const Node& n, const Cond& c, int param) const;
    bool test(const Node& n, const Cond& c) const { return test(n, c, condParam(n, c)); }   // its param looked up now
    int condParam(const Node& n, const Cond& c) const;   // the param a condition reads, its {vars} filled in; -1 none
    bool conds(Node& n, bool animate);           // re-evaluates showIf/enableIf; true if a visibility changed
    void update();                               // after values or vars change
    void relayout();                             // flow, fit, then every node's origin and clip
    void resizeWindow();                         // the window follows the canvas and scale
    void flow(Node& n);
    void place(Node& n, int x, int y, Rect clip);
    void placeChild(Node& n, int i);
    void animate();
    int fullHeight(const Node& n, int i) const;
    Rect bar(const Node& n, int i) const;        // an embed's, list's or scrolling textbox's scrollbar, empty when not shown
    Rect thumb(const Node& n, int i) const;
    int contentHeight(const Node& n, int i) const;
    void setScroll(Node& n, int i, int pixels);
    void reveal(Node& n);                        // embeds with scroll "reveal": their lit radio button in view
    Hit scroller(Node& n, int x, int y);
    const std::string* lookup(const Node& n, const std::string& key) const;
    void paint(Canvas& c, Node& n);
    void paintWidget(Canvas& c, Node& n, int i, Rect r);
    void paintScrollbar(Canvas& c, const Node& n, int i);
    void paintList(Canvas& c, Node& n, int i, Rect r);
    void drawFill(Canvas& c, const Fill& f, Rect r, int tile, bool stretch = false);
    void drawState(Canvas& c, const Node& n, int i, const Fill& f, Rect r);   // a plate's, a button's or a dropdown's, on its way where its image fades
    bool surfOn_ = true;         // the widget being painted lets the skin's surface on
    const Surface* surf() const { return surfOn_ && skin_->surface.tex ? &skin_->surface : nullptr; }
    void drawCaption(Canvas& c, const Text& t, const std::string& s, Rect r, const int pad[4], int dx, int dy, bool multiline, int font = -1);
    std::string shownText(Node& n, int i);       // plates and textboxes: status, source, data or text
    std::string sourceValue(const Widget& w) const;
    std::string numberText(const Node& n, int i) const;
    const Json& valueCell(const Node& n, int i, double v) const;     // "valueText": the table's cell for value v
    bool typedValue(const Node& n, int i, const std::string& t, double& v) const;   // typed text back through "valueText"
    Hit hit(Node& n, int x, int y);
    Hit tipAt(Node& n, int x, int y);
    Hit hit(int x, int y) { return hit(root_, x, y); }
    bool enabled(const Node& n, int i) const;
    bool faded(const Node& n, int i) const;
    void paintFaded(Canvas& c, Node& n, int i, Rect r);
    Node* shownIn(const std::string& stack, const std::string& view, const Vars& vars) const;

    int stepsOf(const Node& n, int i) const;
    int index(const Node& n, int i) const;       // button/dropdown value as a step index
    void sendMidi(const Hit& h);
    std::vector<int> editAllParams(const Hit& h, int which) const;
    uint32_t random();
    void sequence(Node& n, const Action& a);
    void midiToDials(Node& n);

    bool active(const Node& n, int i) const;     // goto/set buttons light up by themselves
    bool activeAction(const Action& a) const;
    int buttonTile(const Node& n, int i) const;
    int plateTile(const Node& n, int i) const;
    const Image* fading(const Node& n, int i) const;   // the image of a plate or a button whose states fade; else null
    int buttonValue(const Node& n, int i) const;   // the value a button's tile shows, before its group
    bool onIf(const Node& n, int i) const;         // the widget has an onIf and it holds
    void act(const Hit& h);
    void flip(const Hit& h);
    Node* findEmbed(Node& n, const std::string& name, int* index);
    bool findWidget(Node& n, const std::string& name, Hit& out, bool deep);
    Node* nodeAt(const std::string& path);
    void releasePress();
    void dropdown(const Hit& h);
    void contextMenu(const Hit& h, int x, int y);
    void itemMenu(const Hit& h, const std::vector<Item>& items, Rect at, const std::string& style, bool current);
    void contextMenu(const Hit& h, int x, int y, const std::vector<Item>& items);
    std::vector<double> scaleList() const;
    void stepScale(int dir);
    void scaleMenu(Rect at);
    void openSkinned(size_t level, std::vector<MenuEntry> items, Rect at, bool below, const MenuStyle* st);
    void closeMenus(size_t from = 0);
    void pickMenu(int id);
    bool menuAt(int x, int y, size_t& level, int& row) const;
    static bool aimsAt(const Rect& r, int fx, int fy, int x, int y);
    Rect menuRow(size_t level, int row) const;
    void hoverMenu(size_t level, int row);
    void openSubmenu(size_t level, int row);
    void paintMenu(Canvas& c, const Menu& m);
    void showTip();
    void hideTip(bool block);
    void paintTip(Canvas& c);
    std::string tipText(const Hit& h) const;     // the widget's tip, and its shortcut when a binding runs its action
    const Binding* bindingFor(const Action& a) const;
    static std::string chordName(const Binding& b);
    bool runKey(Key k, unsigned ch, bool shift, bool ctrl, bool alt, bool fromHost);
    void updateStatus();
    void invalidateStatus(Node& n);
    bool editing(const Node& n, int i) const { return editing_on_ && live(edit_.h) && edit_.h.node == &n && edit_.h.i == i; }
    void startEdit(const Hit& h, bool atClick, int x, int y);
    void editCell(const Hit& h, int row, int col);
    void finishEdit(bool commit);
    void editInsert(const std::string& s);
    void editChanged();                          // the text was typed into: a "typing" entry stores it now
    bool crossShown(const Node& n, int i) const;       // a textbox with a cross holds text, so it shows the cross
    bool crossAt(const Node& n, int i, int x) const;   // and x is over it
    void paintCross(Canvas& c, const Widget& w, Rect r);
    void clearBox(const Hit& h, int x, int y);         // a press on the cross: the text emptied, the box open for typing
    size_t editIndexAt(int x, int y) const;
    void paintEdit(Canvas& c);
    void restartBlink();
    void listDown(const Hit& h, int x, int y, bool dbl, bool shift = false, bool ctrl = false);
    void chooseRow(const Hit& h, int row);
    bool barDown(const Hit& h, int x, int y);   // a press on a widget's scrollbar, answered; false when it missed the bar
    // A list's picked rows ("picked"): their first cells, as its key's text data holds them, and set, in the list's order
    std::shared_ptr<const std::set<std::string>> pickedOf(const Node& n, int i) const;
    void setPicked(const Hit& h, const std::set<std::string>& ids);
    struct ListRow {                             // one data row of a list
        std::vector<std::string> cells;
        int cc = -1, param = -1, ccParam = -1;   // midi_map rows: its CC, the param it moves, the param its CC cell shows
        int src = -1;                            // its place among the list's rows before a filter hid any: the number the rest of the editor knows it by
        int depth = 0;                           // tree lists: its level, and whether rows nest under it and are shown
        bool parent = false, open = false;
        std::string treeKey;                     // tree lists: its text and its parents', each ended by \x1f; a parent's is the start of its rows'
    };
    using ListModel = std::shared_ptr<const std::vector<ListRow>>;
    friend struct ListCache;
    // The rows shown: all of them, or those the filter keeps; *total, when given, is how many there are unfiltered.
    // Built once and kept until the text data, filter, lookups, "min" params or static rows they come from change,
    // so that scrolling a list of thousands of rows does not read them all again; shared, so a caller's copy stays
    // whole while the next call builds new ones.
    ListModel listModel(const Node& n, int i, int* total = nullptr) const;
    std::vector<ListRow> buildListModel(const Node& n, int i, int* total, std::vector<std::string>* treeKeys = nullptr) const;
    void toggleTree(const Hit& h, const std::string& key);   // a tree list's row opened or folded
    void noteChosen(const Hit& h, int row);                  // a list's "chosen" key told of the row the user chose
    void openTreeTo(Node& n, int i, int src);                // a tree list's folded rows over row src opened
    std::string listFilter(const Node& n, int i) const;   // the list's "filter" with its {vars} and {data:} filled in
    static int placeOf(const std::vector<ListRow>& rows, int src);   // where the row numbered src stands among the rows shown, -1 when the filter hid it
    static void pickRange(const std::vector<ListRow>& rows, int a, int b, std::set<std::string>& ids);   // the rows from place a to b, either way, picked
    std::vector<std::pair<int, double>> listRowParams(const Hit& h, int row) const;
    int listRows(const Node& n, int i) const { return (int)listModel(n, i)->size(); }
    mutable std::map<std::string, int> listBuildsOf_;
    void listAction(const Hit& h, const Action& a);
    void setLearnTarget(const Hit& h);
    void drag(const Hit& h, int x, int y, bool shift, bool start);
    void checkValues(Node& n, bool frame = false);   // frame: between the ticks, when the meters rest
    void writeEmbeds(const Node& n, std::string& out) const;
    void writeHidden(const Node& n, std::string& out) const;
    void writeScroll(const Node& n, std::string& out) const;
    void saveUi();
    void syncModal();                            // shows the view the modal key names, or closes it
    void contentSize(int& w, int& h) const;      // the window's visible widgets' extent, the modal's left out
    bool openPopup(const std::string& view);
    void setModal(const std::string& view);
    void standaloneVar();
    bool readDevices();
    bool settingsShown(const Node& n) const;
    void syncDevices();
    // Where a list's rows go: each cellW x cellH, pitchX and pitchY apart, from x, y (the widget's corner). A grid's run
    // down its columns, across of them, each `lines` long: as many as fit in sight, or more when that leaves rows over.
    // A list that is no grid is one column without an end.
    struct ListGeom {
        int x = 0, y = 0, cellW = 0, cellH = 0, pitchX = 1, pitchY = 1, across = 1, lines = INT_MAX;
        bool grid = false;
        int height(int rows) const { return std::min(rows, lines) * pitchY - (grid ? pitchY - cellH : 0); }   // a grid's without the gap under it
    };
    ListGeom listGeom(const Node& n, int i) const;
    int listPlaceAt(const Hit& h, int x, int y, Rect* cell = nullptr) const;   // the place in the model under x, y; -1 none
    int listRowAt(const Hit& h, int x, int y) const;
    void unlight(Node& n);                       // clears every list's right-clicked row    // the row of a list under y, -1 if none
    std::vector<Item> itemsOf(const Node& n, int i) const;   // a dropdown's items, or its "itemsData" lines
};

extern const char* const kModalKey;              // text data naming the open modal view
extern const char* const kModalVeil;             // the root's synthesized modal widgets
extern const char* const kModalBox;

} // namespace hollow
