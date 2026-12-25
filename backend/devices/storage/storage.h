// SPDX-License-Identifier: MIT
#pragma once

// Арбитр носителя: через него к карте обращаются все.
//
// Клиентов два вида: эмуляторы карты (хосты, читают и пишут) и код на МК.
// Хост идёт первым: фоновое чтение перед каждым обращением к носителю
// пропускает его заказы, и очередь решает арбитр, а не клиент. Запись
// платы, утилит и образа - здесь.
//
// Не из ISR: обращение к носителю блокирующее, а обработчики портов
// обязаны возвращаться сразу. При старте зовёт Core0 до запуска Core1
// (storage_init, bank_sd_open), дальше только цикл Core1. В каждый момент
// поток один, поэтому блокировок нет; атомарен только замок писателя - его
// берёт и обработчик шины.

#include <cstdint>

#include "platform/memory.h"
#include "util/service.h"

#include "devices/hal/media.h"
#include "devices/storage/sd_owner.h"

namespace devices::storage {

// Строк кэша чтения, по сектору SRAM; прямое отображение, степень двойки.
// Кэш для повторов (FAT, каталог), задержку прячет упреждение и блочный
// кэш в PSRAM перед ним. 4 строки - 2 КБ. Замер платы: 32 строки
// против 8 - 7.3% попаданий против 6.4%. Другое число - ключом сборки.
#ifndef SOUNDSINTH_STORAGE_CACHE_SECTORS
#define SOUNDSINTH_STORAGE_CACHE_SECTORS 4u
#endif
static_assert((SOUNDSINTH_STORAGE_CACHE_SECTORS & (SOUNDSINTH_STORAGE_CACHE_SECTORS - 1u)) == 0, "the row is found by a remainder: a power of two");
inline constexpr uint32_t kCacheSectors = SOUNDSINTH_STORAGE_CACHE_SECTORS;
// Строка - сектор, номер, носитель, признак.
inline constexpr uint32_t kLineCacheBytes = kCacheSectors * (hal::kSectorBytes + 8u);

// Отдать буфер kLineCacheBytes под построчный кэш. Он нужен, только пока
// нет блочного: его берёт конфигуратор. Без буфера посекторное чтение
// идёт прямо к носителю.
void storage_attach_line_cache(uint8_t* buf);

// --- Блочный кэш: буфер даётся снаружи ---
//
// По два блока каждому носителю - нынешний и упреждающий. Читают подряд,
// поэтому третий блок попаданий не прибавляет: их и так за девяносто
// процентов. Носители не делят блоки: иначе обе стороны карты вытесняли бы
// друг друга.
//
// Память под буфер выделяет вызывающий: слой устройств не знает ни про
// PSRAM, ни про арену, и не зависит от ядра синтезатора.
inline constexpr uint32_t kBlockSectors    = 16; // 8 КБ: у флешки 455 мкс на сектор против 485 при восьми
inline constexpr uint32_t kBlocksPerMedium = 2;  // нынешний и упреждающий
inline constexpr uint32_t kCacheBlockBytes = kBlockSectors * hal::kSectorBytes;
inline constexpr uint32_t kBlockCacheBytes = hal::kMediumCount * kBlocksPerMedium * kCacheBlockBytes;

// Отдать буфер под блочный кэш. bytes меньше kBlockCacheBytes - буфер не
// принимается. Без буфера блочного кэша нет вовсе: чтение идёт посекторно,
// через построчный кэш, если он подключён. to_write - адрес для записи в буфер: у PSRAM запись
// идёт мимо кэша XIP, и его строки перед этим сбрасываются; nullptr - писать
// прямо.
void storage_attach_block_cache(uint8_t* buf, uint32_t bytes, platform::WriteAliasFn to_write);

// Поднять носитель платы (карту). Зовётся один раз при старте;
// повторный вызов сбросит кэш и переинициализирует карту.
bool storage_init();

// Носитель платы: банк .mid и файловая система. Это всегда карта, флешка
// нужна машине как её "SD-карта" и достаётся только эмуляторам. Ответ - из
// снимка носителей.
bool storage_present();
uint32_t storage_sector_count();

// --- Носитель эмулятора карты ---
//
// Хозяев несколько, и смотреть они могут в разное: DivMMC на карту, а
// Z-Controller на флешку, или наоборот. Выбор приходит настройками при
// старте и на ходу не меняется - машина в этот момент думает, что карта у
// неё та же.
//
// Носителя нет физически - эмулятор отвечает "карты нет", а не подставляет
// другой: подмена выглядела бы как чужая файловая система.
// Хозяин - SdOwner, его значение - индекс носителя (kSdOwnerCount
// хозяев). Своей нумерации здесь нет намеренно: она разошлась бы с SdOwner
// молча.

void storage_set_emulator_medium(SdOwner owner, hal::Medium m);
hal::Medium storage_emulator_medium(SdOwner owner);
// Снимок носителя хозяина: наличие, ёмкость, номер.
const hal::MediaState& storage_emulator_state(SdOwner owner);

// Шаг предвыборки: наполнить заказанный блок, если заказ есть. Зовётся
// из свободного времени цикла Core1 и только изнутри sd_spi_task - её
// защита от повторного входа не даёт начать обмен с носителем, пока идёт
// этот: иначе вложенное чтение получило бы отказ занятости.
void storage_prefetch_step();

// То же только для носителя платы - из disk_read. Заказ носителя машины
// остаётся проходу sd_spi_task: ожидание флешки обслуживает шину и зовёт
// sd_spi_task, и обмен с флешкой изнутри disk_read начался бы повторно.
void storage_prefetch_step_board();
bool storage_emulator_read(SdOwner owner, uint32_t lba, uint8_t* dst);

// Сама плата - любой носитель целиком, мимо эмуляторов: FatFs (банк
// .mid, настройки, файлы конфигуратора), утилиты, сторож образа BDI.
// Чтение фоновое: перед обращением к носителю ждущие заказы хоста уходят
// первыми, хост ждёт не дольше одного сектора. Запись обновляет кэш и
// сдвигает storage_changes.
bool storage_tool_read(hal::Medium m, uint32_t lba, uint8_t* dst);
bool storage_tool_write(hal::Medium m, uint32_t lba, const uint8_t* src);
// count секторов подряд одной командой носителю, мимо кэша (утилиты
// конфигуратора: заказов хоста там нет).
bool storage_tool_read_run(hal::Medium m, uint32_t lba, uint32_t count, uint8_t* dst);
// Те же чтение и запись парой для того, кто ведёт носитель через SectorIo:
// проверка тома и сведения о носителе в утилитах.
hal::SectorIo storage_tool_io(hal::Medium m);

// Записи, которые могли переложить файлы на носителе: эмуляторов карты
// (storage_write), FatFs платы и утилит (storage_tool_write). Образ диска
// запоминает
// число при вставке; сдвинулось - участки образа надо сверить заново.
uint32_t storage_changes(hal::Medium m);
// Запись в участки вставленного образа: файлов не перекладывает и
// storage_changes не сдвигает.
bool storage_image_write(hal::Medium m, uint32_t lba, const uint8_t* src);

// Чем пропустить хост вперёд: функция, забирающая его заказы. Ставит цикл
// Core1; пока не поставлена (старт на Core0), фоновое чтение - как обычное.
void storage_set_host_yield(util::ServiceFn fn, void* user);

// Сектор переписан на носителе (любой писатель: хост, BDI, инструменты,
// FatFs, удачно или нет): упреждённые копии у эмуляторов карты больше не
// годны. Ставит эмулятор карты при запуске; слой ниже его не знает.
using SectorWrittenFn = void (*)(hal::Medium m, uint32_t lba);
void storage_on_sector_written(SectorWrittenFn fn);

// Строка здоровья носителя в лог (сбои чтения по причинам). Звать из
// задачи логгера по расписанию.
void storage_log_health();

// Самопроверка при старте: поднять носитель, прочитать сектор 0, напечатать
// сигнатуру и всю таблицу разделов - пустая для хоста то же, что нет карты.
// sector - буфер на kSectorBytes: стек до планировщика короткий. Возвращает,
// поднялся ли носитель; строка без перевода: время старта дописывает
// вызывающий.
bool storage_boot_check(uint8_t* sector);

} // namespace devices::storage
