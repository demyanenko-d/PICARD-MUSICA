// SPDX-License-Identifier: MIT
// Порты шины Z80 для устройств: переходник к таблицам ответов и
// обработчикам этой платы.
//
// Тип обработчика у устройства и у шины один (одна сигнатура): разойдутся -
// сборка остановится.

#include "platform/compiler.h"
#include "platform/hot_path.h"

#include "devices/hal/z80_dos.h"

#include "hostlink/bus.h"
#include "hw_config.h"
#include "pentagon.pio.h" // IRQ_DOS

SOUNDSINTH_HOT_PATH_ATTR("z80_port_set_read")
void devices::hal::z80_port_set_read(uint8_t port, uint8_t value) {
    rp2350::hostlink::port_set_read(port, value);
}

void devices::hal::z80_port_set_read_page(uint8_t port, const uint8_t* page) {
    rp2350::hostlink::port_answer_page(port, page);
}

void devices::hal::z80_port_clear_read(uint8_t port) {
    rp2350::hostlink::port_release(port);
}

static_assert(devices::hal::kPortAnswerMachine == rp2350::hostlink::kPortReleased && devices::hal::kPortAnswerPage == rp2350::hostlink::kPortPaged);
int32_t devices::hal::z80_port_answer(uint8_t port) {
    return rp2350::hostlink::port_answer_state(port);
}

void devices::hal::z80_port_on_write(uint8_t port, PortWriteFn fn) {
    rp2350::hostlink::port_on_write(port, fn);
}

void devices::hal::z80_port_on_read_done(uint8_t port, PortReadDoneFn fn) {
    rp2350::hostlink::port_on_read_done(port, fn);
}

bool devices::hal::z80_port_dos_cell(uint8_t port, const uint8_t* cell) {
    return rp2350::hostlink::port_dos_cell(port, cell);
}

void devices::hal::z80_port_dos_on_read_done(PortReadDoneFn fn) {
    rp2350::hostlink::port_dos_on_read_done(fn);
}

bool devices::hal::z80_port_dos_hold(uint8_t port, PortReadDoneFn fn) {
    return rp2350::hostlink::port_dos_hold(port, fn);
}

bool devices::hal::z80_port_hold(uint8_t port, PortReadDoneFn fn) {
    return rp2350::hostlink::port_hold(port, fn);
}

bool devices::hal::z80_wait_late_ready() {
    return rp2350::hostlink::wait_late_ready();
}

void __not_in_flash_func(devices::hal::z80_wait_late)(bool on) {
    rp2350::hostlink::wait_late(on);
}

// С пути шины Beta Disk: в его банках, не во флеше.
SOUNDSINTH_BDI_CODE("z80_port_hold_answer") void devices::hal::z80_port_hold_answer(uint8_t v) {
    rp2350::hostlink::port_hold_answer(v);
}

// С пути шины Beta Disk: в его банках, не во флеше.
SOUNDSINTH_BDI_CODE("z80_port_dos_route") void devices::hal::z80_port_dos_route(uint8_t port, const uint8_t* cell) {
    rp2350::hostlink::port_dos_route(port, cell);
}

// С пути шины Beta Disk: в его банках, не во флеше.
SOUNDSINTH_BDI_CODE("z80_dos_active") bool devices::hal::z80_dos_active() {
    return (rp2350::hostlink::kPioDetect->irq & (1u << IRQ_DOS)) != 0u;
}

// С потока Beta Disk: в его банках, не во флеше.
SOUNDSINTH_BDI_CODE("z80_nav_open") bool devices::hal::z80_nav_open() {
    return rp2350::hostlink::nav_open();
}

uint8_t* devices::hal::z80_nav_page() {
    return rp2350::hostlink::nav_page();
}

uint8_t* devices::hal::z80_nav_data() {
    return rp2350::hostlink::nav_data();
}

uint8_t devices::hal::z80_port_7ffd() {
    return rp2350::hostlink::port_7ffd();
}
