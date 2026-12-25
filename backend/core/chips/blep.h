// SPDX-License-Identifier: MIT
#pragma once

// Ступеньки с ограниченной полосой для чипов с перепадами (AY/YM и
// родня). Перепад уровня d в дробной позиции phase / kBlepPhases отсчёта idx
// раскладывается по kBlepTaps отсчётам буфера разностей; нарастающий итог
// буфера - выход. Задержка - kBlepTaps / 2 отсчётов.
//
// Сумма строки таблицы - ровно 32768, а последний отвод берёт остаток
// округления: сумма вклада всегда равна d, и итог после любой серии
// перепадов возвращается к тому же уровню без ухода.

#include <cstdint>
#include <cstring>

#include "util/saturate.h"

namespace soundsinth::chips {

inline constexpr uint32_t kBlepTaps      = 16;
inline constexpr uint32_t kBlepPhases    = 32;
inline constexpr uint32_t kBlepPhaseMask = kBlepPhases - 1; // фаза - младшие разряды позиции

// Конец батча из n отсчётов: хвост строки разностей (kBlepTaps) - в её
// начало, за ним нули.
inline void blep_shift(int32_t* row, uint32_t n) {
    std::memmove(row, row + n, kBlepTaps * sizeof(int32_t));
    std::memset(row + kBlepTaps, 0, n * sizeof(int32_t));
}

extern const int16_t kBlepTable[kBlepPhases][kBlepTaps];

// buf - не меньше idx + kBlepTaps элементов.
inline void blep_add(int32_t* buf, uint32_t idx, uint32_t phase, int32_t d) {
    const int16_t* k = kBlepTable[phase];
    int32_t* out     = buf + idx;
    int32_t sum      = 0;
    for (uint32_t i = 0; i + 1 < kBlepTaps; ++i) {
        const int32_t c  = (d * k[i] + 16384) >> 15;
        out[i]          += c;
        sum             += c;
    }
    out[kBlepTaps - 1] += d - sum;
}

// Итог разностей в отсчёт int16: уровень / 2 с ограничением.
inline int16_t blep_clip(int32_t acc) {
    return static_cast<int16_t>(util::sat_s16(acc >> 1));
}

// Конец батча из n отсчётов для одного канала BlepOut: d - его строка
// разностей (open - заведена в батче), acc - уровень, tail - хвост
// ступенек kBlepTaps разностей, to - выход. true - канал звучал. Одна копия
// на все BlepOut: зовётся раз на канал за батч.
bool blep_end_row(int32_t* d, bool open, uint32_t n, int32_t& acc, bool& tail_set, int32_t* tail, int16_t* to);

// Выход чипа с перепадами: N каналов, батч до kMaxBatch отсчётов. Такт t
// ложится в отсчёт t * mul / div от начала (start_unit_, start_rem_ - начало
// батча в тактах и остаток), без накопления ошибки. Перепады канала - в строку разностей,
// end() сводит их в отсчёты int16 (уровень / 2).
//
// Строки разностей даёт вызывающий на время от begin() до end(): чипы,
// которые считаются по очереди, делят одни и те же. В объекте между
// батчами живёт только хвост ступенек, kBlepTaps разностей на канал.
template <uint32_t N, uint32_t kMaxBatch>
class BlepOut {
public:
    using Row = int32_t[kMaxBatch + kBlepTaps];

    void set_clock(uint32_t div, uint32_t mul) {
        div_        = div;
        mul_        = mul;
        start_unit_ = 0;
        start_rem_  = 0;
        last_unit_  = 0;
    }

    // Батч из n отсчётов; возвращает его первый такт. Запись до первого
    // события встанет в его отсчёт, а не в прошлый батч. rows - N строк.
    uint64_t begin(uint32_t n, Row* rows) {
        rows_ = rows;
        for (bool& open : open_) {
            open = false;
        }
        n_                   = n < kMaxBatch ? n : kMaxBatch;
        const uint64_t total = static_cast<uint64_t>(n_) * div_ + start_rem_;
        last_unit_           = start_unit_ + (total + mul_ - 1u) / mul_ - 1u;
        return start_unit_ + (start_rem_ != 0 ? 1u : 0u);
    }
    uint64_t last() const { return last_unit_; }
    // Первый такт отсчёта idx батча.
    uint64_t first(uint32_t idx) const { return start_unit_ + (static_cast<uint64_t>(idx) * div_ + start_rem_ + mul_ - 1u) / mul_; }
    // Такт отсчёта idx батча с фазой phase (1/kBlepPhases отсчёта), не дальше
    // последнего такта батча.
    uint64_t first_at(uint32_t idx, uint32_t phase) const {
        const uint64_t t =
            start_unit_ + (static_cast<uint64_t>(idx) * div_ + static_cast<uint64_t>(phase) * div_ / kBlepPhases + start_rem_ + mul_ - 1u) / mul_;
        return t < last_unit_ ? t : last_unit_;
    }
    uint32_t div() const { return div_; }
    uint32_t mul() const { return mul_; }
    // Период короче отсчёта выхода: перепады чаще отсчёта, канал звучит
    // средним уровнем.
    bool shorter_than_sample(uint32_t period) const { return static_cast<uint64_t>(period) * mul_ < div_; }

    // Позиция такта t в батче: отсчёт и фаза ступеньки.
    struct Pos {
        uint32_t idx, phase;
    };
    Pos at(uint64_t t) const {
        const uint32_t n   = static_cast<uint32_t>((t - start_unit_) * mul_ - start_rem_);
        const uint32_t rem = n % div_;
        // Произведение в 32 разрядах, пока помещается: деление 64 на 32 -
        // подпрограмма на сотни тактов, а позиция нужна на каждое событие.
        const uint32_t phase =
            div_ <= 0xffffffffu / kBlepPhases ? rem * kBlepPhases / div_ : static_cast<uint32_t>((static_cast<uint64_t>(rem) * kBlepPhases) / div_);
        return {n / div_, phase};
    }
    // Уровень канала c сейчас.
    int32_t level(uint32_t c) const { return y_[c]; }
    // Уровень канала c с позиции p.
    void put(Pos p, uint32_t c, int32_t y) {
        if (y == y_[c]) return;
        blep_add(row(c), p.idx, p.phase, y - y_[c]);
        y_[c] = y;
    }

    // Уровень канала c за отсчёт перед idx, уже усреднённый по отсчёту: одна
    // разность без ступеньки, с той же задержкой.
    void put_flat(uint32_t idx, uint32_t c, int32_t y) {
        if (y == y_[c]) return;
        row(c)[idx + kBlepTaps / 2 - 1] += y - y_[c];
        y_[c]                            = y;
    }

    // true - в батче был хоть один ненулевой отсчёт.
    bool end(int16_t* const out[N]) {
        bool sounded = false;
        for (uint32_t c = 0; c < N; ++c) {
            sounded |= blep_end_row(rows_[c], open_[c], n_, acc_[c], tail_set_[c], tail_[c], out[c]);
        }
        const uint64_t total  = static_cast<uint64_t>(n_) * div_ + start_rem_;
        start_unit_          += total / mul_;
        start_rem_            = static_cast<uint32_t>(total % mul_);
        return sounded;
    }

private:
    // Строка канала c, готовая к батчу: хвост прошлых ступенек, дальше нули.
    int32_t* row(uint32_t c) {
        int32_t* const d = rows_[c];
        if (!open_[c]) {
            open_[c] = true;
            if (tail_set_[c]) {
                std::memcpy(d, tail_[c], sizeof(tail_[c]));
            } else {
                std::memset(d, 0, sizeof(tail_[c]));
            }
            std::memset(d + kBlepTaps, 0, n_ * sizeof(int32_t));
        }
        return d;
    }

    // Поля в нуле до set_clock(): объект с ненулевыми начальными значениями
    // лёг бы в .data целиком.
    uint32_t div_        = 0;
    uint32_t mul_        = 0;
    uint64_t start_unit_ = 0; // первый такт батча: целая часть
    uint32_t start_rem_  = 0; // и остаток в долях 1/mul_
    uint32_t n_          = 0;
    uint64_t last_unit_  = 0; // последний такт батча

    Row* rows_                  = nullptr;
    int32_t y_[N]               = {};
    int32_t acc_[N]             = {};
    bool open_[N]               = {}; // строка канала заведена в этом батче
    bool tail_set_[N]           = {}; // в хвосте есть ненулевые разности
    int32_t tail_[N][kBlepTaps] = {};
};

// Перепады каналов сразу в N сумм (сторон), для чипа с линейным смесителем:
// строка разностей - на сторону, а не на канал, отсчёт - 32 разряда без
// среза. Перепад - меньше 65536 по модулю. Строки даёт вызывающий на время
// от begin() до end(), между батчами живёт хвост ступенек.
template <uint32_t N, uint32_t kMaxBatch>
class BlepMix {
public:
    using Row = int32_t[kMaxBatch + kBlepTaps];

    void begin(uint32_t n, Row* rows) {
        rows_ = rows;
        n_    = n < kMaxBatch ? n : kMaxBatch;
        for (uint32_t c = 0; c < N; ++c) {
            std::memcpy(rows[c], tail_[c], sizeof(tail_[c]));
            std::memset(rows[c] + kBlepTaps, 0, n_ * sizeof(int32_t));
        }
    }
    void step(uint32_t c, uint32_t idx, uint32_t phase, int32_t d) {
        if (d != 0) blep_add(rows_[c], idx, phase, d);
    }
    // f(отсчёт, суммы сторон) - на каждый отсчёт батча.
    template <class F>
    void end(F&& f) {
        int32_t acc[N];
        std::memcpy(acc, acc_, sizeof(acc));
        for (uint32_t i = 0; i < n_; ++i) {
            for (uint32_t c = 0; c < N; ++c) {
                acc[c] += rows_[c][i];
            }
            f(i, acc);
        }
        std::memcpy(acc_, acc, sizeof(acc));
        for (uint32_t c = 0; c < N; ++c) {
            std::memcpy(tail_[c], rows_[c] + n_, sizeof(tail_[c]));
        }
    }

private:
    Row* rows_                  = nullptr;
    uint32_t n_                 = 0;
    int32_t acc_[N]             = {};
    int32_t tail_[N][kBlepTaps] = {};
};

// Шаги волны за n отсчётов: фаза растёт на delta за отсчёт, до ближайшего
// шага осталось left (от 1 до size), между шагами - size. f(отсчёт, фаза
// ступеньки) - на каждый шаг. size + delta - в 32 разрядах.
template <class F>
inline void wave_steps(uint32_t left, uint32_t size, uint32_t delta, uint32_t n, F&& f) {
    if (delta == 0) return;
    const uint32_t part = delta / kBlepPhases + 1u;
    for (uint32_t i = 0;;) {
        const uint32_t whole  = left / delta;
        i                    += whole;
        if (i >= n) return;
        left -= whole * delta;
        f(i, left / part);
        left += size;
    }
}

} // namespace soundsinth::chips
