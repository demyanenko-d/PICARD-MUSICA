// SPDX-License-Identifier: MIT
#pragma once

// TurboSound FM (два YM2203): потоки записей в регистры, кадр -> записи
// (чип, регистр, значение) по порядку. Поведение - как у ZXTune
// (module/players/tfm/tfd.cpp, tfc.cpp).
//
// TFD - записи обоих чипов кадр за кадром. TFC - сжатый поток на каждый из
// 6 каналов FM (каналы 0-2 - чип 0, 3-5 - чип 1): ссылки на данные кадра,
// повтор блока, пропуск кадров, сдвиг частоты. Оба разбираются по ходу,
// без развёртки в память.

#include <cstdint>

namespace soundsinth::chiptune {

// Приёмник записей кадра.
struct TfmSink {
    void* self                                                         = nullptr;
    void (*write)(void* self, uint32_t chip, uint8_t reg, uint8_t val) = nullptr;
    void put(uint32_t chip, uint8_t reg, uint8_t val) const { write(self, chip, reg, val); }
};

// Строки заголовка TFC и TFD: название, автор (ASCIIZ подряд).
struct TfmText {
    const char* title  = "";
    const char* author = "";
};

class Tfd {
public:
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте.
    bool open(const uint8_t* data, uint32_t size);
    void frame(const TfmSink& sink);
    uint32_t loops() const { return loops_; }
    TfmText text() const { return text_; }

private:
    uint8_t byte(uint32_t at) const { return at < size_ ? data_[at] : 0xFBu; }
    // Начало записей кадра после маркера в at; пустые кадры группы 0xFE - в pending_.
    uint32_t after_marker(uint32_t at);

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    TfmText text_;
    uint32_t first_         = 0; // записи первого кадра с записями
    uint32_t first_pending_ = 0; // пустых кадров перед ним (группа 0xFE в начале)
    uint32_t total_         = 0; // кадров трека
    uint32_t at_            = 0;
    uint32_t pending_       = 0; // пустых кадров до кадра с записями
    uint32_t frame_         = 0; // номер кадра с записями, которые сейчас в at_
    uint32_t loop_at_       = 0; // записи кадра петли
    uint32_t loop_frame_    = 0;
    uint32_t loops_         = 0;
};

class Tfc {
public:
    static constexpr uint32_t kChannels = 6;

    static bool sniff(const uint8_t* data, uint32_t size);
    bool open(const uint8_t* data, uint32_t size);
    void frame(const TfmSink& sink);
    uint32_t loops() const { return loops_; }
    // Частота кадров файла, Гц (0 в файле - 50).
    uint32_t rate() const { return rate_; }
    // Версия компилятора: 3 символа заголовка, "1.1".
    const char* version() const { return version_; }
    TfmText text() const { return text_; }

private:
    // Состояние разбора канала: курсор, повтор блока, пропуск кадров,
    // последняя частота для сдвигов.
    struct State {
        uint32_t at     = 0;
        uint32_t ret    = 0;
        uint32_t repeat = 0;
        uint32_t skip   = 0;
        uint32_t freq   = 0;
        uint32_t frame  = 0; // кадров выдано с начала канала
    };
    struct Chan {
        State s;
        State loop; // состояние на метке 0x7E
        bool has_loop = false;
        bool ended    = false;
        uint32_t size = 0; // кадров в канале (до 0x7F)
    };

    uint8_t byte(uint32_t at) const { return at < size_ ? data_[at] : 0x7Fu; }
    uint32_t data_at(const State& s, uint32_t at, int32_t offset) const;
    uint32_t frame_data(uint32_t at, uint32_t c, State& s, const TfmSink* sink) const;
    // Кадр канала c; sink == nullptr - только счёт кадров.
    void channel_frame(uint32_t c, Chan& ch, const TfmSink* sink);
    void restart();

    const uint8_t* data_ = nullptr;
    uint32_t size_       = 0;
    uint32_t rate_       = 50;
    char version_[4]     = {};
    TfmText text_;
    uint32_t total_ = 0; // кадров трека - длина самого длинного канала
    uint32_t frame_ = 0;
    uint32_t loops_ = 0;
    bool bad_       = false; // вложенный повтор блока
    Chan ch_[kChannels];
};

} // namespace soundsinth::chiptune
