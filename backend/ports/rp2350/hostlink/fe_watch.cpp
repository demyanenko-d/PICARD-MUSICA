// SPDX-License-Identifier: MIT
#include "hostlink/fe_watch.h"

#include <cinttypes>

#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/timer.h"

#include "platform/log.h"

#include "devices/hid/keyboard.h"

#include "hostlink/bus.h"
#include "hostlink/bus_setup.h"
#include "hw_config.h"

namespace rp2350::hostlink {
namespace {

using devices::hid::kKeyboardPort;
using devices::hid::MatrixWatch;

// Цикл чтения порта идёт, пока обе линии низкие.
constexpr uint32_t kCycle = (1u << kPinIorqN) | (1u << kPinRdN);
// Чтение клавиатуры длится 0.7 мкс при 3.5 МГц; предел - на случай
// остановленной машины.
constexpr uint32_t kMaxSpin = 400;

MatrixWatch s_matrix;
// На следующее чтение ответит плата.
volatile bool s_asked     = false;
volatile bool s_answered  = false; // чтение перед этим взяла плата
volatile uint32_t s_reads = 0, s_late = 0;
// Ответов платы и сколько раз машина пошла после них к другим рядам.
volatile uint32_t s_asks = 0, s_passed = 0;

// Страницу порту ставит клавиатура USB: её ответ остаётся.
__force_inline void stop_answer() {
    if (!s_asked) return;
    s_asked = false;
    if (!port_entry_is_page(s_porttab[kKeyboardPort])) port_release(kKeyboardPort);
}

// Данные ULA верны к концу цикла: берётся последний снимок, в котором линии
// ещё низкие. Адрес и данные - из одного слова.
void __not_in_flash_func(fe_isr)() {
    dma_irqn_acknowledge_channel(kDmaIrqIndexFeWatch, static_cast<uint>(s_dma_port_ptr));
    uint32_t v = sio_hw->gpio_in;
    if ((v & kCycle) != 0) {
        s_late = s_late + 1u;
        stop_answer(); // чей был цикл, уже не узнать
        return;
    }
    if ((v >> kPinA0 & 0xffu) != kKeyboardPort) return;
    if (s_porttab[kKeyboardPort] != 0) {
        // Проверка BREAK ответ не тратит.
        if (s_asked && (v >> (kPinA0 + 8u) & 0xffu) == (0xffu & ~(1u << MatrixWatch::kBreakRow))) return;
        s_answered = s_asked;
        stop_answer();
        return;
    }
    uint32_t last = v;
    for (uint32_t n = 0; (v & kCycle) == 0 && n < kMaxSpin; ++n) {
        last = v;
        v    = sio_hw->gpio_in;
    }
    s_reads         = s_reads + 1u;
    const auto high = static_cast<uint8_t>(last >> (kPinA0 + 8u));
    if (s_answered && high != 0xfeu) s_passed = s_passed + 1u;
    s_answered = false;
    if (s_matrix.read(high, static_cast<uint8_t>(last >> kPinD0), timer0_hw->timerawl)) {
        s_asked = true;
        s_asks  = s_asks + 1u;
        port_answer(kKeyboardPort, MatrixWatch::kTwoKeys);
    }
}

} // namespace

void fe_watch_start() {
    const uint irq = DMA_IRQ_NUM(kDmaIrqIndexFeWatch);
    dma_irqn_set_channel_enabled(kDmaIrqIndexFeWatch, static_cast<uint>(s_dma_port_ptr), true);
    irq_set_exclusive_handler(irq, fe_isr);
    // Ниже обработчиков шины: ждёт конца чужого цикла.
    irq_set_priority(irq, kIrqPrioRelaxed);
    irq_set_enabled(irq, true);
    debug_log("keys: watching the machine keyboard on port FE\n");
}

devices::hid::HostKeys::Rows fe_watch_rows(uint32_t now) {
    return s_matrix.rows(now);
}

void fe_watch_log() {
    if (s_reads == 0) return;
    debug_logf("keys: port FE reads %" PRIu32 ", late %" PRIu32 "\n", s_reads, s_late);
    if (s_asks != 0) debug_logf("keys: ZXC held, answers %" PRIu32 ", passed %" PRIu32 "\n", s_asks, s_passed);
    s_reads  = 0;
    s_late   = 0;
    s_asks   = 0;
    s_passed = 0;
}

} // namespace rp2350::hostlink
