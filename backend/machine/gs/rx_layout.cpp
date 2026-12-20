// SPDX-License-Identifier: MIT
#include "machine/gs/rx_layout.h"

#include <cstring>

namespace machine::gs {
namespace {

using soundsinth::memory::kPsramPageBytes;
using soundsinth::memory::psram_pages_for;

// Заголовок ProTracker: 20 байт названия, затем 31 запись о сэмплах по 30
// байт; длина сэмпла в словах - байты 22 и 23 записи, старшим вперёд.
constexpr uint32_t kTitleBytes      = 20;
constexpr uint32_t kSampleInfoBytes = 30;
constexpr uint32_t kSampleWordsAt   = 22;
// Метка формата - последние четыре байта заголовка.
constexpr uint32_t kTagAt = RxLayout::kHeaderBytes - 4u;
// Последний номер паттерна в таблице порядка; дальше - конец таблицы.
constexpr uint8_t kPatternMax = 0x7fu;

uint32_t page_up(uint32_t v) {
    return psram_pages_for(v) * kPsramPageBytes;
}

} // namespace

void RxLayout::decide(const uint8_t* p, bool mod) {
    decided_ = true;
    paged_   = false;
    if (!mod) return;
    const uint8_t* const tag = p + kTagAt;
    if (std::memcmp(tag, "M.K.", 4) != 0 && std::memcmp(tag, "M!K!", 4) != 0 && std::memcmp(tag, "4CHN", 4) != 0) return;
    const uint8_t* const order = p + devices::gs::kModOrderTable;
    uint32_t top               = 0;
    bool any                   = false;
    for (uint32_t i = 0; i < devices::gs::kModOrderCount && order[i] <= kPatternMax; ++i) {
        any = true;
        if (order[i] > top) top = order[i];
    }
    if (!any) return;
    for (uint32_t i = 0; i < kSamples; ++i) {
        const uint8_t* const w = p + kTitleBytes + kSampleInfoBytes * i + kSampleWordsAt;
        sample_words_[i]       = static_cast<uint16_t>((w[0] << 8) | w[1]);
    }
    head_bytes_ = kHeaderBytes + (top + 1u) * devices::gs::kPatternBytes;
    paged_      = true;
}

uint32_t RxLayout::place(uint32_t at, uint32_t* room, uint32_t* sample) const {
    if (sample) *sample = kSamples;
    if (!decided_ && at < kHeaderBytes) {
        *room = kHeaderBytes - at;
        return at;
    }
    *room = UINT32_MAX;
    if (!paged_ || at < head_bytes_) {
        if (paged_) *room = head_bytes_ - at;
        return at;
    }
    uint32_t file_at = head_bytes_;
    uint32_t buf_at  = head_bytes_;
    for (uint32_t i = 0; i < kSamples; ++i) {
        const uint32_t len = sample_bytes(i);
        if (sample_words_[i] > kEmptySampleWords) buf_at = page_up(buf_at);
        if (at < file_at + len) {
            *room = file_at + len - at;
            if (sample) *sample = i;
            return buf_at + (at - file_at);
        }
        file_at += len;
        buf_at  += len;
    }
    return buf_at + (at - file_at);
}

} // namespace machine::gs
