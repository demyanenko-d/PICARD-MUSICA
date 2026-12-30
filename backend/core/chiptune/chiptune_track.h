// SPDX-License-Identifier: MIT
#pragma once

// Модуль звукового чипа -> плеер VGM. Трекерные модули и записи регистров
// переводятся в журнал VGM при загрузке: песня, ещё раз петля (развёрнута:
// огибающая и шум на втором проходе в той же фазе) и затухание. .ay, KSS,
// SAP и SNDH играются эмулятором процессора по ходу игры.

#include <atomic>
#include <cstdint>

#include "util/service.h"

#include "core/io/byte_source.h"
#include "core/memory/track_memory.h"
#include "core/vgm/vgm.h"

namespace soundsinth::chiptune {

// Сколько байт начала файла нужно sniff().
inline constexpr uint32_t kHeadBytes = 512;
// Файл длиннее не берётся. Трекерные модули - до 96 КБ (пара PT3 по
// 0xC000 и подвал), длиннее бывают записи регистров: TFD до 332 КБ в
// коллекции, SNDH с отсчётами DMA - до 1.67 МБ.
inline constexpr uint32_t kMaxFile = 1u << 21;
// Модуль внутри файла (песня, слитая с проигрывателем Z80, файл с
// заголовком перед модулем) сеанс ищет в файлах не длиннее: всё вместе
// умещается в 64 КБ памяти Z80.
inline constexpr uint32_t kSearchMax = 1u << 16;

// Приёмы на AY/YM, найденные по ходу игры (Track::tricks): громкость
// канала таймером - прямоугольник (SID) или отсчёты (цифра), огибающая
// таймером (sync-buzzer).
inline constexpr uint32_t kTrickSid    = 1;
inline constexpr uint32_t kTrickDigi   = 2;
inline constexpr uint32_t kTrickBuzzer = 4;
// Частота чипа пересчитана: периоды в файле - не под машину-источник (MYM
// под MYMPlay). Не приём, а отметка для хоста.
inline constexpr uint32_t kTrickRecalc = 8;
// Звук помимо чипов журнала: динамик GTIA у SAP (запись CONSOL в журнале).
inline constexpr uint32_t kTrickSpeaker = 16;

// head - начало файла (до kHeadBytes), size - длина файла.
bool sniff(const uint8_t* head, uint32_t head_bytes, uint32_t size);

struct Conversion;

struct Track {
    vgm::Player* player = nullptr;
    // Журнал ещё пишется: шаги convert_step, пока вернут true. До конца frames
    // и log_bytes - нули, длина плеера неизвестна.
    Conversion* conversion = nullptr;
    char format[4]         = {}; // метка формата для хоста: PT3, COP
    uint16_t version       = 0;  // версия трекера цифрами BCD: 0x370 - 3.7, у COP 1.0
    uint32_t frames        = 0;  // кадров трека по его частоте кадров (не всегда 50 Гц)
    uint32_t log_bytes     = 0;
    uint32_t at            = 0;       // начало модуля в файле или упакованного блока
    const char* packer     = nullptr; // чем упакован, nullptr - ничем
    // Отметки kTrick*: у эмулируемой машины растут по ходу игры (пишет поток
    // рендера), у MYM - kTrickRecalc; nullptr - отметок нет.
    const std::atomic<uint32_t>* tricks = nullptr;
    // kTrickRecalc: частота машины-источника, Гц (периоды пересчитаны с неё).
    uint32_t origin_hz = 0;
    // Частота кадров машины в сотых Гц (4883 - Пентагон); 0 - из журнала.
    uint32_t frame_centi_hz = 0;
};

// Сбрасывает mem и кладёт в неё трек. false - отказ, причина в error.
// layout - раскладка каналов (config::AyStereo), ym - уровни YM2149;
// service (может быть nullptr) зовётся во время перевода в журнал.
// search - модуль ищется по подписи по всему файлу; не нашёлся - false,
// а error не тронут.
// Песня от хоста (плейлист m3u): номер, длина и затухание после неё, секунды.
// .ay, KSS, SAP, SNDH; номер с 0. kAuto - песня по умолчанию (у KSS - подбор).
struct SongPick {
    static constexpr uint16_t kAuto = 0xffff;
    uint16_t song                   = kAuto;
    uint16_t seconds                = 0; // 0 - длина формата
    uint8_t fade                    = 0;
};

bool load_track(io::ByteSource src, memory::TrackMemory& mem, uint8_t layout, bool ym, Track& out, const char** error, util::ServiceFn service = nullptr,
                void* user = nullptr, bool search = false, const SongPick& pick = {});
// То же, но модуль OPL готов с первыми секундами журнала: дальше его пишет
// convert_step, пока out.conversion не nullptr.
bool load_track_start(io::ByteSource src, memory::TrackMemory& mem, uint8_t layout, bool ym, Track& out, const char** error, util::ServiceFn service = nullptr,
                      void* user = nullptr, bool search = false, const SongPick& pick = {});

// Перевод модуля по ходу игры, в арене трека: пишет Core1, играет Core0.
struct Conversion {
    Track track; // к концу перевода - с длиной
    bool (*step)(Conversion& c) = nullptr;
};
// Ещё кусок журнала; false - он весь, дальше не звать.
inline bool convert_step(Conversion& c) {
    return c.step(c);
}

} // namespace soundsinth::chiptune
