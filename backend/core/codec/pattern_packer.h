// SPDX-License-Identifier: MIT
#pragma once

// Упаковщик паттернов, сжатый формат:
//
//   [2 байта]             смещение словаря от начала паттерна
//   [rowCount x 2 байта]  смещения начала строк
//   [строки]              на строку: 8 байт маски активных каналов +
//                          N x 2 байта индексов в словарь (N = popcount);
//                          все пустые строки паттерна - одно тело
//   [словарь]             uniqueCells x 6 байт (PatternCell)
//
// Однопроходный: строка пакуется по мере разбора. Буфер растёт с двух
// концов: таблица и строки от начала, словарь от конца; finish() сдвигает
// словарь к строкам и копирует блок в PSRAM.

#include <cstdint>

#include "core/codec/pattern_cell_codec.h"
#include "core/config.h"
#include "core/model/song.h"
#include "core/memory/psram_store.h"

namespace soundsinth::codec {

#if SOUNDSINTH_TEST_COUNTERS
// Только в сборке ПК. Максимумы за прогон: сколько байт заняли словарь и
// строки на самом тяжёлом паттерне; весь блок паттерна (заголовок, строки,
// словарь) - столько занимает буфер упаковки.
extern uint32_t g_max_dict_bytes;
extern uint32_t g_max_rows_bytes;
extern uint32_t g_max_dict_cells;
extern uint32_t g_max_pattern_bytes;
// Пик буфера во время упаковки: строки, словарь с цепочками и головы хеша.
extern uint32_t g_max_pack_bytes;
// Сравнений записей словаря за прогон: шагов по цепочке хеша.
extern uint32_t g_dict_compares;
#endif

class PatternPacker {
public:
    // buffer/buffer_size - временный буфер PatternPack (kPatternPackBufferBytes).
    // row_count/channel_count известны из заголовка паттерна до первой ячейки.
    PatternPacker(uint8_t* buffer, uint32_t buffer_size, uint16_t row_count, uint8_t channel_count);

    // cells - ровно channel_count элементов строки, по каналам. Активная
    // ячейка - не полностью пустая (не note == kNoteNone && instrument == 0
    // && volume.type == None && effect.type == None). false - переполнение
    // буфера (ok()), вызывающий прекращает добавление строк.
    bool add_row(const model::PatternCell* cells);

    bool ok() const { return ok_; }

    // Сдвигает словарь к строкам и копирует блок в данные трека в PSRAM.
    // kPsramAllocFailed - блок не собран (ok() == false, переполнен
    // рабочий буфер в SRAM) или переполнены данные трека в PSRAM; причину
    // различает ok().
    uint32_t finish(memory::PsramStore& psram);

private:
    static bool cell_is_active(const model::PatternCell& c);

    // Ищет cell в словаре по цепочке своего хеша, не нашёл - вставляет
    // (словарь растёт на kPackEntryBytes к началу буфера). Возвращает индекс
    // в порядке появления; словарь не пересортировывается, поэтому индексы,
    // выданные раньше, не меняются. kDictFull - переполнение буфера.
    static constexpr uint16_t kDictFull = 0xffffu;
    uint16_t dict_lookup_or_insert(const model::PatternCell& cell);

    // Хвост буфера на время упаковки: kHashHeads голов цепочек (индекс
    // последней записи с этим хешем, kDictFull - нет), под ними словарь:
    // запись - ячейка kEncodedCellBytes и индекс предыдущей записи цепочки.
    // finish сжимает записи до kEncodedCellBytes.
    static constexpr uint32_t kHashBits       = 7;
    static constexpr uint32_t kHashHeads      = 1u << kHashBits;
    static constexpr uint32_t kHeadsBytes     = kHashHeads * 2u;
    static constexpr uint32_t kPackEntryBytes = kEncodedCellBytes + 2u;
    static uint32_t hash_of(uint32_t key_lo, uint16_t key_hi) { return ((key_lo ^ key_hi) * 2654435761u) >> (32u - kHashBits); }
    uint8_t* heads() { return buffer_ + buffer_size_ - kHeadsBytes; }

    // Запись словаря с индексом вставки k на время упаковки: новые ближе к
    // началу буфера.
    uint8_t* dict_entry(uint32_t k) { return heads() - (k + 1u) * kPackEntryBytes; }

    // Маска и индексы строки с row_start; false - переполнение словаря.
    bool write_row_body(uint32_t row_start, uint64_t mask, const model::PatternCell* cells);

    uint8_t* buffer_;
    uint32_t buffer_size_;
    uint16_t row_count_;
    uint8_t channel_count_;

    uint32_t write_cursor_; // растёт вперёд от конца таблицы смещений: строки
    uint32_t dict_cursor_;  // растёт назад от buffer_size_: словарь
    uint16_t dict_count_       = 0;
    uint16_t rows_written_     = 0;
    uint32_t empty_row_offset_ = 0; // тело первой пустой строки, 0 - ещё не было (0 занят заголовком)
    bool ok_                   = true;
};

} // namespace soundsinth::codec
