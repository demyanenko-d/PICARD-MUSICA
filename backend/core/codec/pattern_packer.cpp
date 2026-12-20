// SPDX-License-Identifier: MIT
#include "core/codec/pattern_packer.h"

#include <cstring>

#include "platform/compiler.h"
#include "util/le_bytes.h"

#include "core/codec/pattern_cell_codec.h"

namespace soundsinth::codec {

#if SOUNDSINTH_TEST_COUNTERS
uint32_t g_max_dict_bytes    = 0;
uint32_t g_max_rows_bytes    = 0;
uint32_t g_max_dict_cells    = 0;
uint32_t g_max_pattern_bytes = 0;
uint32_t g_max_pack_bytes    = 0;
uint32_t g_dict_compares     = 0;
#endif

PatternPacker::PatternPacker(uint8_t* buffer, uint32_t buffer_size, uint16_t row_count, uint8_t channel_count)
    : buffer_(buffer)
    , buffer_size_(buffer_size)
    , row_count_(row_count)
    , channel_count_(channel_count) {
    const uint32_t header_size = row_offset_pos(row_count_);
    write_cursor_              = header_size;
    ok_                        = header_size + kHeadsBytes <= buffer_size_;
    if (!ok_) return;
    dict_cursor_ = buffer_size_ - kHeadsBytes;
    std::memset(heads(), 0xff, kHeadsBytes); // все цепочки пусты (kDictFull)
}

bool PatternPacker::cell_is_active(const model::PatternCell& c) {
    return c.note != model::kNoteNone || c.instrument != 0 || c.volume.type != model::VolumeColumnType::None || c.effect.type != model::Effect::None;
}

uint16_t PatternPacker::dict_lookup_or_insert(const model::PatternCell& cell) {
    // Смещения в блоке 16-битные, буфер не больше 64 КБ: индекс kDictFull
    // недостижим.
    static_assert(65536u / kEncodedCellBytes < kDictFull, "the dictionary index fits 16 bits");
    uint8_t encoded[kEncodedCellBytes];
    encode_cell(cell, encoded);

    // Запись сравнивается словом и полусловом, а не memcmp: вызов memcmp
    // через винир с проверкой выравнивания стоит около 40 тактов. Записи
    // уникальны, поэтому найденный индекс тот же, что при побайтовом
    // сравнении. Запись выровнена на 2, а не на 4: читается memcpy.
    static_assert(kEncodedCellBytes == 6, "the comparison below is a word and a half-word");
    uint32_t key_lo;
    uint16_t key_hi;
    std::memcpy(&key_lo, encoded, 4);
    std::memcpy(&key_hi, encoded + 4, 2);
    uint8_t* const head = heads() + hash_of(key_lo, key_hi) * 2u;
    uint16_t k;
    std::memcpy(&k, head, 2);
    while (k != kDictFull) {
        const uint8_t* const e = dict_entry(k);
        uint32_t lo;
        uint16_t hi;
        std::memcpy(&lo, e, 4);
        std::memcpy(&hi, e + 4, 2);
#if SOUNDSINTH_TEST_COUNTERS
        ++g_dict_compares;
#endif
        if (lo == key_lo && hi == key_hi) return k;
        std::memcpy(&k, e + kEncodedCellBytes, 2);
    }

    if (dict_cursor_ < write_cursor_ + kPackEntryBytes) return kDictFull;
    dict_cursor_     -= kPackEntryBytes;
    uint8_t* const e  = buffer_ + dict_cursor_;
    std::memcpy(e, encoded, kEncodedCellBytes);
    std::memcpy(e + kEncodedCellBytes, head, 2); // прежняя голова - следующая в цепочке
    std::memcpy(head, &dict_count_, 2);
    return dict_count_++;
}

bool PatternPacker::add_row(const model::PatternCell* cells) {
    if (!ok_ || rows_written_ >= row_count_) {
        ok_ = false;
        return false;
    }

    uint64_t mask         = 0;
    uint32_t active_count = 0;
    for (uint8_t ch = 0; ch < channel_count_; ++ch) {
        if (cell_is_active(cells[ch])) {
            mask |= (uint64_t{1} << ch);
            ++active_count;
        }
    }
    const uint32_t table_pos = row_offset_pos(rows_written_);

    // Пустые строки паттерна делят одно тело: читатель идёт только по
    // таблице смещений. У трекерных форматов пустых строк 14-15%.
    if (active_count == 0 && empty_row_offset_ != 0) {
        util::put_le16(buffer_ + table_pos, empty_row_offset_);
        ++rows_written_;
        return true;
    }

    const uint32_t required = kRowMaskBytes + active_count * kCellIndexBytes;

    if (write_cursor_ + required > dict_cursor_) {
        ok_ = false;
        return false;
    }

    // Место под всю строку (маска и индексы) резервируется до вставок в
    // словарь, иначе вставка откусила бы ещё не записанное место строки.
    const uint32_t row_start = write_cursor_;
    write_cursor_            = row_start + required;
    if (active_count == 0) empty_row_offset_ = row_start;

    util::put_le16(buffer_ + table_pos, row_start);
    if (!write_row_body(row_start, mask, cells)) {
        ok_ = false;
        return false;
    }
    ++rows_written_;
    return true;
}

bool PatternPacker::write_row_body(uint32_t row_start, uint64_t mask, const model::PatternCell* cells) {
    for (uint32_t b = 0; b < kRowMaskBytes; ++b) {
        buffer_[row_start + b] = static_cast<uint8_t>((mask >> (b * 8)) & 0xffu);
    }
    uint32_t idx_pos = row_start + kRowMaskBytes;
    for (uint8_t ch = 0; ch < channel_count_; ++ch) {
        if (!(mask & (uint64_t{1} << ch))) continue;
        const uint16_t idx = dict_lookup_or_insert(cells[ch]);
        if (idx == kDictFull) return false;
        util::put_le16(buffer_ + idx_pos, idx);
        idx_pos += kCellIndexBytes;
    }
    return true;
}

uint32_t PatternPacker::finish(memory::PsramStore& psram) {
    if (!ok_) {
        return memory::kPsramAllocFailed;
    }

    const uint32_t dict_bytes = dict_count_ * kEncodedCellBytes;
#if SOUNDSINTH_TEST_COUNTERS
    const uint32_t pack_bytes = write_cursor_ + (buffer_size_ - dict_cursor_);
    if (pack_bytes > g_max_pack_bytes) g_max_pack_bytes = pack_bytes;
#endif

    // Записи лежат от новых к старым по kPackEntryBytes, индексы в строках -
    // в порядке вставки. Сначала записи сжимаются до kEncodedCellBytes к
    // головам: запись k встаёт не ниже своего места, ещё не прочитанные
    // лежат ниже. Затем разворот (index * 6 от начала словаря - нужная
    // запись) и сдвиг к строкам.
    uint8_t* const top = heads();
    for (uint32_t k = 0; k < dict_count_; ++k) {
        std::memmove(top - (k + 1u) * kEncodedCellBytes, dict_entry(k), kEncodedCellBytes);
    }
    uint8_t* const first = top - dict_bytes;
    for (uint32_t k = 0; k < dict_count_ / 2u; ++k) {
        uint8_t* a = first + k * kEncodedCellBytes;
        uint8_t* b = first + (dict_count_ - 1u - k) * kEncodedCellBytes;
        uint8_t tmp[kEncodedCellBytes];
        std::memcpy(tmp, a, kEncodedCellBytes);
        std::memcpy(a, b, kEncodedCellBytes);
        std::memcpy(b, tmp, kEncodedCellBytes);
    }

    const uint32_t dict_offset = write_cursor_; // от начала паттерна
    std::memmove(buffer_ + write_cursor_, first, dict_bytes);

    util::put_le16(buffer_ + kDictOffsetPos, dict_offset);

    const uint32_t total_size = dict_offset + dict_bytes;
#if SOUNDSINTH_TEST_COUNTERS
    // Словарь меряется отдельно: строки могли бы писаться в PSRAM сразу,
    // словарю нужен произвольный доступ в SRAM.
    if (dict_bytes > g_max_dict_bytes) g_max_dict_bytes = dict_bytes;
    if (write_cursor_ > g_max_rows_bytes) g_max_rows_bytes = write_cursor_;
    if (dict_count_ > g_max_dict_cells) g_max_dict_cells = dict_count_;
    if (total_size > g_max_pattern_bytes) g_max_pattern_bytes = total_size;
#endif
    const uint32_t offset = memory::psram_track_alloc(psram, total_size);
    if (offset == memory::kPsramAllocFailed) {
        return offset;
    }
    std::memcpy(memory::psram_track_ptr(psram, offset), buffer_, total_size);
    return offset;
}

} // namespace soundsinth::codec
