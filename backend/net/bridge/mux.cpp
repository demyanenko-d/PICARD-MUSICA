// SPDX-License-Identifier: MIT
#include "net/bridge/mux.h"

#include <new>

#include "util/le_bytes.h"

namespace net::bridge {

namespace {

constexpr uint32_t kHelloEveryUs = 200000;
constexpr uint32_t kHelloBytes = 10, kCreditBytes = 6, kTokenBytes = 5;
constexpr uint32_t kNet = static_cast<uint32_t>(Channel::Net0), kNets = kChannels - kNet;

} // namespace

void Mux::start(uint32_t nonce, const Events& events) {
    new (this) Mux();
    events_ = events;
    nonce_  = nonce;
}

// Сеанс кончился: счётчики потоков с нуля.
void Mux::drop() {
    for (uint32_t c = 0; c < kChannels; ++c) {
        sent_[c] = may_send_[c] = taken_[c] = promised_[c] = 0;
    }
    if (!up_) return;
    up_ = false;
    ++restarts_;
    if (events_.session != nullptr) events_.session(events_.self, false);
}

// Кадр потерян: новое число - другая сторона тоже начнёт сеанс заново.
void Mux::restart() {
    drop();
    if (++nonce_ == 0) nonce_ = 1;
    answer_ = true;
}

void Mux::receive(const uint8_t* p, uint32_t n) {
    while (n != 0) {
        const uint32_t bad = reader_.damaged();
        uint32_t used      = 0;
        Frame f;
        const bool whole  = reader_.feed(p, n, used, f);
        p                += used;
        n                -= used;
        if (up_ && reader_.damaged() != bad) restart();
        if (!whole) continue;
        const bool lost = f.number != rx_number_;
        rx_number_      = static_cast<uint8_t>(f.number + 1u);
        if (f.channel == 0 && f.bytes == kHelloBytes && f.data[0] == static_cast<uint8_t>(Say::Hello)) {
            hello(f.data);
            continue;
        }
        if (up_ && lost) restart();
        if (!up_ || f.channel >= kChannels) continue;
        if (f.channel == 0) {
            link(f.data, f.bytes);
            continue;
        }
        taken_[f.channel] += f.bytes;
        const Port& port   = ports_[f.channel];
        if (port.take != nullptr) port.take(port.self, f.data, f.bytes);
    }
}

// HELLO: протокол, своё число, число другой стороны. Сеанс есть, когда
// каждая сторона увидела своё число в ответе.
void Mux::hello(const uint8_t* p) {
    const uint32_t from = util::le32(p + 2), to = util::le32(p + 6);
    foreign_ = p[1] != kProtocol ? p[1] : uint8_t{0};
    if (foreign_ != 0 || from != peer_ || to != nonce_) drop();
    peer_   = from;
    answer_ = !up_;
    if (foreign_ != 0 || to != nonce_ || up_) return;
    up_ = true;
    if (events_.session != nullptr) events_.session(events_.self, true);
}

void Mux::link(const uint8_t* p, uint32_t n) {
    const auto say = n != 0 ? static_cast<Say>(p[0]) : Say::Hello;
    if (say == Say::Credit && n == kCreditBytes && p[1] < kChannels) {
        may_send_[p[1]] = util::le32(p + 2);
    } else if (say == Say::Ping && n == kTokenBytes) {
        pong_token_ = util::le32(p + 1);
        pong_       = true;
    } else if (say == Say::Pong && n == kTokenBytes && events_.pong != nullptr) {
        events_.pong(events_.self, util::le32(p + 1));
    }
}

// Новый предел потока - когда он вырос на кадр: по байту за раз программа,
// читающая медленно, забила бы порт пределами и кадрами в один байт.
bool Mux::credit(uint8_t* out) {
    constexpr uint32_t kFirst = static_cast<uint32_t>(Channel::At), kStreams = kChannels - kFirst;
    for (uint32_t i = 0; i < kStreams; ++i) {
        const uint32_t c = kFirst + (next_credit_ + i) % kStreams;
        if (ports_[c].room == nullptr) continue;
        const uint32_t limit = taken_[c] + ports_[c].room(ports_[c].self);
        if (static_cast<int32_t>(limit - promised_[c]) < static_cast<int32_t>(kFrameData)) continue;
        promised_[c] = limit;
        next_credit_ = static_cast<uint8_t>((c - kFirst + 1u) % kStreams);
        out[0]       = static_cast<uint8_t>(Say::Credit);
        out[1]       = static_cast<uint8_t>(c);
        util::put_le32(out + 2, limit);
        return true;
    }
    return false;
}

uint32_t Mux::link_message(uint8_t* out, uint32_t now_us) {
    if (answer_ || (!up_ && (!waited_ || now_us - hello_at_ >= kHelloEveryUs))) {
        answer_   = false;
        waited_   = true;
        hello_at_ = now_us;
        out[0]    = static_cast<uint8_t>(Say::Hello);
        out[1]    = kProtocol;
        util::put_le32(out + 2, nonce_);
        util::put_le32(out + 6, peer_);
        return kHelloBytes;
    }
    if (!up_) return 0;
    if (pong_ || ping_) {
        out[0] = static_cast<uint8_t>(pong_ ? Say::Pong : Say::Ping);
        util::put_le32(out + 1, pong_ ? pong_token_ : ping_token_);
        (pong_ ? pong_ : ping_) = false;
        return kTokenBytes;
    }
    return credit(out) ? kCreditBytes : 0u;
}

uint32_t Mux::frame(uint32_t channel, uint32_t n, uint8_t* out) {
    raw_[0] = static_cast<uint8_t>(channel);
    raw_[1] = tx_number_++;
    return encode_frame(raw_, n, out);
}

uint32_t Mux::send(uint8_t* out, uint32_t now_us) {
    uint8_t* const data = raw_ + 2;
    if (const uint32_t n = link_message(data, now_us); n != 0) return frame(0, n, out);
    if (!up_) return 0;
    for (uint32_t i = 1; i < kChannels; ++i) {
        const uint32_t c = i < kNet ? i : kNet + (next_net_ + i - kNet) % kNets;
        const Port& port = ports_[c];
        if (port.pull == nullptr) continue;
        uint32_t cap = kFrameData;
        if (stream(c)) {
            const uint32_t may = may_send_[c] - sent_[c];
            if (may < cap) cap = may;
            if (cap == 0) continue;
        }
        const uint32_t n = port.pull(port.self, data, cap);
        if (n == 0) continue;
        sent_[c] += n;
        if (c >= kNet) next_net_ = static_cast<uint8_t>((c - kNet + 1u) % kNets);
        return frame(c, n, out);
    }
    return 0;
}

} // namespace net::bridge
