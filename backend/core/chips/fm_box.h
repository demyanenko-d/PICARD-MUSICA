// SPDX-License-Identifier: MIT
#pragma once

// Ядра FM ymfm на частоте чипа: движок с общими таблицами и усреднитель
// отсчётов чипа до отсчёта выхода.

#include <cstdint>

#include "ymfm_opl.h"
#include "ymfm_opm.h"
#include "ymfm_opn.h"

#include "core/chips/fm_tables.h"
#include "core/sample_rate.h"

namespace soundsinth::chips {

// Отсчётов в строке буфера канала.
inline constexpr uint32_t kFmBatch = 64;

using Opl3Engine = ymfm::fm_engine_base<ymfm::opl3_registers>;
using OpnaEngine = ymfm::fm_engine_base<ymfm::opna_registers>;
using OpmEngine  = ymfm::fm_engine_base<ymfm::opm_registers>;
struct Intf : ymfm::ymfm_interface {};

// Аргументы generate_channels движков ymfm: шаг kRatioOne - отсчёт FM на
// отсчёт чипа (Q24); предел 16-разрядного отсчёта.
inline constexpr uint32_t kRatioOne = 1u << 24;
inline constexpr int32_t kClip16    = 32767;

template <class Engine>
struct Fm {
    Fm() {
        engine.set_tables(fm_tables());
        engine.reset();
    }
    Intf intf;
    Engine engine{intf};
    // Снятие клавиши действует сразу, а не с такта чипа: журнал ставит
    // снятие и взятие ноты одного канала в один отсчёт, и до такта взятие
    // скрыло бы снятие - нота не перезапустилась бы.
    void write(uint32_t reg, uint8_t value) {
        engine.write(static_cast<uint16_t>(reg), value);
        engine.latch_keyoff();
    }
};

// Счёт на частоте чипа: ядро даёт отсчёты чипа, отсчёт выхода - их среднее
// за своё время (так же сводит частоту VGMPlay). Частоты выше половины
// частоты чипа заворачиваются как в микросхеме, а не вокруг 44100 Гц, и
// отсчётов чипа на отсчёт выхода может быть больше двух. N потоков разом.
inline constexpr uint32_t kBoxOne = 1u << 16; // целый отсчёт чипа, Q16
template <uint32_t N>
struct Box {
    int32_t cur[N] = {};      // текущий отсчёт чипа
    uint32_t used  = kBoxOne; // сколько его ушло в выход, Q16
    // Новых отсчётов чипа на m отсчётов выхода длиной span (Q16).
    uint32_t fresh(uint32_t m, uint32_t span) const { return (used + m * span - 1u) >> 16; }
    // Сумма отсчётов чипа за отсчёт выхода с весом по времени; next(cur)
    // кладёт следующий отсчёт чипа. m - сколько первых потоков суммировать
    // (прочие next кладёт, но acc их не считает), не больше N.
    template <class Next>
    void take(uint32_t span, int64_t* acc, Next&& next, uint32_t m = N) {
        for (uint32_t i = 0; i < m; i++) {
            acc[i] = 0;
        }
        for (uint32_t need = span; need != 0;) {
            if (used == kBoxOne) {
                next(cur);
                used = 0;
            }
            const uint32_t part = kBoxOne - used < need ? kBoxOne - used : need;
            for (uint32_t i = 0; i < m; i++) {
                acc[i] += static_cast<int64_t>(cur[i]) * static_cast<int32_t>(part);
            }
            used += part;
            need -= part;
        }
    }
};
// Отсчётов выхода, на которые хватит kFmBatch - 1 новых отсчётов чипа.
inline uint32_t box_room(uint32_t span) {
    return ((kFmBatch - 1u) << 16) / span;
}
// Кусок счёта: left отсчётов выхода, но не больше box_room(span).
inline uint32_t box_piece(uint32_t span, uint32_t left) {
    const uint32_t room = box_room(span);
    return left < room ? left : room;
}
// Среднее из суммы Box с kMeanFracBits разрядами после запятой; recip -
// 2^(kRecipShift + kMeanFracBits) / span. Постоянный сигнал выходит точно.
inline constexpr uint32_t kMeanFracBits = 3;
inline constexpr uint32_t kRecipShift   = 40;
inline int32_t box_mean8(int64_t acc, uint64_t recip) {
    return static_cast<int32_t>((acc * static_cast<int64_t>(recip) + (int64_t{1} << (kRecipShift - 1))) >> kRecipShift);
}
// Отсчёт выхода из суммы Box с усилением gain: разряды после запятой
// уходят после умножения. box_out_wide - произведение в 64 разрядах.
inline int32_t box_out(int64_t acc, uint64_t recip, int32_t gain) {
    return box_mean8(acc, recip) * gain / (1 << kMeanFracBits);
}
inline int32_t box_out_wide(int64_t acc, uint64_t recip, int32_t gain) {
    return static_cast<int32_t>(static_cast<int64_t>(box_mean8(acc, recip)) * gain / (1 << kMeanFracBits));
}

// Отсчётов чипа на отсчёт выхода для Box (Q16) и обратная величина. Больше
// kFmBatch - 2 отсчётов чипа на отсчёт выхода усреднитель за раз не берёт.
struct BoxRate {
    uint32_t span  = 0;
    uint64_t recip = 0; // 2^(kRecipShift + kMeanFracBits) / span
};
BoxRate box_rate(uint32_t clock, uint32_t divider);

} // namespace soundsinth::chips
