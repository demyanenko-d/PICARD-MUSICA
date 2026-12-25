// SPDX-License-Identifier: MIT
#pragma once

// Расписание MIDI-файла по кадрам для залитого плеером проигрывателя.
//
// В этом режиме плеер отдаёт эмуляции General Sound файл целиком, а потом
// раз в кадр просит очередную порцию MIDI-байт и сам выталкивает её в
// линию с порта A звукогенератора; эти байты играет живой MIDI.
//
// Всё, что нужно знать о файле, плеер подставляет в код проигрывателя перед
// заливкой: разрешение, смещение первой дорожки, их число и длину. Заголовок
// MThd поэтому не разбирается.
//
// Память: файл и рабочие таблицы - в приёмном блоке GS, таблицы в его хвосте.
// В SRAM - только сам объект: курсоры дорожек, счёт клавиш и столбиков.

#include <cstdint>

#include "devices/gs/gs_device.h"

namespace machine::gs {

// Сколько дорожек разбираем. Плеер обрезает их число до 64, и список имён
// у него ровно на 64 записи.
inline constexpr uint8_t kMidiTracksMax = 64;
inline constexpr uint8_t kMidiNameChars = 24;
// Очередь байт у карты - 256 байт; больше за кадр она не отдаёт.
inline constexpr uint16_t kMidiFrameMax = 256;
// За кадр не больше 51 байта данных: на нуле счётчика (#BFCC, 52 байта) плеер
// ставит (#DFFF)=5 и больше не спрашивает блок состояния. #FF счётчик не
// расходует; не влезшее - в следующий кадр.
inline constexpr uint16_t kMidiFrameData = 51;

// Блок состояния #01: 135 байт, и плеер раскладывает их по своим адресам
// (разбор #EC6A).
//
//   0..14   телеметрия MIDI-режима, #BFCD..#BFDB
//   15      (#BD2A)
//   16      (#BD29)
//   17,18   слово (#EF1A), старшим байтом вперёд
//   19,20   слово (#EF24), старшим байтом вперёд
//   21      (#E129)  <- операнд "продолжать играть"
//   22      (#EE14)
//   23      (#EE15)
//   24..98  #FFB4..#FFFE, складываются по "или"
//   99..134 #BFDC..#BFFF
//
// Байт 21 - операнд команды `ld a,nn / and a / jp nz,<цикл кадра>`: ноль
// там значит "кончили", и плеер уходит на следующий трек.
inline constexpr uint16_t kMidiStatePlaying = 21;
// Положение в тиках MIDI, которое плеер печатает шестью знаками (#EE38): 24
// бита из двух слов карты, в блоке старшим байтом вперёд.
//
//   17 - старший байт первого слова, у проигрывателя он всегда ноль
//   18 - младший байт первого слова: биты 23..16 положения
//   19 - старший байт второго слова: биты 15..8
//   20 - младший байт второго слова: биты 7..0
inline constexpr uint16_t kMidiStatePos = 17;
// Байты 22 и 23 у проигрывателя - постоянные #78 и #00, их же плеер кладёт себе
// при старте; блок отдаёт те же значения.
inline constexpr uint16_t kMidiStateConst = 22;

// Картинка нот: три ряда по 25 байт, байты 24..98 блока.
//
//   ряд 0 - подсветка самих клавиш, по три пикселя на звучащую;
//   ряд 1 - полоски белых клавиш, ряд 2 - чёрных. Плеер рисует их
//           исключающим ИЛИ и каждый кадр сдвигает вниз на строку
//           пикселей - отсюда и бегущие полоски.
//
// Клавиша - это нота минус 24 (так считает и карта: #5496 режет ноты ниже
// 24 и выше 109). Октава занимает ровно 28 пикселей, полутона внутри неё
// стоят по kMidiKeyPixel; каждая клавиша светит тремя пикселями. Геометрия
// выведена из рисунка плеера.
inline constexpr uint16_t kMidiStateKeys = 24;
inline constexpr uint16_t kMidiKeyRow    = 25; // байт в ряду
inline constexpr unsigned kMidiKeyRows   = 3u;
inline constexpr uint8_t kMidiKeysMax    = 85; // столько клавиш у рисунка
inline constexpr uint8_t kMidiKeyLowest  = 24; // нота самой левой клавиши
inline constexpr uint8_t kMidiOctavePx   = 28;
inline constexpr unsigned kMidiSemitones = 12u;
inline constexpr uint8_t kMidiKeyWidthPx = 3;
// Левый пиксель клавиши внутри октавы, по полутонам.
inline constexpr uint8_t kMidiKeyPixel[kMidiSemitones] = {0, 3, 5, 7, 10, 13, 15, 17, 19, 21, 23, 25};
// Чёрные клавиши октавы: их полоска идёт вторым рядом.
inline constexpr bool kMidiKeyBlack[kMidiSemitones] = {false, true, false, true, false, false, true, false, true, false, true, false};
// Столбики нот над клавиатурой: 36 штук по три пикселя, байты 99..134
// блока. Разбор #53E8 в коде проигрывателя: столбик выбирается нотой по модулю 36,
// а значение - это скорость, делённая пополам. Плеер (#8C11) делит ещё раз
// и получает высоту. Карта чистит их при чтении, то есть столбик живёт
// один кадр.
inline constexpr uint16_t kMidiStateBars = 99;
inline constexpr uint8_t kMidiBars       = 36;
static_assert(kMidiStateKeys + kMidiKeyRows * kMidiKeyRow == kMidiStateBars, "the key picture must end where the bars begin");
static_assert(kMidiStateBars + kMidiBars == devices::gs::kMidiStateBytes, "the bars must end the state block");
// Сколько кадров горит строка дорожки после взятой ноты.
inline constexpr uint8_t kMidiBlinkFrames = 3;
// Кадр Спектрума: расписание проигрывателя идёт по прерыванию 50 Гц.
inline constexpr uint32_t kMidiFrameUs = 20000;

// Раскладка рабочей области в хвосте приёмного блока.
inline constexpr uint32_t kMidiNamesAt = 0;
inline constexpr uint32_t kMidiInfoAt  = kMidiNamesAt + devices::gs::kMidiNamesBytes;
// Блока состояния здесь нет: он у автомата, первые его байты собирает
// автомат по аргументу #01.
inline constexpr uint32_t kMidiFrameAt = kMidiInfoAt + devices::gs::kMidiInfoBytes;
// Порций две, и они чередуются: пока плеер дочитывает одну, следующая
// собирается в другую. Одной мало: плеер читает порцию побайтно в своём
// темпе, и конец чтения не известен.
inline constexpr uint8_t kMidiFrameSlots = 2;
inline constexpr uint32_t kMidiWorkSize  = kMidiFrameAt + kMidiFrameMax * kMidiFrameSlots;

// Умолчания полей нулевые: глобальный объект ложится в .bss, без образа во
// флеше. Всё, что нужно для игры, ставит begin.
class MidiSched {
public:
    // Разобрать файл. file - начало .mid в памяти, work - рабочая область
    // не меньше kMidiWorkSize. false - разбирать нечего.
    // state - буфер блока состояния на 135 байт, он у автомата в SRAM.
    bool begin(const uint8_t* file, uint32_t len, const devices::gs::MidiFileFacts& facts, uint8_t* work, uint8_t* state);

    const uint8_t* names() const { return work_ + kMidiNamesAt; }
    const uint8_t* info() const { return work_ + kMidiInfoAt; }
    const uint8_t* state() const { return state_; }
    // Признаки "дорожка только что играла": автомат собирает из них строки
    // видимого окна списка.
    const uint8_t* track_flags() const { return blink_; }

    // Собрать порцию очередного кадра в рабочую область. Возвращает её
    // длину вместе с замыкающим #FF.
    uint16_t next_frame();
    // Последняя собранная порция. Зовётся после next_frame().
    const uint8_t* frame() const { return frame_out(); }

    bool ready() const { return ready_; }
    bool finished() const { return finished_; }

    // Диагностика.
    uint8_t track_count() const { return track_count_; }
    uint32_t events() const { return events_; }
    uint32_t bytes_out() const { return bytes_out_; }
    // Сколько байт пришлось пропустить в поисках заголовков дорожек и где
    // разбор остановился: по ним видно, что файл не такой, как ждали.
    uint32_t skipped() const { return skipped_; }
    uint32_t stopped_at() const { return stopped_at_; }
    uint32_t tempo_us() const { return tempo_us_; }
    // Положение в тиках MIDI - то, что плеер показывает строкой Ticks.
    uint32_t position_ticks() const { return static_cast<uint32_t>(now_q16_ >> 16); }
    // Длина всей песни в тиках MIDI - её плеер печатает строкой Total и по ней
    // же рисует ход.
    uint32_t total_ticks() const { return total_ticks_; }

private:
    struct Track {
        uint32_t pos    = 0; // где читать следующее событие
        uint32_t end    = 0;
        uint32_t tick   = 0; // абсолютный тик следующего события
        uint8_t running = 0;
        bool done       = false; // ставит begin до первого чтения
    };

    // Переменная длина MIDI. false - вышли за дорожку.
    bool read_varlen(uint32_t& pos, uint32_t end, uint32_t& out) const;
    // Статус события, явный или running; явный канальный становится running.
    // 0 - события нет: дорожка кончилась или вместо статуса мусор.
    uint8_t read_status(uint32_t& pos, uint32_t end, uint8_t& running) const;
    // Тип мета-события (у дампа его нет) и длина тела. false - вышли за
    // дорожку.
    bool read_body(uint32_t& pos, uint32_t end, uint8_t status, uint8_t& type, uint32_t& len) const;
    // Статус и заголовок тела события: pos - на теле, len - его длина (у
    // канального - байты данных). false - события нет или вышли за дорожку.
    bool read_event_head(uint32_t& pos, uint32_t end, uint8_t& running, uint8_t& status, uint8_t& type, uint32_t& len) const;
    // Байт дорожки по курсору (за концом - ноль), курсор вперёд.
    uint8_t take_byte(Track& t) const {
        const uint8_t b = t.pos < t.end ? file_[t.pos] : 0u;
        ++t.pos;
        return b;
    }
    uint8_t track_index(const Track& t) const { return static_cast<uint8_t>(&t - tracks_); }
    // Порция текущего кадра.
    uint8_t* frame_out() const { return work_ + kMidiFrameAt + static_cast<uint32_t>(frame_slot_) * kMidiFrameMax; }
    // Поставить дорожку на следующее событие, прочитав дельту.
    void arm(Track& t);
    // Выдать событие дорожки в порцию. Возвращает false, если не поместилось.
    bool emit(Track& t, uint16_t& n);
    bool emit_meta(Track& t);
    bool emit_sysex(Track& t, uint8_t status, uint32_t at, uint16_t& n);
    bool emit_channel(Track& t, uint8_t status, uint32_t at, uint16_t& n);
    // Шаги кадра: время, хвост дампа, выбор дорожки, блок состояния.
    void advance_clock();
    void send_sysex_tail(uint8_t* out, uint16_t& n);
    uint8_t earliest_track(uint32_t& tick) const;
    void fill_state(bool stop);
    void scan_name(const Track& t, uint8_t* dst) const;
    // Нота взята или снята: держим счёт по клавишам, как это делает карта.
    void key_change(uint8_t note, bool on);
    // Собрать картинку нот в блок состояния.
    void draw_keys();
    // Длина песни: проход по всем дорожкам со счётом задержек. Один раз на
    // файл, своими указателями - рабочие курсоры трогать нельзя.
    uint32_t scan_total_ticks();

    const uint8_t* file_ = nullptr;
    uint8_t* work_       = nullptr;
    uint8_t* state_      = nullptr;
    // Сколько кадров строка дорожки ещё горит. Карта так же гасит свои
    // счётчики по одному за кадр.
    uint8_t blink_[kMidiTracksMax] = {};

    Track tracks_[kMidiTracksMax] = {};
    uint8_t track_count_          = 0;
    uint16_t division_            = 0;
    uint32_t tempo_us_            = 0; // begin ставит умолчание MIDI 500000 (120 долей в минуту)
    // Положение в тиках MIDI, Q16: от опоры, опора переставляется на смене темпа.
    uint64_t tick_base_q16_ = 0;
    uint64_t us_since_base_ = 0;
    uint64_t now_q16_       = 0;
    uint8_t frame_slot_     = 0;
    // Хвост дампа, не влезшего в кадр; отдаётся прежде выбора дорожки. Кадр
    // обрывается на первом непоместившемся событии, поэтому такой дамп один.
    uint8_t sysex_track_ = 0; // kMidiTracksMax - хвоста нет; ставит begin
    uint32_t sysex_left_ = 0;
    bool ready_          = false;
    bool finished_       = false;
    uint32_t events_     = 0;
    uint32_t bytes_out_  = 0;
    // Сколько голосов держит каждую клавишу: нота бывает взята на
    // нескольких каналах разом, и снятие одной гасило бы чужую.
    uint8_t keys_[kMidiKeysMax] = {};
    // Столбики за кадр: собираются по взятым нотам и гаснут отдачей.
    uint8_t bars_[kMidiBars] = {};
    uint32_t skipped_        = 0;
    uint32_t stopped_at_     = 0;
    uint32_t total_ticks_    = 0;
};

} // namespace machine::gs
