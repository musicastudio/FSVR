#include "midi_link.h"
#include <algorithm>

namespace fsvr {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {

// A MIDI cable carries 31,250 bits a second, ten to a byte. An interface on USB takes bytes faster than that
// and has to hold them, so the link sends no faster than the cable does.
constexpr auto kByte = 320us;
// Ours, not the FS1R's: the pause after a bulk or a newly picked Fseq, for the unit to store or load it before
// what comes next. Its own dumps leave 50 to 300 ms between blocks (Dump Interval).
constexpr auto kBulkGap = 100ms;
// Ours: how long the search waits for an answer after the last question. An answer is ten bytes.
constexpr auto kAnswer = 500ms;
// An FS1R set to device number All answers all sixteen questions, ten bytes each. The search hears them out,
// for twice as long as they take, so none is left to arrive as a parameter change once the link is open.
constexpr auto kRest = kByte * 10 * 16 * 2;
// The search asks output k for system parameter kProbeBase + k: the receive switches and controller numbers,
// 26 one-byte parameters in a row, so 26 outputs.
constexpr int kProbeBase = 0x10, kProbes = 26;
// Ours: the sender's longest sleep. The audio thread wakes it without taking its lock, so a wake can slip
// past it as it goes to sleep, and what was played then waits this long at most.
constexpr auto kIdle = 20ms;
constexpr size_t kLongest = 1 << 16;   // no sysex of an FS1R's is longer: an Fseq of 512 frames is 25,643 bytes
constexpr size_t kInbox = 1024;        // messages the worker has not asked for yet; past it they are dropped

bool bulk(const std::vector<uint8_t>& m) { return m.size() >= 11 && fs1rKind(m.data(), m.size()) == 0x00; }
bool change(const std::vector<uint8_t>& m) { return m.size() >= 10 && fs1rKind(m.data(), m.size()) == 0x10; }

// The memory a parameter change writes, as the address high byte of that memory's bulk: a part's bytes are
// the performance's, an operator's its voice's.
int memory(const std::vector<uint8_t>& m) {
    const int h = m[4];
    return h >= 0x30 && h <= 0x33 ? 0x10 : h >= 0x60 && h <= 0x63 ? 0x40 + (h - 0x60) : h;
}

// With m queued, q is not worth sending: an older parameter change or bulk for the same address, or a parameter
// change of the memory a bulk carries whole.
bool replaces(const std::vector<uint8_t>& m, const std::vector<uint8_t>& q) {
    if (bulk(m)) return (bulk(q) && std::equal(q.begin() + 6, q.begin() + 9, m.begin() + 6)) || (change(q) && memory(q) == m[6]);
    return change(m) && change(q) && std::equal(q.begin() + 4, q.begin() + 7, m.begin() + 4);
}

// The output a search's question or answer belongs to, -1 for any other message.
int probed(const uint8_t* b, size_t n, int kind) {
    if (fs1rKind(b, n) != kind || b[4] != 0 || b[5] != 0) return -1;
    return b[6] >= kProbeBase && b[6] < kProbeBase + kProbes ? b[6] - kProbeBase : -1;
}

}  // namespace

// ---- MidiRing ------------------------------------------------------------------------------------------

bool MidiRing::push(const uint8_t* bytes, size_t size) {
    const size_t t = tail.load(std::memory_order_relaxed), mask = buf.size() - 1;
    if (t - head.load(std::memory_order_acquire) + size + 4 > buf.size()) return false;
    const uint32_t len = (uint32_t)size;
    for (size_t i = 0; i < 4; ++i) buf[(t + i) & mask] = (uint8_t)(len >> (8 * i));
    for (size_t i = 0; i < size; ++i) buf[(t + 4 + i) & mask] = bytes[i];
    tail.store(t + 4 + size, std::memory_order_release);
    return true;
}

bool MidiRing::pop(std::vector<uint8_t>& out) {
    const size_t h = head.load(std::memory_order_relaxed), mask = buf.size() - 1;
    if (h == tail.load(std::memory_order_acquire)) return false;
    uint32_t len = 0;
    for (size_t i = 0; i < 4; ++i) len |= (uint32_t)buf[(h + i) & mask] << (8 * i);
    out.resize(len);
    for (size_t i = 0; i < len; ++i) out[i] = buf[(h + 4 + i) & mask];
    head.store(h + 4 + len, std::memory_order_release);
    return true;
}

// ---- the ports -----------------------------------------------------------------------------------------

MidiLink::~MidiLink() {
    leaving = true;
    close();
    if (finder.joinable()) finder.join();
}

MidiPorts* MidiLink::system() {
    if (!ports) ports = makeMidiPorts();
    return ports.get();
}

std::vector<std::string> MidiLink::inputs() { return system() ? ports->inputs() : std::vector<std::string>(); }
std::vector<std::string> MidiLink::outputs() { return system() ? ports->outputs() : std::vector<std::string>(); }

std::string MidiLink::open(const std::string& outName, const std::string& inName) {
    std::string failed;
    if (outName != outOpen) {
        shutOut();
        if (!outName.empty() && system()) out = ports->openOut(outName);
        if (out) {
            outOpen = outName;
            std::vector<uint8_t> stale;
            while (played.pop(stale)) {}   // what the audio thread left when the port last closed
            sending = true;
            sender = std::thread([this] { run(); });
        } else {
            failed = outName;
        }
    }
    if (inName != inOpen) {
        shutIn();
        if (!inName.empty() && system()) in = ports->openIn(inName, [this](const uint8_t* b, size_t n) { take(b, n); });
        if (in) inOpen = inName;
        else if (failed.empty()) failed = inName;
    }
    return failed;
}

void MidiLink::shutOut() {
    sending = false;
    wake.notify_all();
    if (sender.joinable()) sender.join();
    out.reset();
    outOpen.clear();
    std::lock_guard<std::mutex> g(lock);
    queue.clear();
}

void MidiLink::shutIn() {
    in.reset();
    inOpen.clear();
    partial.clear();
    std::lock_guard<std::mutex> g(lock);
    inbox.clear();
}

void MidiLink::close() {
    shutOut();
    shutIn();
    ports.reset();
}

// ---- to the FS1R ---------------------------------------------------------------------------------------

void MidiLink::send(std::vector<uint8_t> m) {
    if (m.empty() || !sends()) return;
    std::unique_lock<std::mutex> g(lock);
    // The newest for an address goes to the back, so what was queued after the one it replaces still comes
    // before it: a part's voice follows the bank byte that makes the FS1R load one of its own.
    queue.erase(std::remove_if(queue.begin(), queue.end(), [&](const std::vector<uint8_t>& q) { return replaces(m, q); }), queue.end());
    queue.push_back(std::move(m));
    g.unlock();
    wake.notify_one();
}

void MidiLink::play(const uint8_t* bytes, size_t size) {
    if (sends() && played.push(bytes, size)) wake.notify_one();
}

void MidiLink::run() {
    std::vector<uint8_t> m;
    auto clear = Clock::now();   // when the cable has carried what was sent
    bool notes = false;
    auto put = [&](bool gap) {
        if (fs1rKind(m.data(), m.size()) >= 0) m[2] = (uint8_t)((m[2] & 0xF0) | device.load());
        const auto t0 = Clock::now();
        out->send(m.data(), m.size());
        ++sentCount;
        clear = std::max(clear, t0) + kByte * m.size() + (gap ? kBulkGap : 0ms);
    };
    while (sending.load()) {
        while (played.pop(m)) {   // what is played goes first
            notes |= (m[0] & 0xF0) == 0x90;
            put(false);
        }
        {
            std::unique_lock<std::mutex> g(lock);
            const auto now = Clock::now();
            const bool none = queue.empty();
            if (none || now < clear) {   // nothing to send, or the cable is still busy
                wake.wait_until(g, none ? now + kIdle : std::min(clear, now + kIdle), [&] { return !sending.load() || !played.empty() || (none && !queue.empty()); });
                continue;
            }
            m = std::move(queue.front());
            queue.pop_front();
        }
        put(bulk(m) || picksFseq(m.data(), m.size()));
    }
    for (uint8_t ch = 0; notes && ch < 16; ++ch) {   // a note held as the port closes would sound on
        const uint8_t off[3] = {(uint8_t)(0xB0 | ch), 123, 0};
        out->send(off, 3);
    }
}

// ---- from the FS1R -------------------------------------------------------------------------------------

// The input's thread: a sysex comes whole or a buffer at a time, by the system.
void MidiLink::take(const uint8_t* b, size_t n) {
    if (!n) return;
    auto keep = [&](const uint8_t* bytes, size_t size) {
        ++heardCount;
        std::lock_guard<std::mutex> g(lock);
        if (inbox.size() < kInbox) inbox.emplace_back(bytes, bytes + size);
    };
    const bool more = !partial.empty() && (b[0] < 0x80 || b[0] == 0xF7);
    if (b[0] == 0xF0) partial.assign(b, b + n);
    else if (more) partial.insert(partial.end(), b, b + n);
    else {
        if (b[0] < 0xF8) partial.clear();   // a sysex cut short; a real-time byte may come in the middle of one
        if (b[0] >= 0x80 && n <= 3) keep(b, n);
        return;
    }
    if (partial.back() == 0xF7) keep(partial.data(), partial.size());
    else if (partial.size() <= kLongest) return;
    partial.clear();
}

bool MidiLink::heard(std::vector<uint8_t>& m) {
    std::lock_guard<std::mutex> g(lock);
    if (inbox.empty()) return false;
    m = std::move(inbox.front());
    inbox.pop_front();
    return true;
}

// ---- the search ----------------------------------------------------------------------------------------

void MidiLink::search() {
    if (searching()) return;
    close();
    if (finder.joinable()) finder.join();
    overheard = -1;
    busy = true;
    finder = std::thread([this] {
        result = seek();
        busy = false;
    });
}

bool MidiLink::searched(Search& r) {
    if (searching() || !finder.joinable()) return false;
    finder.join();   // it has ended, and left its result
    r = result;
    return true;
}

bool MidiLink::probe(const uint8_t* b, size_t n) {
    if (!searching()) return false;
    if (probed(b, n, 0x30) >= 0) return true;
    const int k = probed(b, n, 0x10);
    if (k >= 0) overheard = k * 16 + (b[2] & 15);
    return k >= 0;
}

MidiLink::Search MidiLink::seek() {
    Search r;
    const std::unique_ptr<MidiPorts> all = makeMidiPorts();
    if (!all) return r;
    const std::vector<std::string> outs = all->outputs(), ins = all->inputs();
    std::mutex m;
    std::condition_variable answer;   // the inputs' threads say so when one comes
    int inAt = -1, outAt = -1, dev = 0;
    auto answered = [&] {
        std::lock_guard<std::mutex> g(m);
        return inAt >= 0;
    };
    std::vector<std::unique_ptr<MidiPorts::In>> listening;   // after what its calls write to, so it closes before they go
    for (size_t i = 0; i < ins.size(); ++i)
        listening.push_back(all->openIn(ins[i], [&, i](const uint8_t* b, size_t n) {
            const int k = probed(b, n, 0x10);
            if (k < 0) return;
            {
                std::lock_guard<std::mutex> g(m);
                if (inAt < 0) inAt = (int)i, outAt = k, dev = b[2] & 15;
            }
            answer.notify_all();
        }));
    for (size_t k = 0; k < outs.size() && k < (size_t)kProbes && !answered() && !leaving.load(); ++k) {
        const std::unique_ptr<MidiPorts::Out> port = all->openOut(outs[k]);
        if (!port) continue;
        ++r.outputs;
        for (int d = 0; d < 16; ++d) {
            const uint8_t ask[8] = {0xF0, 0x43, (uint8_t)(0x30 | d), 0x5E, 0x00, 0x00, (uint8_t)(kProbeBase + k), 0xF7};
            port->send(ask, sizeof ask);
        }
    }
    {
        std::unique_lock<std::mutex> g(m);
        if (answer.wait_for(g, kAnswer, [&] { return inAt >= 0 || leaving.load(); }) && !leaving.load()) answer.wait_for(g, kRest, [&] { return leaving.load(); });
    }
    listening.clear();
    if (inAt >= 0 && outAt < (int)outs.size()) {
        r.out = outs[(size_t)outAt];
        r.in = ins[(size_t)inAt];
        r.device = dev;
    } else if (const int o = overheard.load(); o >= 0 && o / 16 < (int)outs.size()) {
        r.out = outs[(size_t)(o / 16)];
        r.device = o % 16;
    }
    return r;
}

}  // namespace fsvr
