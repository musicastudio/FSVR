// The link to a real FS1R: one MIDI output to it and one input from it (midi_ports.h), and the search for the
// two. Nobody waits for the cable here: a thread of the link's own does the sending, at the pace MIDI carries
// it, woken for what is played, and what the FS1R sends waits for the processor's worker to ask.
#pragma once
#include "midi_ports.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fsvr {

// An FS1R sysex's kind: 0x00 a bulk, 0x10 a parameter change, 0x20 a dump request, 0x30 a parameter request;
// -1 for any other message.
inline int fs1rKind(const uint8_t* b, size_t n) { return n >= 8 && b[0] == 0xF0 && b[1] == 0x43 && b[3] == 0x5E ? b[2] & 0xF0 : -1; }

// A change of the performance's Fseq part, bank or number, which has the FS1R load the Fseq in its own time and
// take that Fseq's start, loop and pitch settings with it: FSVR's have to come after.
inline bool picksFseq(const uint8_t* b, size_t n) { return n >= 10 && fs1rKind(b, n) == 0x10 && b[4] == 0x10 && b[5] == 0 && b[6] >= 0x15 && b[6] <= 0x17; }

// Whole messages from one thread to one other without a lock, each behind its length.
class MidiRing {
public:
    explicit MidiRing(size_t bytes) : buf(bytes) {}   // a power of two
    bool push(const uint8_t* bytes, size_t size);   // false when it does not fit, and the message is dropped
    bool pop(std::vector<uint8_t>& out);
    bool empty() const { return head.load(std::memory_order_acquire) == tail.load(std::memory_order_acquire); }
private:
    std::vector<uint8_t> buf;
    std::atomic<size_t> head{0}, tail{0};   // read and written so far, never wrapped: the difference is what waits
};

class MidiLink {
public:
    ~MidiLink();

    // ---- the worker's side ------------------------------------------------------------------------

    std::vector<std::string> inputs();    // the system's ports now, by name; none where it has no MIDI
    std::vector<std::string> outputs();
    // Opens the two ports, "" for none, in place of what was open; a port open under that name already stays
    // as it is. The name of one that did not open, the other being open all the same; "" when none failed.
    std::string open(const std::string& out, const std::string& in);
    void close();                         // both ports, and the system's MIDI with them
    bool sends() const { return sending.load(std::memory_order_relaxed); }
    bool hears() const { return in != nullptr; }
    void setDevice(int number) { device.store(number & 15); }   // the FS1R's device number, 0..15: its sysex goes out under it

    // Queues a message for the FS1R. A parameter change or a bulk takes the place of one still waiting for
    // the same address, and a bulk that of the parameter changes it holds, so the queue never grows past one
    // message an address however fast they come.
    void send(std::vector<uint8_t> message);
    bool heard(std::vector<uint8_t>& message);   // the next message the FS1R sent: a whole sysex, or a short message

    // The search: every output is asked for a system parameter of its own, under each device number, with
    // every input open. An FS1R answers with the parameter it was asked for, which names the output it
    // listens on, on the input it talks to, under its device number.
    struct Search {
        std::string out, in;      // out empty: nothing answered. in empty: it answered where only the host listens
        int device = 0;
        size_t outputs = 0;       // how many were asked
    };
    void search();                        // closes the ports and starts looking, on a thread of its own; nothing while one runs
    bool searching() const { return busy.load(std::memory_order_relaxed); }
    bool searched(Search& result);        // true once, when a search has ended, with what it found

    // ---- the audio thread's side: never waits -----------------------------------------------------

    void play(const uint8_t* bytes, size_t size);   // sent at once, ahead of what send() queued
    // True for a search's own question or its answer coming in with the host's MIDI, so the engine neither
    // answers the one nor takes the other.
    bool probe(const uint8_t* bytes, size_t size);

    // ---- for the activity lamps: they grow with every message ---------------------------------------

    unsigned sent() const { return sentCount.load(std::memory_order_relaxed); }
    unsigned received() const { return heardCount.load(std::memory_order_relaxed); }

private:
    std::unique_ptr<MidiPorts> ports;
    std::unique_ptr<MidiPorts::Out> out;
    std::unique_ptr<MidiPorts::In> in;
    std::string outOpen, inOpen;          // the open ports' names, so asking for them again leaves them alone
    std::atomic<int> device{0};
    std::atomic<unsigned> sentCount{0}, heardCount{0};

    std::thread sender;
    std::atomic<bool> sending{false};
    MidiRing played{1 << 16};             // from the audio thread
    std::mutex lock;                      // the queue and the inbox
    std::condition_variable wake;         // the sender's: something was played or queued, or the port is closing
    std::deque<std::vector<uint8_t>> queue, inbox;
    std::vector<uint8_t> partial;         // the input thread's: a sysex still arriving

    std::thread finder;
    std::atomic<bool> busy{false}, leaving{false};   // leaving: the link is going, and a search gives up at its next step
    std::atomic<int> overheard{-1};       // a search's answer that came with the host's MIDI: output * 16 + device number
    Search result;                        // the finder's, read once it has ended

    MidiPorts* system();
    void shutOut();
    void shutIn();
    void run();
    void take(const uint8_t* bytes, size_t size);
    Search seek();
};

}  // namespace fsvr
