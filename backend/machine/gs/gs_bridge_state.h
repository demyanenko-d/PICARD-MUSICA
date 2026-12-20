// SPDX-License-Identifier: MIT
#pragma once

// Состояние эмуляции General Sound: общее для моста, разбора принятого и
// сводки журнала, больше ни для кого.

#include <atomic>
#include <cstdint>

#include "core/memory/psram_store.h"

#include "devices/gs/gs_device.h"

#include "machine/gs/midi_sched.h"
#include "machine/gs/rx_layout.h"

namespace machine::gs::bridge {

// --- Приём потока ---
//
// Байты приходят по одному из прерывания записи в порт, а при непустой
// очереди команд - из её разбора в основном потоке; кольцо пишет кто-то
// один из них. В PSRAM оттуда класть нельзя: запись через кэшируемый
// алиас, а прерывание должно быть коротким. В ISR - только кольцо в SRAM,
// в PSRAM перекладывает основной поток.
//
// Кольцо 4 КБ при темпе Z80 61 такт на байт - запас около 70 мс на 3.5 МГц
// (17 мкс на байт) и около 18 мс на 14 МГц.
constexpr uint32_t kRingBytes = 4096;
constexpr uint32_t kRingMask  = kRingBytes - 1;
static_assert((kRingBytes & kRingMask) == 0, "the receive ring is a power of two");
struct RxRing {
    uint8_t ring[kRingBytes] = {};
    volatile uint32_t head   = 0; // пишет приём байта
    volatile uint32_t tail   = 0; // читает основной поток
    volatile uint32_t full   = 0; // сколько байт потеряно на переполнении
    // Снимок счётчика на начале модуля: разность говорит, что в этом модуле
    // дыра.
    volatile uint32_t full_at_begin = 0;
    uint32_t len                    = 0;     // сколько уже переложено в PSRAM
    bool overflow                   = false; // модуль не влез в буфер
    // Просьба бросить принятое: снимок головы кольца.
    volatile uint32_t drop_head = 0;
    volatile bool drop_req      = false;
};

// Память GS - отмеченные блоки распределителя, смена трека их не отбирает:
//  - область эффектов, пока говорит плеер GS;
//  - приём: куда ложится поток модуля или файла .mid, 896 КБ;
//  - принятый модуль: приём после разбора, ужатый до длины модуля. Из него
//    резидент получает паттерны; живёт, пока не разобран следующий.
// Первый резерв берёт эффекты и приём разом; приём под следующий модуль -
// из свободных страниц, под играющим прежним.
struct Memory {
    soundsinth::memory::PsramBlock fx;
    soundsinth::memory::PsramBlock rx;
    soundsinth::memory::PsramBlock live;
    volatile bool wanted    = false; // ставит начало потока
    volatile bool rx_wanted = false; // поток модуля или .mid ждёт приёма
    // Взят ли запрет сборки движка: берётся вместе с областью и разбором
    // модуля, снимается, когда принимать и разбирать больше нечего.
    bool engine_build_locked = false;
    // Отказ в резерве печатается один раз: опрос идёт на каждом витке Core1.
    bool refused               = false;
    volatile bool reserve_hold = false; // плеер придержан битом занятости до резерва
};

// У исходной карты под эффекты отведено 112 КБ, игры заливают единицы
// сэмплов; 128 КБ с запасом. Приёму 896 КБ - четырёхканальному MOD этого
// много больше, чем нужно.
constexpr uint32_t kFxAreaBytes = 128u * 1024u;
constexpr uint32_t kBufferBytes = soundsinth::memory::kGsReceiveBytes - kFxAreaBytes; // потолок файла

// Своё кольцо под сэмплы, а не общее с модулем. Общее потребовало бы метить
// байты принадлежностью: пока основной поток доберётся до кольца, поток
// успевает смениться, и хвост сэмпла ушёл бы в модуль. Цена разделения -
// 2 КБ SRAM, приём модуля не меняется.
constexpr uint32_t kFxRingBytes = 2048;
constexpr uint32_t kFxRingMask  = kFxRingBytes - 1;
static_assert((kFxRingBytes & kFxRingMask) == 0, "the effect ring is a power of two");

// Рабочая область проигрывателя MIDI - в хвосте той части, куда ложится
// файл: имена дорожек, справка и две порции кадра. Файл длиннее kMidiWorkAt
// не принимается.
constexpr uint32_t kMidiWorkBytes = 4096;
constexpr uint32_t kMidiWorkAt    = kBufferBytes - kMidiWorkBytes;
static_assert(kMidiWorkBytes >= gs::kMidiWorkSize, "the MIDI work area is smaller than its layout");

// Принятое ждёт разбора в основном потоке.
struct Parse {
    volatile bool midi_stream  = false; // идёт приём .mid, а не модуля
    volatile bool midi_pending = false; // .mid принят
    uint32_t midi_len          = 0;
    volatile bool load_pending = false; // модуль принят, #D2 пришёл
    // Последний модуль разобран: #31 есть что запускать. После отказа песня
    // в памяти недогружена, собирать из неё движок нельзя. Снимает #D2 (от
    // него до итога разбора #31 ничего не запускает), ставит finish_module.
    volatile bool module_ready = false;
    // Модуль запущен #31/#65 хоть раз: до этого он, как на карте, молчит, и
    // #33 запускает его с начала.
    volatile bool module_started = false;
    // Сколько потоков модуля и .mid начато. Поток, начатый во время
    // разбора, делает итог разбора устаревшим: module_ready не ставится.
    volatile uint32_t streams_begun = 0;
    // Сбросы карты (#F3/#F4 и сброс машины). Разбор идёт сотни
    // миллисекунд, и сброс посреди него отменяет итог: машина после сброса
    // не должна услышать модуль, принятый до него.
    volatile uint32_t resets = 0;
};

// Приём - файл и добивка раскладки: потолок файла раскладка не уменьшает.
constexpr uint32_t kRxBytes = kBufferBytes + RxLayout::kPadBytes;

// Счётчики журнала.
struct Stats {
    uint32_t writes_cmd = 0;
    uint32_t writes_dat = 0;
    // Записей в GSDAT на начало потока. Разница с концом - сколько байт
    // машина подала в порт за модуль, и это единственное число, снятое до
    // автомата: по нему недобор делится на "прислали мало" и "потеряли у
    // себя".
    uint32_t writes_dat_at_begin = 0;
    uint32_t reads_dat           = 0;
    uint32_t module_loads        = 0;
    uint32_t module_fails        = 0;
    // Отказы: потеря в кольце - дыра посреди модуля, переполнение - обрезанный
    // модуль, недобор по заголовкам - байт, пропавший в очереди записи шины.
    // Сумма меньше module_fails на пустой приём и неразобранный модуль.
    uint32_t fails_lost     = 0;
    uint32_t fails_overflow = 0;
    uint32_t fails_short    = 0;
    // Приём модуля от первого байта до #D2: пик заполнения кольца,
    // наибольший промежуток между переносами в PSRAM при идущем потоке и снимок
    // счётчика потерь шины (разность - в строку модуля).
    bool module_started        = false;
    uint32_t ring_peak         = 0;
    uint32_t drain_gap_max_us  = 0;
    uint32_t last_drain_us     = 0;
    uint32_t pio_lost_at_start = 0;
};

// Поток сэмпла эффекта (#38/#3E): байты идут в область эффектов, разбор не
// заводится.
struct FxRx {
    uint8_t ring[kFxRingBytes] = {};
    volatile uint32_t head     = 0;     // пишет приём байта
    volatile uint32_t tail     = 0;     // читает основной поток
    volatile uint8_t handle    = 0;     // чей поток открыт, 0 - не сэмпл
    volatile uint32_t received = 0;     // байт в текущем сэмпле
    volatile bool torn         = false; // байт потерян: сэмпл негодный целиком
    uint32_t at                = 0;     // смещение текущего сэмпла в области
    uint32_t alloc             = 0;     // занято под сэмплы
    uint32_t write             = 0;     // куда пишет основной поток; догоняет alloc
    uint32_t loaded            = 0;     // сэмплов принято за сеанс
    uint32_t lost              = 0;     // сэмплов потеряно: не влезли или рвались
    uint32_t written           = 0;     // байт переложено в PSRAM
    // Сколько байт области уже в PSRAM: запуск эффекта ждёт байтов сэмпла.
    // Пишет только этот поток - перенос и сброс; сброс посреди переноса
    // не случается.
    std::atomic<uint32_t> ready{0};
};

// Очередь записей в порты. Обработчик порта кладёт байт и взводит разряд
// состояния: команды - D0, данных - D7. Разбирает основной поток, по
// порядку прихода; запись уходит из очереди после своего разбора, и пока
// очередь не пуста, обработчик автомат не трогает. Байт открытого потока
// идёт мимо очереди, в кольцо приёма.
constexpr uint32_t kBusQueueLen = 32;
constexpr uint16_t kBusCommand  = 0x100u; // запись в регистр команд, иначе - данных
static_assert((kBusQueueLen & (kBusQueueLen - 1)) == 0, "the bus queue is a power of two");
struct BusQueue {
    uint16_t entries[kBusQueueLen] = {};
    volatile uint32_t head         = 0; // пишет обработчик
    volatile uint32_t tail         = 0; // пишет основной поток
    volatile uint32_t cmd_in       = 0; // счёт по регистрам: пришло - обработчик,
    volatile uint32_t dat_in       = 0; // разобрано - основной поток
    volatile uint32_t cmd_out      = 0;
    volatile uint32_t dat_out      = 0;
    volatile uint32_t pub_seq      = 0; // обработчик менял клетки портов
    volatile uint8_t status_out    = 0; // состояние автомата на последней публикации
    uint32_t lost                  = 0; // записей мимо полной очереди
};

extern devices::gs::GsDevice s_dev;
extern RxRing s_rx;
extern Memory s_mem;
extern MidiSched s_midi;
extern Parse s_parse;
extern RxLayout s_lay;
extern Stats s_stats;
extern FxRx s_fxrx;
extern BusQueue s_busq;

// Запрет сборки движка: берёт мост со сносом трека и разбор модуля.
inline void lock_engine_build() {
    s_mem.engine_build_locked = true;
}
// Приёмный буфер в PSRAM.
uint8_t* gs_buffer();
// Принятый модуль больше не нужен.
void drop_live();
// Обслужить шину и разобрать очередь записей в порты.
void serve_bus();
// Кольцо приёма - в PSRAM.
void drain_ring();
// Снять удержание разбора у автомата, если разбирать больше нечего.
void release_parse_hold();

// Итог потока модуля и файла .mid: разбор и строки журнала.
void finish_module();
void finish_midi();

} // namespace machine::gs::bridge
