// SPDX-License-Identifier: MIT
#include "testing.h"

#include <cstdio>
#include <vector>

#include "host_protocol_link.h"
#include "machine/events.h"
#include "machine/protocol/bus_byte_source.h"
#include "machine/protocol/host_protocol.h"

using namespace soundsinth;
using machine::protocol::HostProtocol;

namespace {

// Настоящий machine::protocol::BusByteSource поверх HostProtocol и стороны хоста
// (pc::tests::Link): крайние размеры файла и неровные шаги чтения, как у
// BinaryReader на полях переменного размера.
struct Host {
    pc::tests::Link link;
    const uint8_t* data                             = nullptr;
    uint32_t size                                   = 0;
    uint32_t windows                                = 0;
    uint8_t scratch[HostProtocol::kDataBufferBytes] = {};

    static void read_window(void* user, uint32_t offset, uint16_t len, uint8_t* dst) {
        auto* self = static_cast<Host*>(user);
        ++self->windows;
        for (uint16_t i = 0; i < len; ++i)
            dst[i] = offset + i < self->size ? self->data[offset + i] : 0;
    }

    static void pump(void* user) {
        auto* self = static_cast<Host*>(user);
        self->link.p->poll();
        pc::tests::host_step(self->link, self, &read_window, self->scratch);
    }
};

struct Rig {
    HostProtocol protocol;
    Host host;
    machine::protocol::BusByteSource bus;

    Rig(const std::vector<uint8_t>& file) : bus(protocol, static_cast<uint32_t>(file.size()), &Host::pump, &host) {
        host.link.attach(protocol);
        host.data        = file.data();
        host.size        = static_cast<uint32_t>(file.size());
        const uint32_t n = host.size;
        host.link.command(HostProtocol::kHcStart, static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n >> 16),
                          static_cast<uint8_t>(n >> 24), /*sector=512*/ 2, 0);
    }
};

std::vector<uint8_t> make_file(uint32_t size) {
    std::vector<uint8_t> f(size);
    for (uint32_t i = 0; i < size; ++i)
        f[i] = static_cast<uint8_t>(i * 37 + 11);
    return f;
}

// Шаги 1..777 по кругу и одно чтение на весь файл: байты те же, окон не
// больше размер / 4096 + 1, медленное - только хвост, все с начала сектора.
void check_size(uint32_t size) {
    const std::vector<uint8_t> file = make_file(size);
    {
        Rig r(file);
        io::ByteSource bs = r.bus.as_byte_source();
        std::vector<uint8_t> got(size);
        uint32_t pos = 0, step = 1, short_reads = 0;
        while (pos < size) {
            const uint32_t n = step < size - pos ? step : size - pos;
            if (bs.read(bs.self, got.data() + pos, n) != n) ++short_reads;
            pos  += n;
            step  = (step % 777) + 1;
        }
        CHECK_EQ(short_reads, 0u);
        CHECK(got == file);
        CHECK(r.host.windows <= size / HostProtocol::kDataBufferBytes + 1);
        CHECK(r.host.link.slow <= 1u);
        CHECK_EQ(r.host.link.unaligned, 0u);
    }
    {
        Rig r(file);
        io::ByteSource bs = r.bus.as_byte_source();
        std::vector<uint8_t> got(size);
        CHECK_EQ(bs.read(bs.self, got.data(), size), size);
        CHECK(got == file);
    }
}

void test_sizes_and_uneven_steps() {
    std::printf("test_bus_byte_source_sizes_and_uneven_steps\n");
    for (const uint32_t size : {1u, 511u, 512u, 4095u, 4096u, 4097u, 1084u + 1024u + 777u})
        check_size(size);
}

// Перемотка внутри окна - без нового запроса; на конец файла - чтение 0;
// за конец - отказ.
void test_seek_edges() {
    std::printf("test_bus_byte_source_seek_edges\n");
    const std::vector<uint8_t> file = make_file(6000);
    Rig r(file);
    io::ByteSource bs = r.bus.as_byte_source();
    uint8_t buf[16];
    CHECK_EQ(bs.read(bs.self, buf, 16), 16u);
    const uint32_t windows = r.host.windows;
    CHECK(bs.seek(bs.self, 15));
    CHECK_EQ(bs.read(bs.self, buf, 1), 1u);
    CHECK_EQ(buf[0], file[15]);
    CHECK_EQ(r.host.windows, windows);
    CHECK(bs.seek(bs.self, 6000));
    CHECK_EQ(bs.read(bs.self, buf, 1), 0u);
    CHECK(!bs.seek(bs.self, 6001));
}

} // namespace

// Хост молчит, машину сбросили: ожидание окна обрывается, чтение
// короткое. Без этого цикл Core1 стоял бы до кадра RESET хоста, а программы
// хоста после сброса нет.
struct Silent {
    machine::protocol::BusByteSource* bus = nullptr;
    uint32_t calls                        = 0;
    static void pump(void* user) {
        auto* self = static_cast<Silent*>(user);
        if (++self->calls == 100) machine::note_host_gone();
        if (self->calls == 100000) self->bus->on_reset(); // страховка теста
    }
};

void test_machine_reset_ends_the_wait() {
    std::printf("test_bus_byte_source_machine_reset\n");
    HostProtocol protocol;
    Silent silent;
    machine::protocol::BusByteSource bus(protocol, 6000, &Silent::pump, &silent);
    silent.bus        = &bus;
    io::ByteSource bs = bus.as_byte_source();
    uint8_t buf[16];
    const uint32_t got = bs.read(bs.self, buf, 16);
    std::printf("  silent host, machine reset: read %u bytes after %u waits, aborted %d\n", got, silent.calls, bus.aborted() ? 1 : 0);
    CHECK_EQ(got, 0u);
    CHECK(silent.calls < 200u);
    CHECK(bus.aborted());
}

// Машину сбросили после START, но до первого окна: окна не будет.
void test_reset_before_the_first_window() {
    HostProtocol protocol;
    Silent silent;
    const uint32_t at_start = machine::g_host_gone.load();
    machine::note_host_gone();
    machine::protocol::BusByteSource bus(protocol, 6000, &Silent::pump, &silent, at_start);
    silent.bus        = &bus;
    silent.calls      = 100;
    io::ByteSource bs = bus.as_byte_source();
    uint8_t buf[16];
    CHECK_EQ(bs.read(bs.self, buf, 16), 0u);
    CHECK(silent.calls < 200u);
    CHECK(bus.aborted());
}

void run_bus_byte_source_tests() {
    test_machine_reset_ends_the_wait();
    test_reset_before_the_first_window();
    test_sizes_and_uneven_steps();
    test_seek_edges();
}
