// SPDX-License-Identifier: MIT
#include "bench.h"

namespace esp32bridge {

using net::bridge::Channel;
using net::bridge::Port;

void Bench::reset() {
    source_left_ = source_at_ = in_ = out_ = 0;
}

void Bench::attach(net::bridge::Mux& mux) {
    Port echo;
    echo.self = this;
    echo.pull = [](void* self, uint8_t* out, uint32_t cap) {
        Bench& b   = *static_cast<Bench*>(self);
        uint32_t n = 0;
        while (n < cap && b.out_ != b.in_) {
            out[n++] = b.echo_[b.out_++ % kEcho];
        }
        return n;
    };
    echo.take = [](void* self, const uint8_t* p, uint32_t n) {
        Bench& b = *static_cast<Bench*>(self);
        for (uint32_t i = 0; i < n; ++i) {
            b.echo_[b.in_++ % kEcho] = p[i];
        }
    };
    echo.room = [](void* self) {
        const Bench& b = *static_cast<Bench*>(self);
        return kEcho - (b.in_ - b.out_);
    };
    mux.attach(Channel::Net0, echo);

    Port sink;
    sink.self = this;
    sink.pull = [](void*, uint8_t*, uint32_t) { return uint32_t{0}; };
    sink.take = [](void*, const uint8_t*, uint32_t) {};
    sink.room = [](void*) { return uint32_t{8192}; };
    mux.attach(Channel::Net1, sink);

    Port source = sink;
    source.pull = [](void* self, uint8_t* out, uint32_t cap) {
        Bench& b         = *static_cast<Bench*>(self);
        const uint32_t n = cap < b.source_left_ ? cap : b.source_left_;
        for (uint32_t i = 0; i < n; ++i) {
            out[i] = static_cast<uint8_t>((b.source_at_ + i) * 7u);
        }
        b.source_at_   += n;
        b.source_left_ -= n;
        return n;
    };
    mux.attach(Channel::Net2, source);
}

} // namespace esp32bridge
