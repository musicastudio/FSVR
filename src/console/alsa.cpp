// console/alsa.cpp - the console on Linux: ALSA sequencer MIDI in and out, ALSA audio out, no window.
//
//   fsvr_console -l                                   list MIDI ports
//   fsvr_console -selftest                            run the engine self check
//   fsvr_console [-D pcm] [-b frames] [-m client:port | -m /dev/ttyAMA0] [-o client:port] [-c ch]
//                [-v voice.syx] [-r eprom.bin | -factory] [-p voice] [-P perf] [-f fseq] [-g gain] [-speed 0..3]
//
// It shows up as the sequencer client "FSVR" with one port, in and out, so it is a MIDI device like any
// other on the machine. With no -m it wires itself to every sound card's MIDI ports, also those plugged in
// later: a USB keyboard or interface, or the board's own USB port in gadget mode. -m with a path reads and
// writes raw MIDI bytes there instead, a UART or a raw MIDI device node.
//
// Like the Windows console it owns no synthesis: MIDI bytes go to fsvr::Device and audio comes back.
#include <alsa/asoundlib.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "fsvr.h"
#include "io/factory.h"
#include "io/smf.h"

static const int      PERIODS          = 4;      // the audio buffer, in blocks
static const int      MAX_BLOCK        = 4096;
static const int      RT_PRIORITY      = 70;     // SCHED_FIFO, above the kernel's audio IRQ threads' default 50
static const size_t   CHUNK            = 256;    // bytes of a long sysex sent at a time
static const int64_t  WIRE_US_PER_BYTE = 320;    // 31250 baud, ten bits a byte: output is paced as a MIDI cable carries it
static const unsigned PORT_IN          = SND_SEQ_PORT_CAP_READ  | SND_SEQ_PORT_CAP_SUBS_READ;
static const unsigned PORT_OUT         = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE;

typedef std::vector<uint8_t> Msg;
static std::mutex       g_mtx;                   // guards the two queues; the audio thread only try-locks it
static std::vector<Msg> g_in, g_out;             // to the engine, and its replies
static snd_seq_t*       g_seq  = nullptr;
static int              g_port = -1;
static int              g_raw  = -1;             // -m /dev/...
static bool             g_auto = false;          // no -m: follow the sound cards
static volatile sig_atomic_t g_quit = 0;

static int64_t now_us() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000LL + t.tv_nsec / 1000; }

// ------------------------------------------------------------------------------------------ MIDI in
// A MIDI byte stream cut into the messages fsvr::Device takes: one channel message, one real-time byte or
// one whole sysex. Running status is followed; system common messages are dropped.
struct Splitter {
    Msg sysex, msg; bool inSysex = false; int need = 0;
    void feed(const uint8_t* b, size_t n) {
        for (size_t i = 0; i < n; i++) {
            uint8_t c = b[i];
            if (c >= 0xF8) { push(Msg{c}); continue; }
            if (c == 0xF0) { sysex.assign(1, c); inSysex = true; continue; }
            if (c == 0xF7) { if (inSysex) { sysex.push_back(c); push(sysex); } inSysex = false; continue; }
            if (c & 0x80) {
                inSysex = false; msg.assign(1, c);
                need = c >= 0xF0 ? 0 : (c & 0xE0) == 0xC0 ? 1 : 2;      // program change and channel pressure carry one byte
                continue;
            }
            if (inSysex) { sysex.push_back(c); continue; }
            if (!need) continue;
            msg.push_back(c);
            if ((int)msg.size() == need + 1) { push(msg); msg.resize(1); }
        }
    }
    static void push(const Msg& m) { std::lock_guard<std::mutex> lk(g_mtx); g_in.push_back(m); }
};

// Every port of a sound card's client is wired to ours, both ways. System, Midi Through and other programs
// have no card and are left to aconnect.
static void connect_cards() {
    snd_seq_client_info_t* c; snd_seq_client_info_alloca(&c);
    snd_seq_port_info_t*   p; snd_seq_port_info_alloca(&p);
    snd_seq_client_info_set_client(c, -1);
    while (snd_seq_query_next_client(g_seq, c) >= 0) {
        if (snd_seq_client_info_get_card(c) < 0) continue;
        int client = snd_seq_client_info_get_client(c);
        snd_seq_port_info_set_client(p, client);
        snd_seq_port_info_set_port(p, -1);
        while (snd_seq_query_next_port(g_seq, p) >= 0) {
            unsigned cap = snd_seq_port_info_get_capability(p); int port = snd_seq_port_info_get_port(p);
            if ((cap & PORT_IN) == PORT_IN && snd_seq_connect_from(g_seq, g_port, client, port) == 0)
                printf("MIDI in: %d:%d %s\n", client, port, snd_seq_port_info_get_name(p));
            if ((cap & PORT_OUT) == PORT_OUT) snd_seq_connect_to(g_seq, g_port, client, port);
        }
    }
    fflush(stdout);
}

static int list_midi() {
    snd_seq_client_info_t* c; snd_seq_client_info_alloca(&c);
    snd_seq_port_info_t*   p; snd_seq_port_info_alloca(&p);
    snd_seq_client_info_set_client(c, -1);
    while (snd_seq_query_next_client(g_seq, c) >= 0) {
        int client = snd_seq_client_info_get_client(c);
        if (client == SND_SEQ_CLIENT_SYSTEM || client == snd_seq_client_id(g_seq)) continue;
        snd_seq_port_info_set_client(p, client);
        snd_seq_port_info_set_port(p, -1);
        while (snd_seq_query_next_port(g_seq, p) >= 0) {
            unsigned cap = snd_seq_port_info_get_capability(p);
            printf("  %3d:%d  %s%s%s\n", client, snd_seq_port_info_get_port(p), snd_seq_port_info_get_name(p),
                   (cap & PORT_IN) == PORT_IN ? "  in" : "", (cap & PORT_OUT) == PORT_OUT ? "  out" : "");
        }
    }
    return 0;
}

static bool open_seq() {
    if (snd_seq_open(&g_seq, "default", SND_SEQ_OPEN_DUPLEX, SND_SEQ_NONBLOCK) < 0) { g_seq = nullptr; return false; }
    snd_seq_set_client_name(g_seq, "FSVR");
    g_port = snd_seq_create_simple_port(g_seq, "FSVR MIDI 1", PORT_IN | PORT_OUT,
                                        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_SYNTHESIZER | SND_SEQ_PORT_TYPE_APPLICATION);
    return g_port >= 0;
}

// A UART or a raw MIDI node. 38400 baud is what the Pi's midi-uart overlays turn into MIDI's 31250.
// A serial port that takes no settings has no UART behind it, as /dev/ttyS0 on a Pi without enable_uart=1.
static int open_raw(const char* path) {
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) fd = open(path, O_RDONLY | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) return fd;
    termios t;
    if (tcgetattr(fd, &t) == 0) {
        cfmakeraw(&t); cfsetspeed(&t, B38400); t.c_cflag |= CLOCAL | CREAD;
        if (tcsetattr(fd, TCSANOW, &t) == 0) return fd;
    } else if (errno == ENOTTY) return fd;         // a raw MIDI node or a pipe: nothing to set
    int why = errno; close(fd); errno = why;
    return -1;
}

// ------------------------------------------------------------------------------------------ the MIDI thread
// Reads the sequencer and the raw device into g_in, and sends what the audio thread left in g_out.
static void midi_thread() {
    Splitter fromSeq, fromRaw;
    snd_midi_event_t* dec = nullptr; snd_midi_event_t* enc = nullptr;
    snd_midi_event_new(CHUNK, &dec); snd_midi_event_new(CHUNK, &enc);
    snd_midi_event_no_status(dec, 1);
    std::vector<pollfd> fds(g_seq ? snd_seq_poll_descriptors_count(g_seq, POLLIN) : 0);
    if (g_seq) snd_seq_poll_descriptors(g_seq, fds.data(), fds.size(), POLLIN);
    if (g_raw >= 0) fds.push_back({g_raw, POLLIN, 0});
    Msg out; size_t at = 0; int64_t due = 0;      // the bytes still to send, and when the wire is free again
    uint8_t buf[CHUNK];
    while (!g_quit) {
        int64_t wait = at < out.size() ? std::max<int64_t>(1, (due - now_us()) / 1000) : 10;
        poll(fds.data(), fds.size(), (int)std::min<int64_t>(wait, 10));
        snd_seq_event_t* ev;
        while (g_seq && snd_seq_event_input(g_seq, &ev) >= 0 && ev) {
            if (ev->type == SND_SEQ_EVENT_PORT_START) { if (g_auto) connect_cards(); continue; }
            if (ev->type == SND_SEQ_EVENT_SYSEX) { fromSeq.feed((const uint8_t*)ev->data.ext.ptr, ev->data.ext.len); continue; }   // a piece of one, any length
            long n = snd_midi_event_decode(dec, buf, sizeof buf, ev);
            if (n > 0) fromSeq.feed(buf, n);
        }
        for (ssize_t n; g_raw >= 0 && (n = read(g_raw, buf, sizeof buf)) > 0;) fromRaw.feed(buf, n);
        if (g_raw >= 0 && (fds.back().revents & (POLLERR | POLLHUP | POLLNVAL))) {     // unplugged: poll would wait no more
            printf("MIDI in: the raw device is gone\n");
            close(g_raw); g_raw = -1; fds.pop_back();
        }

        if (at == out.size()) {
            out.clear(); at = 0;
            std::lock_guard<std::mutex> lk(g_mtx);
            for (auto& m : g_out) out.insert(out.end(), m.begin(), m.end());
            g_out.clear();
        }
        if (at == out.size() || now_us() < due) continue;
        size_t n = std::min(CHUNK, out.size() - at);
        if (g_raw >= 0 && write(g_raw, &out[at], n) < 0) {}
        for (size_t i = 0; g_seq && i < n;) {
            snd_seq_event_t e; snd_seq_ev_clear(&e);
            long used = snd_midi_event_encode(enc, &out[at + i], n - i, &e);
            if (used <= 0) break;
            i += used;
            if (e.type == SND_SEQ_EVENT_NONE) continue;
            snd_seq_ev_set_source(&e, g_port); snd_seq_ev_set_subs(&e); snd_seq_ev_set_direct(&e);
            snd_seq_event_output_direct(g_seq, &e);
        }
        at += n; due = now_us() + (int64_t)n * WIRE_US_PER_BYTE;
    }
}

// MIDI in to the engine and its replies out, from the audio thread: it never waits for the MIDI thread.
static void pump_midi(fsvr::Device& dev) {
    static std::vector<Msg> in;
    if (g_mtx.try_lock()) { in.swap(g_in); g_mtx.unlock(); }
    for (auto& m : in) dev.sendMidi(m.data(), m.size());
    in.clear();
    if (!g_mtx.try_lock()) return;
    for (Msg m; dev.nextMidiOut(m);) g_out.push_back(m);
    g_mtx.unlock();
}

// ------------------------------------------------------------------------------------------ audio
// 16-bit stereo at the device's own rate, as near 48 kHz as it has; fsvr::Device resamples the rest.
static snd_pcm_t* open_pcm(const char* name, unsigned& rate, snd_pcm_uframes_t& period) {
    snd_pcm_t* pcm; int e;
    if ((e = snd_pcm_open(&pcm, name, SND_PCM_STREAM_PLAYBACK, 0)) < 0) { printf("cannot open audio device %s: %s\n", name, snd_strerror(e)); return nullptr; }
    snd_pcm_hw_params_t* hw; snd_pcm_hw_params_alloca(&hw);
    snd_pcm_sw_params_t* sw; snd_pcm_sw_params_alloca(&sw);
    snd_pcm_uframes_t buffer = period * PERIODS;
    snd_pcm_hw_params_any(pcm, hw);
    snd_pcm_hw_params_set_rate_resample(pcm, hw, 0);
    if ((e = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0 ||
        (e = snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE)) < 0 ||
        (e = snd_pcm_hw_params_set_channels(pcm, hw, 2)) < 0 ||
        (e = snd_pcm_hw_params_set_rate_near(pcm, hw, &rate, nullptr)) < 0 ||
        (e = snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, nullptr)) < 0 ||
        (e = snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buffer)) < 0 ||
        (e = snd_pcm_hw_params(pcm, hw)) < 0) { printf("audio device %s takes no 16-bit stereo: %s (try plughw)\n", name, snd_strerror(e)); return nullptr; }
    snd_pcm_sw_params_current(pcm, sw);
    snd_pcm_sw_params_set_start_threshold(pcm, sw, buffer - period);
    snd_pcm_sw_params(pcm, sw);
    printf("audio: %s, %u Hz, %d frames a block (%.1f ms), %d buffered\n", name, rate, (int)period, period * 1000.0 / rate, (int)buffer);
    return pcm;
}

// ------------------------------------------------------------------------------------------ main
static void on_quit(int) { g_quit = 1; }

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);           // a line at a time into a service's log too
    fsvr::Device dev;
    int pick = -1, perfIdx = -1, fseqIdx = -1, channel = -1, block = 128;
    const char* syx = nullptr; const char* romPath = nullptr; const char* pcmName = "default";
    const char* midiIn = nullptr; const char* midiOut = nullptr;
    bool factory = false, list = false; fsvr_factory::Blobs blobs;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "-selftest") return fsvr::Device::selfTest();
        else if (a == "-l") list = true;
        else if (a == "-D" && i + 1 < argc) pcmName = argv[++i];
        else if (a == "-b" && i + 1 < argc) block = std::max(16, std::min(MAX_BLOCK, atoi(argv[++i])));
        else if (a == "-m" && i + 1 < argc) midiIn = argv[++i];
        else if (a == "-o" && i + 1 < argc) midiOut = argv[++i];
        else if (a == "-c" && i + 1 < argc) { channel = atoi(argv[++i]) - 1; dev.forceChannel(channel); }
        else if (a == "-v" && i + 1 < argc) syx = argv[++i];
        else if (a == "-p" && i + 1 < argc) pick = atoi(argv[++i]);
        else if (a == "-P" && i + 1 < argc) perfIdx = atoi(argv[++i]);
        else if (a == "-f" && i + 1 < argc) fseqIdx = atoi(argv[++i]);
        else if (a == "-r" && i + 1 < argc) romPath = argv[++i];
        else if (a == "-g" && i + 1 < argc) dev.setGain(atof(argv[++i]));
        else if (a == "-speed" && i + 1 < argc) dev.setSpeed(atoi(argv[++i]));   // Quality / Speed, 0 Full to 3 Fastest
        else if (a == "-flt16") dev.setFilterPoly32(false);
        else if (a == "-poly" && i + 1 < argc) dev.setPolyphony(atoi(argv[++i]));
        else if (a == "-factory") factory = true;
        else { printf("usage: fsvr_console [-l] [-selftest] [-D pcm] [-b block frames] [-m client:port | -m /dev/...] [-o client:port]\n"
                      "                [-c channel] [-v file.syx [-p index]] [-r eprom.bin | -factory] [-p voice] [-P performance]\n"
                      "                [-f fseq] [-g gain] [-speed 0..3] [-flt16] [-poly voices]\n"
                      "       aplay -L lists the audio devices -D takes; -m with a path reads raw MIDI from a UART or device node\n"); return 1; }
    }
    bool seq = open_seq();
    if (list) { if (!seq) { printf("no ALSA sequencer (modprobe snd-seq)\n"); return 1; } printf("MIDI ports:\n"); return list_midi(); }

    if (romPath && !dev.loadRom(romPath)) { printf("cannot read 2 MB EPROM image %s\n", romPath); return 1; }
    if (factory && !blobs.load(argv[0])) { printf("cannot find plugin/generated: run from the repository, or set FSVR_ROOT\n"); return 1; }
    if (perfIdx >= 0 && !(factory ? fsvr_factory::performance(dev, blobs, perfIdx) : dev.loadRomPerformance(perfIdx))) { printf("-P needs -r or -factory\n"); return 1; }
    if (syx) {
        std::vector<uint8_t> d;
        if (!fsvr_factory::Blobs::read(syx, d)) { printf("cannot open %s\n", syx); return 1; }
        if (!dev.loadSyx(d.data(), d.size(), std::max(0, pick), 0)) { printf("no FS1R voice/performance/Fseq or DX7 voice dump #%d found in %s\n", std::max(0, pick), syx); return 1; }
    } else if (pick >= 0 && factory) fsvr_factory::voice(dev, blobs, 0, pick);
    else if (pick >= 0 && dev.romLoaded()) dev.loadRomVoice(0, pick);
    if (fseqIdx >= 0 && !(factory ? fsvr_factory::fseq(dev, blobs, fseqIdx) : dev.loadRomFseq(fseqIdx))) { printf("-f needs -r or -factory\n"); return 1; }
    printf("performance \"%s\"", dev.performanceName());
    for (int p = 0; p < 4; p++) if (dev.partActive(p)) printf("  part%d \"%s\" alg %d", p + 1, dev.voiceName(p), dev.algorithm(p) + 1);
    if (dev.fseqFrames()) printf("  fseq \"%s\" (%d frames)", dev.fseqName(), dev.fseqFrames());
    printf("\n");

    unsigned rate = (unsigned)fsvr::ENGINE_RATE; snd_pcm_uframes_t period = block;
    snd_pcm_t* pcm = open_pcm(pcmName, rate, period);
    if (!pcm) return 1;
    block = (int)std::min<snd_pcm_uframes_t>(period, MAX_BLOCK);
    dev.setSampleRate(rate);

    if (!seq) printf("no ALSA sequencer (modprobe snd-seq)\n");
    if (midiIn && midiIn[0] == '/') {
        if ((g_raw = open_raw(midiIn)) < 0) { printf("cannot open %s: %s\n", midiIn, strerror(errno)); return 1; }
        printf("MIDI in: %s, raw\n", midiIn);
    } else if (seq && midiIn) {
        snd_seq_addr_t a;
        if (snd_seq_parse_address(g_seq, &a, midiIn) < 0 || snd_seq_connect_from(g_seq, g_port, a.client, a.port) < 0) { printf("cannot connect MIDI input %s\n", midiIn); return 1; }
        printf("MIDI in: %s\n", midiIn);
    } else if (seq) {
        g_auto = true;
        snd_seq_connect_from(g_seq, g_port, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);   // ports that come later
        connect_cards();
    }
    if (seq && midiOut) {
        snd_seq_addr_t a;
        if (snd_seq_parse_address(g_seq, &a, midiOut) < 0 || snd_seq_connect_to(g_seq, g_port, a.client, a.port) < 0) { printf("cannot connect MIDI output %s\n", midiOut); return 1; }
        printf("MIDI out: %s (dump and parameter replies)\n", midiOut);
        dev.setEchoParameters(true);
    }
    if (seq) printf("MIDI port %d:%d \"FSVR MIDI 1\", %s\n", snd_seq_client_id(g_seq), g_port,
                    channel < 0 ? "parts on their receive channels (part 1 = performance channel 1)" : ("all parts on channel " + std::to_string(channel + 1)).c_str());

    signal(SIGINT, on_quit); signal(SIGTERM, on_quit);
    std::thread midi(midi_thread);                 // before the priority is raised: a thread inherits it
    mlockall(MCL_CURRENT | MCL_FUTURE);
    sched_param sp{}; sp.sched_priority = RT_PRIORITY;
    bool rt = sched_setscheduler(0, SCHED_FIFO, &sp) == 0;
    printf("running on the %s kernels%s, Ctrl-C to quit\n", fsvr::Device::simd(), rt ? " at real-time priority" : ", no real-time priority (see ulimit -r)");
    fflush(stdout);

    static float fl[MAX_BLOCK], fr[MAX_BLOCK]; static int16_t pcmBuf[MAX_BLOCK * 2];
    int64_t busy = 0, worst = 0; long blocks = 0, xruns = 0;
    while (!g_quit) {
        pump_midi(dev);
        int64_t t0 = now_us();
        dev.process(fl, fr, block);
        int64_t dt = now_us() - t0;
        busy += dt; worst = std::max(worst, dt); blocks++;
        for (int i = 0; i < block; i++) {
            pcmBuf[2 * i] = fsvr_smf::to_s16(fl[i]);
            pcmBuf[2 * i + 1] = fsvr_smf::to_s16(fr[i]);
        }
        for (int done = 0; done < block && !g_quit;) {
            snd_pcm_sframes_t n = snd_pcm_writei(pcm, pcmBuf + 2 * done, block - done);
            if (n >= 0) { done += (int)n; continue; }
            xruns++;
            if (snd_pcm_recover(pcm, (int)n, 1) < 0) { printf("audio device stopped: %s\n", snd_strerror((int)n)); g_quit = 1; }
        }
    }
    midi.join();
    snd_pcm_close(pcm);
    double played = (double)blocks * block / rate, blockMs = block * 1000.0 / rate;
    printf("\n%.1f s played: the engine took %.1f %% of real time, %.2f ms at worst for a %.2f ms block, %ld underruns\n",
           played, played > 0 ? busy / 1e4 / played : 0.0, worst / 1e3, blockMs, xruns);
    return 0;
}
