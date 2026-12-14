// SPDX-License-Identifier: MIT
#pragma once

// E-Tracker (SAM Coupe, SAA1099): кадр 1/50 с -> регистры SAA1099.
// Повторяет исходный проигрыватель ESI (выход сверен покадрово), а не ZXTune:
// команды ячейки по порядку байт, 0x51 - следующая позиция посреди строки,
// счётчики пропуска строк переживают смену позиции, транспозиция - последняя.
// Отличие от исходника: канал без ноты, сэмпла, паузы и орнамента берёт
// пустой орнамент (исходник читает его с адреса 0; меняется тон молчащего канала).

#include <cstdint>

namespace soundsinth::chiptune {

inline constexpr uint32_t kSaaRegs = 32;

// Регистры SAA1099 после кадра (номер - адрес регистра).
struct SaaRegs {
    uint8_t r[kSaaRegs] = {};
};

class ETracker {
public:
    static constexpr uint32_t kMaxSize  = 0x8000;
    static constexpr uint32_t kChannels = 6;
    // Смещение данных в песне с проигрывателем.
    static constexpr uint32_t kCompiledAt = 0x4b3;

    // Начало данных E-Tracker в файле: 0 - файл данных, kCompiledAt - песня
    // с проигрывателем; -1 - не E-Tracker. avail - доступно байт начала
    // файла, size - длина файла. Заголовок данных песни с проигрывателем
    // проверяется, только если он среди доступных байт.
    static int32_t sniff(const uint8_t* data, uint32_t avail, uint32_t size);
    // data - данные E-Tracker (с начала заголовка), живут дольше объекта;
    // зовётся один раз на свежем объекте. false - данные битые.
    bool open(const uint8_t* data, uint32_t size);
    void frame(SaaRegs& out);
    // Сколько раз список позиций дошёл до конца (0xFF) и вернулся на петлю.
    uint32_t loops() const { return loops_; }

private:
    // Канал: поля исходного проигрывателя. Указатели -
    // смещения в данных или адреса пустых сэмпла и орнамента за ними.
    struct Chan {
        uint32_t pattern      = 0;
        uint32_t sample       = 0;
        uint32_t sample_loop  = 0;
        uint32_t orn          = 0;
        uint32_t orn_loop     = 0;
        uint32_t sample_start = 0;
        uint32_t orn_start    = 0;
        // отклонение тона; в dev_hi - и флаги строки
        uint8_t dev_lo    = 0;
        uint8_t dev_hi    = 0;
        uint8_t levels    = 0;
        uint8_t orn_value = 0;
        uint8_t note      = 0;
        uint8_t row_count = 0;
        uint8_t orn_count = 1;
        uint8_t dev_count = 1;
        uint8_t vol_count = 1;
        uint8_t swap      = 0;
        uint8_t att       = 0;
    };

    uint8_t byte(uint32_t at) const;
    uint16_t word(uint32_t at) const { return static_cast<uint16_t>(byte(at) | byte(at + 1) << 8); }
    void next_position();
    void row(uint32_t c);
    // Тон канала: младший байт - номер, старший - октава с флагами строки.
    uint16_t synth(Chan& ch);
    void step_sample(Chan& ch);
    void step_ornament(Chan& ch);
    uint32_t tone(const Chan& ch) const;
    void step_levels(Chan& ch);

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint8_t marker_      = 0; // байт явного повтора уровней
    uint32_t decode_at_  = 0; // пары (код, длина) таблицы декодирования
    uint32_t pos_        = 0;
    uint32_t pos_loop_   = 0;
    uint8_t line_count_  = 1;
    uint8_t tempo_       = 6;
    uint8_t transpose_   = 0;
    uint8_t noise_[2]    = {}; // тип шума половин: 0 или 3 (от тонового генератора)
    uint8_t noise_or_    = 0;
    uint8_t env_[2]      = {};
    uint32_t loops_      = 0;
    Chan ch_[kChannels];
};

} // namespace soundsinth::chiptune
