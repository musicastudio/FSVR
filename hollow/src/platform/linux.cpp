// Linux (X11): a child of the host's window, run by a thread of its own on a Display connection of its
// own, presenting the GUI canvas with XPutImage and feeding it input. Only that thread touches the
// Display after platformOpen; the host's thread hands it sizes and repaints and wakes it through a pipe.
// The Gui itself runs on that thread under PlatformWindow::lock, which Editor takes (platformHold) for
// the few calls it makes from the host's thread.
#include "../core/core.h"
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace hollow {

struct PlatformWindow {
    Gui* gui = nullptr;
    Display* dpy = nullptr;
    Window win = 0;
    Window parent = None;              // the host's window: keys the editor does not use go back to it
    bool tookFocus = false;            // the keyboard was taken once the window was mapped
    std::atomic<int> focusWant{0};     // platformFocus from another thread, for this one: 1 take, 2 hand back
    GC gc = nullptr;
    XImage* img = nullptr;
    std::vector<uint32_t> frame;       // the canvas at the window's scale, what img points at
    std::thread thread;
    std::recursive_mutex lock;         // the Gui: this thread while it works, Editor's calls from the host
    std::mutex pending;                // what the host's thread asks for
    Rect dirty;
    int wantW = 0, wantH = 0;          // a size to apply, 0 = none
    std::atomic<bool> quit{false};
    bool clockOn = false;              // platformFrames: run() calls Gui::frame 60 times a second (this thread's only)
    int wake[2] = {-1, -1};
    Time lastClick = 0;
    int clickX = 0, clickY = 0;
    // XDND, while the skin takes drops ("drop"): the atoms, and the drag over the window now
    struct {
        Atom aware = None, enter = None, position = None, status = None, leave = None, drop = None, finished = None;
        Atom selection = None, typeList = None, uriList = None, copy = None;
        Window source = None;
        long version = 0;
        bool uris = false;             // the source offers text/uri-list
    } dnd;
};

static int floorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

static void poke(PlatformWindow* w) {
    char c = 1;
    if (write(w->wake[1], &c, 1) < 0) {}   // a full pipe is already awake
}

// The canvas scaled by pixel replication into frame, then the rect r (canvas pixels) to the window.
static void present(PlatformWindow* w, Rect r) {
    Gui& g = *w->gui;
    const std::vector<uint32_t>& px = g.pixels();
    const int s = g.scale(), W = g.width() * s, H = g.height() * s;
    if (!w->img || w->img->width != W || w->img->height != H) {
        if (w->img) {
            w->img->data = nullptr;   // frame owns the pixels
            XDestroyImage(w->img);
        }
        w->frame.assign((size_t)W * H, 0);
        Visual* vis = DefaultVisual(w->dpy, DefaultScreen(w->dpy));
        w->img = XCreateImage(w->dpy, vis, 24, ZPixmap, 0, (char*)w->frame.data(), (unsigned)W, (unsigned)H, 32, W * 4);
        r = {0, 0, g.width(), g.height()};
    }
    if (!w->img) return;
    r = r & Rect{0, 0, g.width(), g.height()};
    if (r.empty()) return;
    for (int y = r.y; y < r.y + r.h; ++y) {
        const uint32_t* src = px.data() + (size_t)y * g.width();
        for (int k = 0; k < s; ++k) {
            uint32_t* dst = w->frame.data() + (size_t)(y * s + k) * W;
            for (int x = r.x; x < r.x + r.w; ++x)
                for (int j = 0; j < s; ++j) dst[x * s + j] = src[x] & 0xffffff;
        }
    }
    XPutImage(w->dpy, w->win, w->gc, w->img, r.x * s, r.y * s, r.x * s, r.y * s, (unsigned)(r.w * s), (unsigned)(r.h * s));
}

static Key keyOf(KeySym k, bool ctrl) {
    switch (k) {
    case XK_Left: case XK_KP_Left: return KeyLeft;
    case XK_Right: case XK_KP_Right: return KeyRight;
    case XK_Up: case XK_KP_Up: return KeyUp;
    case XK_Down: case XK_KP_Down: return KeyDown;
    case XK_Home: case XK_KP_Home: return KeyHome;
    case XK_End: case XK_KP_End: return KeyEnd;
    case XK_Page_Up: case XK_KP_Page_Up: return KeyPageUp;
    case XK_Page_Down: case XK_KP_Page_Down: return KeyPageDown;
    case XK_BackSpace: return KeyBackspace;
    case XK_Delete: case XK_KP_Delete: return KeyDelete;
    case XK_Return: case XK_KP_Enter: return KeyEnter;
    case XK_Escape: return KeyEscape;
    case XK_Tab: return KeyTab;
    case XK_Menu: return KeyMenu;
    case XK_F1: return KeyF1;
    case XK_F2: return KeyF2;
    case XK_F3: return KeyF3;
    case XK_F4: return KeyF4;
    case XK_F5: return KeyF5;
    case XK_F6: return KeyF6;
    case XK_F7: return KeyF7;
    case XK_F8: return KeyF8;
    case XK_F9: return KeyF9;
    case XK_F10: return KeyF10;
    case XK_F11: return KeyF11;
    case XK_F12: return KeyF12;
    case XK_a: case XK_A: return ctrl ? KeySelectAll : KeyNone;
    default: return KeyNone;
    }
}

// ---- files dropped on the window: XDND version 5, the protocol every X11 toolkit drags files with ----

static void dndSend(PlatformWindow* w, Atom type, long l1, long l2, long l4) {
    XEvent m = {};
    m.xclient.type = ClientMessage;
    m.xclient.display = w->dpy;
    m.xclient.window = w->dnd.source;
    m.xclient.message_type = type;
    m.xclient.format = 32;
    m.xclient.data.l[0] = (long)w->win;
    m.xclient.data.l[1] = l1;
    m.xclient.data.l[2] = l2;
    m.xclient.data.l[4] = l4;
    XSendEvent(w->dpy, w->dnd.source, False, NoEventMask, &m);
}

static void dndFinish(PlatformWindow* w, bool done) {
    if (w->dnd.source != None) dndSend(w, w->dnd.finished, done ? 1 : 0, done ? (long)w->dnd.copy : (long)None, 0);   // the action in l[2]
    w->dnd.source = None;
    w->dnd.uris = false;
}

// text/uri-list: a file:// URI per line, percent-encoded, '#' lines comments.
static std::vector<std::string> uriPaths(const std::string& list) {
    std::vector<std::string> out;
    size_t a = 0;
    while (a < list.size()) {
        size_t b = list.find('\n', a);
        if (b == std::string::npos) b = list.size();
        std::string line = list.substr(a, b - a);
        a = b + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\0')) line.pop_back();
        if (line.compare(0, 7, "file://") != 0) continue;
        const size_t slash = line.find('/', 7);   // past the host, usually none
        if (slash == std::string::npos) continue;
        std::string p;
        for (size_t i = slash; i < line.size(); ++i) {
            if (line[i] == '%' && i + 2 < line.size() && std::isxdigit((unsigned char)line[i + 1]) && std::isxdigit((unsigned char)line[i + 2])) {
                p += (char)std::strtol(line.substr(i + 1, 2).c_str(), nullptr, 16);
                i += 2;
            } else {
                p += line[i];
            }
        }
        out.push_back(p);
    }
    return out;
}

// A ClientMessage of the drag protocol: the source's drag entering, moving over, leaving or dropping.
static void dndMessage(PlatformWindow* w, const XClientMessageEvent& c) {
    auto& d = w->dnd;
    if (d.aware == None) return;
    const long* l = c.data.l;
    if (c.message_type == d.enter) {
        d.source = (Window)l[0];
        d.version = (unsigned long)l[1] >> 24;
        d.uris = false;
        if (l[1] & 1) {   // more than three types: the source's list
            Atom type = None;
            int format = 0;
            unsigned long n = 0, left = 0;
            unsigned char* prop = nullptr;
            if (XGetWindowProperty(w->dpy, d.source, d.typeList, 0, 1024, False, XA_ATOM, &type, &format, &n, &left, &prop) == Success && prop) {
                for (unsigned long i = 0; i < n; ++i) d.uris |= ((Atom*)prop)[i] == d.uriList;
                XFree(prop);
            }
        } else {
            for (int i = 2; i < 5; ++i) d.uris |= (Atom)l[i] == d.uriList;
        }
    } else if (c.message_type == d.position) {
        d.source = (Window)l[0];
        dndSend(w, d.status, d.uris ? 1 : 0, 0, d.uris ? (long)d.copy : (long)None);   // which files, only the drop can tell
    } else if (c.message_type == d.leave) {
        d.source = None;
        d.uris = false;
    } else if (c.message_type == d.drop) {
        d.source = (Window)l[0];
        if (!d.uris) dndFinish(w, false);
        else XConvertSelection(w->dpy, d.selection, d.uriList, d.selection, w->win, d.version >= 1 ? (Time)l[2] : CurrentTime);
    }
}

// The dropped list arrives as a property of our window.
static void dndSelection(PlatformWindow* w, const XSelectionEvent& s) {
    if (w->dnd.aware == None || s.selection != w->dnd.selection || w->dnd.source == None) return;
    std::string list;
    if (s.property != None) {
        Atom type = None;
        int format = 0;
        unsigned long n = 0, left = 0;
        unsigned char* prop = nullptr;
        if (XGetWindowProperty(w->dpy, w->win, s.property, 0, LONG_MAX / 4, True, AnyPropertyType, &type, &format, &n, &left, &prop) == Success && prop) {
            list.assign((const char*)prop, n * (size_t)(format / 8));
            XFree(prop);
        }
    }
    dndFinish(w, w->gui->drop(uriPaths(list)));
}

// The child of the root a window sits in, None if it cannot be walked (PointerRoot, None).
static Window topOf(Display* dpy, Window win) {
    if (win == None || win == PointerRoot) return None;
    Window root = None, up = None, *kids = nullptr;
    unsigned n = 0;
    for (;;) {
        if (!XQueryTree(dpy, win, &root, &up, &kids, &n)) return None;
        if (kids) XFree(kids);
        if (up == root || up == None) return win;
        win = up;
    }
}

// Whether focus left the window the editor is in. A GTK host (Reaper's) takes focus back to its own focus
// window, in the same frame, each time the editor takes it, which closed a menu the click had just opened
// (#113); the keyboard is the host's then, but the user has not gone anywhere.
static bool focusLeft(PlatformWindow* w) {
    Window f = None;
    int revert = 0;
    XGetInputFocus(w->dpy, &f, &revert);
    const Window to = topOf(w->dpy, f);
    return to == None || to != topOf(w->dpy, w->win);
}

static void event(PlatformWindow* w, XEvent& e) {
    Gui& g = *w->gui;
    const int s = g.scale();
    switch (e.type) {
    case Expose:
        // The window is mapped by now, so this is the first safe point to take the keyboard, and it is on the
        // window's own thread, which is the only thread XSetInputFocus may be called from here.
        if (!w->tookFocus && !g.skin().keys.empty()) {
            w->tookFocus = true;
            platformFocus(w, true);
        }
        present(w, {floorDiv(e.xexpose.x, s), floorDiv(e.xexpose.y, s), e.xexpose.width / s + 2, e.xexpose.height / s + 2});
        break;
    case ButtonPress: {
        const int x = floorDiv(e.xbutton.x, s), y = floorDiv(e.xbutton.y, s);
        const bool shift = (e.xbutton.state & ShiftMask) != 0, ctrl = (e.xbutton.state & ControlMask) != 0;
        if (!g.skin().keys.empty()) platformFocus(w, true);   // a click takes the keyboard back after the host has had it
        if (e.xbutton.button == 4 || e.xbutton.button == 5) {   // the wheel arrives as buttons
            g.wheel(x, y, e.xbutton.button == 4 ? 1.0 : -1.0, shift);
        } else if (e.xbutton.button == 1) {
            const bool dbl = e.xbutton.time - w->lastClick < 400 && std::abs(e.xbutton.x - w->clickX) < 4 && std::abs(e.xbutton.y - w->clickY) < 4;
            w->lastClick = dbl ? 0 : e.xbutton.time;
            w->clickX = e.xbutton.x;
            w->clickY = e.xbutton.y;
            g.mouseDown(x, y, false, dbl, shift, ctrl);
        } else if (e.xbutton.button == 3) {
            g.mouseDown(x, y, true, false, shift);
        }
        break;
    }
    case ButtonRelease: {
        const int x = floorDiv(e.xbutton.x, s), y = floorDiv(e.xbutton.y, s);
        const bool shift = (e.xbutton.state & ShiftMask) != 0;
        if (e.xbutton.button == 1) g.mouseUp(x, y, shift);
        else if (e.xbutton.button == 3) g.rightUp(x, y, shift);
        break;
    }
    case MotionNotify:
        g.mouseMove(floorDiv(e.xmotion.x, s), floorDiv(e.xmotion.y, s), (e.xmotion.state & ShiftMask) != 0);
        break;
    case LeaveNotify:
        if (!(e.xcrossing.state & Button1Mask)) g.mouseLeave();   // a drag keeps its implicit grab
        break;
    // The editor holds the keyboard while its window is up, so a skin's "keys" shortcuts work without a click
    // first. Text entry keeps every key. Otherwise ours is what a menu, a modal, the focused control or a chord
    // in the skin's bindings uses, and the rest goes on to the host's window.
    case KeyPress: {
        char buf[16] = {};
        KeySym sym = 0;
        const int n = XLookupString(&e.xkey, buf, sizeof buf - 1, &sym, nullptr);
        const bool shift = (e.xkey.state & ShiftMask) != 0, ctrl = (e.xkey.state & ControlMask) != 0;
        const bool alt = (e.xkey.state & Mod1Mask) != 0;
        const Key k = keyOf(sym, ctrl);
        if (g.typing()) {
            if (k != KeyNone) g.keyDown(k, shift, ctrl, alt);
            else if (!ctrl && n == 1 && (unsigned char)buf[0] >= 32 && buf[0] != 127) g.keyChar((unsigned char)buf[0]);   // Latin-1, as the fonts are
            break;
        }
        // The physical key, read with no modifier, so Alt+F is 'F' whatever Alt itself would have typed.
        const KeySym plain = XLookupKeysym(&e.xkey, 0);
        unsigned ch = 0;
        if (plain >= XK_a && plain <= XK_z) ch = (unsigned)(plain - XK_a + 'A');
        else if (plain >= XK_0 && plain <= XK_9) ch = (unsigned)plain;
        else if (plain == XK_minus || plain == XK_KP_Subtract) ch = '-';
        else if (plain == XK_equal || plain == XK_KP_Add) ch = '=';
        else if (plain == XK_period || sym == XK_KP_Decimal) ch = '.';
        else if (plain == XK_comma) ch = ',';
        else if (plain == XK_space) ch = ' ';
        else if (sym >= XK_KP_0 && sym <= XK_KP_9) ch = (unsigned)('0' + (sym - XK_KP_0));   // the keypad's digits, with Num Lock on
        if (g.keyDown(k, shift, ctrl, alt, ch)) {
            // a key that started typing into a focused field is its first character
            if (g.charPending() && !ctrl && n == 1 && (unsigned char)buf[0] >= 32 && buf[0] != 127) g.keyChar((unsigned char)buf[0]);
            break;
        }
        if (w->parent != None) {   // not ours: the host's window gets it
            e.xkey.window = w->parent;
            XSendEvent(w->dpy, w->parent, True, KeyPressMask, &e);
        }
        break;
    }
    case FocusOut:
        if (focusLeft(w)) g.focusLost();
        break;
    case ClientMessage:
        dndMessage(w, e.xclient);
        break;
    case SelectionNotify:
        dndSelection(w, e.xselection);
        break;
    }
}

static void run(PlatformWindow* w) {
    const auto beat = std::chrono::microseconds(16667);   // the frame clock's
    auto next = std::chrono::steady_clock::now(), nextFrame = next;
    const int xfd = ConnectionNumber(w->dpy);
    while (!w->quit) {
        const auto due = w->clockOn ? std::min(next, nextFrame) : next;
        const int wait = (int)std::max<long long>(0, std::chrono::duration_cast<std::chrono::milliseconds>(due - std::chrono::steady_clock::now()).count());
        pollfd fds[2] = {{xfd, POLLIN, 0}, {w->wake[0], POLLIN, 0}};
        if (!XPending(w->dpy)) poll(fds, 2, wait);
        if (fds[1].revents & POLLIN) {
            char buf[64];
            while (read(w->wake[0], buf, sizeof buf) > 0) {}
        }
        if (w->quit) break;
        std::lock_guard<std::recursive_mutex> g(w->lock);
        while (XPending(w->dpy)) {
            XEvent e;
            XNextEvent(w->dpy, &e);
            event(w, e);
        }
        if (std::chrono::steady_clock::now() >= next) {
            next += std::chrono::milliseconds(33);
            if (next < std::chrono::steady_clock::now()) next = std::chrono::steady_clock::now() + std::chrono::milliseconds(33);
            w->gui->tick();
        }
        if (w->clockOn && std::chrono::steady_clock::now() >= nextFrame) {
            nextFrame += beat;
            if (nextFrame < std::chrono::steady_clock::now()) nextFrame = std::chrono::steady_clock::now() + beat;
            w->gui->frame();
        }
        Rect r;
        int ww, wh;
        {
            std::lock_guard<std::mutex> p(w->pending);
            r = w->dirty;
            w->dirty = {};
            ww = w->wantW;
            wh = w->wantH;
            w->wantW = w->wantH = 0;
        }
        if (ww > 0 && wh > 0) XResizeWindow(w->dpy, w->win, (unsigned)ww, (unsigned)wh);
        if (int f = w->focusWant.exchange(0)) platformFocus(w, f == 1);
        if (!r.empty()) present(w, r);
        XFlush(w->dpy);
    }
}

// The standalone's top window, the app's own above the editor (the one the window manager marked with WM_STATE,
// else the highest below the root): WM_CLASS the product id, which the installer's menu entry names as its
// StartupWMClass, and the skin's icon as _NET_WM_ICON, so a dock shows the product's icon whether or not it
// was installed.
static void nameApp(PlatformWindow* w) {
    const Atom wmState = XInternAtom(w->dpy, "WM_STATE", False);
    Window top = w->parent, root = None, up = None, *kids = nullptr;
    unsigned n = 0;
    for (;;) {
        Atom type = None;
        int format = 0;
        unsigned long items = 0, left = 0;
        unsigned char* prop = nullptr;
        XGetWindowProperty(w->dpy, top, wmState, 0, 0, False, AnyPropertyType, &type, &format, &items, &left, &prop);
        if (prop) XFree(prop);
        if (type != None || !XQueryTree(w->dpy, top, &root, &up, &kids, &n)) break;
        if (kids) XFree(kids);
        if (up == root || up == None) break;
        top = up;
    }
    std::string id = pluginInfo().id;
    XClassHint hint{&id[0], &id[0]};
    XSetClassHint(w->dpy, top, &hint);
    const Skin& sk = w->gui->skin();
    if (sk.icon < 0) return;
    const Image& im = sk.images[(size_t)sk.icon];
    im.ready();
    const Rect t = im.tile(0);
    std::vector<unsigned long> data{(unsigned long)t.w, (unsigned long)t.h};   // format 32 travels as longs
    for (int y = t.y; y < t.y + t.h; ++y)
        for (int x = t.x; x < t.x + t.w; ++x) data.push_back(im.px[(size_t)y * im.w + (size_t)x]);   // ARGB, as the property wants
    XChangeProperty(w->dpy, top, XInternAtom(w->dpy, "_NET_WM_ICON", False), XA_CARDINAL, 32, PropModeReplace,
                    (const unsigned char*)data.data(), (int)data.size());
}

PlatformWindow* platformOpen(void* parent, Gui* gui) {
    auto* w = new PlatformWindow;
    w->gui = gui;
    w->dpy = XOpenDisplay(nullptr);
    if (!w->dpy || pipe(w->wake) != 0) {
        if (w->dpy) XCloseDisplay(w->dpy);
        delete w;
        return nullptr;
    }
    for (int fd : w->wake) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    const int screen = DefaultScreen(w->dpy);
    XSetWindowAttributes a = {};
    a.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | LeaveWindowMask | KeyPressMask | FocusChangeMask;
    a.background_pixel = BlackPixel(w->dpy, screen);
    const Window host = parent ? (Window)(uintptr_t)parent : RootWindow(w->dpy, screen);
    if (parent) w->parent = host;   // only a plug-in has a host window to hand unused keys back to
    w->win = XCreateWindow(w->dpy, host, 0, 0, (unsigned)(gui->width() * gui->scale()), (unsigned)(gui->height() * gui->scale()), 0,
                           CopyFromParent, InputOutput, CopyFromParent, CWEventMask | CWBackPixel, &a);
    w->gc = XCreateGC(w->dpy, w->win, 0, nullptr);
    if (!gui->skin().drops.empty()) {
        auto& d = w->dnd;
        auto atom = [w](const char* name) { return XInternAtom(w->dpy, name, False); };
        d.aware = atom("XdndAware");
        d.enter = atom("XdndEnter");
        d.position = atom("XdndPosition");
        d.status = atom("XdndStatus");
        d.leave = atom("XdndLeave");
        d.drop = atom("XdndDrop");
        d.finished = atom("XdndFinished");
        d.selection = atom("XdndSelection");
        d.typeList = atom("XdndTypeList");
        d.uriList = atom("text/uri-list");
        d.copy = atom("XdndActionCopy");
        const Atom version = 5;
        XChangeProperty(w->dpy, w->win, d.aware, XA_ATOM, 32, PropModeReplace, (const unsigned char*)&version, 1);
    }
    if (parent && gui->standalone()) nameApp(w);
    XMapWindow(w->dpy, w->win);
    XFlush(w->dpy);
    std::lock_guard<std::recursive_mutex> first(w->lock);   // run() waits for it, so that it finds both of these set
    gui->window = w;
    w->thread = std::thread(run, w);
    return w;
}

void platformClose(PlatformWindow* w) {
    w->quit = true;
    poke(w);
    if (w->thread.joinable()) w->thread.join();
    if (w->img) {
        w->img->data = nullptr;
        XDestroyImage(w->img);
    }
    XFreeGC(w->dpy, w->gc);
    XDestroyWindow(w->dpy, w->win);
    XCloseDisplay(w->dpy);
    close(w->wake[0]);
    close(w->wake[1]);
    delete w;
}

void platformLowPriority() { setpriority(PRIO_PROCESS, 0, 19); }   // on Linux 0 is the calling thread

void platformHold(PlatformWindow* w, bool hold) {
    if (hold) w->lock.lock();
    else w->lock.unlock();
}

void platformInvalidate(PlatformWindow* w, Rect r) {
    {
        std::lock_guard<std::mutex> p(w->pending);
        w->dirty = w->dirty | r;
    }
    if (std::this_thread::get_id() != w->thread.get_id()) poke(w);
}

// The frame clock: run() calls Gui::frame on its own beat while it runs. Gui::tick asks, on run()'s thread.
void platformFrames(PlatformWindow* w, bool on) { w->clockOn = on; }

void platformSize(PlatformWindow* w, int width, int height) {
    {
        std::lock_guard<std::mutex> p(w->pending);
        w->wantW = width;
        w->wantH = height;
    }
    platformInvalidate(w, {0, 0, w->gui->width(), w->gui->height()});
}

void platformResizeParents(PlatformWindow*, int, int) {}   // X11 hosts size their own frames

// Native menus are the skin's own on Linux: a skin without a "menu" style gets no menus here.
const bool kNativeMenus = false;
int platformMenu(PlatformWindow*, const std::vector<MenuEntry>&, int, int) { return -1; }

void platformTip(PlatformWindow*, const std::string&) {}   // skinned tooltips only, as for menus

// The keyboard goes back to the host's window, whose ancestors then take keys as they did before the editor
// had them. Xlib on this Display is the window's own thread's alone, so a call from elsewhere waits for it.
// Shortcut: not the window that held the keyboard before, as Windows does, since X11 cannot check that one
// is still there and viewable without an error handler, and an error handler is the whole process's.
void platformFocus(PlatformWindow* w, bool on) {
    if (std::this_thread::get_id() != w->thread.get_id()) {
        w->focusWant = on ? 1 : 2;
        poke(w);
        return;
    }
    if (on) {
        XSetInputFocus(w->dpy, w->win, RevertToParent, CurrentTime);
        return;
    }
    Window f = None;
    int revert = 0;
    XGetInputFocus(w->dpy, &f, &revert);
    if (f == w->win && w->parent != None) XSetInputFocus(w->dpy, w->parent, RevertToParent, CurrentTime);
}

// Runs a program with arguments, no shell, collecting its standard output into out when given. Its exit
// status once it ends (0 at once without out), -1 when it cannot be started.
static int spawn(const std::vector<std::string>& args, std::string* out) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    int fd[2] = {-1, -1};
    if (out && pipe(fd) != 0) return -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (out) {
        posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
        posix_spawn_file_actions_addclose(&fa, fd[0]);
    }
    pid_t pid = 0;
    const bool ok = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ) == 0;
    posix_spawn_file_actions_destroy(&fa);
    if (out) {
        close(fd[1]);
        char buf[4096];
        for (ssize_t n; ok && (n = read(fd[0], buf, sizeof buf)) != 0;) {
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) break;
            out->append(buf, (size_t)n);
        }
        close(fd[0]);
    }
    if (!ok) return -1;
    if (!out) return 0;   // a browser keeps running
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Not inverted here: no host on this platform offers keys through its plug-in API instead of the window, so
// the character is read as the key, as it always was.
unsigned platformKeyChar(unsigned, bool* shift) {
    if (shift) *shift = false;
    return 0;
}

void platformOpenUrl(const std::string& url) {
    if (url.compare(0, 7, "http://") == 0 || url.compare(0, 8, "https://") == 0) spawn({"xdg-open", url}, nullptr);
}

void platformWatchClose(PlatformWindow*) {}
void platformCloseApp(PlatformWindow*) {}
PlatformWindow* platformPopup(PlatformWindow*, Gui*) { return nullptr; }   // none yet: the editor grows around the modal

// zenity, else kdialog: the file dialogs every desktop has one of. False when neither is installed.
bool platformFileDialog(PlatformWindow*, bool save, bool multiple, const std::string& title, const Vars& types, const std::string& name, std::string& path) {
    std::vector<std::string> z = {"zenity", "--file-selection", "--title=" + title};
    std::string kfilter;
    if (save) {
        z.push_back("--save");
        z.push_back("--confirm-overwrite");
        if (!name.empty()) z.push_back("--filename=" + name);
    }
    if (multiple) z.insert(z.end(), {"--multiple", "--separator=\n"});   // one path a line, as kdialog's --separate-output
    for (auto& t : types) {
        std::string pats;
        for (size_t a = 0; a <= t.second.size();) {
            size_t b = t.second.find(';', a);
            std::string e = t.second.substr(a, b == std::string::npos ? std::string::npos : b - a);
            if (!e.empty()) pats += (pats.empty() ? "" : " ") + (e == "*" ? std::string("*") : "*." + e);   // "*": any file
            if (b == std::string::npos) break;
            a = b + 1;
        }
        z.push_back("--file-filter=" + t.first + " | " + pats);
        kfilter += (kfilter.empty() ? "" : "\n") + t.first + " (" + pats + ")";
    }
    std::string out;
    int rc = spawn(z, &out);
    if (rc < 0 || rc > 1) {   // no zenity (1 is a cancel)
        out.clear();
        std::vector<std::string> k = {"kdialog", "--title", title, save ? "--getsavefilename" : "--getopenfilename", save && !name.empty() ? name : ".", kfilter};
        if (multiple) k.insert(k.end(), {"--multiple", "--separate-output"});
        rc = spawn(k, &out);
    }
    if (rc != 0) return false;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    path = out;
    return !path.empty();
}

} // namespace hollow
