// SPDX-License-Identifier: MIT
#include "core/chiptune/a2m_unpack.h"

#include <cstring>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

// Распакованное: байты и копии назад. За началом - нули.
struct Out {
    uint8_t* p;
    uint32_t cap;
    uint32_t at = 0;
    bool full() const { return at >= cap; }
    void put(uint8_t b) {
        if (at < cap) p[at++] = b;
    }
    void copy(uint32_t distance, uint32_t n) {
        if (n > cap - at) n = cap - at;
        for (; n != 0 && distance > at; --n) {
            p[at++] = 0;
        }
        if (n == 0) return;
        if (distance == 1) {
            std::memset(p + at, p[at - 1], n);
            at += n;
            return;
        }
        // Копия поверх себя - повтор периода distance: куски удваиваются.
        while (n != 0) {
            const uint32_t k = n < distance ? n : distance;
            std::memcpy(p + at, p + at - distance, k);
            at       += k;
            n        -= k;
            distance += k;
        }
    }
};

// Sixpack: дерево Хаффмана, перестраиваемое с каждым символом. Слова входа -
// по 16 бит, биты от старшего.
class Sixpack {
public:
    Sixpack(const uint8_t* in, uint32_t bytes, uint32_t* work) : in_(in), end_(in + (bytes & ~1u)), node_(reinterpret_cast<Node*>(work)) {
        for (uint32_t i = 1; i <= kAll; ++i) {
            node_[i] = {static_cast<uint16_t>(i / 2u), 1, {static_cast<uint16_t>(2u * i), static_cast<uint16_t>(2u * i + 1u)}};
        }
    }
    void run(Out& out) {
        static constexpr uint32_t kRange = 253, kFirstCopy = 257, kMinCopy = 3;
        static constexpr uint16_t kNear[6] = {0, 16, 80, 336, 1360, 5456};
        while (!out.full()) {
            const uint32_t c = symbol();
            if (over_ || c == kStop) return;
            if (c < kStop) {
                out.put(static_cast<uint8_t>(c));
                continue;
            }
            const uint32_t range = (c - kFirstCopy) / kRange, size = (c - kFirstCopy) % kRange + kMinCopy;
            uint32_t distance = 0;
            for (uint32_t i = 0; i < 2u * range + 4u; ++i) {
                distance |= bit() << i;
            }
            out.copy(distance + kNear[range] + size, size);
        }
    }

private:
    static constexpr uint32_t kInner = 1774, kLeaves = kInner + 1, kAll = 2 * kInner + 1, kStop = 256, kHeavy = 2000;
    struct Node {
        uint16_t up, weight, kid[2];
    };
    static_assert((kAll + 1) * sizeof(Node) <= kA2mUnpackWords * sizeof(uint32_t), "the tree fits the work memory");

    uint32_t bit() {
        if (have_ == 0) {
            if (in_ >= end_) {
                over_ = true;
                return 0;
            }
            word_  = static_cast<uint32_t>(in_[0] | in_[1] << 8);
            in_   += 2;
            have_  = 16;
        }
        return word_ >> --have_ & 1u;
    }
    // Второй сын родителя узла.
    uint32_t twin(uint32_t n) const {
        const Node& up = node_[node_[n].up];
        return up.kid[up.kid[0] == n ? 1 : 0];
    }
    void weigh(uint32_t a, uint32_t b) {
        for (;;) {
            const uint32_t up = node_[a].up;
            node_[up].weight  = static_cast<uint16_t>(node_[a].weight + node_[b].weight);
            a                 = up;
            if (a == 1) break;
            b = twin(a);
        }
        if (node_[1].weight != kHeavy) return;
        for (uint32_t i = 1; i <= kAll; ++i) {
            node_[i].weight >>= 1;
        }
    }
    // Символ стал чаще: поднимается, пока тяжелее соседа своего родителя.
    void learn(uint32_t a) {
        ++node_[a].weight;
        if (node_[a].up == 1) return;
        weigh(a, twin(a));
        uint32_t up = node_[a].up;
        do {
            const uint32_t top = node_[up].up, b = twin(up);
            if (node_[a].weight > node_[b].weight) {
                node_[top].kid[node_[top].kid[0] == up ? 1 : 0] = static_cast<uint16_t>(a);
                const uint32_t mine                             = node_[up].kid[0] == a ? 0 : 1;
                const uint32_t rest                             = node_[up].kid[mine ^ 1u];
                node_[up].kid[mine]                             = static_cast<uint16_t>(b);
                node_[b].up                                     = static_cast<uint16_t>(up);
                node_[a].up                                     = static_cast<uint16_t>(top);
                weigh(b, rest);
                a = b;
            }
            a  = node_[a].up;
            up = node_[a].up;
        } while (up != 1);
    }
    uint32_t symbol() {
        uint32_t n = 1;
        while (n <= kInner && !over_) {
            n = node_[n].kid[bit()];
        }
        if (over_) return kStop;
        learn(n);
        return n - kLeaves;
    }

    const uint8_t* in_;
    const uint8_t* end_;
    Node* node_;
    uint32_t word_ = 0, have_ = 0;
    bool over_ = false;
};

// LZW с кодами 9-14 бит, биты от младшего. Строка словаря - место в
// распакованном: прошлая строка и байт за ней.
void lzw(const uint8_t* in, uint32_t bytes, Out& out, uint32_t* dictionary) {
    constexpr uint32_t kClear = 0x100, kEnd = 0x101, kFirst = 0x102, kMinWidth = 9, kMaxWidth = 14;
    uint32_t at = 0, width = kMinWidth, next = kFirst, last = 0, last_size = 0;
    auto code = [&]() {
        uint32_t v = 0;
        for (uint32_t i = 0; i < width; ++i, ++at) {
            if (at / 8u < bytes) v |= (in[at / 8u] >> (at % 8u) & 1u) << i;
        }
        return v;
    };
    while (at / 8u < bytes && !out.full()) {
        const uint32_t c = code();
        if (c == kEnd) return;
        if (c == kClear) {
            width     = kMinWidth;
            next      = kFirst;
            last      = out.at;
            last_size = 1;
            out.put(static_cast<uint8_t>(code()));
            continue;
        }
        if (c > next || last_size == 0) return;
        if (next < (1u << kMaxWidth)) dictionary[next] = last | (last_size + 1u) << 16;
        const uint32_t from = c >= kFirst ? dictionary[c] & 0xffffu : 0u;
        const uint32_t size = c >= kFirst ? dictionary[c] >> 16 : 1u;
        last                = out.at;
        last_size           = size;
        if (c >= kFirst) {
            out.copy(out.at - from, size);
        } else {
            out.put(static_cast<uint8_t>(c));
        }
        ++next;
        if (next >= (1u << width) && width < kMaxWidth) ++width;
    }
}

// LZSS: окно 4 КБ нулей, запись с места 4078.
void lzss(const uint8_t* in, uint32_t bytes, Out& out) {
    constexpr uint32_t kWindow = 4096, kStart = kWindow - 18;
    uint32_t flags = 0;
    for (uint32_t at = 0; at < bytes && !out.full(); flags >>= 1) {
        if ((flags & 0x100u) == 0) flags = 0xff00u | in[at++];
        if (at >= bytes) return;
        if ((flags & 1u) != 0) {
            out.put(in[at++]);
            continue;
        }
        if (at + 1u >= bytes) return;
        const uint32_t place = in[at] | (in[at + 1u] & 0xf0u) << 4;
        const uint32_t size  = (in[at + 1u] & 15u) + 3u;
        const uint32_t back  = (kStart + out.at - place) & (kWindow - 1u);
        out.copy(back != 0 ? back : kWindow, size);
        at += 2;
    }
}

// aPLib 0.26: биты - из байтов-тегов от старшего, байты - между ними.
class Aplib {
public:
    Aplib(const uint8_t* in, uint32_t bytes) : in_(in), end_(in + bytes) {}
    void run(Out& out) {
        out.put(byte());
        uint32_t last = 0;
        while (!over_ && !out.full()) {
            if (bit() == 0) {
                const uint8_t b = byte();
                if (!over_) out.put(b);
            } else if (bit() == 0) {
                uint32_t distance = gamma(), size = 0;
                if (distance == 2) {
                    distance = last;
                    size     = gamma();
                } else {
                    distance = (distance - 3u) << 8 | byte();
                    size     = gamma() + (distance >= 32000 ? 1u : 0u) + (distance >= 1280 ? 1u : 0u) + (distance < 128 ? 2u : 0u);
                }
                if (!repeat(out, distance, size)) return;
                last = distance;
            } else if (bit() == 0) {
                const uint8_t b = byte();
                if (b >> 1 == 0 || !repeat(out, b >> 1, 2u + (b & 1u))) return;
                last = b >> 1;
            } else {
                uint32_t distance = 0;
                for (uint32_t i = 0; i < 4; ++i) {
                    distance = distance << 1 | bit();
                }
                if (distance > out.at) return;
                out.put(distance != 0 ? out.p[out.at - distance] : uint8_t{0});
            }
        }
    }

private:
    bool repeat(Out& out, uint32_t distance, uint32_t size) const {
        if (over_ || distance == 0 || distance > out.at) return false;
        out.copy(distance, size);
        return true;
    }
    uint8_t byte() {
        if (in_ < end_) return *in_++;
        over_ = true;
        return 0;
    }
    uint32_t bit() {
        if (have_ == 0) {
            tag_  = byte();
            have_ = 8;
        }
        return tag_ >> --have_ & 1u;
    }
    uint32_t gamma() {
        uint32_t v = 1;
        do {
            v = v << 1 | bit();
        } while (bit() != 0 && !over_);
        return v;
    }
    const uint8_t* in_;
    const uint8_t* end_;
    uint32_t tag_ = 0, have_ = 0;
    bool over_ = false;
};

// LZH: блоки с тремя деревьями Хаффмана, как у LHA -lh5-, словарь 16 КБ.
class Lzh {
public:
    Lzh(const uint8_t* in, uint32_t bytes, uint32_t* work) : in_(in), end_(in + bytes), w_(*reinterpret_cast<Work*>(work)) {}
    void run(Out& out) {
        constexpr uint32_t kHeader = 5, kMinCopy = 2; // признак словаря и длина распакованного
        if (static_cast<uint32_t>(end_ - in_) < kHeader) return;
        const uint32_t size = util::le32(in_ + 1);
        if (size < out.cap) out.cap = size;
        in_ += kHeader;
        for (uint32_t left = 0; !out.full(); --left) {
            if (left == 0) {
                left = bits(16);
                if (left == 0 || !trees()) return;
            }
            const uint32_t c = symbol(w_.codes);
            if (over_ > kPad) return;
            if (c < 256) {
                out.put(static_cast<uint8_t>(c));
                continue;
            }
            uint32_t distance = symbol(w_.places);
            if (distance >= kPlaces) return;
            if (distance > 1) distance = (1u << (distance - 1u)) + bits(distance - 1u);
            out.copy(distance + 1u, c - 256u + kMinCopy);
        }
    }

private:
    static constexpr uint32_t kCodes = 511, kPlaces = 15, kLengths = 19, kMaxBits = 16, kPad = 4;
    // Канонические коды: сколько символов каждой длины и символы по порядку.
    template <uint32_t N>
    struct Tree {
        uint16_t count[kMaxBits + 1];
        uint16_t order[N];
        uint16_t only; // символ дерева без кодов
        bool empty;
        bool make(const uint8_t* length, uint32_t n) {
            std::memset(count, 0, sizeof(count));
            for (uint32_t i = 0; i < n; ++i) {
                if (length[i] > kMaxBits) return false;
                ++count[length[i]];
            }
            count[0]                  = 0;
            uint16_t at[kMaxBits + 2] = {};
            uint32_t room             = 1;
            for (uint32_t i = 1; i <= kMaxBits; ++i) {
                at[i + 1u] = static_cast<uint16_t>(at[i] + count[i]);
                room       = room * 2u;
                if (count[i] > room) return false;
                room -= count[i];
            }
            for (uint32_t i = 0; i < n; ++i) {
                if (length[i] != 0) order[at[length[i]]++] = static_cast<uint16_t>(i);
            }
            empty = false;
            return room == 0;
        }
        void single(uint32_t symbol) {
            empty = true;
            only  = static_cast<uint16_t>(symbol);
        }
    };
    struct Work {
        Tree<kCodes> codes;
        Tree<kPlaces> places;
        Tree<kLengths> lengths;
        uint8_t length[kCodes + 32];
    };
    static_assert(sizeof(Work) <= kA2mUnpackWords * sizeof(uint32_t), "the trees fit the work memory");

    uint32_t bit() {
        if (have_ == 0) {
            if (in_ < end_) {
                byte_ = *in_++;
            } else {
                byte_ = 0;
                ++over_;
            }
            have_ = 8;
        }
        return byte_ >> --have_ & 1u;
    }
    uint32_t bits(uint32_t n) {
        uint32_t v = 0;
        while (n-- != 0) {
            v = v << 1 | bit();
        }
        return v;
    }
    template <uint32_t N>
    uint32_t symbol(const Tree<N>& t) {
        if (t.empty) return t.only;
        uint32_t code = 0, first = 0, at = 0;
        for (uint32_t i = 1; i <= kMaxBits; ++i) {
            code |= bit();
            if (code - first < t.count[i]) return t.order[at + code - first];
            at     += t.count[i];
            first   = (first + t.count[i]) << 1;
            code  <<= 1;
        }
        return 0;
    }
    // Длины кодов деревьев длин и мест; после третьей длины первого - нули.
    template <uint32_t N>
    bool small(Tree<N>& t, uint32_t width, bool gap) {
        const uint32_t n = bits(width);
        if (n == 0) {
            t.single(bits(width));
            return true;
        }
        if (n > N) return false;
        std::memset(w_.length, 0, N);
        for (uint32_t i = 0; i < n && over_ <= kPad;) {
            uint32_t v = bits(3);
            while (v >= 7 && v <= kMaxBits && bit() != 0) {
                ++v;
            }
            w_.length[i++] = static_cast<uint8_t>(v);
            if (gap && i == 3) i += bits(2);
        }
        return t.make(w_.length, N);
    }
    bool trees() {
        if (!small(w_.lengths, 15, true)) return false;
        const uint32_t n = bits(16);
        if (n == 0) {
            w_.codes.single(bits(16));
        } else {
            if (n > kCodes) return false;
            std::memset(w_.length, 0, kCodes);
            for (uint32_t i = 0; i < n && over_ <= kPad;) {
                const uint32_t v = symbol(w_.lengths);
                if (v > 2) {
                    w_.length[i++] = static_cast<uint8_t>(v - 2u);
                } else {
                    i += v == 0 ? 1u : v == 1 ? bits(4) + 3u : bits(16) + 20u;
                }
            }
            if (!w_.codes.make(w_.length, kCodes)) return false;
        }
        return small(w_.places, 14, false);
    }

    const uint8_t* in_;
    const uint8_t* end_;
    Work& w_;
    uint32_t byte_ = 0, have_ = 0;
    uint32_t over_ = 0; // байт прочитано за концом
};

} // namespace

uint32_t a2m_unpack(uint32_t version, const uint8_t* in, uint32_t bytes, uint8_t* out, uint32_t cap, uint32_t* work) {
    Out o{out, cap};
    switch (version) {
        case 1:
        case 5:
            Sixpack(in, bytes, work).run(o);
            break;
        case 2:
        case 6:
            lzw(in, bytes, o, work);
            break;
        case 3:
        case 7:
            lzss(in, bytes, o);
            break;
        case 4:
        case 8:
            o.at = bytes < cap ? bytes : cap;
            std::memcpy(out, in, o.at);
            break;
        case 9:
        case 10:
        case 11:
            Aplib(in, bytes).run(o);
            break;
        default:
            Lzh(in, bytes, work).run(o);
            break;
    }
    return o.at;
}

} // namespace soundsinth::chiptune
