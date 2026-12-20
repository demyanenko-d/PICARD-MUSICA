// SPDX-License-Identifier: MIT
#pragma once

// Отвод записей в порты живых устройств: обработчик записи шины (Core1)
// кладёт, читают на другом ядре. Кольцо одно на живой MIDI через порт A
// AY, живой AY и SAA1099. У каждого читателя
// свой хвост; писатель никого не ждёт, читатель, отставший на круг, сам
// видит потерю и считает её.
//
// Запись - слово: штамп шины (младшие 20 разрядов полумикросекунд, оборот
// 0.5 с), порт, байт.

#include <atomic>
#include <cstdint>

#include "platform/compiler.h"
#include "util/single_writer.h"

namespace machine::live {

enum class TapPort : uint8_t {
    AySelect = 0, // #FFFD - выбор регистра AY
    AyData   = 1, // #BFFD - данные AY
    SaaAddr  = 2, // #1FF - номер регистра SAA1099
    SaaData  = 3, // #FF - данные SAA1099
};

// Ёмкость кольца. Задаёт живой MIDI: до ~3100 байт/с, по 10 записей на
// байт - 2048 записей переживают 66 мс плотного потока без читателя; по
// журналам платы за один разбор копится до 340.
// Управление MultiSound: запись 1111xxxx в #FFFD. Разряд 0 - чип (единица -
// первый), разряд 1 в нуле - читать состояние YM2203, разряд 2 в нуле - звук
// FM, разряд 3 в нуле - такт SAA1099.
inline constexpr uint8_t kMsControlMask    = 0xf0u;
inline constexpr uint8_t kMsControlValue   = 0xf0u;
inline constexpr uint8_t kMsChipFirstBit   = 0x01u;
inline constexpr uint8_t kMsYmStatusOffBit = 0x02u;
inline constexpr uint8_t kMsFmOffBit       = 0x04u;
inline constexpr uint8_t kMsSaaClockOffBit = 0x08u;
constexpr bool ms_is_control(uint8_t data) {
    return (data & kMsControlMask) == kMsControlValue;
}
// Номер чипа TurboSound из управляющего байта: первый - 0.
constexpr uint8_t ms_chip_of(uint8_t data) {
    return (data & kMsChipFirstBit) != 0 ? 0 : 1;
}

inline constexpr uint32_t kTapRing      = 2048; // степень двойки
inline constexpr uint32_t kTapStampBits = 20;
inline constexpr uint32_t kTapStampMask = (1u << kTapStampBits) - 1u;
// Запись: штамп с разряда kTapStampLsb, порт - 4 разряда с kTapPortLsb, байт - младший.
inline constexpr uint32_t kTapPortLsb  = 8;
inline constexpr uint32_t kTapPortMask = 0x0fu;
inline constexpr uint32_t kTapStampLsb = 12;
static_assert(kTapStampLsb + kTapStampBits == 32 && kTapPortLsb + 4u == kTapStampLsb, "the tap record fills 32 bits");
inline constexpr uint32_t kTapMidiBytesPerSec = 3100;
inline constexpr uint32_t kTapWritesPerByte   = 10;
inline constexpr uint32_t kTapSpanMs          = kTapRing * 1000u / (kTapMidiBytesPerSec * kTapWritesPerByte);

inline uint32_t tap_stamp(uint32_t e) {
    return e >> kTapStampLsb;
}
// Номер порта записи; чей он (TapPort, DacPort) - знает читатель кольца.
inline uint8_t tap_port(uint32_t e) {
    return static_cast<uint8_t>((e >> kTapPortLsb) & kTapPortMask);
}
inline uint8_t tap_data(uint32_t e) {
    return static_cast<uint8_t>(e);
}

struct TapReader {
    uint32_t tail = 0;
    uint32_t lost = 0; // записей, ушедших из кольца непрочитанными
};

// Кольцо отвода на N записей (степень двойки): общее - kTapRing, у
// цифрового звука своё. Запись - как у общего: штамп, порт, байт.
template <uint32_t N>
struct TapRing {
    static_assert((N & (N - 1u)) == 0u, "the ring size is a power of two");
    uint32_t buf[N];
    std::atomic<uint32_t> head{0}; // пишет Core1

    // Из обработчика записи шины: встраивается в него, во флеш не ходит.
    SOUNDSINTH_ALWAYS_INLINE void push(uint32_t stamp, uint8_t port, uint8_t data) {
        const uint32_t h  = head.load(std::memory_order_relaxed);
        buf[h & (N - 1u)] = ((stamp & kTapStampMask) << kTapStampLsb) | (static_cast<uint32_t>(port) << kTapPortLsb) | data;
        head.store(h + 1u, std::memory_order_release);
    }
    // Отставший на круг читатель перескакивает на самое старое, что ещё
    // лежит в кольце: остальное потеряно.
    bool peek(TapReader& r, uint32_t& e) const {
        const uint32_t h = head.load(std::memory_order_acquire);
        if (r.tail == h) return false;
        if (h - r.tail > N) {
            r.lost += h - r.tail - N;
            r.tail  = h - N;
        }
        e = buf[r.tail & (N - 1u)];
        return true;
    }
    uint32_t head_now() const { return head.load(std::memory_order_acquire); }
};

// Из обработчика записи шины.
void tap_push(uint32_t stamp, TapPort port, uint8_t data);

// Следующая запись читателя, не забирая её; false - новых нет.
bool tap_peek(TapReader& r, uint32_t& e);
inline void tap_next(TapReader& r) {
    ++r.tail;
}
inline bool tap_pop(TapReader& r, uint32_t& e) {
    if (!tap_peek(r, e)) return false;
    tap_next(r);
    return true;
}

// Голова кольца: читатель с этого места видит только новые записи.
uint32_t tap_head();

// Сколько записей отвод увидел с загрузки.
uint32_t tap_seen();

// Сброс машины у читателя отвода: голову кольца на момент сброса и номер
// запроса пишет Core1 (request), номер исполненного - рендер (take).
struct TapReset {
    uint32_t head = 0;
    std::atomic<uint32_t> req{0};
    uint32_t done  = 0;
    uint32_t count = 0; // сбросов исполнено

    void request() {
        head = tap_head();
        util::single_writer_add(req, 1u, std::memory_order_release);
    }
    // Запрошен ли сброс; если да - записи до него выброшены из r. Сколько бы
    // запросов ни пришло до вызова, сброс один.
    bool take(TapReader& r) {
        const uint32_t q = req.load(std::memory_order_acquire);
        if (q == done) return false;
        done = q;
        if (static_cast<int32_t>(head - r.tail) > 0) r.tail = head;
        ++count;
        return true;
    }
};

} // namespace machine::live
