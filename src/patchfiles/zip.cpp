// patchfiles/zip.cpp - zip archives read (stored and deflated entries) and written (stored). Ours.
#include "zip.h"
#include <cstring>

namespace fsvr::zip {

namespace {

constexpr uint32_t kLocal   = 0x04034b50;   // a file's own header, before its bytes
constexpr uint32_t kCentral = 0x02014b50;   // its entry in the directory at the end
constexpr uint32_t kEnd     = 0x06054b50;   // the end record, which says where the directory is
constexpr size_t   kLocalSize = 30, kCentralSize = 46, kEndSize = 22;
constexpr int      kStored = 0, kDeflated = 8;
constexpr uint16_t kUtf8Names = 0x0800, kEncrypted = 0x0001;
constexpr uint16_t kVersion = 20;
constexpr uint16_t kNoDate = 0x0021;        // 1 January 1980, the format's zero
constexpr size_t   kMost = 64u << 20;       // what one archive may unpack to: a patch file is a few kilobytes

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

void put16(std::vector<uint8_t>& o, uint32_t v) { o.push_back((uint8_t)v); o.push_back((uint8_t)(v >> 8)); }
void put32(std::vector<uint8_t>& o, uint32_t v) { put16(o, v & 0xFFFF); put16(o, v >> 16); }

uint32_t crc32(const std::vector<uint8_t>& d) {
    struct Table {
        uint32_t t[256];
        Table() {
            for (uint32_t i = 0; i < 256; ++i) {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                t[i] = c;
            }
        }
    };
    static const Table table;
    uint32_t c = 0xFFFFFFFFu;
    for (uint8_t b : d) c = table.t[(c ^ b) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// ---- inflate (RFC 1951) ---------------------------------------------------------------------------------

struct Bits {
    const uint8_t* p;
    size_t n, at = 0;
    uint32_t held = 0;
    int count = 0;
    bool ended = false;   // it asked for bits past the end

    int get(int need) {
        uint32_t v = held;
        while (count < need) {
            if (at >= n) { ended = true; return 0; }
            v |= (uint32_t)p[at++] << count;
            count += 8;
        }
        held = v >> need;
        count -= need;
        return (int)(v & ((1u << need) - 1));
    }
};

constexpr int kMaxBits = 15, kLengthCodes = 286, kDistanceCodes = 30, kFixedCodes = 288, kOrderCodes = 19;

// A canonical Huffman code: how many codes there are of each length, and the symbols in code order.
struct Huffman {
    short count[kMaxBits + 1];
    short symbol[kFixedCodes];
};

// Negative when the lengths say more codes than fit, 0 for a complete code, positive for an incomplete one.
int build(Huffman& h, const short* length, int n) {
    std::memset(h.count, 0, sizeof h.count);
    for (int s = 0; s < n; ++s) h.count[length[s]]++;
    if (h.count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len <= kMaxBits; ++len) {
        left = (left << 1) - h.count[len];
        if (left < 0) return left;
    }
    short at[kMaxBits + 1];
    at[1] = 0;
    for (int len = 1; len < kMaxBits; ++len) at[len + 1] = (short)(at[len] + h.count[len]);
    for (int s = 0; s < n; ++s)
        if (length[s]) h.symbol[at[length[s]]++] = (short)s;
    return left;
}

int decode(Bits& in, const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= kMaxBits; ++len) {
        code |= in.get(1);
        if (in.ended) return -1;
        const int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

bool codes(Bits& in, std::vector<uint8_t>& out, const Huffman& lengths, const Huffman& distances, size_t limit) {
    static const short lengthBase[29]    = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lengthExtra[29]   = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short distanceBase[30]  = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const short distanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    constexpr int kEndOfBlock = 256;
    for (;;) {
        int s = decode(in, lengths);
        if (s < 0) return false;
        if (s == kEndOfBlock) return true;
        if (s < kEndOfBlock) {
            out.push_back((uint8_t)s);
        } else {
            s -= kEndOfBlock + 1;
            if (s >= 29) return false;
            int run = lengthBase[s] + in.get(lengthExtra[s]);
            s = decode(in, distances);
            if (s < 0 || s >= kDistanceCodes) return false;
            const size_t back = (size_t)distanceBase[s] + (size_t)in.get(distanceExtra[s]);
            if (in.ended || back > out.size()) return false;
            for (; run > 0; --run) {
                const uint8_t b = out[out.size() - back];
                out.push_back(b);
            }
        }
        if (out.size() > limit) return false;
    }
}

bool inflate(const uint8_t* p, size_t n, std::vector<uint8_t>& out, size_t limit) {
    Bits in{p, n};
    for (;;) {
        const int last = in.get(1), type = in.get(2);
        if (in.ended) return false;
        if (type == 0) {   // stored: a length, its complement, the bytes
            in.held = 0;
            in.count = 0;
            if (n - in.at < 4) return false;
            const size_t len = le16(p + in.at);
            if ((len ^ 0xFFFF) != le16(p + in.at + 2)) return false;
            in.at += 4;
            if (n - in.at < len) return false;
            out.insert(out.end(), p + in.at, p + in.at + len);
            in.at += len;
        } else if (type == 1) {   // the fixed codes
            short length[kFixedCodes];
            int s = 0;
            for (; s < 144; ++s) length[s] = 8;
            for (; s < 256; ++s) length[s] = 9;
            for (; s < 280; ++s) length[s] = 7;
            for (; s < kFixedCodes; ++s) length[s] = 8;
            Huffman lengths, distances;
            build(lengths, length, kFixedCodes);
            for (s = 0; s < kDistanceCodes; ++s) length[s] = 5;
            build(distances, length, kDistanceCodes);
            if (!codes(in, out, lengths, distances, limit)) return false;
        } else if (type == 2) {   // codes of the block's own, their lengths coded in turn
            static const short order[kOrderCodes] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nlen = in.get(5) + 257, ndist = in.get(5) + 1, ncode = in.get(4) + 4;
            if (in.ended || nlen > kLengthCodes || ndist > kDistanceCodes) return false;
            short length[kLengthCodes + kDistanceCodes] = {};
            for (int i = 0; i < ncode; ++i) length[order[i]] = (short)in.get(3);
            Huffman lengths, distances;
            if (build(lengths, length, kOrderCodes) != 0) return false;
            for (int i = 0; i < nlen + ndist;) {
                const int s = decode(in, lengths);
                if (s < 0) return false;
                if (s < 16) { length[i++] = (short)s; continue; }
                short len = 0;
                int repeat;
                if (s == 16) {
                    if (i == 0) return false;
                    len = length[i - 1];
                    repeat = 3 + in.get(2);
                } else {
                    repeat = s == 17 ? 3 + in.get(3) : 11 + in.get(7);
                }
                if (in.ended || i + repeat > nlen + ndist) return false;
                while (repeat--) length[i++] = len;
            }
            if (!length[256]) return false;   // no end of block
            int left = build(lengths, length, nlen);
            if (left < 0 || (left > 0 && nlen - lengths.count[0] != 1)) return false;   // incomplete only with one code
            left = build(distances, length + nlen, ndist);
            if (left < 0 || (left > 0 && ndist - distances.count[0] != 1)) return false;
            if (!codes(in, out, lengths, distances, limit)) return false;
        } else {
            return false;
        }
        if (out.size() > limit) return false;
        if (last) return true;
    }
}

} // namespace

bool is(const std::vector<uint8_t>& file) {
    return file.size() >= kEndSize && (le32(file.data()) == kLocal || le32(file.data()) == kEnd);   // the end record alone: an empty archive
}

bool read(const std::vector<uint8_t>& file, std::vector<Entry>& out) {
    out.clear();
    if (!is(file)) return false;
    const uint8_t* p = file.data();
    const size_t n = file.size();
    // The end record is the last thing in the file but for its comment, 64 KiB at most.
    size_t end = n - kEndSize;
    for (size_t back = 0; le32(p + end) != kEnd; ++back, --end)
        if (back == 0xFFFF || end == 0) return false;
    const size_t count = le16(p + end + 10), dirSize = le32(p + end + 12);
    size_t at = le32(p + end + 16);
    if (at > n || dirSize > n - at) return false;
    size_t total = 0;
    for (size_t k = 0; k < count; ++k) {
        if (n - at < kCentralSize || le32(p + at) != kCentral) return false;
        const uint16_t flags = le16(p + at + 8), method = le16(p + at + 10);
        const uint32_t crc = le32(p + at + 16);
        const size_t packed = le32(p + at + 20), size = le32(p + at + 24);
        const size_t nameLen = le16(p + at + 28), extraLen = le16(p + at + 30), commentLen = le16(p + at + 32);
        const size_t local = le32(p + at + 42);
        if (n - at - kCentralSize < nameLen + extraLen + commentLen) return false;
        Entry e;
        e.name.assign((const char*)p + at + kCentralSize, nameLen);
        at += kCentralSize + nameLen + extraLen + commentLen;
        if (flags & kEncrypted) return false;
        if (!e.name.empty() && e.name.back() == '/') continue;   // a folder
        if (local > n || n - local < kLocalSize || le32(p + local) != kLocal) return false;
        const size_t data = local + kLocalSize + le16(p + local + 26) + le16(p + local + 28);
        if (data > n || packed > n - data) return false;
        if (size > kMost || (total += size) > kMost) return false;
        if (method == kStored) {
            if (packed != size) return false;
            e.data.assign(p + data, p + data + size);
        } else if (method == kDeflated) {
            if (!inflate(p + data, packed, e.data, size) || e.data.size() != size) return false;
        } else {
            return false;
        }
        if (crc32(e.data) != crc) return false;
        out.push_back(std::move(e));
    }
    return true;
}

std::vector<uint8_t> write(const std::vector<Entry>& entries) {
    std::vector<uint8_t> out, dir;
    for (const Entry& e : entries) {
        const uint32_t at = (uint32_t)out.size(), crc = crc32(e.data), size = (uint32_t)e.data.size();
        auto fields = [&](std::vector<uint8_t>& o) {   // what a file's header and its directory entry share
            put16(o, kVersion);
            put16(o, kUtf8Names);
            put16(o, kStored);
            put16(o, 0);   // time
            put16(o, kNoDate);
            put32(o, crc);
            put32(o, size);
            put32(o, size);
            put16(o, (uint32_t)e.name.size());
            put16(o, 0);   // extra field
        };
        put32(out, kLocal);
        fields(out);
        out.insert(out.end(), e.name.begin(), e.name.end());
        out.insert(out.end(), e.data.begin(), e.data.end());
        put32(dir, kCentral);
        put16(dir, kVersion);   // made by
        fields(dir);
        put16(dir, 0);   // comment
        put16(dir, 0);   // disk
        put16(dir, 0);   // internal attributes
        put32(dir, 0);   // external attributes
        put32(dir, at);
        dir.insert(dir.end(), e.name.begin(), e.name.end());
    }
    const uint32_t dirAt = (uint32_t)out.size();
    out.insert(out.end(), dir.begin(), dir.end());
    put32(out, kEnd);
    put16(out, 0);   // this disk
    put16(out, 0);   // the directory's disk
    put16(out, (uint32_t)entries.size());
    put16(out, (uint32_t)entries.size());
    put32(out, (uint32_t)dir.size());
    put32(out, dirAt);
    put16(out, 0);   // comment
    return out;
}

} // namespace fsvr::zip
