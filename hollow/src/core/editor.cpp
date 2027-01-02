// The platform-independent GUI: the tree of shown views, conditions, flow, fit, animation and
// scrolling, painting, input, text entry, menus and tooltips, lists, runtime values, MIDI learn,
// actions, GUI state and live reload; plus Editor and renderView on top of it. The custom kinds
// draw and take input in kinds.cpp.
#include "core.h"
#include <algorithm>
#include <cctype>
#include <climits>
#include <map>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <sstream>

namespace hollow {

using Clock = std::chrono::steady_clock;
using ms = std::chrono::milliseconds;

const char* const kModalKey = "hollow.modal";
const char* const kModalVeil = "hollow_modal_veil";
const char* const kModalBox = "hollow_modal";
static const char* const kCloseKey = "hollow.close";   // a processor's "1" closes the standalone without asking
// The standalone's settings modal: a param and a text data key of items per device list.
static const char* const kDevices[6] = {"api", "output", "input", "rate", "buffer", "midi"};

// A menu item that is one of a dropdown's choices: not a separator, a heading, a submenu or an action.
static bool isChoice(const Item& it) { return !it.separator && !it.disabled && it.items.empty() && it.action.type == Action::None; }

static Vars toVars(const Json& j) {
    Vars v;
    for (auto& m : j.members) v.emplace_back(m.first, m.second.str());
    return v;
}

static void setVar(Vars& vars, const std::string& k, const std::string& v) {
    for (auto& kv : vars)
        if (kv.first == k) { kv.second = v; return; }
    vars.emplace_back(k, v);
}

static void writeVars(const Vars& vars, std::string& o) {
    o += '{';
    for (size_t i = 0; i < vars.size(); ++i) o += (i ? "," : "") + jsonQuote(vars[i].first) + ":" + jsonQuote(vars[i].second);
    o += '}';
}

static bool visible(const Inst& s) { return !s.hidden && s.shown; }

static void outline(Canvas& c, Rect r, uint32_t col, int k = 1) {   // a k px rectangle on r
    fillRect(c, {r.x, r.y, r.w, k}, col);
    fillRect(c, {r.x, r.y + r.h - k, r.w, k}, col);
    fillRect(c, {r.x, r.y + k, k, r.h - 2 * k}, col);
    fillRect(c, {r.x + r.w - k, r.y + k, k, r.h - 2 * k}, col);
}

// The size of text as drawText lays it out: lines break at a newline or the two characters "\n".
static void textSize(const Font& f, const std::string& s, int& w, int& h) {
    w = 0;
    int lines = 1;
    for (size_t i = 0, start = 0; i <= s.size(); ++i) {
        bool br = i < s.size() && (s[i] == '\n' || (s[i] == '\\' && i + 1 < s.size() && s[i + 1] == 'n'));
        if (i < s.size() && !br) continue;
        w = std::max(w, f.width(s.substr(start, i - start)));
        if (!br) break;
        ++lines;
        if (s[i] == '\\') ++i;
        start = i + 1;
    }
    h = lines * f.height;
}

Gui::Gui(const Skin* skin, State& state, Editor::Host* host, const std::string& root)
    : skin_(skin), base_(skin), state_(state), host_(host), rootName_(root) {
    vars_ = skin->vars;
    midiSeen_ = state.midiInCount();
    std::random_device rd;   // Tausworthe seeds must exceed 1, 7 and 15
    taus_[0] = rd() | 2;
    taus_[1] = rd() | 8;
    taus_[2] = rd() | 16;
    standaloneVar();
    rebuild();
}

Gui::~Gui() {   // closed mid-gesture: notes stop, springs return, the host's gesture ends
    stopAhead();
    closePopup();
    releasePress();
    end();
}

void Gui::drawAhead() {
    if (ahead_.joinable()) return;
    std::vector<size_t> images;   // frames (`moves`) wait until they are shown
    for (size_t i = 0; i < skin_->images.size(); ++i)
        if (const Image& img = skin_->images[i]; img.late && !img.moves && !img.late->last && img.late->left) images.push_back(i);
    aheadStop_ = false;
    try {
        ahead_ = std::thread([this, skin = skin_, images = std::move(images)] {
            platformLowPriority();
            try { hollow::drawAhead(*skin, images, aheadStop_); } catch (...) {}   // it would end the host; what is missing is drawn when it is shown
        });
    } catch (const std::system_error&) {}        // no thread to be had: the same
}

void Gui::stopAhead() {
    aheadStop_ = true;
    if (ahead_.joinable()) ahead_.join();
}

// ---- the tree of shown views ------------------------------------------------------------------

void Gui::rebuild() {
    releasePress();
    finishEdit(false);
    closeMenus();
    end();
    ++gen_;
    focus_ = {};
    behind_ = {};
    learnTarget_ = {};
    const std::string& name = rootName_.empty() ? skin_->root : rootName_;
    const View* v = skin_->view(name);
    w_ = v ? std::max(v->w, 1) : 320;
    h_ = v ? std::max(v->h, 1) : 200;
    canvas_.assign((size_t)w_ * h_, 0);
    root_ = Node();
    build(root_, name, nullptr, "", 0);
    modalVeil_ = modalBox_ = -1;
    modalShown_.clear();
    for (size_t i = 0; v && i < v->widgets.size(); ++i) {
        if (v->widgets[i].name == kModalVeil) modalVeil_ = (int)i;
        if (v->widgets[i].name == kModalBox) modalBox_ = (int)i;
    }
    resolve(root_);
    conds(root_, false);
    relayout();
}

void Gui::build(Node& n, const std::string& view, Node* parent, const std::string& path, int depth) {
    n.view = skin_->view(view);
    n.viewName = view;
    n.parent = parent;
    n.path = path;
    n.w.clear();
    if (!n.view) return;
    n.h = n.view->h;
    n.w.resize(n.view->widgets.size());
    for (size_t i = 0; i < n.w.size(); ++i) {
        const Widget& w = n.view->widgets[i];
        Inst& s = n.w[i];
        s.hidden = w.hidden;
        s.local = s.local2 = w.value;
        s.r = w.rect;
        if (w.kind != Kind::Embed || depth >= 16) continue;
        bool loop = false;
        for (Node* p = &n; p; p = p->parent) loop |= p->viewName == w.view;
        if (loop) continue;
        s.child.reset(new Node);
        s.child->vars = w.vars;
        build(*s.child, w.view, &n, path.empty() ? w.name : path + "/" + w.name, depth + 1);
    }
}

// Shows view in the embed widget k of node p (a goto, or restoring saved pages).
void Gui::show(Node& p, int k, const std::string& view, const Vars& vars) {
    releasePress();
    finishEdit(false);
    end();
    const Spot focus = spotOf(focus_);   // found again below when it, or the same view in its place, is still there
    ++gen_;
    focus_ = {};
    if (learnTarget_.node) setLearnTarget({});   // leaving a page clears the learn target
    int depth = 0;
    for (Node* q = &p; q->parent; q = q->parent) ++depth;
    const Widget& e = p.view->widgets[k];
    Inst& s = p.w[k];
    s.child.reset(new Node);
    s.child->vars = vars;
    s.scroll = 0;
    build(*s.child, view, &p, p.path.empty() ? e.name : p.path + "/" + e.name, depth + 1);
    resolve(*s.child);
    focus_ = hitAt(focus);
    conds(root_, false);
    relayout();
}

const std::string* Gui::lookup(const Node& n, const std::string& key) const {
    for (const Node* p = &n; p; p = p->parent)
        for (auto& kv : p->vars)
            if (kv.first == key) return &kv.second;
    for (auto& kv : vars_)
        if (kv.first == key) return &kv.second;
    return nullptr;
}

// {name} is the var's value, {name:upper} the value in upper case; unknown names stay as they are.
std::string Gui::subst(const Node& n, const std::string& s) const {
    if (s.find('{') == std::string::npos) return s;
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        size_t e = s[i] == '{' ? s.find('}', i) : std::string::npos;
        std::string key = e != std::string::npos ? s.substr(i + 1, e - i - 1) : "";
        bool upper = key.size() > 6 && key.compare(key.size() - 6, 6, ":upper") == 0;
        const std::string* v = e != std::string::npos ? lookup(n, upper ? key.substr(0, key.size() - 6) : key) : nullptr;
        if (!v) { o += s[i]; continue; }
        for (char c : *v) o += upper && c >= 'a' && c <= 'z' ? char(c - 32) : c;
        i = e;
    }
    return o;
}

int Gui::paramOf(const Hit& h, const std::string& id) const { return id.empty() ? -1 : state_.indexOf(subst(*h.node, id)); }

void Gui::resolve(Node& n) {
    if (!n.view) return;
    for (size_t i = 0; i < n.w.size(); ++i) {
        const Widget& w = n.view->widgets[i];
        Inst& s = n.w[i];
        const std::string& p1 = w.params.size() > 0 ? w.params[0] : w.param;
        s.param = p1.empty() ? -1 : state_.indexOf(subst(n, p1));
        s.param2 = w.params.size() > 1 ? state_.indexOf(subst(n, w.params[1])) : -1;
        s.mirror.clear();
        for (auto& m : w.mirror)
            if (int q = state_.indexOf(subst(n, m)); q >= 0) s.mirror.push_back(q);
        s.cond[0] = condParam(n, w.showIf);
        s.cond[1] = condParam(n, w.enableIf);
        s.cell[0] = w.valueText.rowParam.empty() ? -1 : state_.indexOf(subst(n, w.valueText.rowParam));
        s.cell[1] = w.valueText.colParam.empty() ? -1 : state_.indexOf(subst(n, w.valueText.colParam));
        s.text = subst(n, w.text.text);
        s.key = subst(n, w.key);
        s.textHeight = -1;
        if (s.child) resolve(*s.child);
    }
}

Rect Gui::rectOf(const Node& n, int i) const {
    const Rect& r = n.w[i].r;
    return {n.x + r.x, n.y + r.y, r.w, r.h};
}

Node* Gui::findEmbed(Node& n, const std::string& name, int* index) {
    if (!n.view) return nullptr;
    for (size_t i = 0; i < n.w.size(); ++i)
        if (n.view->widgets[i].kind == Kind::Embed && n.view->widgets[i].name == name) { *index = (int)i; return &n; }
    for (auto& s : n.w)
        if (s.child)
            if (Node* r = findEmbed(*s.child, name, index)) return r;
    return nullptr;
}

bool Gui::findWidget(Node& n, const std::string& name, Hit& out, bool deep) {
    if (!n.view) return false;
    for (size_t i = 0; i < n.w.size(); ++i)
        if (n.view->widgets[i].name == name) { out = {&n, (int)i, gen_}; return true; }
    if (deep)
        for (auto& s : n.w)
            if (s.child && findWidget(*s.child, name, out, true)) return true;
    return false;
}

Node* Gui::nodeAt(const std::string& path) {
    Node* n = &root_;
    for (size_t pos = 0; pos < path.size() && n;) {
        size_t e = std::min(path.find('/', pos), path.size());
        std::string seg = path.substr(pos, e - pos);
        pos = e + 1;
        Node* next = nullptr;
        for (size_t i = 0; n->view && i < n->w.size() && !next; ++i)
            if (n->w[i].child && n->view->widgets[i].name == seg) next = n->w[i].child.get();
        n = next;
    }
    return n;
}

// The node the embed named stack shows, if it shows view with those vars (vars it does not list are ignored).
Node* Gui::shownIn(const std::string& stack, const std::string& view, const Vars& vars) const {
    int k;
    Node* p = const_cast<Gui*>(this)->findEmbed(const_cast<Node&>(root_), stack, &k);
    Node* shown = p ? p->w[k].child.get() : nullptr;
    if (!shown || shown->viewName != view) return nullptr;
    for (auto& kv : vars)
        if (std::find(shown->vars.begin(), shown->vars.end(), kv) == shown->vars.end()) return nullptr;
    return shown;
}

// ---- conditions, flow, fit, animation and scrolling ---------------------------------------------

int Gui::condParam(const Node& n, const Cond& c) const { return c.param.empty() ? -1 : state_.indexOf(subst(n, c.param)); }

// Params compare plain values; a var compares as text for equals / notEquals and as a number for
// atLeast / atMost. An unknown param satisfies only notEquals, a var that is not a number neither
// atLeast nor atMost.
bool Gui::test(const Node& n, const Cond& c, int p) const {
    if (c.op == Cond::None) return true;
    if (c.op == Cond::Shows) return shownIn(c.stack, c.view, c.vars) != nullptr;
    if (c.op == Cond::Not) {
        const Cond& part = c.parts.front();
        return !test(n, part);
    }
    if (c.op == Cond::All || c.op == Cond::Any) {   // nested parts resolve their params here
        for (auto& part : c.parts)
            if (test(n, part) != (c.op == Cond::All)) return c.op == Cond::Any;
        return c.op == Cond::All;
    }
    double v = 0;
    if (!c.var.empty()) {
        const std::string* s = lookup(n, c.var);
        std::string t = s ? *s : "";
        if (c.op == Cond::Set) return !t.empty();
        if (c.op == Cond::Equals || c.op == Cond::NotEquals) return (t == c.text) == (c.op == Cond::Equals);
        const char* q = t.c_str();
        if (!parseNumber(q, q + t.size(), v)) return false;
    } else if (p < 0) {
        return c.op == Cond::NotEquals;
    } else {
        v = state_.get(p);
    }
    double ref = c.op == Cond::Set ? state_.def(p).min : c.value, eps = 1e-9 * std::max(1.0, std::fabs(ref));
    switch (c.op) {
    case Cond::Set: return std::fabs(v - ref) > eps;
    case Cond::Equals: return std::fabs(v - ref) <= eps;
    case Cond::NotEquals: return std::fabs(v - ref) > eps;
    case Cond::AtLeast: return v >= ref - eps;
    case Cond::AtMost: return v <= ref + eps;
    default: return true;
    }
}

// Also passes each embed's enabled state down: a disabled embed disables everything inside it. In
// a view with "animate" a widget that appears grows from nothing and one that hides shrinks first.
bool Gui::conds(Node& n, bool anim) {
    bool moved = false;
    for (size_t i = 0; n.view && i < n.w.size(); ++i) {
        const Widget& w = n.view->widgets[i];
        Inst& s = n.w[i];
        bool shown = test(n, w.showIf, s.cond[0]), on = test(n, w.enableIf, s.cond[1]);
        if (shown != (s.shown && !s.hiding)) {
            moved = true;
            if (anim && n.view->animate > 0) {
                if (shown && !s.shown) s.animH = 0;
                if (!shown && s.animH < 0) s.animH = s.r.h;
                s.shown = true;
                s.hiding = !shown;
                animating_ = true;
            } else {
                s.shown = shown;
                s.hiding = false;
                s.animH = -1;
            }
        }
        if (on != s.enabled) { s.enabled = on; invalidate(rectOf(n, (int)i) & n.clip); }
        if (!s.child) continue;
        bool inside = enabled(n, (int)i);
        if (inside != s.child->enabled) { s.child->enabled = inside; invalidate(rectOf(n, (int)i) & n.clip); }
        moved |= conds(*s.child, anim);
    }
    return moved;
}

void Gui::update() {
    if (conds(root_, true)) relayout();
}

// A root view with "fit" makes the window the bounding box of its visible widgets.
void Gui::relayout() {
    flow(root_);
    if (modalBox_ >= 0 && !modalShown_.empty()) {   // the modal centred over the window, which grows to hold it
        const View* mv = skin_->view(modalShown_);
        int bw, bh, m = skin_->dp(16);
        contentSize(bw, bh);
        int mw = mv ? mv->w : 0, mh = mv ? mv->h : 0, W = std::max(bw, mw + 2 * m), H = std::max(bh, mh + 2 * m);
        if (popup_) W = bw, H = bh;   // in a window of its own: the veil over this one as it is
        root_.w[modalVeil_].r = {0, 0, W, H};
        root_.w[modalBox_].r = {(W - mw) / 2, (H - mh) / 2, mw, mh};
    }
    if (root_.view && root_.view->fit) {
        int w = 1, h = 1;
        for (auto& s : root_.w)
            if (visible(s)) { w = std::max(w, s.r.x + s.r.w); h = std::max(h, s.r.y + s.r.h); }
        if (w != w_ || h != h_) {
            w_ = w;
            h_ = h;
            canvas_.assign((size_t)w_ * h_, 0);
            dirty_ = {};
            resizeWindow();
        }
    }
    place(root_, 0, 0, {0, 0, w_, h_});
    invalidateAll();
}

void Gui::contentSize(int& w, int& h) const {
    w = root_.view->w, h = root_.view->h;
    if (!root_.view->fit) return;
    w = h = 1;
    for (size_t i = 0; i < root_.w.size(); ++i)
        if ((int)i != modalVeil_ && (int)i != modalBox_ && visible(root_.w[i]))
            w = std::max(w, root_.w[i].r.x + root_.w[i].r.w), h = std::max(h, root_.w[i].r.y + root_.w[i].r.h);
}

int Gui::fullHeight(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    const Inst& s = n.w[i];
    return w.fit && s.child && s.child->view ? s.child->h : w.rect.h;
}

// How high a page is that an embed fits itself to: as high as the picture that fills it, where the two differ only by
// rounding. The page rounds its own height, a picture cut from the window the two edges it has there.
static int fittedHeight(const Skin& skin, const View& v) {
    if (skin.scale == 1 || v.fill.image < 0) return v.h;
    const Image& img = skin.images[(size_t)v.fill.image];
    const int h = img.tile(0).h;
    return !img.sliced && std::abs(h - v.h) == 1 ? h : v.h;
}

// Each widget's rect: its own, the size of the view it shows ("fit"), its animated height; then
// "flow": "column" stacks the visible ones in file order from the first widget's y.
void Gui::flow(Node& n) {
    if (!n.view) return;
    for (size_t i = 0; i < n.w.size(); ++i) {
        const Widget& w = n.view->widgets[i];
        Inst& s = n.w[i];
        s.r = w.rect;
        if (s.child) {
            flow(*s.child);
            if (w.fit && s.child->view) {
                if (!s.child->view->flow) s.child->h = fittedHeight(*skin_, *s.child->view);
                s.r.w = s.child->view->w;
                s.r.h = s.child->h;
            }
        }
        if (s.animH >= 0) s.r.h = std::min(s.animH, s.r.h);
    }
    if (!n.view->flow) {
        n.h = n.view->h;
        return;
    }
    int y = n.w.empty() ? 0 : n.view->widgets[0].rect.y, count = 0;
    for (auto& s : n.w)
        if (visible(s)) {
            if (count++) y += n.view->gap;
            s.r.y = y;
            y += s.r.h;
        }
    n.h = y;
}

// One 30 Hz frame of animated flow: each animating widget grows or shrinks by its view's step
// (the rack: min(h + 25, full) opening, max(h, 25) - 25 closing); a scroll with "follow" keeps a
// growing widget inside the view.
void Gui::animate() {
    bool any = false;
    std::vector<std::pair<Node*, int>> growing;
    std::function<void(Node&)> step = [&](Node& n) {
        for (size_t i = 0; n.view && i < n.w.size(); ++i) {
            Inst& s = n.w[i];
            if (s.animH >= 0) {
                int full = fullHeight(n, (int)i), by = std::max(1, n.view->animate);
                if (s.hiding) {
                    s.animH = std::max(s.animH, by) - by;
                    if (s.animH == 0) { s.shown = false; s.hiding = false; s.animH = -1; }
                } else {
                    s.animH = std::min(s.animH + by, full);
                    if (s.animH >= full) s.animH = -1;
                    else growing.push_back({&n, (int)i});
                }
                any = any || s.animH >= 0;
            }
            if (s.child) step(*s.child);
        }
    };
    step(root_);
    animating_ = any;
    relayout();
    for (auto& g : growing) {
        Node* view = g.first;
        Node* p = view->parent;
        if (!p) continue;
        for (size_t k = 0; k < p->w.size(); ++k) {
            if (p->w[k].child.get() != view || !p->view->widgets[k].scroll.follow) continue;
            const Rect& r = view->w[g.second].r;
            int s = p->w[k].scroll, h = rectOf(*p, (int)k).h;
            if (r.y + r.h > s + h) s = r.y + r.h - h;
            if (r.y < s) s = r.y;
            setScroll(*p, (int)k, s);
        }
    }
}

void Gui::place(Node& n, int x, int y, Rect clip) {
    n.x = x;
    n.y = y;
    n.clip = clip;
    for (size_t i = 0; n.view && i < n.w.size(); ++i)
        if (n.w[i].child) placeChild(n, (int)i);
}

void Gui::placeChild(Node& n, int i) {
    Inst& s = n.w[i];
    Rect r = rectOf(n, i), content = r;
    int range = n.view->widgets[i].scroll.width > 0 ? std::max(0, s.child->h - r.h) : 0;
    s.scroll = std::clamp(s.scroll, 0, range);
    content.w -= bar(n, i).w;
    place(*s.child, r.x, r.y - s.scroll, n.clip & content);
}

int Gui::contentHeight(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    if (n.w[i].child) return n.w[i].child->h;
    if (w.kind == Kind::List) return listGeom(n, i).height(listRows(n, i));
    if (w.kind == Kind::Textbox && w.scroll.width > 0 && w.text.font >= 0) {   // its lines, wrapped beside its bar (shown or not)
        const Inst& s = n.w[i];
        const Rect r = rectOf(n, i);
        const int width = r.w - w.pad[0] - w.pad[2] - std::min(w.scroll.width, r.w);
        const uint64_t rev = s.key.empty() ? 0 : state_.dataRevision(s.key);
        if (s.textHeight < 0 || s.textRev != rev || s.textWidth != width) {   // laid out again only when its text or width changes
            const Font& f = skin_->fonts[w.text.font];
            const std::string text = !s.key.empty() && state_.hasData(s.key) ? state_.data(s.key) : s.text;
            s.textHeight = w.text.markdown ? markdownHeight(markdownLines(skin_->fonts, text, width, w.text.font, w.text.headingFont, w.text.boldFont))
                                           : (int)textLines(f, text, width, w.multiline || w.text.wrap, w.text.wrap).size() * f.height;
            s.textRev = rev;
            s.textWidth = width;
        }
        return s.textHeight + w.pad[1] + w.pad[3];
    }
    return 0;
}

// A grid has as many columns as fit in its width less the scroll bar's, shown or not, so that how many fit
// never turns on whether the bar shows (which turns on the height, which turns on how many fit).
Gui::ListGeom Gui::listGeom(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    const Rect r = rectOf(n, i);
    ListGeom g;
    g.x = r.x;
    g.y = r.y;
    const int on = w.gridParam.empty() ? -1 : state_.indexOf(subst(n, w.gridParam));
    g.grid = w.gridW > 0 && (on < 0 || state_.get((size_t)on) > 0);
    if (g.grid) {
        g.cellW = w.gridW;
        g.cellH = w.gridH;
        g.pitchX = w.gridW + w.gridGap;
        g.pitchY = w.gridH + w.gridGap;
        const int room = r.w - (w.scroll.width > 0 ? std::min(w.scroll.width, r.w) : 0);
        g.across = std::max(1, (room + w.gridGap) / g.pitchX);
        g.lines = std::max({1, (r.h + w.gridGap) / g.pitchY, (listRows(n, i) + g.across - 1) / g.across});
    } else {
        g.cellW = g.pitchX = std::max(1, r.w);
        g.cellH = w.rowHeight;
        g.pitchY = std::max(1, w.rowHeight + w.rowGap);
    }
    return g;
}

Rect Gui::bar(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    if (w.scroll.width <= 0 || (w.kind != Kind::List && w.kind != Kind::Textbox && !n.w[i].child)) return {};
    Rect r = rectOf(n, i);
    if (!w.scroll.always && contentHeight(n, i) <= r.h) return {};
    int bw = std::min(w.scroll.width, r.w);
    return {r.x + r.w - bw, r.y, bw, r.h};
}

// The thumb's length is in proportion to the part shown, and at least the bar's width.
Rect Gui::thumb(const Node& n, int i) const {
    Rect b = bar(n, i);
    if (b.empty()) return b;
    int total = std::max(contentHeight(n, i), b.h), range = total - b.h;
    int th = std::clamp((int)((long long)b.h * b.h / total), std::min(b.w, b.h), b.h);
    return {b.x, b.y + (range > 0 ? (int)((long long)(b.h - th) * n.w[i].scroll / range) : 0), b.w, th};
}

void Gui::setScroll(Node& n, int i, int pixels) {
    Inst& s = n.w[i];
    int old = s.scroll;
    s.scroll = std::clamp(pixels, 0, std::max(0, contentHeight(n, i) - rectOf(n, i).h));
    if (s.child) placeChild(n, i);
    if (s.scroll == old) return;
    invalidate(rectOf(n, i) & n.clip);
    if (s.child) saveUi();
}

// An embed with scroll "reveal" centres the first radio button inside it that is on (a chooser's
// current choice), after an action changes pages or vars.
void Gui::reveal(Node& n) {
    for (size_t i = 0; n.view && i < n.w.size(); ++i) {
        Inst& s = n.w[i];
        if (!s.child) continue;
        const Node& c = *s.child;
        for (size_t k = 0; n.view->widgets[i].scroll.reveal && c.view && k < c.w.size(); ++k) {
            const Action& a = c.view->widgets[k].action;
            if (a.type == Action::Value && c.w[k].param >= 0 && state_.get(c.w[k].param) == a.amount) {
                setScroll(n, (int)i, c.w[k].r.y + c.w[k].r.h / 2 - rectOf(n, (int)i).h / 2);
                break;
            }
        }
        reveal(*s.child);
    }
}

// The innermost embed or list under the point whose content is taller than it.
Hit Gui::scroller(Node& n, int x, int y) {
    if (!n.view || !n.clip.contains(x, y)) return {};
    for (auto it = n.view->order.rbegin(); it != n.view->order.rend(); ++it) {
        const Widget& w = n.view->widgets[*it];
        Inst& s = n.w[*it];
        if (!visible(s) || !rectOf(n, *it).contains(x, y)) continue;
        if (w.kind == Kind::Veil) return {};   // nothing behind a veil (a modal's) scrolls
        bool tall = contentHeight(n, *it) > rectOf(n, *it).h;
        if (w.kind == Kind::List || w.kind == Kind::Textbox) {
            if (tall) return {&n, *it, gen_};
            continue;
        }
        if (!s.child) continue;
        if (!enabled(n, *it)) return {};
        if (Hit h = scroller(*s.child, x, y)) return h;
        if (w.scroll.width > 0 && tall) return {&n, *it, gen_};
    }
    return {};
}

// ---- values -------------------------------------------------------------------------------------

double Gui::plain(const Node& n, int i, int which) const {
    const Inst& s = n.w[i];
    int p = which ? s.param2 : s.param;
    return p >= 0 ? state_.get(p) : which ? s.local2 : s.local;
}

double Gui::norm(const Node& n, int i, int which) const {
    const Inst& s = n.w[i];
    int p = which ? s.param2 : s.param;
    if (p >= 0) return state_.toNormal(p, state_.get(p));
    const Widget& w = n.view->widgets[i];
    double v = which ? s.local2 : s.local;
    if (w.kind == Kind::Custom) return std::clamp(v, 0.0, 1.0);   // pads keep 0..1 locally
    return w.rangeMax == w.rangeMin ? 0 : std::clamp((v - w.rangeMin) / (w.rangeMax - w.rangeMin), 0.0, 1.0);
}

int Gui::stepsOf(const Node& n, int i) const {
    int p = n.w[i].param;
    return p >= 0 ? state_.def(p).steps : n.view->widgets[i].steps;
}

int Gui::index(const Node& n, int i) const {
    const Inst& s = n.w[i];
    if (s.param < 0) return (int)std::lround(s.local);
    int steps = state_.def(s.param).steps;
    double t = state_.toNormal(s.param, state_.get(s.param));
    return steps > 0 ? (int)std::lround(t * steps) : t >= 0.5 ? 1 : 0;
}

void Gui::setPlain(const Hit& h, double v, int which) {
    Inst& s = inst(h);
    int p = which ? s.param2 : s.param;
    if (p >= 0) {
        double old = state_.get(p);
        state_.set(p, v);
        if (state_.get(p) != old && host_ && state_.def(p).host) host_->edit(p, state_.get(p));
        for (int m : which ? std::vector<int>() : s.mirror) {   // "mirror": the same normalized value
            double before = state_.get(m);
            state_.set(m, state_.fromNormal(m, state_.toNormal(p, state_.get(p))));
            if (state_.get(m) != before && host_ && state_.def(m).host) host_->edit(m, state_.get(m));
        }
        for (int q : editAllParams(h, which)) {   // "editAll": the same value at every listed var value
            double before = state_.get(q);
            state_.set(q, state_.get(p));
            if (state_.get(q) != before && host_ && state_.def(q).host) host_->edit(q, state_.get(q));
        }
    } else {
        const Widget& w = wid(h);
        if (w.kind == Kind::Dial || w.kind == Kind::Number) {
            v = std::clamp(v, std::min(w.rangeMin, w.rangeMax), std::max(w.rangeMin, w.rangeMax));
            if (w.steps > 0 && w.rangeMax != w.rangeMin)
                v = w.rangeMin + std::round((v - w.rangeMin) / (w.rangeMax - w.rangeMin) * w.steps) * (w.rangeMax - w.rangeMin) / w.steps;
        }
        (which ? s.local2 : s.local) = v;
    }
    invalidate(rectOf(*h.node, h.i));
    sendMidi(h);
    update();
}

void Gui::setNorm(const Hit& h, double t, int which) {
    t = std::clamp(t, 0.0, 1.0);
    int p = which ? inst(h).param2 : inst(h).param;
    const Widget& w = wid(h);
    setPlain(h, p >= 0 ? state_.fromNormal(p, t) : w.kind == Kind::Custom ? t : w.rangeMin + t * (w.rangeMax - w.rangeMin), which);
}

// A number's steppers: the skin's "steppers" for the plate it is drawn on, unless it opts out or takes no input.
const Skin::Stepper* Gui::stepperOf(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    if (w.kind != Kind::Number || !w.stepper || w.fill.image < 0 || (!w.dragOn && !w.editable)) return nullptr;
    auto it = skin_->steppers.find(w.fill.image);
    return it == skin_->steppers.end() || 2 * it->second.width >= n.w[i].r.w ? nullptr : &it->second;
}

void Gui::stepNumber(const Hit& h, int dir) {
    const Widget& w = wid(h);
    int p = inst(h).param;
    double lo = p >= 0 ? state_.def(p).min : std::min(w.rangeMin, w.rangeMax), hi = p >= 0 ? state_.def(p).max : std::max(w.rangeMin, w.rangeMax);
    int steps = p >= 0 ? state_.def(p).steps : w.steps;
    double unit = (hi - lo) / (steps > 0 ? steps : 100);
    if (w.hasRange && p >= 0) lo = std::max(lo, std::min(w.rangeMin, w.rangeMax)), hi = std::min(hi, std::max(w.rangeMin, w.rangeMax));
    double v = plain(*h.node, h.i) + dir * unit;
    if (p >= 0 && v > state_.def(p).skip[0] && v < state_.def(p).skip[1]) v = state_.def(p).skip[dir > 0];   // a step into "skip" lands past it
    setPlain(h, std::clamp(v, lo, hi));
}

void Gui::setParam(int p, double v) {
    if (p < 0) return;
    bool host = host_ && state_.def(p).host;
    double old = state_.get(p);
    if (host) host_->beginEdit(p);
    state_.set(p, v);
    if (host && state_.get(p) != old) host_->edit(p, state_.get(p));
    if (host) host_->endEdit(p);
    update();
}

void Gui::setParams(const std::vector<std::pair<int, double>>& values) {
    std::vector<int> gesture;
    for (auto& pv : values)
        if (pv.first >= 0 && host_ && state_.def(pv.first).host && std::find(gesture.begin(), gesture.end(), pv.first) == gesture.end()) {
            host_->beginEdit(pv.first);
            gesture.push_back(pv.first);
        }
    for (auto& pv : values) {
        if (pv.first < 0) continue;
        double old = state_.get(pv.first);
        state_.set(pv.first, pv.second);
        if (host_ && state_.def(pv.first).host && state_.get(pv.first) != old) host_->edit(pv.first, state_.get(pv.first));
    }
    for (int q : gesture) host_->endEdit(q);
    update();
}

void Gui::beginParams(const std::vector<int>& ps) {
    for (int p : ps)
        if (p >= 0 && host_ && state_.def(p).host && std::find(editing_.begin(), editing_.end(), p) == editing_.end()) {
            host_->beginEdit(p);
            editing_.push_back(p);
        }
}

// Outside a gesture this is the same as setParam.
void Gui::editParam(int p, double v) {
    if (std::find(editing_.begin(), editing_.end(), p) == editing_.end()) {
        setParam(p, v);
        return;
    }
    double old = state_.get(p);
    state_.set(p, v);
    if (state_.get(p) != old) host_->edit(p, state_.get(p));
    update();
}

double Gui::defaultOf(const Hit& h, int which) const {
    int p = which ? inst(h).param2 : inst(h).param;
    if (p >= 0) return state_.def(p).def;
    const Widget& w = wid(h);
    return w.kind == Kind::Custom ? w.value : w.def;
}

// "editAll": while its param is on, a widget whose param template holds {var} writes the params
// of every listed value of the var (the current one included), in the same gesture.
std::vector<int> Gui::paramsFor(const Node& n, const std::string& tpl) const {
    std::vector<int> out;
    auto add = [&](const std::string& t) {
        int q = state_.indexOf(subst(n, t));
        if (q >= 0 && std::find(out.begin(), out.end(), q) == out.end()) out.push_back(q);
    };
    int on = skin_->editAllParam.empty() ? -1 : state_.indexOf(skin_->editAllParam);
    std::string var = "{" + skin_->editAllVar + "}";
    if (on < 0 || state_.get(on) <= state_.def(on).min || tpl.find(var) == std::string::npos) {
        add(tpl);
        return out;
    }
    for (auto& v : skin_->editAllValues) {
        std::string t = tpl;
        for (size_t pos; (pos = t.find(var)) != std::string::npos;) t.replace(pos, var.size(), v);
        add(t);
    }
    return out;
}

// The params besides the widget's own that an edit of it writes under "editAll".
std::vector<int> Gui::editAllParams(const Hit& h, int which) const {
    const Widget& w = wid(h);
    const std::string& tpl = which ? (w.params.size() > 1 ? w.params[1] : std::string()) : (w.params.empty() ? w.param : w.params[0]);
    std::vector<int> out = tpl.empty() ? std::vector<int>() : paramsFor(*h.node, tpl);
    int self = which ? inst(h).param2 : inst(h).param;
    out.erase(std::remove(out.begin(), out.end(), self), out.end());
    return out;
}

// Only host params reach the host; host: false ones live in State alone.
void Gui::begin(const Hit& h) {
    std::vector<int> ps = {inst(h).param, inst(h).param2};
    ps.insert(ps.end(), inst(h).mirror.begin(), inst(h).mirror.end());
    for (int which : {0, 1})
        for (int q : editAllParams(h, which)) ps.push_back(q);
    for (int p : ps)
        if (p >= 0 && host_ && state_.def(p).host && std::find(editing_.begin(), editing_.end(), p) == editing_.end()) {
            host_->beginEdit(p);
            editing_.push_back(p);
        }
}

void Gui::end() {
    for (int p : editing_) host_->endEdit(p);
    editing_.clear();
}

// A dial with "midi" plays its value as pitch bend (14 bits) or a controller (7 bits), on change.
void Gui::sendMidi(const Hit& h) {
    const Widget& w = wid(h);
    if (w.kind != Kind::Dial || w.midi < 0) return;
    double t = norm(*h.node, h.i);
    int v = (int)std::lround(t * (w.midi == 128 ? 16383 : 127));
    Inst& s = inst(h);
    if (v == s.sent) return;
    s.sent = v;
    uint8_t m[3] = {0xe0, (uint8_t)(v & 127), (uint8_t)(v >> 7)};
    if (w.midi < 128) { m[0] = 0xb0; m[1] = (uint8_t)w.midi; m[2] = (uint8_t)v; }
    state_.pushMidi(m, 3);
}

// Incoming MIDI of a dial's kind moves it like a drag would (without sending it back).
void Gui::midiToDials(Node& n) {
    for (size_t i = 0; n.view && i < n.w.size(); ++i) {
        const Widget& w = n.view->widgets[i];
        Inst& s = n.w[i];
        if (s.child) midiToDials(*s.child);
        if (w.kind != Kind::Dial || w.midi < 0 || !visible(s)) continue;
        Hit h{&n, (int)i, gen_};
        if (pressed(h)) continue;
        int v = w.midi == 128 ? state_.pitchBend() + 8192 : state_.cc(w.midi);
        if (v < 0 || v == s.sent) continue;
        s.sent = v;
        begin(h);
        setNorm(h, v / (w.midi == 128 ? 16383.0 : 127.0));
        end();
    }
}

// ---- painting -----------------------------------------------------------------------------------

void Gui::invalidate(Rect r) {
    r = r & Rect{0, 0, w_, h_};
    if (r.empty()) return;
    dirty_ = dirty_ | r;
    if (window) platformInvalidate(window, r);
}

const std::vector<uint32_t>& Gui::pixels() {
    if (!dirty_.empty()) {
        Canvas c{canvas_.data(), w_, h_, dirty_};
        dirty_ = {};
        for (int y = c.clip.y; y < c.clip.y + c.clip.h; ++y) std::fill_n(&canvas_[(size_t)y * w_ + c.clip.x], c.clip.w, 0u);
        paint(c, root_);   // the focused control's ring with it (paint)
        if (learnOn_ && live(learnTarget_)) {   // the MIDI learn target's outline
            Rect saved = c.clip;
            c.clip = c.clip & learnTarget_.node->clip;
            outline(c, rectOf(*learnTarget_.node, learnTarget_.i), skin_->learnOutline, skin_->lw());
            c.clip = saved;
        }
        if (!tipShown_.empty()) paintTip(c);
        if (rowDrag_.on) {   // rows dragged: what they would land on outlined, and the ghost by the pointer
            if (rowDrag_.takes && !rowDrag_.mark.empty()) outline(c, rowDrag_.mark, skin_->focusOutline, skin_->lw());
            if (!rowDrag_.text.empty()) paintBox(c, rowDrag_.ghost, rowDrag_.text);
        }
        for (auto& m : menus_) paintMenu(c, m);
    }
    return canvas_;
}

// Fills and widget artwork go through the skin's surface (skin.json "surface"); text never does.
void Gui::drawFill(Canvas& c, const Fill& f, Rect r, int tile, bool stretch) {
    if (f.image >= 0) drawImage(c, skin_->images[f.image], f.tile >= 0 ? f.tile : tile, r, stretch, surf(), f.tint, f.same);
    else if (f.hasColour) fillRect(c, r, f.colour, surf());
}

void Gui::drawCaption(Canvas& c, const Text& t, const std::string& s, Rect r, const int pad[4], int dx, int dy, bool multiline, int font) {
    if (font < 0) font = t.font;
    if (s.empty() || font < 0) return;
    Rect tr{r.x + pad[0] + dx, r.y + pad[1] + dy, r.w - pad[0] - pad[2], r.h - pad[1] - pad[3]};
    if (t.markdown) return drawMarkdown(c, skin_->fonts, markdownLines(skin_->fonts, s, tr.w, font, t.headingFont, t.boldFont), tr);
    drawText(c, skin_->fonts[font], s, tr, t.align, t.valign, multiline || t.wrap, t.wrap);
}

// A colour a kind reads where it draws: "#rrggbbaa", or "@name" from skin.json's "colours" with the
// widget's {vars} resolved first, so "@op{op}" follows the operator shown.
uint32_t Gui::colour(const Node& n, const std::string& s, uint32_t def) const {
    if (s.size() < 2 || s[0] != '@') return parseColour(s, def);
    return parseColour(paletteColour(skin_->colours, subst(n, s)), def);
}

void Gui::light(std::vector<int> ps) {
    ps.erase(std::remove(ps.begin(), ps.end(), -1), ps.end());
    std::sort(ps.begin(), ps.end());
    ps.erase(std::unique(ps.begin(), ps.end()), ps.end());
    if (ps == lit_) return;
    lit_ = std::move(ps);
    invalidateAll();
}

void Gui::paint(Canvas& c, Node& n) {
    if (!n.view) return;
    Rect saved = c.clip;
    c.clip = saved & n.clip;
    if (!c.clip.empty()) {
        drawFill(c, n.view->fill, {n.x, n.y, n.view->w, n.h}, 0);
        Rect inner = c.clip;
        // The focused control's ring, inside its rect, drawn once the control's layer is: what lies on a higher layer
        // (a status box over a list, a modal) covers it, as menus and tooltips do.
        bool ring = live(focus_) && focus_.node == &n && focusable(focus_);
        const int ringLayer = ring ? n.view->widgets[(size_t)focus_.i].layer : 0;
        auto drawRing = [&] {
            c.clip = inner;
            outline(c, rectOf(n, focus_.i), skin_->focusOutline, skin_->lw());
            ring = false;
        };
        for (int i : n.view->order) {
            if (ring && n.view->widgets[(size_t)i].layer > ringLayer) drawRing();
            Rect r = rectOf(n, i);
            c.clip = inner & r;
            if (!visible(n.w[i]) || c.clip.empty()) continue;
            if (faded(n, i)) paintFaded(c, n, i, r);
            else paintWidget(c, n, i, r);
        }
        if (ring) drawRing();
    }
    c.clip = saved;
}

bool Gui::activeAction(const Action& a) const {
    if (a.type == Action::Set) {
        for (auto& kv : a.vars) {
            const std::string* v = nullptr;
            for (auto& s : vars_)
                if (s.first == kv.first) v = &s.second;
            if (!v || *v != kv.second) return false;
        }
        return !a.vars.empty();
    }
    if (a.type != Action::Goto || !shownIn(a.stack, a.target, a.vars)) return false;
    for (auto& kv : a.set) {   // and every skin-wide var it sets holds that value
        const std::string* v = nullptr;
        for (auto& s : vars_)
            if (s.first == kv.first) v = &s.second;
        if (!v || *v != kv.second) return false;
    }
    return true;
}

bool Gui::active(const Node& n, int i) const { return activeAction(n.view->widgets[i].action); }

// A disabled control is drawn at the skin's opacity over what lies under it, unless it has a tile of its own
// for that. An embed is not: its controls fade one by one.
bool Gui::faded(const Node& n, int i) const {
    const Widget& w = n.view->widgets[(size_t)i];
    return skin_->disabledOpacity < 1.f && !enabled(n, i) && !w.disabledTile && w.kind != Kind::Embed;
}

void Gui::paintFaded(Canvas& c, Node& n, int i, Rect r) {
    const Rect k = c.clip;
    std::vector<uint32_t> under((size_t)k.w * k.h);
    for (int y = 0; y < k.h; ++y) std::copy_n(c.px + (size_t)(k.y + y) * c.w + k.x, k.w, under.begin() + (size_t)y * k.w);
    paintWidget(c, n, i, r);
    const uint32_t a = (uint32_t)std::lround(skin_->disabledOpacity * 256);
    for (int y = 0; y < k.h; ++y) {
        uint32_t* p = c.px + (size_t)(k.y + y) * c.w + k.x;
        const uint32_t* u = under.data() + (size_t)y * k.w;
        for (int x = 0; x < k.w; ++x) {
            uint32_t o = 0;
            for (int sh = 0; sh < 32; sh += 8) {
                const uint32_t top = p[x] >> sh & 0xff, bot = u[x] >> sh & 0xff;
                o |= ((bot * (256 - a) + top * a) >> 8) << sh;
            }
            p[x] = o;
        }
    }
}

bool Gui::enabled(const Node& n, int i) const { return n.enabled && !n.view->widgets[i].disabled && n.w[i].enabled; }

// Button paint: the strip holds [normal][pressed][hover] groups (each present only
// when flagged) plus a disabled tile; pressed wins over hover, the value clamps inside its group.
int Gui::buttonTile(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    if (w.fill.tile >= 0 || w.fill.image < 0) return std::max(w.fill.tile, 0);
    int tiles = skin_->images[w.fill.image].tiles;
    if (tiles < 2) return 0;
    if (!enabled(n, i) && w.disabledTile) return tiles - 1;
    int states = std::max(1, (tiles - (w.disabledTile ? 1 : 0)) / (1 + w.hoverTiles + w.pressedTiles));
    Hit me{const_cast<Node*>(&n), i};
    bool pressed = w.pressedTiles && live(press_) && press_ == me;
    bool hovered = w.hoverTiles && live(hover_) && hover_ == me;
    int group = pressed ? 1 : hovered ? 1 + w.pressedTiles : 0;
    return std::clamp(buttonValue(n, i), 0, states - 1) + states * group;
}

int Gui::plateTile(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    return onIf(n, i) || ((w.source == Widget::MidiIn || w.source == Widget::Modified) && sourceValue(w) == "1");
}

const Image* Gui::fading(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    if ((w.kind != Kind::Plate && w.kind != Kind::Button) || w.fill.image < 0 || w.fill.tile >= 0) return nullptr;
    const Image& img = skin_->images[w.fill.image];
    return img.tiles > 1 && (img.fade[0] > 0 || img.fade[1] > 0) ? &img : nullptr;
}

void Gui::drawState(Canvas& c, const Node& n, int i, const Fill& f, Rect r) {
    const int tile = n.view->widgets[i].kind == Kind::Plate ? plateTile(n, i) : buttonTile(n, i);   // a dropdown has a button's
    const Fade* s = n.w[i].fade.get();
    if (!fading(n, i) || tile > 1 || !s) return drawFill(c, f, r, tile);
    if (s->on != (tile == 1)) wantFrames();   // the next frame sets it going
    drawBetween(c, r, s->at, [&](Canvas& to, int t) { drawFill(to, f, r, t); });
}

bool Gui::onIf(const Node& n, int i) const {
    const Cond& c = n.view->widgets[i].onIf;
    return c.op != Cond::None && test(n, c);
}

int Gui::buttonValue(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    return w.onIf.op != Cond::None ? onIf(n, i)
         : w.source == Widget::MidiIn || w.source == Widget::Modified ? sourceValue(w) == "1"
         : w.action.type == Action::Goto || w.action.type == Action::Set ? active(n, i)
         : w.action.type == Action::Value ? n.w[i].param >= 0 && state_.get(n.w[i].param) == w.action.amount
         : w.action.type == Action::Scale && w.action.amount > 0 ? std::fabs(w.action.amount - chosenScale_) < 1e-9
         : w.action.type == Action::Step ? 0 : index(n, i);
}

// What a "source" shows: CPU load in percent or the voice count as text, MIDI activity or the
// modified state as "0" / "1".
std::string Gui::sourceValue(const Widget& w) const {
    switch (w.source) {
    case Widget::Cpu: return formatInt(w.format.empty() ? "%d" : w.format, (int)std::lround(state_.load() * 100));
    case Widget::MidiIn: return Clock::now() < midiUntil_ ? "1" : "0";
    case Widget::Modified: return state_.modified() ? "1" : "0";
    case Widget::Voices: return state_.voices() < 0 ? "" : formatInt(w.format.empty() ? "%d" : w.format, state_.voices());
    case Widget::Scale: return formatNumber("%g", chosenScale_) + "x";
    default: return "";
    }
}

// Plates and textboxes: the status line when they show it, a runtime value, text data, their text.
std::string Gui::shownText(Node& n, int i) {
    const Widget& w = n.view->widgets[i];
    Inst& s = n.w[i];
    if (w.source == Widget::Cpu || w.source == Widget::Voices || w.source == Widget::Scale) return s.data = sourceValue(w);
    s.stored = !s.key.empty() && state_.hasData(s.key);
    s.data = s.stored ? state_.data(s.key) : std::string();
    if (w.status && !status_.empty()) return status_;
    const std::string& text = s.stored ? s.data : s.text;
    return text.empty() && !w.empty.empty() ? withData(n, w.empty) : text;
}

// "valueText": the table's cell [row][col], each index fixed, a param's value, or else v (the widget's
// value) less "first". Null when there is none.
const Json& Gui::valueCell(const Node& n, int i, double v) const {
    const Widget::ValueText& vt = n.view->widgets[i].valueText;
    if (vt.table.empty()) return skin_->table("");
    Hit h{const_cast<Node*>(&n), i, gen_};
    auto index = [&](int fixed, const std::string& param) -> long {
        if (fixed >= 0) return fixed;
        int p = param.empty() ? -1 : paramOf(h, param);
        return std::lround(p >= 0 ? state_.get(p) : v - vt.first);
    };
    long r = index(vt.row, vt.rowParam), c = index(vt.col, vt.colParam);
    return r >= 0 && c >= 0 ? skin_->table(vt.table)[(size_t)r][(size_t)c] : skin_->table("");
}

// "valueText" "alt": the other reading of x, the number the widget shows otherwise, and back
static double altReading(const Widget::ValueText::Alt& a, double x) {
    if (a.reciprocal != 0) return x != 0 ? a.reciprocal / x : 0;
    return a.multiply != 0 ? x * a.multiply : x;
}
static double altBack(const Widget::ValueText::Alt& a, double y) {
    if (a.reciprocal != 0) return y != 0 ? a.reciprocal / y : 0;
    return a.multiply != 0 ? y / a.multiply : y;
}

// A table cell, a label or typed text as a number: "4.0k" and "4.0 kHz" are 4000. False when it does not start with one.
static bool cellNumber(const std::string& s, double& x) {
    const char* p = s.c_str();
    const char* end = p + s.size();
    while (p < end && *p == ' ') ++p;
    if (!parseNumber(p, end, x)) return false;
    while (p < end && *p == ' ') ++p;
    if (p < end && (*p == 'k' || *p == 'K')) x *= 1000;
    return true;
}

bool Gui::altShown(const Node& n, int i) const {
    const Cond& c = n.view->widgets[i].valueText.alt.when;
    return c.op != Cond::None && test(n, c, c.param.empty() ? -1 : state_.indexOf(subst(n, c.param)));
}

// Typed text back into the widget's value through its "valueText": the alt reading undone, then the scale, or
// among the values the widget takes the table's cell that reads the same, else the nearest by number. A param
// whose labels are all numbers reads the same way. False otherwise, and the text is the plain value.
bool Gui::typedValue(const Node& n, int i, const std::string& t, double& v) const {
    const Widget& w = n.view->widgets[i];
    const Widget::ValueText& vt = w.valueText;
    const bool alt = altShown(n, i);
    const ParamDef* labelled = vt.scale == 0 && vt.table.empty() && w.format.empty() && n.w[i].param >= 0 ? &state_.def(n.w[i].param) : nullptr;
    if (labelled) {
        double y;
        if (labelled->labels.empty() || labelled->max - labelled->min != labelled->steps) return false;
        for (auto& l : labelled->labels)
            if (!cellNumber(l, y)) return false;
    } else if (vt.scale == 0 && vt.table.empty()) {
        return false;
    }
    double x = 0;
    const bool number = cellNumber(t, x);
    if (alt) {
        if (!number) return false;
        x = altBack(vt.alt, x);
    }
    const int p = n.w[i].param;
    double lo = p >= 0 ? state_.def(p).min : w.rangeMin, hi = p >= 0 ? state_.def(p).max : w.rangeMax;
    if (w.hasRange) lo = std::max(lo, std::min(w.rangeMin, w.rangeMax)), hi = std::min(hi, std::max(w.rangeMin, w.rangeMax));
    if (vt.scale != 0 && vt.table.empty()) {
        if (!number) return false;
        v = std::clamp(x / vt.scale, lo, hi);
        return true;
    }
    bool found = false;
    double best = 0;
    for (double c = std::ceil(lo); c <= hi; c += 1) {
        const size_t k = labelled ? (size_t)(c - labelled->min) : 0;
        const std::string cell = !labelled ? valueCell(n, i, c).str() : k < labelled->labels.size() ? labelled->labels[k] : "";
        double y;
        if (!alt && !t.empty() && cell == t) {
            v = c;
            return true;
        }
        if (number && cellNumber(cell, y) && (!found || std::fabs(y - x) < best)) {
            best = std::fabs(y - x);
            v = c;
            found = true;
        }
    }
    return found;
}

// A dial's "arc": its value as a lit stretch of the knob's rim, from 0 where the range holds it, else the minimum.
static void drawArc(Canvas& c, Rect r, const Widget& w, double lo, double hi, double v, uint32_t col) {
    const double from = lo < 0 && hi > 0 ? -lo / (hi - lo) : 0, sweep = w.json["arcSweep"].num(270) * 3.14159265358979 / 180;
    const double width = std::max(2.0, r.w * 0.07), radius = std::min(r.w, r.h) / 2.0 - width / 2;
    const int steps = (int)std::ceil(std::fabs(v - from) * sweep * radius / 3);   // a joint every three pixels
    std::vector<std::pair<double, double>> pts;
    for (int k = 0; k <= steps && steps > 0; ++k) {
        const double a = (from + (v - from) * k / steps - 0.5) * sweep;
        pts.emplace_back(r.x + r.w / 2.0 + radius * std::sin(a), r.y + r.h / 2.0 - radius * std::cos(a));
    }
    drawPolyline(c, pts, col, width);
}

std::string Gui::numberText(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    double v = plain(n, i);
    if (w.clampShown && w.hasRange) v = std::clamp(v, std::min(w.rangeMin, w.rangeMax), std::max(w.rangeMin, w.rangeMax));
    if (w.hasZeroText && v == 0) return w.zeroText;
    const Widget::ValueText& vt = w.valueText;
    const char* altFormat = safeFormat(vt.alt.format) ? vt.alt.format.c_str() : "%g";
    if (vt.scale != 0 && vt.table.empty()) {   // "valueText" scaled: value * scale through its format
        if (altShown(n, i)) return formatNumber(altFormat, altReading(vt.alt, v * vt.scale));
        return formatNumber(safeFormat(vt.format) ? vt.format.c_str() : "%g", v * vt.scale);
    }
    const Json& cell = valueCell(n, i, v);
    if (cell.type == Json::String && !cell.s.empty()) {   // "valueText" from a table, else the plain number
        double x;
        if (altShown(n, i) && cellNumber(cell.s, x)) return formatNumber(altFormat, altReading(vt.alt, x));
        return cell.s;
    }
    ParamDef local;
    local.min = w.rangeMin;
    local.max = w.rangeMax;
    int p = n.w[i].param;
    return displayText(p >= 0 ? state_.def(p) : local, v, w.format);
}

void Gui::paintScrollbar(Canvas& c, const Node& n, int i) {   // the track stretched to the full height, the thumb over it
    Rect b = bar(n, i);
    if (b.empty()) return;
    const Widget& w = n.view->widgets[i];
    Rect t = thumb(n, i);
    if (w.scroll.track >= 0) drawImage(c, skin_->images[w.scroll.track], 0, b, true, surf());
    else fillRect(c, b, 0xff303030);
    if (w.scroll.thumb >= 0) drawImage(c, skin_->images[w.scroll.thumb], pressed(Hit{const_cast<Node*>(&n), i}) ? 1 : 0, t, true, surf());
    else fillRect(c, t, 0xff909090);
}

void Gui::paintWidget(Canvas& c, Node& n, int i, Rect r) {
    const Widget& w = n.view->widgets[i];
    struct Keep { bool& on; bool was; ~Keep() { on = was; } } keep{surfOn_, surfOn_};   // restored after the widget
    surfOn_ = surfOn_ && w.surface;
    Inst& s = n.w[i];
    static const int noPad[4] = {0, 0, 0, 0};
    if (s.param >= 0) s.drawn = state_.get(s.param);
    if (s.param2 >= 0) s.drawn2 = state_.get(s.param2);
    for (int k = 0; k < 2; ++k)
        if (s.cell[k] >= 0) s.drawnCell[k] = state_.get(s.cell[k]);
    Fill own;   // a tint naming a {var}, or a number's {value} (the text it shows), is resolved here: "@op{value}"
    if (!w.fill.tintRef.empty()) {
        own = w.fill;
        std::string t = own.tintRef;
        if (size_t at = t.find("{value}"); at != std::string::npos && w.kind == Kind::Number) t.replace(at, 7, numberText(n, i));
        own.tint = colour(n, t, 0);
    }
    const Fill& fill = w.fill.tintRef.empty() ? w.fill : own;
    switch (w.kind) {
    case Kind::Plate: {   // with an onIf: tile 1 and the text's onFont while it holds
        bool on = onIf(n, i);
        drawState(c, n, i, fill, r);
        drawCaption(c, w.text, withData(n, shownText(n, i)), r, w.pad, 0, 0, true, on ? w.text.onFont : -1);
        break;
    }
    case Kind::Button:
    case Kind::Dropdown: {
        drawState(c, n, i, fill, r);
        bool pressed = w.pressedTiles && live(press_) && press_ == Hit{&n, i};   // offset only with pressed tiles
        std::string caption = w.source == Widget::Cpu || w.source == Widget::Voices || w.source == Widget::Scale ? sourceValue(w) : s.text;
        if (w.captionFromItem) {
            std::function<bool(const std::vector<Item>&)> find = [&](const std::vector<Item>& items) {
                for (auto& it : items) {
                    if (isChoice(it) && std::abs(it.value - plain(n, i)) < 1e-9) {
                        caption = it.shortLabel;
                        return true;
                    }
                    if (find(it.items)) return true;
                }
                return false;
            };
            find(w.itemsData.empty() ? w.items : itemsOf(n, i));
        }
        bool lit = w.text.onFont >= 0 && buttonValue(n, i) > 0;   // a lit button's text in its onFont
        drawCaption(c, w.text, withData(n, caption), r, w.pad, pressed ? w.pressOffset[0] : 0, pressed ? w.pressOffset[1] : 0, true,
                    lit ? w.text.onFont : -1);
        break;
    }
    case Kind::Dial:
    case Kind::Meter: {
        if (w.kind == Kind::Dial) drawFill(c, fill, r, 0);
        double v = norm(n, i);
        if (w.kind == Kind::Meter && !s.key.empty()) {   // "key": the level is the text data's number, 0..1
            s.stored = state_.hasData(s.key);
            s.data = state_.data(s.key);
            const char *p = s.data.c_str(), *end = p + s.data.size();
            v = parseNumber(p, end, v) ? std::clamp(v, 0.0, 1.0) : 0.0;
        }
        if (w.image >= 0 && w.slider && w.kind == Kind::Dial) {   // slider: tile 0 moved along the axis
            const Image& img = skin_->images[w.image];
            Rect t = img.tile(0);
            int x = w.vertical ? r.x : r.x + (int)(v * (r.w - t.w - 1));
            int y = w.vertical ? r.y + (r.h - t.h) - (int)(v * (r.h - t.h - 1)) : r.y;
            drawImage(c, img, 0, {x, y, t.w, t.h}, false, surf());
        } else if (w.image >= 0) {
            const Image& img = skin_->images[w.image];
            // "frames": "floor": frame floor(level * frames / range), the last frame at full scale
            int tile = w.floorFrames ? std::min((int)std::floor(v * img.tiles), img.tiles - 1)
                                     : (int)std::lround(v * (img.tiles - 1));
            drawImage(c, img, tile, r, false, surf());
            if (w.kind == Kind::Dial && w.json.has("arc")) drawArc(c, r, w, s.param >= 0 ? state_.def(s.param).min : w.rangeMin,
                                                                   s.param >= 0 ? state_.def(s.param).max : w.rangeMax, v, colour(n, w.json["arc"].str(), 0));
        } else if (w.kind == Kind::Meter) {   // no image: its fill, then a bar in "colour", up from the bottom or ("vertical": false) from the left
            drawFill(c, fill, r, 0);
            const uint32_t ink = colour(n, w.json["colour"].str(), 0xffffffff);
            const int h = (int)std::lround(v * r.h), len = (int)std::lround(v * r.w);
            if (w.vertical) fillRect(c, {r.x, r.y + r.h - h, r.w, h}, ink);
            else fillRect(c, {r.x, r.y, len, r.h}, ink);
        }
        break;
    }
    case Kind::Number: {
        drawFill(c, fill, r, 0);
        int pad[4] = {w.pad[0], w.pad[1], w.pad[2], w.pad[3]};
        if (const Skin::Stepper* st = stepperOf(n, i)) {   // down at the left end, up at the right, lit while held
            bool held = live(press_) && press_ == Hit{&n, i} && stepDir_ != 0;
            for (int k = 0; k < 2; ++k) {
                int img = k ? st->up : st->down;
                if (img < 0) continue;
                const Image& im = skin_->images[img];
                Rect t = im.tile(0);
                int x = k ? r.x + r.w - st->width + (st->width - t.w) / 2 : r.x + (st->width - t.w) / 2;
                drawImage(c, im, held && stepDir_ == (k ? 1 : -1) ? 1 : 0, {x, r.y + (r.h - t.h) / 2, t.w, t.h});
            }
            pad[0] = std::max(pad[0], st->width);
            pad[2] = std::max(pad[2], st->width);
        }
        if (editing(n, i)) paintEdit(c);
        else drawCaption(c, w.text, numberText(n, i), r, pad, 0, 0, false);
        if (isLit(s.param) && !(live(hover_) && hover_ == Hit{&n, i}))   // what a dot under the pointer sets
            if (const uint32_t lit = colour(n, "@lit", 0)) outline(c, r, lit, skin_->lw());
        break;
    }
    case Kind::Textbox: {
        drawFill(c, fill, r, 0);
        int pad[4] = {w.pad[0], w.pad[1], w.pad[2], w.pad[3]};
        if (w.clear) pad[2] = std::max(pad[2], r.h);   // the text stops short of the cross
        if (editing(n, i)) {
            paintEdit(c);
        } else if (w.scroll.width > 0) {   // its lines from where it is scrolled to, beside its bar
            const std::string text = shownText(n, i);
            if (text != s.scrolled) s.scrolled = text, s.scroll = 0;   // another text starts from its top
            const int tall = contentHeight(n, i), bw = std::min(w.scroll.width, r.w);
            s.scroll = std::clamp(s.scroll, 0, std::max(0, tall - r.h));
            const Rect saved = c.clip;
            c.clip = c.clip & r;
            drawCaption(c, w.text, text, {r.x, r.y - s.scroll, r.w - bw, std::max(tall, r.h + s.scroll)}, pad, 0, 0, w.multiline);
            c.clip = saved;
            paintScrollbar(c, n, i);
        } else {
            drawCaption(c, w.text, shownText(n, i), r, pad, 0, 0, w.multiline);
        }
        if (crossShown(n, i)) paintCross(c, w, r);
        break;
    }
    case Kind::Plot: {   // the processor's scope values across the width, or zero data (a trace on the bottom row, no bars)
        drawFill(c, fill, r, 0);
        // the colours read here, where a palette name's {vars} have values ("@op{op}" follows the var)
        const uint32_t line = colour(n, w.json["line"].str(), w.line), line2 = colour(n, w.json["line2"].str(), w.line2),
                       glow = colour(n, w.json["glow"].str(), 0);
        std::vector<int> col((size_t)std::max(r.w, 0), 0);
        float vals[256];
        int n = w.source == Widget::Scope ? std::min(state_.scope(vals, 256), 256) : 0;
        if (!s.key.empty()) {   // "key": the values are the text data's numbers, 0..1, up to 256 of them
            s.stored = state_.hasData(s.key);
            s.data = state_.data(s.key);
            const char *p = s.data.c_str(), *end = p + s.data.size();
            for (double v; n < 256 && p < end;) {
                while (p < end && (*p == ' ' || *p == '\n' || *p == ',')) ++p;
                if (p >= end || !parseNumber(p, end, v)) break;
                vals[n++] = (float)v;
            }
        }
        auto height = [&](float v) { return (int)std::lround(std::clamp(v, 0.0f, 1.0f) * (r.h - 1)); };
        if (n > 1 && w.drawMode == 0) {   // a trace through the values, smooth, "width" design units wide, over its "glow"
            std::vector<std::pair<double, double>> pts;
            double lw = std::max(1.0, w.json["width"].num(1) * skin_->density), inner = r.h - lw;
            for (int k = 0; k < n; ++k)
                pts.push_back({r.x + 0.5 + (r.w - 1) * double(k) / (n - 1), r.y + lw / 2 + inner * (1 - std::clamp((double)vals[k], 0.0, 1.0))});
            if (glow >> 24) drawPolyline(c, pts, glow, 4 * lw);
            drawPolyline(c, pts, line, lw);
            break;
        }
        if (n > 0 && w.drawMode == 0) {   // a trace: each column reads the value under it
            for (int x = 0; x < r.w; ++x) col[(size_t)x] = height(vals[(size_t)x * n / r.w]);
        } else if (n > 0) {               // bars: one per value, centred on its share of the width
            int bw = std::max(1, r.w / n / 3);
            for (int k = 0; k < n; ++k) {
                int x = (int)((k + 0.5) * r.w / n) - bw / 2;
                for (int b = 0; b < bw; ++b)
                    if (x + b >= 0 && x + b < r.w) col[(size_t)(x + b)] = height(vals[k]);
            }
        }
        drawScope(c, r, col, w.drawMode, line, line2, skin_->lw());
        break;
    }
    case Kind::List:
        drawFill(c, fill, r, 0);
        if (w.rowHeight > 0 && (!w.columns.empty() || w.source != Widget::NoSource || !w.rows.empty())) paintList(c, n, i, r);
        else drawCaption(c, w.header, w.header.text, {r.x, r.y, r.w, w.rowHeight > 0 ? w.rowHeight : r.h}, noPad, 0, 0, false);
        break;
    case Kind::Embed:
        if (s.child) paint(c, *s.child);
        paintScrollbar(c, n, i);
        break;
    case Kind::Custom:
        drawFill(c, fill, r, 0);
        if (w.ops && w.ops->draw) w.ops->draw(*this, c, Hit{&n, i, gen_}, r);
        break;
    case Kind::Veil:
    case Kind::Tree:
        drawFill(c, fill, r, 0);
        break;
    }
}

// ---- lists --------------------------------------------------------------------------------------

// Whether needle, in lower case already, is part of s, whatever the case of its ASCII letters.
static bool hasText(const std::string& s, const std::string& needle) {
    auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
    return std::search(s.begin(), s.end(), needle.begin(), needle.end(), [&](char a, char b) { return lower(a) == b; }) != s.end();
}

// A list's "filter": its {vars} and {data:key} filled in.
std::string Gui::listFilter(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    return w.filter.empty() ? std::string() : withData(n, subst(n, w.filter));
}

// Rows of a list: a midi_map list's assignments ("cc | param name"), then its fixed rows unless
// already listed (a param with its CC or -1, a label whose CC cell is an internal param), then its
// static rows, leaving out one that names a param already listed, then a row for each line of its
// data. Of those, with a filter, the rows with the filter in one of their cells. Each row carries its
// number before the filter (src), which is how the rest of the editor knows it: the selected row, the
// row a right-click is for and what a click sets all stay the same while the filter comes and goes.
struct ListCache {
    std::string sig;   // what the rows were made of (Gui::listModel)
    Gui::ListModel rows;
    int total = 0;
    std::vector<std::string> treeKeys;   // a tree list's rows' keys by their src, the folded ones among them
};

// The rows as listModel last built them, while nothing they are made of has changed: the text data of the
// rows and of the "lookup" columns (by their revisions), the "min" params, the filter, and the static rows
// with their {data:} filled in. A midi_map list follows the MIDI map, which has no revision: built each time.
Gui::ListModel Gui::listModel(const Node& n, int i, int* total) const {
    const Widget& w = n.view->widgets[i];
    const Inst& s = n.w[i];
    if (w.source == Widget::MidiMap) {
        int t = 0;
        auto rows = std::make_shared<const std::vector<ListRow>>(buildListModel(n, i, &t));
        if (total) *total = t;
        return rows;
    }
    std::string sig;
    for (auto& row : w.rows)
        for (auto& cell : row) sig += withData(n, cell) + '\x1f';
    const Json& d = w.json["dataRows"];
    if (d.has("key")) {
        const std::string ref = subst(n, d["key"].str());
        sig += '\x1e' + ref + '#' + std::to_string(state_.dataRevision(ref));
    }
    for (const Column& c : w.columns) {
        if (!c.lookup.empty()) {
            const std::string ref = subst(n, c.lookup);
            sig += '\x1e' + ref + '#' + std::to_string(state_.dataRevision(ref));
        }
        if (const int mp = c.min.empty() ? -1 : state_.indexOf(subst(n, c.min)); mp >= 0) sig += '\x1e' + std::to_string(state_.get((size_t)mp));
    }
    sig += '\x1d' + listFilter(n, i);
    for (auto& k : s.open) sig += '\x1c' + k;
    if (!s.list || s.list->sig != sig || !s.list->rows) {
        auto made = std::make_shared<ListCache>();
        made->sig = std::move(sig);
        made->rows = std::make_shared<const std::vector<ListRow>>(buildListModel(n, i, &made->total, &made->treeKeys));
        s.list = std::move(made);
    }
    if (total) *total = s.list->total;
    return s.list->rows;
}

std::vector<Gui::ListRow> Gui::buildListModel(const Node& n, int i, int* total, std::vector<std::string>* treeKeys) const {
    const Widget& w = n.view->widgets[i];
    if (const Json& d = w.json["dataRows"]; d.has("key")) ++listBuildsOf_[subst(n, d["key"].str())];
    std::vector<ListRow> rows;
    std::vector<std::string> names;
    if (w.source == Widget::MidiMap) {
        auto map = state_.midiMap();
        for (auto& cp : map) {
            rows.push_back({{std::to_string(cp.first), state_.def(cp.second).name}, cp.first, cp.second, -1});
            names.push_back(state_.def(cp.second).name);
        }
        for (auto& f : w.fixed) {
            if (!f.ccParam.empty()) {
                int q = state_.indexOf(f.ccParam);
                if (q >= 0) rows.push_back({{std::to_string((int)std::lround(state_.get(q))), f.label}, -1, -1, q});
                continue;
            }
            int q = state_.indexOf(f.param);
            if (q < 0 || std::any_of(map.begin(), map.end(), [&](const std::pair<int, int>& cp) { return cp.second == q; })) continue;
            rows.push_back({{"-1", f.label.empty() ? state_.def(q).name : f.label}, -1, q, -1});
            names.push_back(rows.back().cells[1]);
        }
    }
    for (auto row : w.rows) {
        for (auto& cell : row) cell = withData(n, cell);
        if (row.empty() || std::find(names.begin(), names.end(), row.back()) == names.end()) rows.push_back({row, -1, -1, -1});
    }
    const Json& d = w.json["dataRows"];   // after them, a row for each line of a text data key
    if (d.has("key")) {
        std::string ref = subst(n, d["key"].str()), text = state_.hasData(ref) ? state_.data(ref) : std::string();
        for (size_t p = 0, k = 1; p < text.size(); ++k) {
            size_t e = std::min(text.find('\n', p), text.size());
            std::vector<std::string> fields;   // the line's tab-separated fields: {1}, {2}, ...; {n} is the row's number
            for (size_t f = p; f <= e;) {
                size_t t = std::min(text.find('\t', f), e);
                fields.push_back(text.substr(f, t - f));
                f = t + 1;
            }
            std::vector<std::string> cells;
            for (auto& tpl : d["row"].items) {
                std::string c = tpl.str(), out;
                for (size_t q = 0; q < c.size(); ++q) {
                    size_t z = q + 1;   // {n}, or a field's number from 1: {1} ... {10} ...
                    while (z < c.size() && c[z] >= '0' && c[z] <= '9') ++z;
                    const bool num = z > q + 1 && c[q + 1] != '0' && z < c.size() && c[z] == '}';
                    if (c[q] == '{' && (num || (q + 2 < c.size() && c[q + 1] == 'n' && c[q + 2] == '}'))) {
                        const size_t f = num ? (size_t)std::atoi(c.c_str() + q + 1) - 1 : 0;
                        out += !num ? std::to_string(k) : f < fields.size() ? fields[f] : std::string();
                        q = num ? z : q + 2;
                    } else out += c[q];
                }
                cells.push_back(out);
            }
            rows.push_back({cells, -1, -1, -1});
            p = e + 1;
        }
    }
    for (size_t k = 0; k < rows.size(); ++k) rows[k].src = (int)k;
    if (total) *total = (int)rows.size();
    if (w.treeCell >= 0) {   // "tree": each row's level, by the spaces leading its cell, and its key; a row holds the deeper ones after it
        std::vector<std::string> path;
        for (auto& r : rows) {
            const std::string t = (size_t)w.treeCell < r.cells.size() ? r.cells[(size_t)w.treeCell] : std::string();
            const size_t lead = std::min(t.find_first_not_of(' '), t.size());
            r.depth = (int)(lead / (size_t)w.treeSpaces);
            path.resize((size_t)r.depth);   // a row more than a level deeper than the one before: the levels between are ""
            path.push_back(t.substr(lead));
            for (auto& part : path) r.treeKey += part + '\x1f';
        }
        for (size_t k = 0; k + 1 < rows.size(); ++k) rows[k].parent = rows[k + 1].depth > rows[k].depth;
        if (treeKeys)
            for (auto& r : rows) treeKeys->push_back(r.treeKey);
    }
    // "lookup" columns: each row's number off its data key by the row's first cell, then "min" leaves out the
    // rows under its param's value.
    std::vector<bool> looked(w.columns.size(), false);
    for (size_t col = 0; col < w.columns.size(); ++col) {
        const Column& cdef = w.columns[col];
        if (cdef.lookup.empty()) continue;
        looked[col] = true;
        std::map<std::string, std::string> by;
        const std::string text = state_.data(subst(n, cdef.lookup));
        for (size_t p = 0; p < text.size();) {
            size_t e = std::min(text.find('\n', p), text.size()), t = text.find('\t', p);
            if (t < e) by[text.substr(p, t - p)] = text.substr(t + 1, e - t - 1);
            p = e + 1;
        }
        for (auto& r : rows) {
            if (r.cells.size() <= col) r.cells.resize(col + 1);
            auto at = r.cells.empty() ? by.end() : by.find(r.cells[0]);
            r.cells[col] = at == by.end() ? "0" : at->second;
        }
        const int mp = cdef.min.empty() ? -1 : state_.indexOf(subst(n, cdef.min));
        if (const double least = mp >= 0 ? state_.get((size_t)mp) : 0; least > 0)
            rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const ListRow& r) { return std::atof(r.cells[col].c_str()) < least; }), rows.end());
    }
    std::string filter = listFilter(n, i);
    if (filter.empty() && w.treeCell >= 0) {   // a tree's rows under a folded row are not shown; a filter shows every row it keeps
        std::vector<ListRow> shown;
        int under = 1 << 30;   // the level of the folded row the rows are in, while they are deeper than it
        for (auto& r : rows) {
            if (r.depth > under) continue;
            under = 1 << 30;
            r.open = r.parent && n.w[i].open.count(r.treeKey);
            if (r.parent && !r.open) under = r.depth;
            shown.push_back(std::move(r));
        }
        return shown;
    }
    if (filter.empty()) return rows;
    for (auto& r : rows) r.parent = false;   // filtered, a tree's rows are shown whatever is folded, and nothing folds
    for (auto& c : filter) c = c >= 'A' && c <= 'Z' ? char(c + 32) : c;
    auto matches = [&](const ListRow& r) {
        for (size_t col = 0; col < r.cells.size(); ++col)
            if ((col >= looked.size() || !looked[col]) && hasText(r.cells[col], filter)) return true;
        return false;
    };
    rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const ListRow& r) { return !matches(r); }), rows.end());
    return rows;
}

// "{data:key|default}" anywhere in a caption or cell: the text data under key (with {vars}, which
// the caption's own {vars} have already filled), or the default until there is some.
std::string Gui::withData(const Node& n, const std::string& s) const {
    std::string out;
    size_t p = 0;
    for (size_t at; (at = s.find("{data:", p)) != std::string::npos;) {
        size_t end = s.find('}', at + 6);
        if (end == std::string::npos) break;
        std::string ref = s.substr(at + 6, end - at - 6), def;
        size_t bar = ref.find('|');
        if (bar != std::string::npos) def = ref.substr(bar + 1), ref = ref.substr(0, bar);
        ref = subst(n, ref);
        out += s.substr(p, at - p) + (state_.hasData(ref) && !state_.data(ref).empty() ? state_.data(ref) : def);
        p = end + 1;
    }
    return out + s.substr(p);
}

// A chooser list's "set" value for a row: one number for every row, or an array of one per row.
static double listSetValue(const Json& j, int row) { return j.type == Json::Array ? j[(size_t)row].num() : j.num(); }

// What a bound list's row sets: a static row, the list's param to its "values" entry (or "first" + row)
// with its "set" values; a "dataRows" row, their "param" (else the list's) to their "first" + its index
// among them with their "set" values.
std::vector<std::pair<int, double>> Gui::listRowParams(const Hit& h, int row) const {
    const Widget& w = h.node->view->widgets[h.i];
    const Json& values = w.json["values"];
    std::vector<std::pair<int, double>> v;
    if (row < (int)w.rows.size()) {
        v.push_back({h.node->w[h.i].param, values.size() ? values[(size_t)row].num() : row + w.json["first"].num()});
        for (auto& m : w.json["set"].members) v.push_back({paramOf(h, m.first), listSetValue(m.second, row)});
        return v;
    }
    const Json& d = w.json["dataRows"];
    row -= (int)w.rows.size();
    v.push_back({d.has("param") ? paramOf(h, d["param"].str()) : h.node->w[h.i].param, row + d["first"].num()});
    for (auto& m : d["set"].members) v.push_back({paramOf(h, m.first), listSetValue(m.second, row)});
    return v;
}

// The row a list shows lit, of its `total` rows before any filter: the one last chosen, or for a bound list the
// first row whose params all hold what it sets, -1 when none does. The static rows are tried in order; of the
// "dataRows" rows only one can hold, the one whose index their param's value names (each sets "first" + its
// index), so a list of thousands finds it at once.
int Gui::listSelected(const Node& n, int i, int total) const {
    if (n.w[i].param < 0) return n.w[i].row;
    const Hit h{const_cast<Node*>(&n), i, gen_};
    const Widget& w = n.view->widgets[i];
    auto held = [&](int k) {
        for (auto& pv : listRowParams(h, k))
            if (pv.first < 0 || state_.get(pv.first) != pv.second) return false;
        return true;
    };
    const int fixed = std::min((int)w.rows.size(), total);
    for (int k = 0; k < fixed; ++k)
        if (held(k)) return k;
    const Json& d = w.json["dataRows"];
    if (!d.has("key") || total <= fixed) return -1;
    const int p = d.has("param") ? paramOf(h, d["param"].str()) : h.node->w[h.i].param;
    if (p < 0) return -1;
    const double at = state_.get(p) - d["first"].num();
    const long long k = std::llround(at);
    if ((double)k != at || k < 0 || k >= total - fixed) return -1;
    return held(fixed + (int)k) ? fixed + (int)k : -1;
}

int Gui::placeOf(const std::vector<ListRow>& rows, int src) {
    auto at = std::lower_bound(rows.begin(), rows.end(), src, [](const ListRow& r, int s) { return r.src < s; });
    return at != rows.end() && at->src == src ? (int)(at - rows.begin()) : -1;
}

// Where a list's column col goes in a row's rect: in a grid where its "at" puts it, if it has one, else at x (from the row's left, past the
// columns before it) its width, or the rest of the row past the columns, x then moving past it and the gap. False for
// a column with no width, a cell kept for its text (a rowFont's): not shown, it takes no room.
static bool columnRect(const Widget& w, bool grid, const Rect& row, size_t col, int& x, Rect& out) {
    const Column* cd = col < w.columns.size() ? &w.columns[col] : nullptr;
    if (grid) {
        if (!cd || !cd->hasAt) return false;
        out = {row.x + cd->at.x, row.y + cd->at.y, cd->at.w, cd->at.h};
        return true;
    }
    out = {x, row.y, cd ? cd->width : row.x + row.w - x, row.h};
    if (cd && out.w <= 0) return false;
    x += out.w + w.colGap;
    return true;
}

// Rows from the top, each rowHeight tall and rowGap apart over gapFill, down to the bottom even
// past the data; cells from the left, colGap apart, in the row text style inset by the widget's pad.
// A grid's rows are its cells, a column of them after another (listGeom); a column with "at" goes where it says in one.
// The rows are those the filter keeps, but the selected row is still the one it was, shown or not.
void Gui::paintList(Canvas& c, Node& n, int i, Rect r) {
    const Widget& w = n.view->widgets[i];
    const Inst& s = n.w[i];
    Rect content = r;
    content.w -= bar(n, i).w;
    int total = 0;
    if (w.treeCell >= 0 && s.param >= 0 && s.context < 0) {   // a selection that moved into a folded row: the rows over it open, once
        listModel(n, i, &total);
        if (const int want = listSelected(n, i, total); want >= 0 && want != s.revealed) openTreeTo(n, i, want);
    }
    const ListModel keep = listModel(n, i, &total);
    const auto& model = *keep;
    const ListGeom g = listGeom(n, i);
    const int pitch = g.pitchY, rows = (int)model.size(), height = g.height(rows), cellW = g.grid ? g.cellW : content.w;
    const int sel = s.context >= 0 ? s.context : listSelected(n, i, total);
    const auto picks = pickedOf(n, i);
    n.w[i].scroll = std::clamp(s.scroll, 0, std::max(0, height - r.h));   // fewer rows than it was scrolled for
    if (s.param >= 0 && s.context < 0) {
        if (sel != s.revealed) {   // a selection that moved (a load, the host, another list) scrolls into view, once
            Inst& m = n.w[i];
            m.revealed = sel;
            int at = placeOf(model, sel), top = at % g.lines * pitch;   // no place while the filter hides it: nothing to scroll to
            if (at >= 0 && (top < m.scroll || top + g.cellH > m.scroll + content.h))
                m.scroll = std::clamp(top - (content.h - g.cellH) / 2, 0, std::max(0, height - r.h));
        }
    }
    Rect saved = c.clip;
    c.clip = c.clip & content;
    if (w.hasGapFill) fillRect(c, content, w.gapFill);
    for (int cell = s.scroll / pitch * g.across;; ++cell) {   // the cells in sight, a line at a time
        const int line = cell / g.across, column = cell % g.across, k = column * g.lines + line;   // and the place each shows
        int y = content.y + line * pitch - s.scroll, x0 = content.x + column * g.pitchX;
        if (line >= g.lines || y >= content.y + content.h) break;
        Rect row{x0, y, cellW, g.cellH};
        const bool lit = k < rows && model[(size_t)k].src == sel;
        const bool picked = k < rows && picks && !model[(size_t)k].cells.empty() && picks->count(model[(size_t)k].cells[0]);
        if (lit && w.hasSelectFill) fillRect(c, row, w.selectFill);
        else if (picked && w.hasPickFill) fillRect(c, row, w.pickFill);
        else if (w.hasRowFill && (k < rows || !g.grid)) fillRect(c, row, w.rowFill);   // a grid's empty cells are not drawn
        if (k >= rows || w.row.font < 0) continue;
        const auto& cells = model[(size_t)k].cells;
        const bool selectFont = lit && w.selectRow.font >= 0;   // the selected row reads in its own font, every cell
        int rowFont = -1;   // else the font its "rowFont" cell names, every cell
        if (w.rowFontCell >= 0 && w.rowFontCell < (int)cells.size() && !selectFont)
            if (auto f = w.rowFonts.find(cells[(size_t)w.rowFontCell]); f != w.rowFonts.end()) rowFont = f->second;
        int x = x0;
        for (size_t col = 0; col < cells.size(); ++col) {
            const Column* cd = col < w.columns.size() ? &w.columns[col] : nullptr;
            Rect cr;
            if (!columnRect(w, g.grid, row, col, x, cr)) continue;
            if (cd && cd->image >= 0) {   // an icon: tile 1 on the selected row when there is one
                const Image& img = skin_->images[cd->image];
                Rect t = img.tile(0);
                int tile = cd->tileCell ? std::atoi(cells[col].c_str()) : lit && img.tiles > 1 ? 1 : 0;
                if (!cells[col].empty() && !(cd->hideZero && !std::atoi(cells[col].c_str()))) drawImage(c, img, tile, {cr.x + (cr.w - t.w) / 2, cr.y + (cr.h - t.h) / 2, t.w, t.h});
                continue;
            }
            Text style = selectFont ? w.selectRow : w.row;
            if (cd) {
                style.align = cd->align;
                if (cd->font >= 0 && !selectFont) style.font = cd->font;
                if (cd->selectFont >= 0 && selectFont) style.font = cd->selectFont;
            }
            if (rowFont >= 0) style.font = rowFont;
            if ((int)col == w.treeCell) {   // a tree's cell: in by its level, the fold's tile on a row that holds others, its text after
                const ListRow& m = model[(size_t)k];
                const int in = m.depth * w.treeIndent, tw = w.treeImage >= 0 ? skin_->images[w.treeImage].tile(0).w : 0;
                if (m.parent && w.treeImage >= 0) {
                    const Image& img = skin_->images[w.treeImage];
                    const Rect t = img.tile(0);
                    drawImage(c, img, (m.open ? w.treeOpen : w.treeFolded)[lit], {cr.x + in, cr.y + (cr.h - t.h) / 2, t.w, t.h});
                }
                const std::string& text = cells[col];
                drawCaption(c, style, text.substr(std::min(text.find_first_not_of(' '), text.size())), {cr.x + in + tw, cr.y, std::max(0, cr.w - in - tw), cr.h}, w.pad, 0, 0, false);
                continue;
            }
            drawCaption(c, style, cells[col], cr, w.pad, 0, 0, false);
        }
    }
    if (!rows && !w.empty.empty() && w.row.font >= 0) {   // on the third row, in the middle
        Text style = w.row;
        style.align = 1;
        drawCaption(c, style, withData(n, w.empty), {content.x, content.y + 2 * (w.rowHeight + w.rowGap), content.w, w.rowHeight}, w.pad, 0, 0, false);
    }
    c.clip = saved;
    if (editing(n, i)) paintEdit(c);
    paintScrollbar(c, n, i);
}

// A press selects the row under it; a double-click on an "edit": "int" cell of a source row edits it. In a list
// with "picked", Ctrl (Cmd on a Mac) picks the row or lets it go, Shift picks the rows from the one a range runs
// from (the last pressed, else the selected) to this one, Ctrl+Shift adds them; neither chooses a row. A plain
// press chooses it and lets every pick go.
void Gui::listDown(const Hit& h, int x, int y, bool dbl, bool shift, bool ctrl) {
    const Widget& w = wid(h);
    Inst& s = inst(h);
    const Rect r = rectOf(*h.node, h.i);
    Rect cell;
    const int at = listPlaceAt(h, x, y, &cell);
    int total = 0;
    const ListModel keep = listModel(*h.node, h.i, &total);
    const auto& model = *keep;
    if (at < 0 || at >= (int)model.size()) return;
    const ListRow& m = model[(size_t)at];
    const int row = m.src;
    const bool grid = listGeom(*h.node, h.i).grid;
    if (w.treeCell >= 0 && m.parent) {   // a tree: a press on a fold's tile opens or folds its row, choosing nothing; so does a double-click on the row
        Rect tree;
        for (int cx = cell.x, col = 0; col <= w.treeCell; ++col) columnRect(w, grid, cell, (size_t)col, cx, tree);
        const int tx = tree.x + m.depth * w.treeIndent, tw = w.treeImage >= 0 ? skin_->images[w.treeImage].tile(0).w : 0;
        if (dbl || (tw > 0 && x >= tx && x < tx + tw)) {
            toggleTree(h, m.treeKey);
            return;
        }
    }
    // A "click" column's image (a star of five) answers the press itself, and the row stays as it was: a press
    // writes the step it lands on, a double-click 0.
    for (int cx = cell.x, col = 0; col < (int)w.columns.size(); ++col) {
        const Column& cdef = w.columns[(size_t)col];
        Rect cr;
        if (!columnRect(w, grid, cell, (size_t)col, cx, cr) || cdef.click.empty() || cdef.image < 0 || !cr.contains(x, y)) continue;
        if (cdef.hideZero && (col >= (int)m.cells.size() || !std::atoi(m.cells[(size_t)col].c_str()))) continue;   // nothing shown to press
        const Rect t = skin_->images[cdef.image].tile(0);
        const int ix = cr.x + (cr.w - t.w) / 2;
        if (x < ix || x >= ix + t.w || m.cells.empty()) return;
        // step 1.."steps" by where it lands; the second press of a double-click, 0
        const int step = dbl ? 0 : std::clamp((x - ix) * std::max(1, cdef.steps) / t.w + 1, 1, std::max(1, cdef.steps));
        state_.setData(subst(*h.node, cdef.click), m.cells[0] + "\t" + std::to_string(step) + "\t" + std::to_string(++clickCount_));
        invalidate(r);
        return;
    }
    if (!w.listClick.empty()) {   // rows that act as buttons: each press is the row's, and no row is chosen
        if (m.cells.empty()) return;
        state_.setData(subst(*h.node, w.listClick), m.cells[0] + "\t1\t" + std::to_string(++clickCount_));
        invalidate(r);
        return;
    }
    if (!w.dragLabel.empty() && !ctrl && !shift && !dbl && !m.cells.empty()) {   // a press that may become a drag: of its row, or of the picks it is one of
        const auto now = pickedOf(*h.node, h.i);
        const bool many = now && now->size() >= 2 && now->count(m.cells[0]);
        rowDrag_ = {};
        rowDrag_.from = h, rowDrag_.x = x, rowDrag_.y = y;
        auto fixed = [&](const ListRow& p) {
            return w.dragFixedCell >= 0 && w.dragFixedCell < (int)p.cells.size() && !p.cells[(size_t)w.dragFixedCell].empty();
        };
        rowDrag_.fixed = w.dragFixedCell >= 0;
        if (many) {
            for (auto& p : model)
                if (!p.cells.empty() && now->count(p.cells[0])) {
                    rowDrag_.ids.push_back(p.cells[0]);
                    rowDrag_.fixed = rowDrag_.fixed && fixed(p);
                }
        } else {
            rowDrag_.ids = {m.cells[0]};
            rowDrag_.fixed = rowDrag_.fixed && fixed(m);
        }
        rowDrag_.label = withData(*h.node, rowLabel(w.dragLabel, {m.cells}, many ? (int)now->size() : 0, false));
        if (many) {   // chosen at the release, if no drag comes first: a drag keeps the picks
            rowDrag_.deferred = true;
            return;
        }
    }
    if (!w.picked.empty() && (ctrl || shift)) {
        if (m.cells.empty()) return;
        std::set<std::string> ids;
        if (const auto now = pickedOf(*h.node, h.i)) ids = *now;
        const int chosen = placeOf(model, listSelected(*h.node, h.i, total));
        if (ids.empty() && chosen >= 0 && !model[(size_t)chosen].cells.empty()) ids.insert(model[(size_t)chosen].cells[0]);   // the chosen row is the first pick
        if (shift) {
            int from = placeOf(model, s.anchor);
            if (from < 0) from = chosen >= 0 ? chosen : at;
            if (!ctrl) ids.clear();
            pickRange(model, from, at, ids);
        } else {
            if (!ids.erase(m.cells[0])) ids.insert(m.cells[0]);
            s.anchor = row;
        }
        s.cursor = row;
        setPicked(h, ids);
        invalidate(r);
        return;
    }
    chooseRow(h, row);
    if (!dbl) return;
    int cx = r.x;
    for (size_t col = 0; col < w.columns.size(); ++col) {
        if (x >= cx && x < cx + w.columns[col].width) {
            if (w.columns[col].editInt) editCell(h, row, (int)col);
            return;
        }
        cx += w.columns[col].width + w.colGap;
    }
}

// A plain press or key chooses a list's row: every pick let go, the row's params set (a bound list's), and its
// "chosen" key told.
void Gui::chooseRow(const Hit& h, int row) {
    Inst& s = inst(h);
    if (!wid(h).picked.empty()) {
        s.anchor = s.cursor = row;
        setPicked(h, {});
    }
    s.row = row;
    if (s.param >= 0) setParams(listRowParams(h, row));
    noteChosen(h, row);
    invalidate(rectOf(*h.node, h.i));
}

void Gui::pickRange(const std::vector<ListRow>& rows, int a, int b, std::set<std::string>& ids) {
    for (int k = std::min(a, b); k <= std::max(a, b); ++k)
        if (!rows[(size_t)k].cells.empty()) ids.insert(rows[(size_t)k].cells[0]);
}

// { "midi_map": "remove" } drops the selected row's assignment (a fixed CC cell goes back to its
// default); "reset" drops them all and restores the skin's default assignments.
void Gui::listAction(const Hit& h, const Action& a) {
    Inst& s = inst(h);
    int total = 0;
    const ListModel keep = listModel(*h.node, h.i, &total);
    const auto& model = *keep;
    if (a.target == "reset") {
        for (auto& cp : state_.midiMap()) state_.assign(cp.first, -1);
        applyLearnDefaults(state_, *skin_);
    } else if (a.target == "remove" && s.row >= 0 && placeOf(model, s.row) >= 0) {
        const ListRow& r = model[(size_t)placeOf(model, s.row)];
        if (r.cc >= 0) state_.assign(r.cc, -1);
        else if (r.ccParam >= 0) setParam(r.ccParam, state_.def(r.ccParam).def);
    }
    s.row = std::min(s.row, total - 1);
    invalidate(rectOf(*h.node, h.i));
}

// A list's picked rows: the lines of its "picked" key's text data, read again when the key changes.
std::shared_ptr<const std::set<std::string>> Gui::pickedOf(const Node& n, int i) const {
    const Widget& w = n.view->widgets[(size_t)i];
    if (w.picked.empty()) return nullptr;
    const Inst& s = n.w[(size_t)i];
    const std::string ref = subst(n, w.picked);
    const uint64_t rev = state_.dataRevision(ref);
    if (s.pickedSet && s.pickedRev == rev) return s.pickedSet;
    auto ids = std::make_shared<std::set<std::string>>();
    const std::string d = state_.data(ref);
    for (size_t p = 0; p < d.size();) {
        const size_t e = std::min(d.find('\n', p), d.size());
        if (e > p) ids->insert(d.substr(p, e - p));
        p = e + 1;
    }
    s.pickedRev = rev;
    s.pickedSet = ids;
    return ids;
}

// The picks as the list's key's text data, in the list's order, a line each.
void Gui::setPicked(const Hit& h, const std::set<std::string>& ids) {
    const Widget& w = wid(h);
    if (w.picked.empty()) return;
    std::string text;
    if (!ids.empty()) {
        const ListModel keep = listModel(*h.node, h.i);
        for (auto& row : *keep)
            if (!row.cells.empty() && ids.count(row.cells[0])) text += row.cells[0] + "\n";
    }
    const std::string ref = subst(*h.node, w.picked);
    if (state_.data(ref) != text) state_.setData(ref, text);
}

std::string Gui::rowLabel(const std::string& tpl, const std::vector<std::vector<std::string>>& rows, int picks, bool shift, bool* emptied) const {
    std::string s = tpl;
    for (size_t p = 0; (p = s.find("{cell:", p)) != std::string::npos;) {
        const size_t e = s.find('}', p);
        if (e == std::string::npos) break;
        const int n = std::atoi(s.c_str() + p + 6);
        const size_t dot = s.find('.', p);
        std::string v;
        if (dot < e) {   // the k-th part, over the rows, each part once
            const int k = std::atoi(s.c_str() + dot + 1);
            std::vector<std::string> parts;
            for (auto& r : rows) {
                if (n < 1 || n > (int)r.size()) continue;
                const std::string& c = r[(size_t)n - 1];
                for (size_t a = 0; a < c.size();) {
                    const size_t b = std::min(c.find('|', a), c.size());
                    if (b > a && std::find(parts.begin(), parts.end(), c.substr(a, b - a)) == parts.end()) parts.push_back(c.substr(a, b - a));
                    a = b + 1;
                }
            }
            if (k >= 1 && k <= (int)parts.size()) v = parts[(size_t)k - 1];
        } else if (!rows.empty() && n >= 1 && n <= (int)rows[0].size()) {
            v = rows[0][(size_t)n - 1];
        }
        if (v.empty() && emptied) *emptied = true;
        s.replace(p, e - p + 1, v);
        p += v.size();
    }
    // {sum:n|one|many}: cell n added up over the rows, "one" when it comes to 1, "many" otherwise, a # in it the sum;
    // nothing when it comes to 0, which leaves an optional item out
    for (size_t p; (p = s.find("{sum:")) != std::string::npos;) {
        const size_t e = s.find('}', p);
        if (e == std::string::npos) break;
        const int n = std::atoi(s.c_str() + p + 5);
        long long sum = 0;
        for (auto& r : rows)
            if (n >= 1 && n <= (int)r.size()) sum += std::atoll(r[(size_t)n - 1].c_str());
        const size_t bar = s.find('|', p), bar2 = bar < e ? s.find('|', bar + 1) : std::string::npos;
        std::string one = bar < e ? s.substr(bar + 1, (bar2 < e ? bar2 : e) - bar - 1) : std::string("#");
        std::string many = bar2 < e ? s.substr(bar2 + 1, e - bar2 - 1) : one;
        std::string v = sum == 0 ? std::string() : sum == 1 ? one : many;
        for (size_t q; (q = v.find('#')) != std::string::npos;) v.replace(q, 1, std::to_string(sum));
        if (v.empty() && emptied) *emptied = true;
        s.replace(p, e - p + 1, v);
    }
    for (const char* tag : {"{picked:", "{shift:"}) {
        const size_t len = std::strlen(tag);
        for (size_t p; (p = s.find(tag)) != std::string::npos;) {
            const size_t e = s.find('}', p), bar = s.find('|', p);
            if (e == std::string::npos) break;
            std::string one = s.substr(p + len, (bar < e ? bar : e) - p - len), other = bar < e ? s.substr(bar + 1, e - bar - 1) : std::string();
            const bool first = tag[1] == 'p' ? picks > 0 : shift;
            if (tag[1] == 'p')
                for (size_t q; (q = one.find('#')) != std::string::npos;) one.replace(q, 1, std::to_string(picks));
            if (tag[1] == 'p' && (first ? one : other).empty() && emptied) *emptied = true;
            s.replace(p, e - p + 1, first ? one : other);
        }
    }
    return s;
}

// Rows dragged over x, y: the "drop" under the pointer, if any, and what landing there does, in the ghost.
void Gui::dragOver(int x, int y, bool shift) {
    shift = shift && !rowDrag_.fixed;   // rows that cannot move are copied, Shift or not
    invalidate(rowDrag_.ghost);
    invalidate(rowDrag_.mark);
    rowDrag_.target = {};
    rowDrag_.takes = rowDrag_.runs = false;
    rowDrag_.id.clear();
    rowDrag_.mark = {};
    std::string over;
    const Hit h = hit(x, y);
    if (h && !wid(h).dropKey.empty()) {
        const Widget& w = wid(h);
        if (w.kind == Kind::List) {
            Rect cell;
            const int place = listPlaceAt(h, x, y, &cell);
            const ListModel keep = listModel(*h.node, h.i);
            if (place >= 0 && place < (int)keep->size()) {
                const auto& cells = (*keep)[(size_t)place].cells;
                const std::string say = w.dropCell >= 0 && w.dropCell < (int)cells.size() ? cells[(size_t)w.dropCell] : std::string();
                if (!say.empty() && !cells.empty()) {   // the row's drop cell says what it does; "!" refuses, saying why
                    rowDrag_.target = h;
                    rowDrag_.id = w.dropId.empty() ? cells[0] : rowLabel(w.dropId, {cells}, 0, false);   // a list's id: {cell:n}
                    rowDrag_.row = (*keep)[(size_t)place].src;
                    rowDrag_.mark = cell & rectOf(*h.node, h.i);
                    rowDrag_.takes = say[0] != '!';
                    rowDrag_.runs = say[0] == '+';
                    over = rowLabel(say.substr(say[0] == '!' || say[0] == '+' ? 1 : 0), {cells}, 0, shift);
                }
            }
        } else {
            rowDrag_.target = h;
            rowDrag_.row = -1;
            rowDrag_.id = subst(*h.node, w.dropId);
            rowDrag_.takes = true;
            rowDrag_.mark = rectOf(*h.node, h.i);
            over = withData(*h.node, rowLabel(subst(*h.node, w.dropLabel), {}, 0, shift));
        }
    }
    rowDrag_.text = rowDrag_.label + (over.empty() ? std::string() : "\n" + over);
    int gw = 0, gh = 0;
    boxSize(rowDrag_.text, gw, gh);
    rowDrag_.ghost = {std::clamp(x + skin_->dp(14), 0, std::max(0, w_ - gw)), std::clamp(y + skin_->dp(10), 0, std::max(0, h_ - gh)), gw, gh};
    invalidate(rowDrag_.ghost);
    invalidate(rowDrag_.mark);
}

void Gui::endRowDrag() {
    invalidate(rowDrag_.ghost);
    invalidate(rowDrag_.mark);
    rowDrag_ = {};
}

// ---- input ----------------------------------------------------------------------------------------

Hit Gui::hit(Node& n, int x, int y) {
    if (!n.view || !n.clip.contains(x, y)) return {};
    for (auto it = n.view->order.rbegin(); it != n.view->order.rend(); ++it) {
        int i = *it;
        const Widget& w = n.view->widgets[i];
        Inst& s = n.w[i];
        if (!visible(s) || !rectOf(n, i).contains(x, y)) continue;
        if (s.child) {
            if (!enabled(n, i)) continue;
            if (bar(n, i).contains(x, y)) return {&n, i, gen_};
            if (Hit h = hit(*s.child, x, y)) return h;
            continue;
        }
        if (!enabled(n, i)) continue;
        bool input = w.kind == Kind::Button || w.kind == Kind::Dropdown || w.kind == Kind::Dial || w.kind == Kind::Number ||
                     w.kind == Kind::Veil || w.kind == Kind::List || !w.context.empty() ||
                     (w.kind == Kind::Textbox && w.editable && !w.key.empty()) || (w.kind == Kind::Textbox && bar(n, i).contains(x, y)) ||
                     (w.kind == Kind::Custom && w.ops && (w.ops->down || w.ops->dbl || w.ops->right || w.ops->wheel));
        if (input) return {&n, i, gen_};
    }
    return {};
}

// The topmost visible widget under the point that has something to show: a tip of its own, or a keyboard
// shortcut that runs its action, which is a tooltip whether or not the skin wrote one.
Hit Gui::tipAt(Node& n, int x, int y) {
    if (!n.view || !n.clip.contains(x, y)) return {};
    for (auto it = n.view->order.rbegin(); it != n.view->order.rend(); ++it) {
        Inst& s = n.w[*it];
        if (!visible(s) || !rectOf(n, *it).contains(x, y)) continue;
        const Widget& w = n.view->widgets[*it];
        if (w.kind == Kind::Veil) return {};   // nor shows its tip
        if (s.child) {
            if (Hit h = tipAt(*s.child, x, y)) return h;
        } else if (!w.tip.empty() || !w.rowTip.empty() || bindingFor(w.action)) {
            return {&n, *it, gen_};
        }
    }
    return {};
}

void Gui::flip(const Hit& h) {
    Inst& s = inst(h);
    if (s.param < 0) {
        setPlain(h, s.local != 0 ? 0 : 1);
        return;
    }
    const ParamDef& d = state_.def(s.param);
    int k = index(*h.node, h.i);
    double v = d.steps >= 2 ? state_.fromNormal(s.param, double((k + 1) % (d.steps + 1)) / d.steps) : k ? d.min : d.max;
    begin(h);
    setPlain(h, v);
    end();
}

void Gui::act(const Hit& h) {
    if (wid(h).toggle) flip(h);
    runAction(*h.node, h.i, wid(h).action);
}

// May rebuild part of the tree: callers must not use their Hit afterwards.
void Gui::runAction(Node& n, int i, const Action& action) {
    const Action a = action;   // a copy: the tree (and a menu's items) may change under it
    switch (a.type) {
    case Action::None:
        return;
    case Action::Url:
        platformOpenUrl(a.target);
        return;
    case Action::Standalone:   // "settings": the app's audio and MIDI settings; "close": quit without asking
        if (!window || !standalone()) return;
        if (a.target == "close") {
            closing_ = true;
            platformCloseApp(window);
        } else if (!skin_->settingsView.empty() && !settingsShown(root_) && readDevices()) {
            setModal(skin_->settingsView);
        } else {
            host_->showDevices();   // the app's own window, with the ASIO driver's panel: the skin's view is in sight or there is none
        }
        return;
    case Action::Modal:   // text data first (what the modal is for), then the view, or "" to close it
        for (auto& kv : a.vars) state_.setData(subst(n, kv.first), subst(n, kv.second));
        setModal(a.target);
        return;
    case Action::Focus:
        focusStep(a.target);
        return;
    case Action::Scale:   // a window scale, the next or previous one, or the scale menu under the widget
        if (a.target == "next" || a.target == "prev") stepScale(a.target == "next" ? 1 : -1);
        else if (a.amount > 0) setScale(a.amount);
        else scaleMenu(rectOf(n, i));
        return;
    case Action::File: {   // a native dialog; the chosen path goes to text data, for the product to act on
        std::string path;
        const bool save = a.target == "save";
        if (!window || !platformFileDialog(window, save, a.multiple && !save, a.title, a.vars, withData(n, a.nameKey), path)) return;
        state_.setData(subst(n, a.key), path);
        invalidateAll();
        return;
    }
    case Action::MidiMap:
        listAction({&n, i, gen_}, a);
        return;
    case Action::Presets:
        presetMenu(*this, {&n, i, gen_}, a);
        return;
    case Action::Sequence:
        sequence(n, a);
        return;
    case Action::Data:   // text data keys set to the given texts (a curve reset, a name)
        for (auto& kv : a.vars) state_.setData(subst(n, kv.first), subst(n, kv.second));
        return;
    case Action::Step:
        if (n.w[i].param >= 0) {
            Hit h{&n, i, gen_};
            begin(h);
            double v = state_.get(n.w[i].param) + a.amount;
            if (a.wrap) {
                const ParamDef& d = state_.def((size_t)n.w[i].param);
                const double lo = std::min(d.min, d.max), hi = std::max(d.min, d.max);
                if (v > hi) v = lo;
                else if (v < lo) v = hi;
            }
            setPlain(h, v);
            end();
        }
        return;
    case Action::Set:
        for (auto& kv : a.vars) setVar(vars_, kv.first, kv.second);
        resolve(root_);
        break;
    case Action::Cycle: {   // the var to its next value, wrapping; from anywhere outside the list, the first
        if (a.values.empty()) return;
        const std::string* now = lookup(n, a.target);
        size_t at = 0;
        while (at < a.values.size() && (!now || a.values[at] != *now)) ++at;
        setVar(vars_, a.target, a.values[at + 1 < a.values.size() ? at + 1 : 0]);
        resolve(root_);
        break;
    }
    case Action::Toggle: {
        Hit t;
        if (!findWidget(n, a.target, t, false) && !findWidget(root_, a.target, t, true)) return;
        inst(t).hidden = !inst(t).hidden;
        inst(t).toggled = true;
        break;
    }
    case Action::Value:   // a radio button: its param to this value, then its goto if it has one
        if (n.w[i].param >= 0) {
            Hit h{&n, i, gen_};
            begin(h);
            setPlain(h, a.amount);
            end();
        }
        if (a.stack.empty()) return;
        [[fallthrough]];
    case Action::Goto: {
        int k;
        Node* p = findEmbed(root_, a.stack, &k);
        if (!p || !skin_->view(a.target)) return;
        for (auto& kv : a.set) setVar(vars_, kv.first, kv.second);
        show(*p, k, a.target, a.vars);
        if (!a.set.empty()) resolve(root_);
        break;
    }
    }
    conds(root_, false);
    relayout();
    reveal(root_);
    saveUi();
}

// ---- step sequences ---------------------------------------------------------------------------------

// A three-component Tausworthe generator, seeded per editor.
uint32_t Gui::random() {
    uint32_t& s1 = taus_[0];
    uint32_t& s2 = taus_[1];
    uint32_t& s3 = taus_[2];
    s1 = ((s1 & 0xfffffffeu) << 12) ^ (((s1 << 13) ^ s1) >> 19);
    s2 = ((s2 & 0xfffffff8u) << 4) ^ (((s2 << 2) ^ s2) >> 25);
    s3 = ((s3 & 0xfffffff0u) << 17) ^ (((s3 << 3) ^ s3) >> 11);
    return s1 ^ s2 ^ s3;
}

// Params <prefix><n>.<leaf>, n = 1..count, as a step sequence. insert / delete shift every leaf at
// step index; reset sets one leaf row to its defaults; random fills it with random valid values,
// by these rules for the rows (on, tie, accent: a coin; octave -1..1; note_order: steps
// that are on 0..7, steps that are off the previous on-step's value; transpose: a major or minor
// scale degree, the scale picked once per row), uniform over the param's values otherwise.
void Gui::sequence(Node& n, const Action& a) {
    if (a.count < 1) return;
    auto id = [&](int step, const std::string& leaf) { return state_.indexOf(a.prefix + std::to_string(step) + "." + leaf); };
    if (a.target == "reset" || a.target == "random") {
        const std::string& leaf = a.leaf;
        if (a.target == "reset") {
            for (int step = 1; step <= a.count; ++step)
                if (int q = id(step, leaf); q >= 0) setParam(q, state_.def(q).def);
            return;
        }
        static const int major[7] = {0, 2, 4, 5, 7, 9, 11}, minor[7] = {0, 2, 3, 5, 7, 8, 10};
        const int* scale = major;
        double lastOn = 0;
        for (int step = 1; step <= a.count; ++step) {
            int q = id(step, leaf);
            if (q < 0) continue;
            uint32_t r = random();
            const ParamDef& d = state_.def(q);
            double v;
            if (leaf == "on" || leaf == "tie" || leaf == "accent") {
                v = r & 1;
            } else if (leaf == "octave") {
                v = (int)(r % 3) - 1;
            } else if (leaf == "note_order") {
                int on = id(step, "on");
                if (on < 0 || state_.get(on) != 0) lastOn = v = r & 7;
                else v = std::clamp(lastOn, -2.0, 9.0);
            } else if (leaf == "transpose") {
                if (step == 1) scale = (random() & 1) ? major : minor;   // step 1 takes a second value for the scale
                v = scale[r % 7];
            } else {
                double t = d.steps > 0 ? double(r % (uint32_t)(d.steps + 1)) / d.steps : (r >> 8) / double(1 << 24);
                v = state_.fromNormal(q, t);
            }
            setParam(q, v);
        }
        return;
    }
    std::string idx = subst(n, a.index);
    const char* p = idx.c_str();
    double at;
    if (!parseNumber(p, p + idx.size(), at)) return;
    int k = std::clamp((int)std::lround(at), 1, a.count);
    std::vector<std::string> leaves;
    std::string first = a.prefix + "1.";
    for (size_t q = 0; q < state_.size(); ++q)
        if (state_.def(q).id.compare(0, first.size(), first) == 0) leaves.push_back(state_.def(q).id.substr(first.size()));
    for (auto& leaf : leaves) {
        if (a.target == "insert") {   // index..count-1 one up (the last dropped), index to its defaults
            for (int step = a.count; step > k; --step)
                if (id(step, leaf) >= 0 && id(step - 1, leaf) >= 0) setParam(id(step, leaf), state_.get(id(step - 1, leaf)));
            if (id(k, leaf) >= 0) setParam(id(k, leaf), state_.def(id(k, leaf)).def);
        } else if (a.target == "delete") {   // index+1..count one down, count to its defaults
            for (int step = k; step < a.count; ++step)
                if (id(step, leaf) >= 0 && id(step + 1, leaf) >= 0) setParam(id(step, leaf), state_.get(id(step + 1, leaf)));
            if (id(a.count, leaf) >= 0) setParam(id(a.count, leaf), state_.def(id(a.count, leaf)).def);
        }
    }
}

// A press cut short (the tree rebuilt, the editor closed) ends as a release far outside, so held
// notes stop and springs return.
void Gui::releasePress() {
    if (!live(press_)) return;
    Hit h = press_;
    press_ = {};
    stepDir_ = 0;
    const Widget& w = wid(h);
    if (w.kind == Kind::Custom && w.ops->up) w.ops->up(*this, h, rectOf(*h.node, h.i), INT_MIN / 2, INT_MIN / 2);
    if (w.kind == Kind::Dial && w.spring >= 0) setNorm(h, w.spring);
}

void Gui::setLearnTarget(const Hit& h) {
    if (live(learnTarget_)) invalidate(rectOf(*learnTarget_.node, learnTarget_.i));
    int p = h ? inst(h).param : -1;
    learnTarget_ = p >= 0 && state_.def(p).host ? h : Hit{};
    state_.learn(learnTarget_ ? p : -1);
    if (live(learnTarget_)) invalidate(rectOf(*h.node, h.i));
}

void Gui::drag(const Hit& h, int x, int y, bool shift, bool start) {
    const Widget& w = wid(h);
    Rect r = rectOf(*h.node, h.i);
    if (w.kind == Kind::Dial && w.drag == DragAbsolute) {
        int len = std::max((w.vertical ? r.h : r.w) - 2 * w.margin - 1, 1);
        setNorm(h, w.vertical ? 1.0 - double(y - r.y - w.margin) / len : double(x - r.x - w.margin) / len);
        return;
    }
    if (w.kind == Kind::Dial && w.drag == DragRotary) {
        // Shortcut: a 270 degree sweep (7:30 to 4:30 o'clock) around the rect centre is assumed.
        double a = std::atan2(x - (r.x + r.w / 2.0), (r.y + r.h / 2.0) - y) * 57.29577951308232;
        setNorm(h, (a + 135) / 270);
        return;
    }
    // Relative drag: re-anchor while in range, so overshoot past an end is kept.
    bool vertical = w.kind == Kind::Number || w.vertical;
    int pos = vertical ? y : x;
    if (start) {
        anchorNorm_ = norm(*h.node, h.i);
        anchorPos_ = pos;
        zone_ = 0;   // "sensitivityZones": the column the drag starts in picks the rate
        if (w.kind == Kind::Number && !w.zones.empty() && r.w > 0)
            zone_ = w.zones[(size_t)std::clamp((int)((long long)(x - r.x) * (long long)w.zones.size() / r.w), 0, (int)w.zones.size() - 1)];
        return;
    }
    // Rates are per design pixel, so a skin at a higher density drags at the same speed on screen.
    double px = skin_->density;
    double perPixel = w.sensitivity / (200.0 * px);   // dials: a full range per 200 px at 1.0
    if (w.kind == Kind::Number) {                    // numbers: sensitivity is value units per pixel
        int p = inst(h).param;
        double span = p >= 0 ? state_.def(p).max - state_.def(p).min : w.rangeMax - w.rangeMin, units = zone_ > 0 ? zone_ : w.sensitivity;
        perPixel = units <= 0 ? 1 / (200.0 * px) : span != 0 ? units / std::fabs(span) / px : 0;   // a log taper gets the linear rate
    }
    double t = anchorNorm_ + (vertical ? anchorPos_ - pos : pos - anchorPos_) * perPixel * (shift ? w.fine : 1.0);
    if (w.kind == Kind::Number && w.hasRange && inst(h).param >= 0) {   // "range" bounds the drag within the param
        double a = state_.toNormal(inst(h).param, w.rangeMin), b = state_.toNormal(inst(h).param, w.rangeMax);
        t = std::clamp(t, std::min(a, b), std::max(a, b));
    }
    if (t >= 0 && t <= 1) {
        anchorNorm_ = t;
        anchorPos_ = pos;
    }
    setNorm(h, t);
}

void Gui::mouseDown(int x, int y, bool right, bool dbl, bool shift, bool ctrl) {
    hideTip(true);
    if (!menus_.empty()) {   // a press inside a menu waits for its release; outside it only closes them
        size_t level;
        int row;
        if (menuAt(x, y, level, row)) menuPressed_ = true;
        else closeMenus();
        return;
    }
    if (editing_on_) {
        if (!right && edit_.r.contains(x, y)) {   // in the field: place the caret, or select all on a double-click
            edit_.caret = dbl ? edit_.text.size() : editIndexAt(x, y);
            if (dbl) edit_.anchor = 0;
            else if (!shift) edit_.anchor = edit_.caret;
            editDrag_ = !dbl;
            restartBlink();
            invalidate(edit_.r);
            return;
        }
        finishEdit(true);   // clicking elsewhere commits, and the click goes on
    }
    if (live(press_)) return;
    Hit h = hit(x, y);
    // A press on a control that takes the keyboard focuses it, and one on empty space lets go. A press on
    // anything else, a button or the piano, leaves the focus where it is, as a toolbar does. A text box
    // has it while it is typed into (startEdit), which not every press on one begins.
    if (const Hit f = focusFor(h); !h || (focusable(f) && wid(f).kind != Kind::Textbox)) {
        setFocus(f);
        if (!live(focus_)) releaseKeys();
    }
    if (right) {   // context menus open on the release; empty space has none (the scale menu is a skin's { "scale": "menu" })
        if (h && wid(h).kind == Kind::Custom && wid(h).ops && wid(h).ops->right) wid(h).ops->right(*this, h, rectOf(*h.node, h.i), x, y, shift, false);
        return;
    }
    if (!h) return;
    if (learnOn_) setLearnTarget(h);   // MIDI learn: the clicked control learns
    const Widget& w = wid(h);
    Rect r = rectOf(*h.node, h.i);
    switch (w.kind) {
    case Kind::Button:
        press_ = h;
        invalidate(r);
        if (w.press == PressDown) act(h);
        else if (w.press != PressUp) {
            if (w.toggle) flip(h);
            else if (w.action.type != Action::Step) { begin(h); setPlain(h, 1); }
            nextRepeat_ = Clock::now() + ms(400);
            runAction(*h.node, h.i, w.action);
        }
        break;
    case Kind::Dropdown:
        dropdown(h);
        break;
    case Kind::Embed:   // a press on an embed is one on its scrollbar
        barDown(h, x, y);
        break;
    case Kind::List:
        if (!barDown(h, x, y)) listDown(h, x, y, dbl, shift, ctrl);
        break;
    case Kind::Custom:
        if (!w.ops) break;
        if (dbl && w.ops->dbl) w.ops->dbl(*this, h, r, x, y);
        else if (w.ops->down && w.ops->down(*this, h, r, x, y, shift)) press_ = h;
        break;
    case Kind::Textbox:
        if (barDown(h, x, y) || !w.editable || w.key.empty()) break;
        if (crossAt(*h.node, h.i, x)) {
            clearBox(h, x, y);
            break;
        }
        if (w.editOnClick) {
            startEdit(h, true, x, y);
            editDrag_ = true;
        } else if (dbl) {
            startEdit(h, false, x, y);
        }
        break;
    case Kind::Number:
        if (const Skin::Stepper* st = stepperOf(*h.node, h.i); st && (x < r.x + st->width || x >= r.x + r.w - st->width)) {
            stepDir_ = x < r.x + st->width ? -1 : 1;   // a press on a stepper: one step now, more while held
            press_ = h;
            begin(h);
            stepNumber(h, stepDir_);
            nextRepeat_ = Clock::now() + ms(400);
            break;
        }
        if (dbl && w.editable) {
            startEdit(h, false, x, y);
            break;
        }
        if (!w.dragOn && !dbl) break;   // "drag": false
        [[fallthrough]];
    case Kind::Dial:
        begin(h);
        if (dbl) {   // "reset": the default, 0 when the range holds 0, or nothing
            int p = inst(h).param;
            double lo = p >= 0 ? state_.def(p).min : w.rangeMin, hi = p >= 0 ? state_.def(p).max : w.rangeMax;
            if (w.reset == Widget::ResetDefault) setPlain(h, defaultOf(h));
            else if (w.reset == Widget::ResetZero && std::min(lo, hi) <= 0 && std::max(lo, hi) >= 0) setPlain(h, 0);
            end();
            break;
        }
        press_ = h;
        drag(h, x, y, shift, true);
        break;
    default:   // a veil swallows the click
        break;
    }
    updateStatus();
}

// A press on a widget's scrollbar drags its thumb, or pages toward the press; false when it missed the bar.
bool Gui::barDown(const Hit& h, int x, int y) {
    const Rect t = thumb(*h.node, h.i);
    if (t.empty() || !bar(*h.node, h.i).contains(x, y)) return false;
    if (t.contains(x, y)) {
        press_ = h;
        anchorPos_ = y;
        anchorScroll_ = inst(h).scroll;
        invalidate(t);
    } else {
        const int page = rectOf(*h.node, h.i).h;
        setScroll(*h.node, h.i, inst(h).scroll + (y < t.y ? -page : page));
    }
    return true;
}

void Gui::mouseMove(int x, int y, bool shift) {
    const int fromX = mouseX_, fromY = mouseY_;
    mouseX_ = x;
    mouseY_ = y;
    if (!menus_.empty()) {   // the highlight follows the pointer; leaving the menus keeps it
        size_t level;
        int row;
        if (!menuAt(x, y, level, row)) return;
        // On the way to an open submenu the parent keeps its row: across the pad and shadow at its
        // edge (no row), and across the rows a pointer heading for the submenu passes over
        const bool subOpen = level + 1 < menus_.size();
        if (subOpen && (row < 0 || aimsAt(menus_[level + 1].r, fromX, fromY, x, y))) return;
        hoverMenu(level, row);
        return;
    }
    if (editDrag_ && editing_on_) {
        edit_.caret = editIndexAt(x, y);
        invalidate(edit_.r);
        return;
    }
    if (live(rowDrag_.from)) {   // a press on a draggable row: a drag once it has moved 4 px
        if (!rowDrag_.on && std::max(std::abs(x - rowDrag_.x), std::abs(y - rowDrag_.y)) >= skin_->dp(4)) {
            rowDrag_.on = true;
            hideTip(true);
        }
        if (rowDrag_.on) {
            dragOver(x, y, shift);
            return;
        }
    }
    if (live(press_)) {
        wantFrames();
        const Widget& w = wid(press_);
        if (w.kind == Kind::Dial || (w.kind == Kind::Number && !stepDir_)) {
            drag(press_, x, y, shift, false);
        } else if (w.kind == Kind::Custom && w.ops->drag) {
            w.ops->drag(*this, press_, rectOf(*press_.node, press_.i), x, y, shift);
        } else if (w.kind == Kind::Embed || w.kind == Kind::List || w.kind == Kind::Textbox) {
            Node& n = *press_.node;
            Rect b = bar(n, press_.i), t = thumb(n, press_.i);
            int travel = b.h - t.h, range = contentHeight(n, press_.i) - b.h;
            if (travel > 0) setScroll(n, press_.i, anchorScroll_ + (int)((long long)(y - anchorPos_) * range / travel));
        }
        updateStatus();
        return;
    }
    Hit tip = tipAt(root_, x, y);
    const int tipRow = live(tip) && !wid(tip).rowTip.empty() ? listPlaceAt(tip, x, y) : -1;
    if (skin_->tooltip.on) {   // shown after the pointer rests on one widget (one row of a list with a rowTip); moving on hides it
        if (!(tip == tipHit_ && tip.gen == tipHit_.gen && tipRow == tipRow_)) {
            hideTip(false);
            tipBlocked_ = false;
            tipHit_ = tip;
            tipRow_ = tipRow;
        }
        if (tipShown_.empty()) tipStill_ = Clock::now();
    } else {
        std::string text = tipText(tip);
        if (text != tip_) {
            tip_ = text;
            if (window) platformTip(window, tip_);
        }
    }
    Hit h = hit(x, y);
    if (!(h == hover_ && live(hover_))) {
        if (live(hover_)) {
            Rect r = rectOf(*hover_.node, hover_.i);
            invalidate(r);
            const Widget& o = wid(hover_);
            if (o.ops && o.ops->hover) o.ops->hover(*this, hover_, r, INT_MIN / 2, INT_MIN / 2);
        }
        hover_ = h;
        wheelAcc_ = 0;
        if (h) invalidate(rectOf(*h.node, h.i));
        const bool field = h && (wid(h).kind == Kind::Number || wid(h).kind == Kind::Dial) && inst(h).param >= 0;   // a plot over it lights its own
        light(field ? std::vector<int>{inst(h).param} : std::vector<int>{});
    }
    if (h && wid(h).ops && wid(h).ops->hover) wid(h).ops->hover(*this, h, rectOf(*h.node, h.i), x, y);
    updateStatus();
}

void Gui::mouseUp(int x, int y, bool shift) {
    if (!menus_.empty()) {
        // A release soon after opening is ignored (unless the menu was pressed), so a click opens
        // it and leaves it open. Later, a release over an item picks it. With a release guard (the
        // press-drag-release style) a release outside closes the menus; without one it is ignored,
        // so a click on a button that opens a menu below it leaves the menu open.
        const MenuStyle& st = *menus_[0].style;
        if (!menuPressed_ && Clock::now() - menuOpened_ < ms(st.releaseGuard)) return;
        size_t level;
        int row;
        if (menuAt(x, y, level, row)) {
            const MenuEntry& e = row >= 0 ? menus_[level].items[row] : MenuEntry();
            if (row >= 0 && e.items.empty() && !e.separator && !e.disabled) pickMenu(e.id);
        } else if (st.releaseGuard > 0) {
            closeMenus();
        }
        return;
    }
    editDrag_ = false;
    if (rowDrag_.on) {   // the drop: "<target id>\t<copy|move>\t<count>\t<ids, a comma between>\t<target row>" to its key; Shift moves (but rows that cannot)
        dragOver(x, y, shift);
        const RowDrag d = rowDrag_;
        endRowDrag();
        if (d.takes && live(d.target)) {
            const Widget& tw = wid(d.target);
            std::string ids;
            for (auto& i : d.ids) ids += (ids.empty() ? "" : ",") + i;
            state_.setData(subst(*d.target.node, tw.dropKey), d.id + "\t" + (shift && !d.fixed ? "move" : "copy") + "\t" + std::to_string(++clickCount_) + "\t" + ids + "\t" + std::to_string(d.row));
            if (d.runs) runAction(*d.target.node, d.target.i, tw.dropAction);
        }
        press_ = {};
        return;
    }
    if (live(rowDrag_.from)) {   // released where it was pressed: a press on a pick chooses its row now
        const RowDrag d = rowDrag_;
        endRowDrag();
        if (const int row = d.deferred ? listRowAt(d.from, d.x, d.y) : -1; row >= 0) chooseRow(d.from, row);
    }
    if (!live(press_)) {
        press_ = {};
        return;
    }
    Hit h = press_;
    press_ = {};
    stepDir_ = 0;
    const Widget& w = wid(h);
    Rect r = rectOf(*h.node, h.i);
    invalidate(r);
    if (w.kind == Kind::Button && (w.press == PressMomentary || w.press == PressRepeat)) {
        if (w.toggle) flip(h);
        else if (w.action.type != Action::Step) { setPlain(h, 0); end(); }
        if (w.action.type != Action::Step) runAction(*h.node, h.i, w.action);   // a nudge acts only while held
    } else if (w.kind == Kind::Button && w.press == PressUp) {
        if (r.contains(x, y)) act(h);
    } else {
        if (w.kind == Kind::Custom && w.ops->up) w.ops->up(*this, h, r, x, y);
        if (w.kind == Kind::Dial && w.spring >= 0) setNorm(h, w.spring);
        end();
    }
    mouseMove(x, y, shift);
}

// Right releases: a custom kind's right hook, or the widget's context menu at the pointer.
void Gui::rightUp(int x, int y, bool shift) {
    if (!menus_.empty() || editing_on_) return;
    Hit h = hit(x, y);
    if (!h) return;
    const Widget& w = wid(h);
    if (w.kind == Kind::Custom && w.ops && w.ops->right) w.ops->right(*this, h, rectOf(*h.node, h.i), x, y, shift, true);
    else if (w.kind == Kind::List && w.json.has("contextRow")) {
        // the row's number before any filter hid rows, which is how the processor counts them
        const std::vector<Item> items = listRowItems(h, listRowAt(h, x, y));
        if (!items.empty()) contextMenu(h, x, y, items);
    } else if (!w.context.empty()) contextMenu(h, x, y);
}

// A list's menu for one of its rows: the row, as "contextRow" text data, for whatever the menu runs, the row lit
// until the menu and the modal that may follow close, and the items, "{cell:n}" in a label the row's n-th cell so
// the menu names what it is for. None when the row is not there.
std::vector<Item> Gui::listRowItems(const Hit& h, int row) {
    const Widget& w = wid(h);
    // The model is read again here, and the processor may have shortened the list since the rows were counted.
    const ListModel keep = listModel(*h.node, h.i);
    const auto& model = *keep;
    const int at = placeOf(model, row);
    if (row < 0 || at < 0) return {};
    const std::vector<std::string> cells = model[(size_t)at].cells;
    // A list with "picked": a right-click off its picks lets them go, as a click would; on one of two or more, the
    // menu is for them all, and its labels read their rows (rowLabel), the one right-clicked first.
    int picks = 0;
    std::vector<std::vector<std::string>> rows{cells};
    if (!w.picked.empty() && !cells.empty()) {
        const auto now = pickedOf(*h.node, h.i);
        if (now && !now->count(cells[0])) setPicked(h, {});
        else if (now && now->size() >= 2) {
            picks = (int)now->size();
            for (auto& m : model)
                if (!m.cells.empty() && m.cells[0] != cells[0] && now->count(m.cells[0])) rows.push_back(m.cells);
        }
    }
    std::string v = std::to_string(row);
    for (auto& c : cells) v += "\t" + c;
    state_.setData(subst(*h.node, w.json["contextRow"].str()), v);
    unlight(root_);
    inst(h).context = row;
    contextLit_ = true;
    invalidate(rectOf(*h.node, h.i));
    std::function<void(std::vector<Item>&)> fill = [&](std::vector<Item>& items) {
        for (size_t k = 0; k < items.size();) {
            bool emptied = false;
            items[k].label = rowLabel(items[k].label, rows, picks, false, &emptied);
            if ((items[k].optional && emptied) || !test(*h.node, items[k].show)) {
                items.erase(items.begin() + (long)k);
                continue;
            }
            fill(items[k].items);
            ++k;
        }
    };
    std::vector<Item> items = w.context;
    fill(items);
    return items;
}

void Gui::unlight(Node& n) {
    for (size_t i = 0; n.view && i < n.w.size(); ++i) {
        if (n.w[i].context >= 0) { n.w[i].context = -1; invalidate(rectOf(n, (int)i) & n.clip); }
        if (n.w[i].child) unlight(*n.w[i].child);
    }
}

// The place under x, y in the rows shown, as the lines and cells lie (listGeom), and that row's or cell's rect; -1
// between them. It may be past the last row.
int Gui::listPlaceAt(const Hit& h, int x, int y, Rect* cell) const {
    const ListGeom g = listGeom(*h.node, h.i);
    const int at = y - g.y + inst(h).scroll, ax = x - g.x, a = g.across > 1 ? ax / g.pitchX : 0;
    if (at < 0 || at % g.pitchY >= g.cellH) return -1;
    if (g.across > 1 && (ax < 0 || a >= g.across || ax % g.pitchX >= g.cellW)) return -1;
    if (cell) *cell = {g.x + a * g.pitchX, g.y + at / g.pitchY * g.pitchY - inst(h).scroll, g.cellW, g.cellH};
    return at / g.pitchY < g.lines ? a * g.lines + at / g.pitchY : -1;
}

// The number of the row under x, y (see ListRow::src), -1 between rows and past the last.
int Gui::listRowAt(const Hit& h, int x, int y) const {
    const int place = listPlaceAt(h, x, y);
    if (place < 0) return -1;
    const ListModel model = listModel(*h.node, h.i);
    return place < (int)model->size() ? (*model)[(size_t)place].src : -1;
}

void Gui::mouseLeave() {
    hideTip(false);
    tipHit_ = {};
    if (live(press_) || !live(hover_)) return;
    Rect r = rectOf(*hover_.node, hover_.i);
    invalidate(r);
    const Widget& o = wid(hover_);
    if (o.ops && o.ops->hover) o.ops->hover(*this, hover_, r, INT_MIN / 2, INT_MIN / 2);
    hover_ = {};
    light({});
    updateStatus();
}

// Dials and numbers with a "wheel" fraction move by it per notch (Shift multiplies it by fine); a
// stepped param keeps the unsnapped remainder between notches and lands on the nearest step.
// Elsewhere the wheel scrolls the embed or list under the pointer.
void Gui::wheel(int x, int y, double notches, bool shift) {
    if (live(press_) || !menus_.empty()) return;
    hideTip(true);
    Hit h = hit(x, y);
    if (h && wid(h).kind == Kind::Custom && wid(h).ops && wid(h).ops->wheel) {
        wid(h).ops->wheel(*this, h, rectOf(*h.node, h.i), x, y, notches, shift);
        return;
    }
    if (h && (wid(h).kind == Kind::Dial || wid(h).kind == Kind::Number) && wid(h).wheel > 0) {
        const Widget& w = wid(h);
        int steps = stepsOf(*h.node, h.i);
        double target = norm(*h.node, h.i) + wheelAcc_ + notches * w.wheel * (shift ? w.fine : 1.0);
        target = std::clamp(target, 0.0, 1.0);
        double snapped = steps > 0 ? std::round(target * steps) / steps : target;
        wheelAcc_ = target - snapped;
        begin(h);
        setNorm(h, snapped);
        end();
        return;
    }
    // Shortcut: 30 px per notch in embeds (a fixed step, not measured), a row in lists, a line in a textbox.
    if (Hit e = scroller(root_, x, y)) {
        const Widget& w = wid(e);
        int step = w.kind == Kind::List      ? listGeom(*e.node, e.i).pitchY * w.wheelRows
                   : w.kind == Kind::Textbox ? skin_->fonts[w.text.font].height * w.wheelRows
                                             : skin_->dp(30);
        setScroll(*e.node, e.i, inst(e).scroll - (int)std::lround(notches * step));
    }
}

// ---- the focus: the control that has the keyboard ---------------------------------------------------

Gui::Spot Gui::spotOf(const Hit& h) const { return live(h) ? Spot{h.node->path, h.node->viewName, h.i} : Spot{}; }

Hit Gui::hitAt(const Spot& s) {
    Node* n = s.i < 0 ? nullptr : nodeAt(s.path);
    return n && n->viewName == s.view && s.i < (int)n->w.size() ? Hit{n, s.i, gen_} : Hit{};
}

bool Gui::reachable(const Hit& h) const {
    if (!live(h) || !visible(inst(h)) || !enabled(*h.node, h.i)) return false;
    for (const Node* n = h.node; n->parent; n = n->parent) {
        const Node& p = *n->parent;
        size_t k = 0;
        while (k < p.w.size() && p.w[k].child.get() != n) ++k;
        if (k == p.w.size() || !visible(p.w[k])) return false;
    }
    return true;
}

// The controls that hold a value the keys can change, or text they can type.
bool Gui::focusable(const Hit& h) const {
    if (!reachable(h)) return false;
    const Widget& w = wid(h);
    switch (w.kind) {
    case Kind::Dropdown: return inst(h).param >= 0;   // one with no param is a menu button
    case Kind::List: return w.rowHeight > 0;
    case Kind::Dial: return w.spring < 0;   // a wheel that springs back is for holding
    case Kind::Number: return w.dragOn || w.editable;
    case Kind::Textbox: return w.editable && !w.key.empty() && w.text.font >= 0;
    default: return false;
    }
}

// A dial hands the focus to the number in its view that shows the same param: that field is where the value
// reads and where one is typed, so a knob and its value are one stop for Tab, not two.
Hit Gui::focusFor(const Hit& h) const {
    if (!h || wid(h).kind != Kind::Dial || inst(h).param < 0) return h;
    const Node& n = *h.node;
    for (size_t i = 0; i < n.w.size(); ++i)
        if (const Hit f{h.node, (int)i, gen_}; n.view->widgets[i].kind == Kind::Number && n.w[i].param == inst(h).param && focusable(f)) return f;
    return h;
}

void Gui::setFocus(const Hit& h) {
    if (live(h) && live(focus_) && h == focus_) return;
    if (live(focus_)) invalidate(rectOf(*focus_.node, focus_.i) & focus_.node->clip);
    focus_ = live(h) ? h : Hit{};
    if (!live(focus_)) return;
    invalidate(rectOf(*h.node, h.i) & h.node->clip);
    if (window) platformFocus(window, true);
}

std::string Gui::focusPath() const {
    return live(focus_) ? (focus_.node->path.empty() ? "" : focus_.node->path + "/") + wid(focus_).name : std::string();
}

// The controls in sight, in the order the skin lists them, an embed's where the embed stands.
std::vector<Hit> Gui::focusOrder() {
    std::vector<Hit> out;
    std::function<void(Node&)> walk = [&](Node& n) {
        for (size_t i = 0; n.view && i < n.w.size(); ++i) {
            const Hit h{&n, (int)i, gen_};
            if (n.w[i].child) {
                if (visible(n.w[i]) && enabled(n, (int)i)) walk(*n.w[i].child);
            } else if (focusable(h) && focusFor(h) == h && !(rectOf(n, (int)i) & n.clip).empty()) {
                out.push_back(h);
            }
        }
    };
    if (modalShown_.empty()) walk(root_);
    else if (modalBox_ >= 0 && visible(root_.w[modalBox_]) && root_.w[modalBox_].child) walk(*root_.w[modalBox_].child);
    return out;
}

// Tab: the control after `from`, or the one before it, round the ends; from none, the first or the last.
void Gui::tabFocus(int dir, const Hit& from) {
    const std::vector<Hit> order = focusOrder();
    if (order.empty()) return;
    const auto at = live(from) ? std::find(order.begin(), order.end(), from) : order.end();
    const size_t n = order.size();
    setFocus(order[at == order.end() ? (dir > 0 ? 0 : n - 1) : ((size_t)(at - order.begin()) + n + dir) % n]);
}

// The plate the control's centre is in, drawn with one of the skin's "focus" "groups" images, the smallest when
// boxes nest. Boxes and their controls share a view.
int Gui::groupBox(const Hit& h) const {
    const Node& n = *h.node;
    const Rect r = rectOf(n, h.i);
    const int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    int best = -1;
    long long area = 0;
    for (size_t i = 0; i < n.w.size() && !skin_->focusGroups.empty(); ++i) {
        const Widget& w = n.view->widgets[i];
        if (w.kind != Kind::Plate || !visible(n.w[i]) || std::find(skin_->focusGroups.begin(), skin_->focusGroups.end(), w.fill.image) == skin_->focusGroups.end())
            continue;
        const Rect b = rectOf(n, (int)i);
        const long long a = (long long)b.w * b.h;
        if (b.contains(cx, cy) && (best < 0 || a < area)) best = (int)i, area = a;
    }
    return best;
}

// The Focus action: "nextGroup" and "prevGroup" move to the first control of the group after the focused
// control's or before it, "nextPane" and "prevPane" to the first control of the pane, round the ends; with
// nothing focused, to the first or the last. A group is the box a control sits in (groupBox), or its view
// when it is in none; a pane is the embed of the root view it is in. Both follow the order Tab does.
void Gui::focusStep(const std::string& where) {
    const bool pane = where == "nextPane" || where == "prevPane";
    const int dir = where == "nextGroup" || where == "nextPane" ? 1 : where == "prevGroup" || where == "prevPane" ? -1 : 0;
    const std::vector<Hit> order = focusOrder();
    if (!dir || order.empty()) return;
    auto ownerOf = [&](const Hit& h) {   // the group or pane, as the node that holds it and a box in that node
        if (!pane) return std::make_pair((const Node*)h.node, groupBox(h));
        const Node* n = h.node;
        while (n->parent && n->parent != &root_) n = n->parent;
        return std::make_pair(n, -1);
    };
    std::vector<std::pair<const Node*, int>> owners;   // in the order their first controls stand
    std::vector<size_t> firsts;
    int at = -1;
    for (size_t k = 0; k < order.size(); ++k) {
        const auto o = ownerOf(order[k]);
        auto it = std::find(owners.begin(), owners.end(), o);
        if (it == owners.end()) {
            owners.push_back(o);
            firsts.push_back(k);
            it = owners.end() - 1;
        }
        if (live(focus_) && order[k] == focus_) at = (int)(it - owners.begin());
    }
    const int n = (int)owners.size();
    const int to = at < 0 ? (dir > 0 ? 0 : n - 1) : ((at + dir) % n + n) % n;
    setFocus(order[firsts[(size_t)to]]);
}

Node* Gui::modalNode() {
    if (isPopup_) return &root_;
    if (modalShown_.empty() || modalBox_ < 0 || !visible(root_.w[modalBox_])) return nullptr;
    return root_.w[modalBox_].child.get();
}

// The button Enter presses in a modal: its view's "enter", when it shows and takes input.
Hit Gui::defaultButton() {
    Node* n = modalNode();
    Hit b;
    if (!n || !n->view || n->view->enter.empty() || !findWidget(*n, n->view->enter, b, false)) return {};
    return reachable(b) ? b : Hit{};
}

// A modal opening: its view's "focus" widget has the keyboard. A text box waits for its first key to start
// typing, so it copies its text no sooner than that, by when the processor has filled it in.
void Gui::focusModal() {
    Node* n = modalNode();
    Hit f;
    if (n && n->view && !n->view->focus.empty() && findWidget(*n, n->view->focus, f, false) && focusable(f)) setFocus(f);
}

// Shift+F10 or the menu key on the focused control: its right-click menu, under it, or a list's for its selected
// row, under that row. A control with no menu of its own has the menu of the group box it sits in. Whether there
// is one; open: and opens it.
bool Gui::focusMenu(const Hit& h, bool open) {
    const Widget& w = wid(h);
    const Rect r = rectOf(*h.node, h.i);
    if (w.kind == Kind::List && w.json.has("contextRow")) {
        int total = 0;
        const ListModel keep = listModel(*h.node, h.i, &total);
        const int row = listSelected(*h.node, h.i, total), at = placeOf(*keep, row);
        if (at < 0 || w.context.empty()) return false;
        if (!open) return true;
        const ListGeom g = listGeom(*h.node, h.i);
        const int x = g.x + at / g.lines * g.pitchX, y = g.y + at % g.lines * g.pitchY - inst(h).scroll + g.cellH;
        const std::vector<Item> items = listRowItems(h, row);
        if (!items.empty()) contextMenu(h, std::clamp(x, r.x, r.x + r.w), std::clamp(y, r.y, r.y + r.h), items);
        return true;
    }
    Hit owner = h;
    if (w.context.empty()) {
        const int box = groupBox(h);
        if (box < 0 || h.node->view->widgets[(size_t)box].context.empty()) return false;
        owner = {h.node, box, gen_};
    }
    if (open) contextMenu(owner, r.x, r.y + r.h);
    return true;
}

// A chord of one of the focused control's menu items (its "key") chooses that item, as a pick from the menu does:
// a list's for its selected row. A control with no menu of its own has its box's, as for Shift+F10.
bool Gui::itemKey(const Hit& h, Key k, unsigned ch, int mods, bool fromHost) {
    const Widget& w = wid(h);
    Hit owner = h;
    if (w.context.empty() && w.kind != Kind::List) {
        const int box = groupBox(h);
        if (box < 0) return false;
        owner = {h.node, box, gen_};
    }
    std::function<const Item*(const std::vector<Item>&)> find = [&](const std::vector<Item>& items) -> const Item* {
        for (auto& it : items) {
            if (it.separator || it.disabled) continue;
            for (const Binding& b : it.keys)
                if ((b.shift ? 1 : 0) + (b.ctrl ? 2 : 0) + (b.alt ? 4 : 0) == mods && (b.ch ? b.ch == ch : b.key == k)) return &it;
            if (const Item* sub = find(it.items)) return sub;
        }
        return nullptr;
    };
    const Item* hit = find(wid(owner).context);
    if (!hit) return false;
    if (secondCopy(k, ch, mods, fromHost)) return true;
    std::vector<Item> rowItems;   // a list's menu as its selected row has it: an item left out for that row takes no key
    if (w.kind == Kind::List && w.json.has("contextRow")) {
        int total = 0;
        listModel(*h.node, h.i, &total);   // the count only; the rows stay cached
        rowItems = listRowItems(h, listSelected(*h.node, h.i, total));
        if (rowItems.empty() || !(hit = find(rowItems))) return true;   // no row selected, or not this row's: nothing to act on
    }
    const Item it = *hit;   // a copy: what it runs may change the tree under it
    if (it.action.type != Action::None) {
        runAction(*owner.node, owner.i, it.action);
        return true;
    }
    begin(owner);
    setPlain(owner, it.value);
    end();
    runAction(*owner.node, owner.i, wid(owner).action);
    return true;
}

// A named key for the focused control, true when the control has a use for it. Tab moves on and Escape lets go.
// The arrows step a number or a dial by one of its steps, ten with Shift or by Page Up and Page Down, and a
// dropdown to the choice above or below. Home and End go to the ends: of the range, of a dropdown's choices.
// Delete and Backspace (the delete key of a keyboard that has only one) set the default. In a list the up and
// down arrows, Home, End and the Page keys move the selection, and in a tree Left and Right fold and open. Enter opens what there is to open: a number for
// typing, a dropdown's menu. A text box that has the focus but is not being typed into starts typing on an
// arrow, Home, End, Delete, Backspace or Enter, and the key then does what it does in the text.
bool Gui::focusKey(Key k, bool shift, bool fromHost) {
    const Hit h = focus_;
    const Widget& w = wid(h);
    if (k == KeyMenu || (k == KeyF10 && shift)) {   // its right-click menu
        if (!focusMenu(h, false)) return false;
        if (!secondCopy(k, 0, 1, fromHost)) focusMenu(h, true);
        return true;
    }
    const bool upDown = k == KeyUp || k == KeyDown, side = k == KeyLeft || k == KeyRight, page = k == KeyPageUp || k == KeyPageDown;
    const bool ends = k == KeyHome || k == KeyEnd, reset = k == KeyDelete || k == KeyBackspace;
    bool uses = k == KeyTab || k == KeyEscape;
    switch (w.kind) {
    case Kind::Number: uses = uses || upDown || side || page || ends || reset || (k == KeyEnter && w.editable); break;
    case Kind::Dial: uses = uses || upDown || side || page || ends || reset; break;
    case Kind::Dropdown: uses = uses || upDown || ends || reset || k == KeyEnter; break;
    case Kind::List: uses = uses || upDown || page || ends || (side && (listGeom(*h.node, h.i).grid || w.treeCell >= 0)) || (k == KeyDelete && w.source == Widget::MidiMap); break;
    case Kind::Textbox: uses = uses || side || ends || reset || (k == KeyEnter && !defaultButton()); break;
    default: break;
    }
    if (!uses) return false;
    if (secondCopy(k, 0, shift ? 1 : 0, fromHost)) return true;
    const int far = 1 << 20;   // more steps than a range holds, so Home and End stop at its ends
    if (k == KeyTab) {
        tabFocus(shift ? -1 : 1, h);
    } else if (k == KeyEscape && w.kind == Kind::List && !w.picked.empty() && pickedOf(*h.node, h.i) && !pickedOf(*h.node, h.i)->empty()) {
        setPicked(h, {});   // a list's picks go first, and the list keeps the keyboard
        invalidate(rectOf(*h.node, h.i));
    } else if (k == KeyEscape) {   // lets go; in a modal, closes it as its Cancel would
        setFocus({});
        if (modalNode()) dismiss();
        releaseKeys();
    } else if (w.kind == Kind::List) {
        listKey(h, k, shift);
    } else if (w.kind == Kind::Textbox) {
        startEdit(h, false, 0, 0);
        if (editing_on_ && k != KeyEnter) keyDown(k, shift, false, false);
    } else if (k == KeyEnter) {
        if (w.kind == Kind::Dropdown) dropdown(h);
        else startEdit(h, false, 0, 0);
    } else if (reset) {
        begin(h);
        setPlain(h, defaultOf(h));
        end();
        if (w.kind == Kind::Dropdown) runAction(*h.node, h.i, w.action);
    } else if (w.kind == Kind::Dropdown) {   // down its menu is on; Home is the menu's top
        stepDropdown(h, (k == KeyDown || k == KeyEnd ? 1 : -1) * (ends ? far : 1));
    } else {                                  // up is more; Home is the least
        begin(h);
        stepNumber(h, (k == KeyUp || k == KeyRight || k == KeyPageUp || k == KeyEnd ? 1 : -1) * (ends ? far : shift || page ? 10 : 1));
        end();
    }
    return true;
}

// A dropdown's choice `dir` on down its menu (up it when negative), stopping at the first and the last, set as
// a pick from the menu sets it. Headings, submenu titles and the items that run an action are not choices.
void Gui::stepDropdown(const Hit& h, int dir) {
    const std::vector<Item> items = itemsOf(*h.node, h.i);
    std::vector<double> values;
    std::function<void(const std::vector<Item>&)> walk = [&](const std::vector<Item>& its) {
        for (auto& it : its) {
            if (isChoice(it)) values.push_back(it.value);
            walk(it.items);
        }
    };
    walk(items);
    const double v = plain(*h.node, h.i);
    int at = 0, n = (int)values.size();
    while (at < n && std::abs(values[(size_t)at] - v) >= 1e-9) ++at;
    const int to = at == n ? (dir > 0 ? 0 : n - 1) : std::clamp(at + dir, 0, n - 1);   // from a value that is no choice: the first or the last
    if (!n || to == at) return;
    begin(h);
    setPlain(h, values[(size_t)to]);
    end();
    runAction(*h.node, h.i, wid(h).action);
}

// The selection of a list moved among the rows it shows, as a click on the row moves it (a bound list's row
// sets its params), and kept in sight a row at a time. With none selected it starts from the top, or for the
// keys that go up from the bottom. In a grid Up and Down move a line of cells, Left and Right a cell, and the Page
// keys a page of lines. A MIDI map's Delete drops the selected assignment. In a list with "picked", Shift moves a
// cursor instead and picks the rows from where the range runs from to it, choosing none; a plain key lets the
// picks go.
// After the row's params are set: the value the row set its param to (its number when it sets none), and a count, so
// that the same row chosen again is news too. The user's choice, where a param that moved may be a session's.
void Gui::noteChosen(const Hit& h, int row) {
    const Widget& w = wid(h);
    if (w.chosen.empty()) return;
    const auto pv = h.node->w[h.i].param >= 0 ? listRowParams(h, row) : std::vector<std::pair<int, double>>();
    char v[32];
    std::snprintf(v, sizeof v, "%g", pv.empty() ? (double)row : pv[0].second);
    state_.setData(subst(*h.node, w.chosen), std::string(v) + "\t" + std::to_string(++clickCount_));
}

void Gui::toggleTree(const Hit& h, const std::string& key) {
    Inst& s = inst(h);
    if (!s.open.erase(key)) s.open.insert(key);
    invalidate(rectOf(*h.node, h.i));
}

// The folded rows a tree list's row src is in, opened so that it shows (not the row itself): none when it shows
// already, a filter shows every row, or there is no such row.
void Gui::openTreeTo(Node& n, int i, int src) {
    const ListModel keep = listModel(n, i);
    if (!n.w[i].list || src < 0 || src >= (int)n.w[i].list->treeKeys.size() || placeOf(*keep, src) >= 0 || !listFilter(n, i).empty()) return;
    const std::string key = n.w[i].list->treeKeys[(size_t)src];
    for (size_t e = key.find('\x1f'); e != std::string::npos && e + 1 < key.size(); e = key.find('\x1f', e + 1)) n.w[i].open.insert(key.substr(0, e + 1));
}

void Gui::listKey(const Hit& h, Key k, bool shift) {
    const Widget& w = wid(h);
    if (k == KeyDelete) {
        listAction(h, Action{Action::MidiMap, "remove"});
        return;
    }
    int total = 0;
    const ListModel keep = listModel(*h.node, h.i, &total);
    const auto& model = *keep;
    const int rows = (int)model.size();
    if (!rows) return;
    Inst& s = inst(h);
    const Rect r = rectOf(*h.node, h.i);
    const ListGeom g = listGeom(*h.node, h.i);
    const int pitch = g.pitchY, page = std::max(1, r.h / pitch - 1);
    int side = g.grid ? g.lines : 1;   // Left and Right: a grid's column
    const bool up = k == KeyUp || k == KeyLeft || k == KeyPageUp || k == KeyEnd;
    const bool picking = shift && !w.picked.empty();
    const int chosen = placeOf(model, listSelected(*h.node, h.i, total));
    int at = picking && placeOf(model, s.cursor) >= 0 ? placeOf(model, s.cursor) : chosen;
    int to = -1;   // a tree's Right on a row open: its first row; Left on a row in another: that row
    if (w.treeCell >= 0 && !picking && (k == KeyLeft || k == KeyRight)) {   // a tree: Right opens a row, Left folds it
        if (chosen < 0) return;
        const ListRow& m = model[(size_t)chosen];
        if (m.parent && m.open == (k == KeyLeft)) {
            toggleTree(h, m.treeKey);
            return;
        }
        if (k == KeyRight ? !m.parent : m.depth == 0) return;
        to = chosen + 1;
        if (k == KeyLeft)
            for (to = chosen; to > 0 && model[(size_t)to].depth >= m.depth;) --to;
    }
    if (at < 0) at = up ? rows : -1, side = 1;
    int step = k == KeyUp ? -1 : k == KeyDown ? 1 : k == KeyLeft ? -side : k == KeyRight ? side : k == KeyPageUp ? -page : page;
    if (g.grid && (k == KeyLeft ? at < side : k == KeyRight && at / side == (rows - 1) / side)) step = 0;   // no column there
    at = to >= 0 ? to : k == KeyHome ? 0 : k == KeyEnd ? rows - 1 : at + step;
    at = std::clamp(at, 0, rows - 1);
    const int row = model[(size_t)at].src, top = at % g.lines * pitch;
    if (picking) {
        int from = placeOf(model, s.anchor);
        if (from < 0) from = chosen >= 0 ? chosen : at, s.anchor = model[(size_t)from].src;
        std::set<std::string> ids;
        pickRange(model, from, at, ids);
        s.cursor = row;
        setPicked(h, ids);
        setScroll(*h.node, h.i, std::max(std::min(s.scroll, top), top + g.cellH - r.h));
        invalidate(r);
        return;
    }
    s.revealed = row;   // in sight by the scroll below, so the paint has no selection to centre
    chooseRow(h, row);
    setScroll(*h.node, h.i, std::max(std::min(s.scroll, top), top + g.cellH - r.h));
}

// ---- keyboard: text entry, menus, lists -------------------------------------------------------------

// HOLLOW_KEYLOG=<path>: where the keyboard path went, appended a line at a time. Opened once, on the first
// call, and left open; unset means every call is one pointer test.
static std::FILE* keyLogFile() {
    static std::FILE* f = [] {
        const char* p = std::getenv("HOLLOW_KEYLOG");
        return p && *p ? std::fopen(p, "a") : nullptr;
    }();
    return f;
}

bool keyLogOn() { return keyLogFile() != nullptr; }

void keyLog(const char* fmt, ...) {
    std::FILE* f = keyLogFile();
    if (!f) return;
    va_list a;
    va_start(a, fmt);
    std::vfprintf(f, fmt, a);
    va_end(a);
    std::fputc('\n', f);
    std::fflush(f);
}

bool Gui::wantsKeys() const { return !menus_.empty() || editing_on_ || live(focus_) || !modalShown_.empty(); }

bool Gui::charPending() const { return charPending_; }

// Text entry, a menu or the focused control is done with the keyboard. A skin with shortcuts keeps it anyway,
// since its chords have to work without a click first; one without hands it back, as the editor always did.
void Gui::releaseKeys() {
    if (window && !wantsKeys() && skin_->keys.empty()) platformFocus(window, false);
}

void Gui::focusLost() {
    closeMenus();
    finishEdit(true);
    setFocus({});
}

// A key nothing in the editor wanted: the skin's "keys" bindings get it, and the first chord that
// matches, where its `when` holds, wins. Running its action is what makes the key ours; an unmatched key
// goes back to the host.
bool Gui::runKey(Key k, unsigned ch, bool shift, bool ctrl, bool alt, bool fromHost) {
    const int mods = (shift ? 1 : 0) | (ctrl ? 2 : 0) | (alt ? 4 : 0);
    for (const Binding& b : skin_->keys) {
        if (b.shift != shift || b.ctrl != ctrl || b.alt != alt) continue;
        if (b.ch ? b.ch != ch : b.key != k) continue;
        if (!test(root_, b.when)) continue;
        if (!secondCopy(k, ch, mods, fromHost)) runAction(root_, 0, b.action);   // Goto, Set and Cycle read no widget, so the root stands in for one
        return true;
    }
    return false;
}

// A key about to be acted on: true when it is the same key by the other route, this close behind the last,
// which is the host sending one press two ways (seen with Shift+digit). That one was acted on already, so
// this copy is ours and does nothing. The memory is then spent, so the next press acts whichever route it
// comes by; a repeat along one route is two presses and never matches, so holding a key still repeats.
bool Gui::secondCopy(Key k, unsigned ch, int mods, bool fromHost) {
    const Time now = Clock::now();
    if (lastChordMods_ == mods && lastChordCh_ == ch && lastChordKey_ == (int)k && lastChordFromHost_ != fromHost &&
        now - lastChordAt_ < ms(50)) {
        lastChordMods_ = -1;
        return true;
    }
    lastChordAt_ = now;
    lastChordCh_ = ch;
    lastChordKey_ = (int)k;
    lastChordMods_ = mods;
    lastChordFromHost_ = fromHost;
    return false;
}

// A chord as a tooltip shows it: "Alt+F", "Shift+1", "Ctrl+Alt+Esc". ASCII on every platform, including
// macOS, because a skin's fonts are bitmap strips and have no ⌥ or ⌘ glyph in them.
std::string Gui::chordName(const Binding& b) {
    std::string s;
    if (b.ctrl) s += "Ctrl+";
    if (b.alt) s += "Alt+";
    if (b.shift) s += "Shift+";
    if (b.ch == ' ') return s + "Space";
    if (b.ch) return s + (char)b.ch;
    switch (b.key) {
    case KeyLeft: return s + "Left";
    case KeyRight: return s + "Right";
    case KeyUp: return s + "Up";
    case KeyDown: return s + "Down";
    case KeyHome: return s + "Home";
    case KeyEnd: return s + "End";
    case KeyPageUp: return s + "PgUp";
    case KeyPageDown: return s + "PgDn";
    case KeyMenu: return s + "Menu";
    case KeyBackspace: return s + "Backspace";
    case KeyDelete: return s + "Delete";
    case KeyEnter: return s + "Enter";
    case KeyEscape: return s + "Esc";
    case KeyTab: return s + "Tab";
    default:
        if (b.key >= KeyF1 && b.key <= KeyF12) return s + "F" + std::to_string(b.key - KeyF1 + 1);
        return {};
    }
}

// The binding that does what this widget's action does, so a tooltip can name the shortcut without the
// skin writing it out twice. Goto matches on view, stack and vars, Set on the vars it writes, and a
// Cycle matches any Set of one of its values, which is how the V and N buttons both show Alt+U.
const Binding* Gui::bindingFor(const Action& a) const {
    if (a.type == Action::None) return nullptr;
    for (const Binding& b : skin_->keys) {
        const Action& x = b.action;
        if (x.type == a.type) {
            if (x.type == Action::Set ? x.vars == a.vars : x.target == a.target && x.stack == a.stack && x.vars == a.vars && x.set == a.set)
                return &b;
        } else if (x.type == Action::Cycle && a.type == Action::Set && a.vars.size() == 1 && a.vars[0].first == x.target &&
                   std::find(x.values.begin(), x.values.end(), a.vars[0].second) != x.values.end()) {
            return &b;
        }
    }
    return nullptr;
}

// A widget's tooltip with its shortcut after it, or the shortcut alone when the widget has no tip of its
// own, so a binding is never invisible. Its {data:key|default} and {var} are filled in as a caption's are.
std::string Gui::tipText(const Hit& h) const {
    if (!live(h)) return {};
    const Widget& w = wid(h);
    std::string tip = w.tip.empty() ? w.tip : withData(*h.node, subst(*h.node, w.tip));
    const std::string& rowTip = !w.gridTip.empty() && listGeom(*h.node, h.i).grid ? w.gridTip : w.rowTip;
    if (!rowTip.empty()) {   // over a row, the row's own, less the lines its cells leave empty
        const int place = listPlaceAt(h, mouseX_, mouseY_);
        const ListModel model = place >= 0 ? listModel(*h.node, h.i) : ListModel();
        if (model && place < (int)model->size()) {
            std::istringstream lines(withData(*h.node, rowLabel(subst(*h.node, rowTip), {(*model)[(size_t)place].cells}, 0, false)));
            std::string row;
            for (std::string line; std::getline(lines, line);) {
                const size_t from = line.find_first_not_of(' ');
                if (from != std::string::npos) row += (row.empty() ? "" : "\n") + line.substr(from, line.find_last_not_of(' ') + 1 - from);
            }
            if (!row.empty()) tip = row;
        }
    }
    const Binding* b = bindingFor(w.action);
    if (!b) return tip;
    std::string chord = chordName(*b);
    return tip.empty() ? chord : tip + " (" + chord + ")";
}

bool Gui::keyDown(Key k, bool shift, bool ctrl, bool alt, unsigned ch, bool fromHost) {
    charPending_ = false;   // set again below for a key whose character the text entry is still waiting for
    if (rowDrag_.on && k == KeyEscape) {   // rows dragged: let go, dropped nowhere
        endRowDrag();
        return true;
    }
    if (!menus_.empty()) {   // arrows move over the top menu's items (skipping separators, wrapping), Enter picks
        Menu& m = menus_.back();
        size_t level = menus_.size() - 1;
        if (k == KeyEscape) {
            closeMenus();
            return true;
        }
        if (m.style->escapeOnly) return true;
        int n = (int)m.items.size();
        if (k == KeyLeft && level > 0) {
            closeMenus(level);
        } else if ((k == KeyEnter || k == KeyRight) && m.sel >= 0 && !m.items[m.sel].items.empty()) {
            openSubmenu(level, m.sel);
            if (menus_.size() > level + 1) keyDown(KeyHome, false, false);
        } else if (k == KeyEnter) {
            if (m.sel >= 0) pickMenu(m.items[m.sel].id);
        } else if (n && (k == KeyUp || k == KeyDown || k == KeyHome || k == KeyEnd)) {
            int dir = k == KeyUp || k == KeyEnd ? -1 : 1;
            int s = k == KeyHome ? -1 : k == KeyEnd ? n : m.sel < 0 && dir < 0 ? n : m.sel;
            for (int t = 0; t < n; ++t) {
                s = ((s + dir) % n + n) % n;
                if (!m.items[s].separator && !m.items[s].disabled) break;
            }
            if (!m.items[s].separator && !m.items[s].disabled) {
                m.sel = s;
                closeMenus(level + 1);
                invalidate(m.r);
            }
        }
        return true;
    }
    if (!editing_on_) {
        // The focused control takes the named keys it has a use for. Any other, and every key that types, goes
        // on as if nothing had the keyboard, so Space still reaches the host's transport.
        if (live(focus_) && !focusable(focus_)) setFocus({});   // it was hidden or disabled since
        // The first key of a value or a name starts typing it, the old text selected so the key replaces it: a
        // digit, minus or point on a number that can be typed into, any key that types on a text box. The
        // character comes next. Shift+digit stays a chord.
        if (live(focus_) && k == KeyNone && !ctrl && !alt) {
            const Widget& w = wid(focus_);
            const bool digit = (ch >= '0' && ch <= '9') || ch == '-' || ch == '.';
            if ((w.kind == Kind::Number && w.editable && digit && !shift) || w.kind == Kind::Textbox) {
                startEdit(focus_, false, 0, 0);
                if (editing_on_) {
                    charPending_ = true;
                    return true;
                }
            }
        }
        if (live(focus_) && k == KeySelectAll && !alt && wid(focus_).kind == Kind::List && !wid(focus_).picked.empty()) {   // every row picked
            if (secondCopy(k, ch, 2 | (shift ? 1 : 0), fromHost)) return true;
            const ListModel keep = listModel(*focus_.node, focus_.i);
            std::set<std::string> ids;
            for (auto& row : *keep)
                if (!row.cells.empty()) ids.insert(row.cells[0]);
            setPicked(focus_, ids);
            invalidate(rectOf(*focus_.node, focus_.i));
            return true;
        }
        if (live(focus_) && k != KeyNone && !ctrl && !alt && focusKey(k, shift, fromHost)) return true;
        if (live(focus_) && itemKey(focus_, k, ch, (shift ? 1 : 0) | (ctrl ? 2 : 0) | (alt ? 4 : 0), fromHost)) return true;
        // The skin's shortcuts get the key; a modal keeps them to itself, since its own controls are what the
        // keyboard is for while it is up.
        if (modalShown_.empty() && !isPopup_) return runKey(k, ch, shift, ctrl, alt, fromHost);
        if (k == KeyTab && !ctrl && !alt) tabFocus(shift ? -1 : 1, {});   // into a modal's controls, from its first or its last
        else if (k == KeyEscape) dismiss();   // Escape closes a modal, as its Cancel would
        else if (k == KeyEnter && !ctrl && !alt) {   // and Enter presses its default button, as its OK would
            if (const Hit b = defaultButton()) act(b);
        }
        return true;
    }
    Edit& e = edit_;
    size_t lo = std::min(e.anchor, e.caret), hi = std::max(e.anchor, e.caret), size = e.text.size();
    auto prev = [&](size_t i) { while (i > 0 && (e.text[--i] & 0xc0) == 0x80) {} return i; };
    auto next = [&](size_t i) { while (i < size && (e.text[++i] & 0xc0) == 0x80) {} return i; };
    bool move = true;   // a caret move; without Shift it drops the selection
    switch (k) {
    case KeyEscape:
        finishEdit(false);
        return true;
    case KeyTab: {   // commits, and the next control has the keyboard
        const Hit from = e.h;
        finishEdit(true);
        tabFocus(shift ? -1 : 1, from);
        return true;
    }
    case KeyEnter:
        if (!e.multiline || ctrl) {
            finishEdit(true);
            if (const Hit b = defaultButton()) act(b);   // in a modal, what was typed is what its OK takes
            return true;
        }
        editInsert("\n");
        return true;
    case KeySelectAll:
        e.anchor = 0;
        e.caret = size;
        move = false;
        break;
    case KeyLeft:
        e.caret = lo != hi && !shift ? lo : prev(e.caret);
        break;
    case KeyRight:
        e.caret = lo != hi && !shift ? hi : next(e.caret);
        break;
    case KeyHome:
        while (e.caret > 0 && e.text[e.caret - 1] != '\n') --e.caret;
        break;
    case KeyEnd:
        while (e.caret < size && e.text[e.caret] != '\n') ++e.caret;
        break;
    case KeyUp:
    case KeyDown: {   // multi-line: the same x on the line above or below
        if (!e.multiline) break;
        const Font& f = skin_->fonts[e.style.font];
        Rect tr{e.r.x + e.pad[0], e.r.y + e.pad[1], e.r.w - e.pad[0] - e.pad[2], e.r.h - e.pad[1] - e.pad[3]};
        int lines = 1, ln = 0;
        for (size_t i = 0; i < size; ++i)
            if (e.text[i] == '\n') { ++lines; ln += i < e.caret; }
        if (k == KeyUp ? ln == 0 : ln + 1 == lines) break;
        size_t a = e.caret;
        while (a > 0 && e.text[a - 1] != '\n') --a;
        int top = tr.y + (e.style.valign == 1 ? textTop(f, tr.h, lines)
                        : e.style.valign == 2 ? tr.h - 1 - (f.height * (lines - 1) + f.ink1)
                        : 0);   // the first line's box, as editLines places it
        size_t lineEnd = std::min(e.text.find('\n', a), size);
        int tw = f.width(e.text.substr(a, lineEnd - a));
        int x = tr.x + (e.style.align == 1 ? (tr.w - tw) / 2 : e.style.align == 2 ? tr.w - tw : 0) + f.width(e.text.substr(a, e.caret - a));
        e.caret = editIndexAt(x, top + (ln + (k == KeyUp ? -1 : 1)) * f.height);
        break;
    }
    case KeyBackspace:
    case KeyDelete:
        if (lo == hi) {
            if (k == KeyBackspace) lo = prev(lo);
            else hi = next(hi);
        }
        e.text.erase(lo, hi - lo);
        e.caret = e.anchor = lo;
        move = false;
        editChanged();
        break;
    default:   // the page keys, the F-keys and the menu key type nothing and move nothing
        return true;
    case KeyNone:
        // A printable key: nothing to do with the key itself, since the character it types is the whole of
        // it and comes next. The press is still the entry's, so the host never sees it, but the character
        // that follows must reach keyChar rather than being taken along with the key. An Alt or Ctrl chord
        // types nothing and so has no character to wait for; AltGr, which arrives as both of them held,
        // types one and does.
        charPending_ = (ctrl && alt) || (!ctrl && !alt);
        return true;
    }
    if (move && !shift) e.anchor = e.caret;
    restartBlink();
    invalidate(e.r);
    return true;
}

void Gui::keyChar(unsigned cp) {
    if (!editing_on_ || cp < 32 || cp == 127 || cp > 0x10ffff) return;
    std::string u;
    if (cp < 0x80) u += (char)cp;
    else if (cp < 0x800) { u += (char)(0xc0 | cp >> 6); u += (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { u += (char)(0xe0 | cp >> 12); u += (char)(0x80 | (cp >> 6 & 63)); u += (char)(0x80 | (cp & 63)); }
    else { u += (char)(0xf0 | cp >> 18); u += (char)(0x80 | (cp >> 12 & 63)); u += (char)(0x80 | (cp >> 6 & 63)); u += (char)(0x80 | (cp & 63)); }
    editInsert(u);
}

void Gui::editInsert(const std::string& s) {
    size_t lo = std::min(edit_.anchor, edit_.caret), hi = std::max(edit_.anchor, edit_.caret);
    edit_.text.replace(lo, hi - lo, s);
    edit_.caret = edit_.anchor = lo + s.size();
    editChanged();
    restartBlink();
    invalidate(edit_.r);
}

// The text was typed into: an entry that stores as it goes ("commit": "typing") does so now.
void Gui::editChanged() {
    if (edit_.live && edit_.commit) edit_.commit(edit_.text);
}

// A textbox's cross (its "clear"): a square as wide as the box is tall at its right end, there while it
// holds text.
bool Gui::crossShown(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    const Inst& s = n.w[i];
    if (w.kind != Kind::Textbox || !w.clear) return false;
    if (editing(n, i)) return !edit_.text.empty();
    return !((!s.key.empty() && state_.hasData(s.key)) ? state_.data(s.key) : s.text).empty();
}

bool Gui::crossAt(const Node& n, int i, int x) const {
    Rect r = rectOf(n, i);
    return crossShown(n, i) && x >= r.x + r.w - r.h && x < r.x + r.w;
}

void Gui::paintCross(Canvas& c, const Widget& w, Rect r) {
    if (w.text.font < 0) return;
    const uint32_t col = skin_->fonts[w.text.font].colour;
    const double cx = r.x + r.w - r.h / 2.0, cy = r.y + r.h / 2.0, d = std::max(2.0, r.h / 7.0), lw = skin_->lw();
    drawPolyline(c, {{cx - d, cy - d}, {cx + d, cy + d}}, col, lw);
    drawPolyline(c, {{cx - d, cy + d}, {cx + d, cy - d}}, col, lw);
}

void Gui::clearBox(const Hit& h, int x, int y) {
    if (!editing(*h.node, h.i)) startEdit(h, false, x, y);
    if (!editing(*h.node, h.i)) return;   // no font to type with
    edit_.text.clear();
    edit_.caret = edit_.anchor = 0;
    if (edit_.commit) edit_.commit(edit_.text);
    restartBlink();
    invalidate(rectOf(*h.node, h.i));
}

void Gui::restartBlink() {
    blinkStart_ = Clock::now();
    caretOn_ = true;
}

// Numbers (double-click when editable): the whole text selected, the caret at its start; they
// commit through the param's text parsing (labels, then the number; units are ignored) and keep
// their value if it does not parse. Textboxes (double-click, or a click with "editOn": "click",
// which places the caret): their text, stored under their key.
void Gui::startEdit(const Hit& h, bool atClick, int x, int y) {
    const Widget& w = wid(h);
    if (w.text.font < 0) return;   // nothing to type with
    closeMenus();
    Edit& e = edit_;
    e = Edit();
    e.h = h;
    e.r = rectOf(*h.node, h.i);
    e.style = w.text;
    std::copy(w.pad, w.pad + 4, e.pad);
    if (w.kind == Kind::Textbox && w.clear) {   // the field ends where the cross begins, so a press on the cross places no caret
        e.r.w -= e.r.h;
        e.pad[2] = std::max(0, e.pad[2] - e.r.h);
    }
    if (w.kind == Kind::Number) {
        e.text = numberText(*h.node, h.i);
        e.anchor = e.text.size();
        e.commit = [this, h](const std::string& t) {
            double v;
            int p = inst(h).param;
            const char* s = t.c_str();
            while (*s == ' ') ++s;
            if (!typedValue(*h.node, h.i, t, v) && !(p >= 0 ? state_.parse(p, t, v) : parseNumber(s, t.c_str() + t.size(), v))) return;
            begin(h);
            setPlain(h, v);
            end();
        };
    } else {
        const std::string& key = inst(h).key;
        e.multiline = w.multiline;
        e.live = w.commitTyping;
        e.text = state_.hasData(key) ? state_.data(key) : inst(h).text;
        if (w.multiline)
            for (size_t p; (p = e.text.find("\\n")) != std::string::npos;) e.text.replace(p, 2, "\n");
        e.caret = e.text.size();
        e.commit = [this, key](const std::string& t) { state_.setData(key, t); };
    }
    editing_on_ = true;
    if (focusable(h)) setFocus(h);
    if (atClick) e.caret = e.anchor = editIndexAt(x, y);
    restartBlink();
    hideTip(true);
    if (window) platformFocus(window, true);
    invalidate(e.r);
    updateStatus();
}

// A list's "edit": "int" cell (0..127): an assignment or a fixed param row moves to the typed CC,
// a fixed label row sets its internal param.
void Gui::editCell(const Hit& h, int row, int col) {
    const Widget& w = wid(h);
    const ListModel keep = listModel(*h.node, h.i);
    const auto& model = *keep;
    const int place = placeOf(model, row);   // row is its number before any filter; it is drawn at its place among those shown
    if (w.row.font < 0 || place < 0) return;
    const ListRow r = model[(size_t)place];
    if (r.param < 0 && r.ccParam < 0) return;
    Rect wr = rectOf(*h.node, h.i);
    int pitch = std::max(1, w.rowHeight + w.rowGap), x = wr.x;
    for (int c = 0; c < col; ++c) x += w.columns[c].width + w.colGap;
    Edit& e = edit_;
    e = Edit();
    e.h = h;
    e.r = {x, wr.y + place * pitch - inst(h).scroll, w.columns[col].width, w.rowHeight};
    e.style = w.row;
    e.style.align = w.columns[col].align;
    std::copy(w.pad, w.pad + 4, e.pad);
    e.text = r.cells[(size_t)col];
    e.caret = 0;
    e.anchor = e.text.size();
    e.commit = [this, r](const std::string& t) {
        double v;
        const char* s = t.c_str();
        while (*s == ' ') ++s;
        if (!parseNumber(s, t.c_str() + t.size(), v)) return;
        int to = std::clamp((int)std::lround(v), 0, 127);
        if (r.ccParam >= 0) {
            setParam(r.ccParam, to);
            return;
        }
        if (to == r.cc) return;
        if (r.cc >= 0) state_.assign(r.cc, -1);
        state_.assign(to, r.param);
    };
    editing_on_ = true;
    restartBlink();
    if (window) platformFocus(window, true);
    invalidate(e.r);
}

void Gui::finishEdit(bool commit) {
    if (!editing_on_) return;
    editing_on_ = false;
    editDrag_ = false;
    Edit e = std::move(edit_);
    edit_ = Edit();
    if (live(e.h)) {
        invalidate(e.r);
        if (commit && e.commit) e.commit(e.text);
    }
    if (live(e.h) && live(focus_) && focus_ == e.h && wid(e.h).kind == Kind::Textbox) setFocus({});   // a text box has it only while typed into
    releaseKeys();
    updateStatus();
}

namespace {
struct EditLine {
    size_t a, b;   // bytes of the text
    int x, y;      // where the line starts
};
}

// The edited text laid out as drawText lays out a caption: lines at newlines, in the padded field.
static std::vector<EditLine> editLines(const Font& f, const Text& style, const int pad[4], Rect r, const std::string& s) {
    Rect tr{r.x + pad[0], r.y + pad[1], r.w - pad[0] - pad[2], r.h - pad[1] - pad[3]};
    std::vector<EditLine> lines;
    for (size_t a = 0;;) {
        size_t b = std::min(s.find('\n', a), s.size());
        lines.push_back({a, b, 0, 0});
        if (b == s.size()) break;
        a = b + 1;
    }
    int n = (int)lines.size();
    int y = tr.y + (style.valign == 1 ? textTop(f, tr.h, n)
                  : style.valign == 2 ? tr.h - 1 - (f.height * (n - 1) + f.ink1)
                  : 0);
    for (auto& l : lines) {
        int tw = f.width(s.substr(l.a, l.b - l.a));
        l.x = tr.x + (style.align == 1 ? (tr.w - tw) / 2 : style.align == 2 ? tr.w - tw : 0);
        l.y = y;
        y += f.height;
    }
    return lines;
}

size_t Gui::editIndexAt(int x, int y) const {
    const Font& f = skin_->fonts[edit_.style.font];
    auto lines = editLines(f, edit_.style, edit_.pad, edit_.r, edit_.text);
    size_t k = 0;
    while (k + 1 < lines.size() && y >= lines[k + 1].y) ++k;
    const EditLine& l = lines[k];
    int px = l.x;
    for (size_t i = l.a; i < l.b;) {
        size_t j = i + 1;
        while (j < l.b && (edit_.text[j] & 0xc0) == 0x80) ++j;
        int gw = f.width(edit_.text.substr(i, j - i));
        if (x < px + gw / 2) return i;
        px += gw;
        i = j;
    }
    return l.b;
}

// The selection band and the caret in the font's colours ("fonts" in skin.json), the text in its own.
// Shortcut: text wider than the field is clipped, not scrolled to keep the caret in view.
void Gui::paintEdit(Canvas& c) {
    const Edit& e = edit_;
    const Font& f = skin_->fonts[e.style.font];
    Rect saved = c.clip;
    c.clip = c.clip & e.r;
    size_t lo = std::min(e.anchor, e.caret), hi = std::max(e.anchor, e.caret);
    for (auto& l : editLines(f, e.style, e.pad, e.r, e.text)) {
        size_t a = std::clamp(lo, l.a, l.b), b = std::clamp(hi, l.a, l.b);
        if (a < b) fillRect(c, {l.x + f.width(e.text.substr(l.a, a - l.a)), l.y, f.width(e.text.substr(a, b - a)), f.height}, f.selection);
        drawText(c, f, e.text.substr(l.a, l.b - l.a), {l.x, l.y, e.r.x + e.r.w - l.x, f.height}, 0, 0, false);
        if (caretOn_ && e.caret >= l.a && e.caret <= l.b) {
            int cx = std::min(l.x + f.width(e.text.substr(l.a, e.caret - l.a)), e.r.x + e.r.w - 1);
            fillRect(c, {cx, l.y, 1, f.height}, f.caret ? f.caret : f.colour);
        }
    }
    c.clip = saved;
}

// ---- menus --------------------------------------------------------------------------------------

// A menu of items (dropdowns, context menus): an item with an action runs it, any other sets the
// widget's value and runs the widget's own action. The pick keeps a copy of the items, since a
// skin reload may come before it.
void Gui::itemMenu(const Hit& h, const std::vector<Item>& items, Rect at, const std::string& style, bool current) {
    auto copy = std::make_shared<std::vector<Item>>(items);
    auto flat = std::make_shared<std::vector<const Item*>>();
    double v = plain(*h.node, h.i);
    std::function<std::vector<MenuEntry>(const std::vector<Item>&)> build = [&](const std::vector<Item>& its) {
        std::vector<MenuEntry> out;
        for (auto& it : its) {
            if (it.action.type == Action::Standalone && !standalone()) continue;   // only the app has its settings
            if (!test(*h.node, it.show)) continue;
            MenuEntry e;
            e.label = withData(*h.node, subst(*h.node, it.label));
            e.icon = it.icon;
            e.tile = it.tile;
            e.separator = it.separator;
            e.disabled = it.disabled;
            e.columnBreak = it.columnBreak;
            e.check = it.check;
            if (!it.keys.empty()) e.shortcut = chordName(it.keys[0]);   // its own key, else a binding that does the same
            else if (const Binding* b = it.action.type != Action::None ? bindingFor(it.action) : nullptr) e.shortcut = chordName(*b);
            bool on = it.action.type != Action::None ? activeAction(it.action) : std::abs(it.value - v) < 1e-9;
            e.current = current && isChoice(it) && on;
            e.checked = it.check && on;
            if (!it.separator && it.items.empty()) {
                e.id = (int)flat->size();
                flat->push_back(&it);
            }
            e.items = build(it.items);
            if (e.separator && (out.empty() || out.back().separator)) continue;   // items left out leave no two lines together
            out.push_back(std::move(e));
        }
        while (!out.empty() && out.back().separator) out.pop_back();
        return out;
    };
    openMenu(build(*copy), at, style, [this, h, copy, flat](int id) {
        if (id < 0 || id >= (int)flat->size() || !live(h)) return;
        const Item& it = *(*flat)[id];
        if (it.action.type != Action::None) {
            runAction(*h.node, h.i, it.action);
            return;
        }
        begin(h);
        setPlain(h, it.value);
        end();
        runAction(*h.node, h.i, wid(h).action);
    });
}

void Gui::dropdown(const Hit& h) { itemMenu(h, itemsOf(*h.node, h.i), menuAnchor(h), wid(h).menuStyle, true); }

// No line break or tab, no '>' (a submenu), and nothing read as a heading or a separator.
std::string menuLine(std::string label) {
    for (char& c : label)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        else if (c == '>') c = '-';
    while (!label.empty() && (label[0] == '#' || label[0] == ' ')) label.erase(0, 1);
    return label == "-" || label.empty() ? "(unnamed)" : label;
}

// "itemsData" and "perColumn" (skin-format.md, Lists): only the choices are counted, so stepping through them
// with the keys never runs a command.
std::vector<Item> Gui::itemsOf(const Node& n, int i) const {
    const Widget& w = n.view->widgets[i];
    if (w.itemsData.empty()) return w.items;
    std::vector<Item> out;
    std::string d = state_.data(subst(n, w.itemsData));
    int value = 0;
    for (size_t p = 0; p < d.size();) {
        size_t e = std::min(d.find('\n', p), d.size());
        std::string line = d.substr(p, e - p);
        p = e + 1;
        std::vector<Item>* menu = &out;
        for (size_t g; (g = line.find('>')) != std::string::npos; line.erase(0, g + 1)) {
            const std::string group = line.substr(0, g);
            auto sub = std::find_if(menu->begin(), menu->end(), [&](const Item& x) { return !x.items.empty() && x.label == group; });
            if (sub == menu->end()) {
                Item s;
                s.label = s.shortLabel = group;
                menu->push_back(std::move(s));
                sub = menu->end() - 1;
            }
            menu = &sub->items;
        }
        Item it;
        if (line == "-") it.separator = true;
        else if (!line.empty() && line[0] == '#') it.label = it.shortLabel = line.substr(1), it.disabled = true;
        else if (size_t tab = line.find('\t'), eq = line.find('=', tab); tab != std::string::npos && eq != std::string::npos) {
            it.label = it.shortLabel = line.substr(0, tab);
            it.action.type = Action::Data;
            it.action.vars.push_back({line.substr(tab + 1, eq - tab - 1), line.substr(eq + 1)});
        } else it.label = it.shortLabel = line, it.value = (double)value++;
        menu->push_back(std::move(it));
    }
    // as few columns as hold perColumn each, the items shared evenly, so no column is left nearly empty
    std::function<void(std::vector<Item>&)> columns = [&](std::vector<Item>& menu) {
        const size_t n = menu.size(), per = (size_t)w.perColumn, cols = per ? (n + per - 1) / per : 1;
        for (size_t c = 1; c < cols; ++c) menu[c * (n / cols) + std::min(c, n % cols)].columnBreak = true;
        for (Item& it : menu) columns(it.items);
    };
    columns(out);
    return out;
}

// A menu opens below its widget (or over it, by style), or with "menuAt" at a point of the widget's
// view, such as the top-left of a neighbouring value field.
Rect Gui::menuAnchor(const Hit& h) const {
    Rect r = rectOf(*h.node, h.i);
    const Widget& w = wid(h);
    if (!w.hasMenuAt) return r;
    const Rect& v = h.node->w[(size_t)h.i].r;
    return {r.x - v.x + w.menuAt[0], r.y - v.y + w.menuAt[1], 0, 0};
}

// At the pointer, in the widget's menu style, else the style named "plain" if the skin has one.
void Gui::contextMenu(const Hit& h, int x, int y) { contextMenu(h, x, y, wid(h).context); }

void Gui::contextMenu(const Hit& h, int x, int y, const std::vector<Item>& items) {
    const Widget& w = wid(h);
    std::string style = !w.menuStyle.empty() ? w.menuStyle : skin_->menuStyles.count("plain") ? "plain" : "";
    itemMenu(h, items, {x, y, 0, 0}, style, false);
}

// The scales the window can be at: the skin's "scales", else 1x to 4x.
std::vector<double> Gui::scaleList() const {
    return base_->scales.empty() ? std::vector<double>{1, 2, 3, 4} : base_->scales;
}

// The scale one up or down from the chosen one, wrapping round at either end.
void Gui::stepScale(int dir) {
    const std::vector<double> scales = scaleList();
    const int n = (int)scales.size();
    int at = 0;
    for (int i = 0; i < n; ++i)
        if (std::fabs(scales[i] - chosenScale_) < std::fabs(scales[at] - chosenScale_)) at = i;
    setScale(scales[((at + dir) % n + n) % n]);
}

void Gui::scaleMenu(Rect at) {
    const std::vector<double> scales = scaleList();
    std::vector<MenuEntry> menu;
    for (size_t i = 0; i < scales.size(); ++i) {
        MenuEntry e;
        e.label = formatNumber("%g", scales[i]) + "x";
        e.id = (int)i + 1;
        e.current = scales[i] == chosenScale_;
        menu.push_back(e);
    }
    openMenu(std::move(menu), at, "", [this, scales](int id) {
        if (id > 0) setScale(scales[(size_t)id - 1]);
    });
}

// Skinned in the named style (or the default "menu"), or native: for "native", or without a menu
// style. Native menus mark the current item with their own check mark.
// A skinned menu opens without a window too (a GUI driven by a test); a native one needs the window.
void Gui::openMenu(std::vector<MenuEntry> items, Rect at, const std::string& style, std::function<void(int)> pick) {
    if (items.empty()) return;
    const MenuStyle* st = &skin_->menu;
    auto named = skin_->menuStyles.find(style);
    if (named != skin_->menuStyles.end()) st = &named->second;
    if ((style == "native" && kNativeMenus) || !st->on) {   // native menus check only toggle items, never the current value
        if (window) pick(platformMenu(window, items, at.x, at.y + at.h));
        return;
    }
    closeMenus();
    pick_ = std::move(pick);
    menuOpened_ = Clock::now();
    menuPressed_ = false;
    openSkinned(0, std::move(items), at, !st->over, st);
    if (window) platformFocus(window, true);
}

// ---- for tests: widgets by path, the open menu, the modal ------------------------------------------

// "topbar/save_menu": embed names from the root, then the widget's name; a visible widget only.
bool Gui::widgetRect(const std::string& path, Rect& r) {
    size_t slash = path.rfind('/');
    Node* n = nodeAt(slash == std::string::npos ? "" : path.substr(0, slash));
    Hit h;
    if (!n || !findWidget(*n, path.substr(slash == std::string::npos ? 0 : slash + 1), h, false) || !visible(inst(h))) return false;
    r = rectOf(*h.node, h.i) & h.node->clip;
    return !r.empty();
}

// The tooltip a visible widget would show, its keyboard shortcut included, by embed path and name. For
// tools and tests; the runtime itself reads it off the widget the pointer is over.
std::string Gui::tipOf(const std::string& path) {
    size_t slash = path.rfind('/');
    Node* n = nodeAt(slash == std::string::npos ? "" : path.substr(0, slash));
    Hit h;
    if (!n || !findWidget(*n, path.substr(slash == std::string::npos ? 0 : slash + 1), h, false)) return {};
    return tipText(h);
}

// The text a widget shows, by embed path and name: a number's formatted value, a plate's or textbox's text.
// For tools and tests.
std::string Gui::textOf(const std::string& path) {
    size_t slash = path.rfind('/');
    Node* n = nodeAt(slash == std::string::npos ? "" : path.substr(0, slash));
    Hit h;
    if (!n || !findWidget(*n, path.substr(slash == std::string::npos ? 0 : slash + 1), h, false)) return {};
    return wid(h).kind == Kind::Number ? numberText(*h.node, h.i) : shownText(*h.node, h.i);
}

std::vector<Gui::Probe> Gui::probes() {
    std::vector<Probe> out;
    std::function<void(Node&)> walk = [&](Node& n) {
        for (size_t i = 0; n.view && i < n.w.size(); ++i) {
            if (!visible(n.w[i]) || !enabled(n, (int)i)) continue;
            Rect r = rectOf(n, (int)i) & n.clip;
            if (!r.empty()) out.push_back({(n.path.empty() ? "" : n.path + "/") + n.view->widgets[i].name, &n.view->widgets[i], r, n.w[i].param});
            if (n.w[i].child) walk(*n.w[i].child);
        }
    };
    walk(root_);
    return out;
}

std::vector<std::string> Gui::menuLabels() const {
    std::vector<std::string> out;
    if (!menus_.empty())
        for (auto& e : menus_.back().items) out.push_back(e.separator ? "-" : e.label);
    return out;
}

std::vector<std::string> Gui::menuShortcuts() const {
    std::vector<std::string> out;
    if (!menus_.empty())
        for (auto& e : menus_.back().items) out.push_back(e.shortcut);
    return out;
}

bool Gui::chooseMenu(const std::string& label) {
    if (menus_.empty()) return false;
    for (auto& e : menus_.back().items)
        if (!e.separator && !e.disabled && e.items.empty() && e.label == label) {
            pickMenu(e.id);
            return true;
        }
    return false;
}

static bool hasShadow(const MenuStyle& s) { return (s.shadow >> 24) != 0; }
static int shadowOf(const Skin& sk, const MenuStyle& s) { return hasShadow(s) ? sk.lw() : 0; }   // its width

// Geometry: rows (rowHeight, separators separatorHeight) inside pad, labels after an indent when
// any item is a check item, 10 px more for a submenu arrow, a 1 px shadow right and below. Placed
// below `at` (or over it, top-left on its top-left), then slid to stay inside the window.
void Gui::openSkinned(size_t level, std::vector<MenuEntry> items, Rect at, bool below, const MenuStyle* st) {
    const Font& f = skin_->fonts[st->font];
    Menu m;
    m.style = st;
    const Skin& sk = *skin_;
    int checkW = st->check >= 0 ? sk.images[st->check].tile(0).w : sk.dp(5), sh = shadowOf(sk, *st);
    for (auto& e : items) {
        if (e.check) m.indent = std::max(m.indent, std::max(sk.dp(8), checkW + sk.dp(3)));
        if (e.icon >= 0) m.indent = std::max(m.indent, sk.images[e.icon].tile(0).w + sk.dp(5));
    }
    int w = 0, h = 0, colH = 0, cols = 1;
    for (size_t k = 0; k < items.size(); ++k) {
        const MenuEntry& e = items[k];
        if (e.columnBreak && k > 0) { ++cols; colH = 0; }   // columns side by side, as the native menus have them
        m.col.push_back(cols - 1);
        if (!e.separator)
            w = std::max(w, f.width(e.label) + (e.items.empty() ? 0 : sk.dp(10)) + (e.shortcut.empty() ? 0 : sk.dp(24) + f.width(e.shortcut)));
        colH += e.separator ? st->separatorHeight : st->rowHeight;
        h = std::max(h, colH);
        if (e.current) m.sel = (int)k;
    }
    m.colW = w + m.indent + st->pad[0] + st->pad[2];   // each column padded, so columns never touch
    h += st->pad[1] + st->pad[3] + sh;
    w = m.colW * cols + sh;
    if (below && level == 0) w = std::max(w, at.w);
    int x = at.x, y = below ? at.y + at.h : at.y;
    m.r = {std::max(0, std::min(x, w_ - w)), std::max(0, std::min(y, h_ - h)), w, h};
    m.items = std::move(items);
    closeMenus(level);
    menus_.push_back(std::move(m));
    invalidate(menus_.back().r);
}

void Gui::closeMenus(size_t from) {
    if (menus_.size() <= from) return;
    for (size_t k = from; k < menus_.size(); ++k) invalidate(menus_[k].r);
    menus_.resize(from);
    if (from > 0) return;
    pick_ = nullptr;
    releaseKeys();
}

void Gui::pickMenu(int id) {
    std::function<void(int)> pick = std::move(pick_);
    closeMenus();
    if (pick) pick(id);
}

Rect Gui::menuRow(size_t level, int row) const {
    const Menu& m = menus_[level];
    const MenuStyle& st = *m.style;
    int y = m.r.y + st.pad[1];
    for (int k = 0; k < row; ++k)
        if (m.col[(size_t)k] == m.col[(size_t)row]) y += m.items[k].separator ? st.separatorHeight : st.rowHeight;
    int left = m.r.x + st.pad[0] + m.col[(size_t)row] * m.colW, right = m.r.x + m.r.w - st.pad[2] - shadowOf(*skin_, st);
    if (m.col.back() > 0) right = left + m.colW - st.pad[0] - st.pad[2];   // one of several columns
    return {left, y, right - left, m.items[row].separator ? st.separatorHeight : st.rowHeight};
}

// Whether a pointer moving from (fx, fy) to (x, y) heads for the menu at r: it moves towards r's near
// side and stays inside the triangle from where it was to that side's two ends.
bool Gui::aimsAt(const Rect& r, int fx, int fy, int x, int y) {
    const bool right = r.x >= fx, left = r.x + r.w <= fx;
    if (!right && !left) return false;
    const int edge = right ? r.x : r.x + r.w, run = edge - fx, step = x - fx;
    if (run == 0 || (step > 0) != (run > 0) || step == 0) return false;
    const double t = double(step) / run;   // how far along to the edge, 0 to 1
    return y >= fy + (r.y - fy) * t && y <= fy + (r.y + r.h - fy) * t;
}

Rect Gui::menuItemRect(size_t level, int row) const {
    if (level >= menus_.size()) return {};
    return row < 0 ? menus_[level].r : menuRow(level, row);
}

// The topmost menu under the point, and the row under it (-1 outside the rows).
bool Gui::menuAt(int x, int y, size_t& level, int& row) const {
    for (size_t k = menus_.size(); k-- > 0;) {
        if (!menus_[k].r.contains(x, y)) continue;
        level = k;
        row = -1;
        for (int j = 0; j < (int)menus_[k].items.size(); ++j) {
            Rect r = menuRow(k, j);
            if (y >= r.y && y < r.y + r.h && x >= r.x && x < r.x + r.w) row = j;
        }
        return true;
    }
    return false;
}

// Highlights a row (a separator clears the highlight) and opens its submenu at the menu's right
// edge + 1, its top on the row's top; any deeper menu closes.
void Gui::hoverMenu(size_t level, int row) {
    Menu& m = menus_[level];
    if (row >= 0 && (m.items[row].separator || m.items[row].disabled)) row = -1;
    if (row < 0 || row == m.sel) {
        if (row < 0 && m.sel >= 0) { m.sel = -1; invalidate(m.r); }
        if (row < 0) closeMenus(level + 1);
        return;
    }
    m.sel = row;
    invalidate(m.r);
    openSubmenu(level, row);
}

// Row `row`'s submenu, if it has one, in place of any deeper menu.
void Gui::openSubmenu(size_t level, int row) {
    const Menu& m = menus_[level];
    closeMenus(level + 1);
    if (m.items[row].items.empty()) return;
    const Rect r = menuRow(level, row);
    openSkinned(level + 1, m.items[row].items, {m.r.x + m.r.w + 1, r.y - m.style->pad[1], 0, 0}, false, m.style);
}

// The body (cut corners when there is no border), the shadow, then the rows: the hovered one in
// hoverFill, a hoverBand one text line tall behind its label and hoverFont; check marks and submenu
// arrows from the style's images, or drawn in the separator colour.
void Gui::paintMenu(Canvas& c, const Menu& m) {
    const MenuStyle& st = *m.style;
    const Rect& r = m.r;
    const int k1 = skin_->lw(), sh = shadowOf(*skin_, st), R = r.x + r.w, B = r.y + r.h;   // k1: a line, sh: the shadow
    Rect body{r.x, r.y, r.w - sh, r.h - sh};
    if (st.border >> 24) {
        fillRect(c, body, st.border);
        fillRect(c, {body.x + k1, body.y + k1, body.w - 2 * k1, body.h - 2 * k1}, st.fill);
    } else {   // cut corners
        fillRect(c, {body.x + k1, body.y, body.w - 2 * k1, k1}, st.fill);
        fillRect(c, {body.x, body.y + k1, body.w, body.h - 2 * k1}, st.fill);
        fillRect(c, {body.x + k1, body.y + body.h - k1, body.w - 2 * k1, k1}, st.fill);
    }
    if (sh) {
        fillRect(c, {R - sh, r.y + 2 * sh, sh, (B - 2 * sh) - (r.y + 2 * sh)}, st.shadow);
        fillRect(c, {R - 2 * sh, B - 2 * sh, 2 * sh, sh}, st.shadow);
        fillRect(c, {r.x + 2 * sh, B - sh, (R - sh) - (r.x + 2 * sh), sh}, st.shadow);
    }
    for (int k = 0; k < (int)m.items.size(); ++k) {
        const MenuEntry& e = m.items[k];
        Rect row = menuRow((size_t)(&m - menus_.data()), k);
        if (e.separator) {
            fillRect(c, {row.x, row.y + skin_->dp(1), row.w, k1}, st.separator);
            continue;
        }
        bool hot = k == m.sel;
        const Font& f = skin_->fonts[e.disabled && st.disabledFont >= 0 ? st.disabledFont : hot && st.hoverFont >= 0 ? st.hoverFont : st.font];
        int textX = row.x + m.indent;
        int textY = row.y + textTop(f, row.h);   // the label centred in the row the way "middle" centres
        if (hot) {
            fillRect(c, row, st.hoverFill);
            if (st.hoverBand >> 24) fillRect(c, {textX, textY, row.w, f.height}, st.hoverBand);
        }
        if (e.checked) {
            if (st.check >= 0) {
                const Image& img = skin_->images[st.check];
                Rect t = img.tile(0);
                drawImage(c, img, 0, {row.x, row.y + (row.h - t.h + 1) / 2, t.w, t.h});
            } else {   // a 5 x 5 diamond (odd sizes at other densities)
                int n = skin_->dp(5) | 1;
                for (int i = 0; i < n; ++i) {
                    int hgt = n - 2 * std::abs(i - n / 2);
                    fillRect(c, {row.x + i, row.y + row.h / 2 - hgt / 2, 1, hgt}, st.separator);
                }
            }
        }
        if (e.icon >= 0) {   // in the check mark's place
            const Image& img = skin_->images[e.icon];
            const int t = std::clamp(e.tile, 0, img.tiles - 1);
            const Rect s = img.tile(t);
            drawImage(c, img, t, {row.x, row.y + (row.h - s.h + 1) / 2, s.w, s.h});
        }
        drawText(c, f, e.label, {textX, textY, row.x + row.w - textX, f.height}, 0, 0, false);
        if (!e.shortcut.empty()) drawText(c, f, e.shortcut, {textX, textY, row.x + row.w - textX, f.height}, 2, 0, false);
        if (!e.items.empty()) {
            if (st.arrow >= 0) {
                const Image& img = skin_->images[st.arrow];
                Rect t = img.tile(0);
                drawImage(c, img, 0, {row.x + row.w - skin_->dp(7), row.y + (row.h - t.h) / 2, t.w, t.h});
            } else {   // a 4 x 7 right-pointing triangle
                int tw = skin_->dp(4), th = 2 * tw - 1;
                for (int i = 0; i < tw; ++i) fillRect(c, {row.x + row.w - skin_->dp(7) + i, row.y + (row.h - th) / 2 + i, 1, th - 2 * i}, st.separator);
            }
        }
    }
}

// ---- skinned tooltips and the status display ------------------------------------------------------

void Gui::showTip() {
    const std::string text = tipText(tipHit_);
    int w = 0, h = 0;
    boxSize(text, w, h);
    int y = mouseY_ + std::max(1, skin_->dp(20) / scale_);   // below the pointer, or above it at the bottom edge
    if (y + h > h_) y = std::max(0, mouseY_ - h - skin_->dp(2));
    tipShown_ = text;
    tipRect_ = {std::max(0, std::min(mouseX_, w_ - w)), y, w, h};
    invalidate(tipRect_);
}

void Gui::hideTip(bool block) {
    tipBlocked_ = tipBlocked_ || block;
    if (tipShown_.empty()) return;
    tipShown_.clear();
    invalidate(tipRect_);
}

void Gui::paintTip(Canvas& c) { paintBox(c, tipRect_, tipShown_); }

// A box in the tooltip's style: the tip's, and a drag's ghost.
void Gui::paintBox(Canvas& c, Rect r, const std::string& text) {
    const TipStyle& t = skin_->tooltip;
    int b = skin_->lw();
    fillRect(c, r, t.border);
    fillRect(c, {r.x + b, r.y + b, r.w - 2 * b, r.h - 2 * b}, t.fill);
    drawText(c, boxFont(), text,
             {r.x + b + t.pad[0], r.y + b + t.pad[1], r.w - 2 * b - t.pad[0] - t.pad[2], r.h - 2 * b - t.pad[1] - t.pad[3]}, 0, 0, true);
}

// Its size around text.
void Gui::boxSize(const std::string& text, int& w, int& h) const {
    const TipStyle& t = skin_->tooltip;
    const int b = skin_->lw();
    textSize(boxFont(), text, w, h);
    w += t.pad[0] + t.pad[2] + 2 * b;
    h += t.pad[1] + t.pad[3] + 2 * b;
}

// Its font: the tooltip's, else (a skin of native tooltips, whose ghost still needs one) its menus', else its first.
const Font& Gui::boxFont() const {
    const int f = skin_->tooltip.font >= 0 ? skin_->tooltip.font : skin_->menu.font >= 0 ? skin_->menu.font : 0;
    return skin_->fonts[(size_t)f];
}

// The param being dragged or edited, else the one under the pointer, else the last one for 1.5 s.
void Gui::updateStatus() {
    auto now = Clock::now();
    int p = -1;
    for (const Hit* h : {&press_, &edit_.h, &hover_})
        if (p < 0 && live(*h) && (h != &edit_.h || editing_on_)) p = inst(*h).param;
    if (p >= 0) {
        statusParam_ = p;
        statusUntil_ = now + ms(1500);
    } else if (now >= statusUntil_) {
        statusParam_ = -1;
    }
    std::string t = statusParam_ >= 0 ? state_.def(statusParam_).name + ": " + state_.text(statusParam_, state_.get(statusParam_)) : std::string();
    if (t == status_) return;
    status_ = t;
    invalidateStatus(root_);
}

void Gui::invalidateStatus(Node& n) {
    for (size_t i = 0; n.view && i < n.w.size(); ++i) {
        if (n.view->widgets[i].status && visible(n.w[i])) invalidate(rectOf(n, (int)i) & n.clip);
        if (n.w[i].child) invalidateStatus(*n.w[i].child);
    }
}

// ---- ticks: automation, sources, kinds, MIDI, repeats, tooltips, caret, animation, live reload ------

void Gui::checkValues(Node& n, bool frame) {
    if (!n.view) return;
    for (size_t i = 0; i < n.w.size(); ++i) {
        const Widget& w = n.view->widgets[i];
        Inst& s = n.w[i];
        if (!visible(s)) continue;
        if (s.child) {
            checkValues(*s.child, frame);
            continue;
        }
        if (frame && (w.source == Widget::LevelL || w.source == Widget::LevelR)) continue;   // they fall a step a tick
        Rect r = rectOf(n, (int)i);
        if ((r & n.clip).empty()) continue;
        bool changed = (s.param >= 0 && state_.get(s.param) != s.drawn) || (s.param2 >= 0 && state_.get(s.param2) != s.drawn2) ||
                       (!s.key.empty() && (state_.hasData(s.key) != s.stored || state_.data(s.key) != s.data));
        for (int k = 0; k < 2; ++k)   // a table's text follows the params that index it
            if (s.cell[k] >= 0 && state_.get(s.cell[k]) != s.drawnCell[k]) changed = true;
        if (changed && !s.key.empty() && w.kind == Kind::Custom) {   // kinds keep no copy of their data at paint
            s.stored = state_.hasData(s.key);
            s.data = state_.data(s.key);
        }
        if (w.onIf.op != Cond::None && onIf(n, (int)i) != (s.lit == 1)) {   // a lit state that turned with another param
            s.lit = onIf(n, (int)i);
            changed = true;
        }
        if (s.text.find("{data:") != std::string::npos) {   // a caption follows the text data it names
            std::string t = withData(n, s.text);
            if (t != s.caption) { s.caption = t; changed = true; }
        }
        if (w.kind == Kind::List && w.json["dataRows"].has("key")) {   // a list follows the text data its rows come from
            const std::string ref = subst(n, w.json["dataRows"]["key"].str());
            std::string d = ref + '#' + std::to_string(state_.dataRevision(ref));
            if (d != s.data) { s.data = d; changed = true; }
        }
        if (w.kind == Kind::List && !w.filter.empty()) {   // a list follows its filter, and starts again from the top when it changes
            std::string f = listFilter(n, (int)i);
            if (f != s.filter) { s.filter = f; s.scroll = 0; s.revealed = -2; changed = true; }
        }
        if (w.kind == Kind::List) {   // and its "lookup" columns' data, and their "min" params as it does its filter
            std::string looked, least;
            for (const Column& c : w.columns) {
                if (!c.lookup.empty()) {
                    const std::string ref = subst(n, c.lookup);
                    looked += ref + '#' + std::to_string(state_.dataRevision(ref)) + '\x1f';
                }
                if (const int mp = c.min.empty() ? -1 : state_.indexOf(subst(n, c.min)); mp >= 0) least += std::to_string(state_.get((size_t)mp)) + ' ';
            }
            if (const std::string view = w.json["view"].str(); !view.empty()) least += state_.data(view);   // and the text naming what it lists
            if (listGeom(n, (int)i).grid) least += "grid";   // and the param that makes it a grid
            for (const Json* set : {&w.json["set"], &w.json["dataRows"]["set"]})   // and the params that light its rows
                for (auto& m : set->members)
                    if (const int p = paramOf(Hit{&n, (int)i, gen_}, m.first); p >= 0) looked += std::to_string(state_.get((size_t)p)) + ' ';
            if (!w.picked.empty()) {   // and the rows picked
                const std::string ref = subst(n, w.picked);
                looked += ref + '#' + std::to_string(state_.dataRevision(ref)) + '\x1f';
            }
            if (!w.empty.empty()) looked += withData(n, w.empty);   // and what it says when empty
            if (looked != s.looked) { s.looked = looked; changed = true; }
            if (least != s.least) { s.least = least; s.scroll = 0; s.revealed = -2; changed = true; }
        }
        if (const Image* img = fading(n, (int)i)) {
            const bool on = (w.kind == Kind::Button ? buttonTile(n, (int)i) : plateTile(n, (int)i)) == 1;
            if (!s.fade) s.fade = std::make_unique<Fade>(), s.fade->at = s.fade->on = on;
            if (s.fade->step(*img, on, false)) changed = true;
            if (s.fade->moving()) wantFrames();
        }
        if (w.source == Widget::MidiMap) {   // the list follows the assignments and its CC params
            std::string sig;
            for (auto& row : *listModel(n, (int)i))
                for (auto& c : row.cells) sig += c + "";
            if (sig != s.data) { s.data = sig; changed = true; }
        } else if (w.source == Widget::LevelL || w.source == Widget::LevelR) {   // a -60..0 dB meter
            float pk = state_.takePeak(w.source == Widget::LevelR);
            double t = pk > 1e-6f ? std::clamp((20 * std::log10((double)pk) + 60) / 60, 0.0, 1.0) : 0.0;
            double span = w.rangeMax - w.rangeMin, shown = span ? (s.local - w.rangeMin) / span : 0;
            t = std::max(t, shown - 0.03);   // falls about 54 dB a second
            double v = w.rangeMin + std::max(t, 0.0) * span;
            if (v != s.local) { s.local = v; changed = true; }
        } else if (w.source == Widget::Scope) {
            std::string v = std::to_string(state_.scopeCount());
            if (v != s.data) { s.data = v; changed = true; }
        } else if (w.source != Widget::NoSource) {
            std::string v = sourceValue(w);
            if (v != s.data) { s.data = v; changed = true; }
        }
        if (changed) invalidate(r);
        if (w.kind == Kind::Custom && w.ops && w.ops->tick) w.ops->tick(*this, Hit{&n, (int)i, gen_}, r);
    }
}

void Gui::wantFrames() {
    framesAsked_ = true;
    if (framesOn_) return;
    framesOn_ = true;
    if (window) platformFrames(window, true);
}

void Gui::frame() {
    if (framesOn_) checkValues(root_, true);
}

void Gui::tick() {
    ++ticks_;
    if (window && !isPopup_ && dirty_.empty()) drawAhead();   // it has been shown
    for (const Image& img : skin_->images) img.letGo();
    auto now = Clock::now();
    if (live(press_) && wid(press_).kind == Kind::Button && wid(press_).press == PressRepeat) {
        // Shortcut: repeats run on this ~30 Hz tick, so the 100 ms period has up to one tick of jitter.
        if (now >= nextRepeat_) {
            nextRepeat_ = now + ms(100);
            runAction(*press_.node, press_.i, wid(press_).action);
        }
    }
    if (live(press_) && stepDir_ && now >= nextRepeat_) {   // a held stepper repeats as a repeat button does
        nextRepeat_ = now + ms(100);
        stepNumber(press_, stepDir_);
    }
    if (!isPopup_ && state_.ui() != savedUi_) {   // the host loaded a state
        loaded = true;
        applyUi(state_.ui());
        kindsLoaded(*this);
    }
    unsigned midi = state_.midiInCount();
    if (midi != midiSeen_) {
        midiSeen_ = midi;
        midiUntil_ = now + ms(200);
        midiToDials(root_);
    }
    int lp = skin_->learnParam.empty() ? -1 : state_.indexOf(skin_->learnParam);
    bool learn = lp >= 0 && state_.get(lp) > state_.def(lp).min;
    if (learn != learnOn_) {
        learnOn_ = learn;
        setLearnTarget({});
    }
    syncModal();
    syncDevices();
    if (contextLit_ && menus_.empty() && modalShown_.empty()) {
        unlight(root_);   // by the tree, since a modal's show may have left a Hit on the list dead
        contextLit_ = false;
    }
    if (!isPopup_ && standalone() && window && state_.data(kCloseKey) == "1") {
        state_.setData(kCloseKey, "");
        closing_ = true;
        platformCloseApp(window);
    }
    framesAsked_ = live(press_);   // a drag, and a kind that asks in its tick
    checkValues(root_);
    if (framesOn_ != framesAsked_) {
        framesOn_ = framesAsked_;
        if (window) platformFrames(window, framesOn_);
    }
    loaded = false;
    update();
    if (live(focus_) && !focusable(focus_)) {   // the focused control was hidden or disabled
        setFocus({});
        releaseKeys();
    }
    updateStatus();
    if (animating_) animate();
    if (skin_->tooltip.on && window && live(tipHit_) && tipShown_.empty() && !tipBlocked_ && menus_.empty() && !live(press_) &&
        now - tipStill_ >= ms(skin_->tooltip.delay))
        showTip();
    if (editing_on_) {   // the caret blinks every 600 ms
        bool on = (now - blinkStart_) / ms(600) % 2 == 0;
        if (on != caretOn_) {
            caretOn_ = on;
            invalidate(edit_.r);
        }
    }
    if (owned_ && !owned_->dir.empty() && ticks_ % 30 == 0) {
        uint64_t stamp = skinDirStamp(owned_->dir);
        if (stamp != stamp_) {
            stamp_ = stamp;
            std::string err;
            auto s = loadSkinDir(owned_->dir, &err);   // a broken edit keeps the current skin
            if (!err.empty()) std::fprintf(stderr, "hollow: %s", err.c_str());
            if (s) {
                setSkin(s.get());   // reads the old tree, so the old skin must still be alive
                owned_ = s;
            }
        }
    }
}

void Gui::watch(std::shared_ptr<Skin> skin) {
    owned_ = std::move(skin);
    if (!owned_->dir.empty()) stamp_ = skinDirStamp(owned_->dir);
}

// ---- GUI state ----------------------------------------------------------------------------------

// Asks the host for the new size and sizes our window; when the host declines (or cannot resize),
// the windows around ours are resized too.
void Gui::resizeWindow() {
    if (!window) return;
    bool asked = host_ && host_->resize(w_ * scale_, h_ * scale_);
    if (!asked) platformResizeParents(window, w_ * scale_, h_ * scale_);   // measures the frames before we move
    platformSize(window, w_ * scale_, h_ * scale_);
}

// A skin with "scales" is loaded again at the one nearest s and drawn at that size; any other is drawn at
// 1x and shown at s (1 to 4) pixel repeats. In the standalone what is drawn is the nearest to s times the
// display's factor, so 1x on a 200% display is as large as on a 100% one; s stays the choice.
void Gui::setScale(double s) {
    if (base_->scales.empty()) {
        const double was = chosenScale_;
        chosenScale_ = std::clamp((int)std::lround(s), 1, 4);
        int k = std::clamp((int)std::lround(chosenScale_ * display_), 1, 4);
        if (k == scale_) {
            if (chosenScale_ != was) { saveUi(); invalidateAll(); }
            return;
        }
        scale_ = k;
        resizeWindow();
        saveUi();
        return;
    }
    auto nearest = [&](double v) {
        double z = base_->scales[0];
        for (double c : base_->scales)
            if (std::fabs(c - v) < std::fabs(z - v)) z = c;
        return z;
    };
    const double was = chosenScale_;
    chosenScale_ = nearest(s);
    double z = nearest(chosenScale_ * display_);
    if (z == zoom_) {
        if (chosenScale_ != was) { saveUi(); invalidateAll(); }
        return;
    }
    stopAhead();
    std::string ui = uiJson(), err;
    auto old = std::move(zoomed_);   // the tree still points into it until applyUi rebuilds
    zoomed_ = z == 1 ? nullptr : scaledSkin(*base_, z, &err);
    if (z != 1 && !zoomed_) { zoomed_ = std::move(old); return; }
    zoom_ = z;
    skin_ = zoomed_ ? zoomed_.get() : base_;
    applyUi(ui, false);
    resizeWindow();
    saveUi();
}

// The display's own factor (the standalone's DPI over 96 on Windows): the chosen scale is drawn again for it.
void Gui::setDisplayScale(double f) {
    if (f <= 0 || f == display_) return;
    display_ = f;
    setScale(chosenScale_);
}

void Gui::writeEmbeds(const Node& n, std::string& o) const {
    for (size_t i = 0; n.view && i < n.w.size(); ++i) {
        const Node* c = n.w[i].child.get();
        if (!c || (&n == &root_ && (int)i == modalBox_)) continue;   // a modal is not a page to come back to
        const Widget& w = n.view->widgets[i];
        if (c->viewName != w.view || c->vars != w.vars) {
            o += (o.back() == '{' ? "" : ",") + jsonQuote(c->path) + ":{\"view\":" + jsonQuote(c->viewName) + ",\"vars\":";
            writeVars(c->vars, o);
            o += '}';
        }
        writeEmbeds(*c, o);
    }
}

void Gui::writeHidden(const Node& n, std::string& o) const {
    for (size_t i = 0; n.view && i < n.w.size(); ++i) {
        const Inst& s = n.w[i];
        if (s.toggled) {
            std::string path = (n.path.empty() ? "" : n.path + "/") + n.view->widgets[i].name;
            o += (o.back() == '{' ? "" : ",") + jsonQuote(path) + ":" + (s.hidden ? "true" : "false");
        }
        if (s.child) writeHidden(*s.child, o);
    }
}

void Gui::writeScroll(const Node& n, std::string& o) const {
    for (size_t i = 0; n.view && i < n.w.size(); ++i) {
        const Inst& s = n.w[i];
        if (!s.child) continue;
        if (s.scroll)   // in 1x pixels, so it reads back at any scale
            o += (o.back() == '{' ? "" : ",") + jsonQuote(s.child->path) + ":" + std::to_string((int)std::lround(s.scroll / zoom_));
        writeScroll(*s.child, o);
    }
}

std::string Gui::uiJson() const {
    std::string o = "{\"scale\":" + formatNumber("%g", chosenScale_) + ",\"vars\":";
    writeVars(vars_, o);
    o += ",\"embeds\":{";
    writeEmbeds(root_, o);
    o += "},\"hidden\":{";
    writeHidden(root_, o);
    o += "},\"scroll\":{";
    writeScroll(root_, o);
    return o + "}}";
}

void Gui::saveUi() {
    if (isPopup_) return;   // a modal's window: the session's GUI state is the editor's
    savedUi_ = uiJson();
    state_.setUi(savedUi_);
}

void Gui::applyUi(const std::string& json, bool withScale) {
    Json j;
    double scale = chosenScale_;
    vars_ = skin_->vars;
    if (parseJson(json, j) && j.type == Json::Object) {
        scale = j["scale"].num(scale);
        for (auto& m : j["vars"].members) setVar(vars_, m.first, m.second.str());
    }
    standaloneVar();   // a session saved in the standalone opens in a host without its buttons
    rebuild();
    // Saved pages go parent first, so each path finds the embed its parent entry just showed.
    for (auto& m : j["embeds"].members) {
        size_t slash = m.first.rfind('/');
        Node* p = nodeAt(slash == std::string::npos ? "" : m.first.substr(0, slash));
        std::string name = m.first.substr(slash == std::string::npos ? 0 : slash + 1);
        std::string view = m.second["view"].str();
        for (size_t i = 0; p && p->view && skin_->view(view) && i < p->w.size(); ++i)
            if (p->w[i].child && p->view->widgets[i].name == name) { show(*p, (int)i, view, toVars(m.second["vars"])); break; }
    }
    for (auto& m : j["hidden"].members) {
        size_t slash = m.first.rfind('/');
        Node* p = nodeAt(slash == std::string::npos ? "" : m.first.substr(0, slash));
        Hit t;
        if (p && findWidget(*p, m.first.substr(slash == std::string::npos ? 0 : slash + 1), t, false)) {
            inst(t).hidden = m.second.flag();
            inst(t).toggled = true;
        }
    }
    for (auto& m : j["scroll"].members) {   // clamped by the layout below
        Node* c = nodeAt(m.first);
        Node* p = c ? c->parent : nullptr;
        for (size_t i = 0; p && i < p->w.size(); ++i)
            if (p->w[i].child.get() == c) p->w[i].scroll = (int)std::lround(m.second.num() * zoom_);
    }
    conds(root_, false);
    relayout();
    if (withScale) setScale(scale);
    saveUi();
    syncModal();
}

// ---- modals ---------------------------------------------------------------------------------------

// The skin var "standalone" is "1" in the standalone app, for what only it has (its audio settings).
void Gui::standaloneVar() { setVar(vars_, "standalone", standalone() ? "1" : "0"); }

void Gui::setModal(const std::string& view) {
    state_.setData(kModalKey, view);
    syncModal();
}

void Gui::dismiss() { setModal(""); }

// The modal shows the view the text data under kModalKey names: over the window behind a veil, with
// the keyboard (Escape closes it). An action or the processor sets the key; "" closes it. A modal the
// window cannot hold (a fitted window shrunk to a bar) goes into a window of its own, where the platform
// has one, rather than growing this one around it: this one keeps its size under the veil.
void Gui::syncModal() {
    if (modalBox_ < 0 || isPopup_) return;
    std::string v = state_.data(kModalKey);
    if (!skin_->view(v)) v.clear();
    if (v == modalShown_) return;
    closeMenus();
    finishEdit(false);
    if (modalShown_.empty()) behind_ = spotOf(focus_);   // opening: the control that had the keyboard gets it back after
    setFocus({});
    hover_ = {};
    closePopup();
    modalShown_ = v;
    bool popped = false;
    if (!v.empty() && window) {
        const View* mv = skin_->view(v);
        int bw, bh, m = skin_->dp(16);
        contentSize(bw, bh);
        popped = (mv->w + 2 * m > bw || mv->h + 2 * m > bh) && openPopup(v);
    }
    root_.w[modalVeil_].hidden = v.empty();
    root_.w[modalBox_].hidden = v.empty() || popped;
    if (!v.empty() && !popped) show(root_, modalBox_, v, {});
    else relayout();
    if (v.empty()) setFocus(hitAt(behind_));
    else if (popped) popup_->focusModal();
    else focusModal();
    if (window) platformFocus(window, live(focus_) || (!v.empty() && !popped));
}

// A Gui of the modal's view in a window of its own, drawn with this one's skin at this one's scale and vars.
bool Gui::openPopup(const std::string& view) {
    popup_ = std::make_unique<Gui>(base_, state_, host_, view);
    Gui& p = *popup_;
    p.isPopup_ = true;
    p.zoomed_ = zoomed_;
    p.zoom_ = zoom_;
    p.chosenScale_ = chosenScale_;
    p.display_ = display_;
    p.scale_ = scale_;
    p.skin_ = skin_;
    std::string ui = "{\"vars\":{";
    for (size_t i = 0; i < vars_.size(); ++i) ui += (i ? "," : "") + jsonQuote(vars_[i].first) + ":" + jsonQuote(vars_[i].second);
    p.applyUi(ui + "}}", false);
    popupWin_ = p.window = platformPopup(window, &p);
    if (!popupWin_) popup_.reset();
    return popupWin_ != nullptr;
}

void Gui::closePopup() {
    if (popupWin_) platformClose(popupWin_);   // the window first, then the GUI it drew
    if (popup_) popup_->window = nullptr;
    popupWin_ = nullptr;
    popup_.reset();
}

// The standalone's window is closing: with a "close" modal and its condition holding, that modal opens
// instead and the window stays.
bool Gui::closeRequested() {
    if (closing_ || skin_->closeModal.empty()) return true;
    if (!test(root_, skin_->closeIf)) return true;
    setModal(skin_->closeModal);
    return false;
}

// The first rule naming the path's extension, or "*" (any file, one with no extension, a folder).
static const Skin::DropRule* dropRule(const Skin& skin, const std::string& path) {
    const size_t dot = path.find_last_of('.'), sep = path.find_last_of("/\\");
    std::string ext = dot == std::string::npos || (sep != std::string::npos && dot < sep) ? std::string() : path.substr(dot + 1);
    for (char& c : ext) c = (char)std::tolower((unsigned char)c);
    for (auto& r : skin.drops)
        for (auto& t : r.types)
            if (t == "*" || (!ext.empty() && t == ext)) return &r;
    return nullptr;
}

bool Gui::dropAccepts(const std::string& path) const { return !isPopup_ && modalShown_.empty() && dropRule(*skin_, path); }

// Each rule's key gets every path it takes, one per line, as a "multiple" File action's dialog gives them.
bool Gui::drop(const std::vector<std::string>& paths) {
    if (isPopup_ || !modalShown_.empty()) return false;
    std::vector<std::pair<std::string, std::string>> taken;   // key, its paths
    for (auto& p : paths)
        if (const Skin::DropRule* r = dropRule(*skin_, p)) {
            auto it = std::find_if(taken.begin(), taken.end(), [&](const auto& t) { return t.first == r->key; });
            if (it == taken.end()) taken.push_back({r->key, p});
            else it->second += "\n" + p;
        }
    for (auto& t : taken) state_.setData(t.first, t.second);
    if (!taken.empty()) invalidateAll();
    return !taken.empty();
}

// The settings modal's lists and params from the app's audio and MIDI setup (Editor::Host::devices): each
// list's items as lines of text data "standalone.<list>.items", its choice in the param "standalone.<list>";
// the MIDI inputs' lines carry a second field, "1" for an open input and "0" for a closed one, and a pick of
// one (the param at 1 + its row) flips it.
bool Gui::readDevices() {
    devicesRead_ = std::chrono::steady_clock::now();
    std::vector<DeviceList> lists;
    if (!window || !host_ || !host_->devices(lists) || lists.size() < 6) return false;
    for (int k = 0; k < 6; ++k) {
        const DeviceList& l = lists[(size_t)k];
        std::string items;
        for (size_t i = 0; i < l.items.size(); ++i) {
            bool on = std::find(l.on.begin(), l.on.end(), (int)i) != l.on.end();
            items += (k == 5 ? l.items[i] + (on ? "\t1" : "\t0") : menuLine(l.items[i])) + "\n";   // the MIDI inputs are a list, the rest dropdowns
        }
        state_.setData(std::string("standalone.") + kDevices[k] + ".items", items);
        int p = state_.indexOf(std::string("standalone.") + kDevices[k]);
        if (p < 0) continue;
        state_.set((size_t)p, k == 5 || l.on.empty() ? 0 : l.on[0]);
        deviceSent_[k] = state_.get((size_t)p);
    }
    return true;
}

// Whether the settings view is in sight: as the modal, or in any embed that shows.
bool Gui::settingsShown(const Node& n) const {
    for (size_t i = 0; n.view && i < n.w.size(); ++i) {
        const Inst& s = n.w[i];
        if (!s.child || s.hidden || !s.shown) continue;
        if (s.child->viewName == skin_->settingsView || settingsShown(*s.child)) return true;
    }
    return false;
}

// While the settings view shows: it is read when it comes into sight, a choice made there goes to the
// app's setup, and everything is read back, since a new API or device changes what the others offer.
void Gui::syncDevices() {
    const bool shown = window && !skin_->settingsView.empty() && (settingsShown(root_) || (isPopup_ && rootName_ == skin_->settingsView));
    if (shown != devicesShown_) {
        devicesShown_ = shown;
        if (shown) readDevices();
        return;
    }
    if (!shown) return;
    for (int k = 0; k < 6; ++k) {
        int p = state_.indexOf(std::string("standalone.") + kDevices[k]);
        if (p < 0 || state_.get((size_t)p) == deviceSent_[k]) continue;
        int item = (int)std::lround(state_.get((size_t)p)) - (k == 5 ? 1 : 0);
        if (item >= 0) host_->setDevice(k, item);
        readDevices();
        return;
    }
    // The app applies a request from its own loop (a new API's devices list then), and devices come and go.
    if (std::chrono::steady_clock::now() - devicesRead_ > std::chrono::seconds(1)) readDevices();
}

// A new skin at 1x (live reload); a GUI at another scale loads it again at that scale.
void Gui::setSkin(const Skin* skin) {
    closePopup();   // it draws with the skin going
    stopAhead();
    std::string ui = uiJson(), err;
    int w = w_, h = h_;
    auto old = std::move(zoomed_);   // the tree still points into it until applyUi rebuilds
    base_ = skin;
    if (zoom_ != 1 && !skin->scales.empty()) zoomed_ = scaledSkin(*skin, zoom_, &err);
    if (!zoomed_) zoom_ = 1;
    skin_ = zoomed_ ? zoomed_.get() : base_;
    applyUi(ui);
    if (w != w_ || h != h_) resizeWindow();
}

// ---- Editor and offscreen rendering --------------------------------------------------------------

struct Editor::Impl {
    Gui gui;
    void* parent = nullptr;   // the host window the view lives in
    Impl(std::shared_ptr<Skin> skin, State& state, Host& host) : gui(skin.get(), state, &host) {
        gui.watch(std::move(skin));
        gui.applyUi(state.ui());
    }
};

Editor::Editor(std::shared_ptr<Skin> skin, State& state, Host& host)
    : impl_(new Impl(skin ? std::move(skin) : std::make_shared<Skin>(), state, host)) {}

Editor::~Editor() { detach(); }

// A host may move an open editor into another window of its own: Cubase's "Always on top" swaps the
// plug-in window, and clap-wrapper's VST3 view hands the new one to set_parent without destroying the
// GUI first (WrappedView::removed only forgets the old one). The view leaves the old window and opens
// in the new one, or the new window stays empty.
bool Editor::attach(void* parent) {
    Gui& g = impl_->gui;
    if (g.window && parent != impl_->parent) detach();
    impl_->parent = parent;
    if (!g.window) {
        g.state().setData(kModalKey, "");   // a new window never opens on a modal an old one left
        PlatformWindow* w = platformOpen(parent, &g);
        if (g.window != w) g.window = w;   // where the window has a thread of its own, it is set before that starts
        if (g.window && g.standalone() && !g.skin().closeModal.empty()) platformWatchClose(g.window);
    }
    return g.window != nullptr;
}

void Editor::detach() {
    if (!impl_->gui.window) return;
    platformHold(impl_->gui.window, true);
    impl_->gui.focusLost();   // commits text entry and closes menus while the window still exists
    impl_->gui.closePopup();
    platformHold(impl_->gui.window, false);
    platformClose(impl_->gui.window);
    impl_->gui.window = nullptr;
    impl_->gui.stopAhead();
}

int Editor::width() const { return impl_->gui.width() * impl_->gui.scale(); }
int Editor::height() const { return impl_->gui.height() * impl_->gui.scale(); }
double Editor::scale() const { return impl_->gui.picked(); }
void Editor::setScale(double s) {
    if (impl_->gui.window) platformHold(impl_->gui.window, true);
    impl_->gui.setScale(s);
    if (impl_->gui.window) platformHold(impl_->gui.window, false);
}
void Editor::setDisplayScale(double f) {
    if (impl_->gui.window) platformHold(impl_->gui.window, true);
    impl_->gui.setDisplayScale(f);
    if (impl_->gui.window) platformHold(impl_->gui.window, false);
}

// A key from the host's own plug-in API, which is the only route in a host that keeps the keyboard. It runs
// on the host's thread, so it takes the GUI's lock the way every other call from there does.
bool Editor::key(Key k, unsigned character, bool shift, bool ctrl, bool alt) {
    // Which key typed that character, and whether Shift was held to type it: only the layout knows either,
    // and the bindings are on keys rather than on characters, so that Shift+2 is one chord wherever a layout
    // puts the quote it types. The Shift it reports is taken on top of the host's, because a host may report
    // no modifiers at all on the character, Shift having been spent producing it, and
    // send the Shift press as an event of its own beforehand. Where the layout cannot be asked, a character
    // stands for its own key, which is right for a letter or a digit and is all there is to go on anyway.
    bool shiftTyped = false;
    unsigned ch = platformKeyChar(character, &shiftTyped);
    shift = shift || shiftTyped;
    if (!ch) {
        if ((character >= '0' && character <= '9') || (character >= 'A' && character <= 'Z')) ch = character;
        else if (character >= 'a' && character <= 'z') ch = character - 'a' + 'A';
        else if (character == '-' || character == '=' || character == '.' || character == ',') ch = character;
        else if (character == '+') ch = '=', shift = true;   // the = key with Shift, where a layout puts it
    }
    if (impl_->gui.window) platformHold(impl_->gui.window, true);
    const bool used = impl_->gui.keyDown(k, shift, ctrl, alt, ch, true);
    // No WM_CHAR follows a key the host offered here, since the host kept the keyboard: the character it
    // reported is the one text entry is waiting for.
    if (used && impl_->gui.charPending()) impl_->gui.keyChar(character);
    if (impl_->gui.window) platformHold(impl_->gui.window, false);
    keyLog("host key char=%u ch=%c key=%d alt=%d ctrl=%d shift=%d used=%d", character, ch ? (char)ch : '.', (int)k, (int)alt, (int)ctrl,
           (int)shift, (int)used);
    return used;
}

bool renderView(const Skin& skin, const std::string& view, std::vector<uint8_t>& rgba, int& width, int& height, const std::string& stateBlob,
                double scale) {
    if (!skin.view(view)) return false;
    State state(skin.params);
    if (!stateBlob.empty()) state.load(stateBlob);
    Gui gui(&skin, state, nullptr, view);
    if (!stateBlob.empty()) gui.applyUi(state.ui());   // its vars and pages too
    if (scale > 0 && !skin.scales.empty()) gui.setScale(scale);
    const std::vector<uint32_t>& px = gui.pixels();
    width = gui.width();
    height = gui.height();
    rgba.resize(px.size() * 4);
    for (size_t i = 0; i < px.size(); ++i) {
        rgba[i * 4] = (uint8_t)(px[i] >> 16);
        rgba[i * 4 + 1] = (uint8_t)(px[i] >> 8);
        rgba[i * 4 + 2] = (uint8_t)px[i];
        rgba[i * 4 + 3] = (uint8_t)(px[i] >> 24);
    }
    return true;
}

} // namespace hollow
