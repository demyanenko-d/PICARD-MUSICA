// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "core/io/memory_byte_source.h"
#include "player/load/progressive_loader.h"
#include "player/load/session_loader.h"

#include "app.h"

namespace pc::app {

// --- Загрузка как на плате (--board-load) ---
//
// Состояние между блоками рендера: план и очередь (player::load::ProgressiveLoader),
// позиция и занятые голосами сэмплы (наблюдатель тика движка, как
// publish_tick_state у платы), бюджет байтов по скорости источника.
struct BoardLoad {
    player::load::ProgressiveLoader pl;
    uint16_t plan_mem[3 * player::load::kProgressiveMaxSamples]                  = {};
    player::load::TrackFormat format                                             = player::load::TrackFormat::None;
    soundsinth::memory::TrackMemory* mem                                         = nullptr;
    soundsinth::model::Song* song                                                = nullptr;
    soundsinth::io::MemoryByteSource* src                                        = nullptr;
    uint16_t order_pos                                                           = 0;
    std::atomic<uint32_t> in_use_bits[player::load::kProgressiveMaxSamples / 32] = {};
    uint32_t total_frames                                                        = 0;
    bool position_goes_back                                                      = false;
    double bytes_per_frame                                                       = 0.0;
    double budget_bytes                                                          = 0.0;
    uint16_t prefetch_count                                                      = 0;
    uint16_t prefetch_failed                                                     = 0;
    uint32_t loaded_bg                                                           = 0; // догружено под звук
    uint32_t late                                                                = 0; // из них - после позиции первой ноты
    uint32_t late_positions                                                      = 0; // суммарное опоздание, в позициях order
    uint32_t done_at_frame                                                       = 0; // когда план кончился (0 - не кончился)
    uint32_t frames                                                              = 0;
    // Молчащие ноты по позициям order: на какой позиции песни движок не
    // нашёл сэмпла. Снимается по приросту счётчика движка за кусок рендера.
    const soundsinth::engine::TrackerEngine* engine = nullptr;
    uint32_t last_miss                              = 0;
    uint32_t miss_by_pos[256]                       = {};
};

bool board_prepare(const AppArgs* args, std::vector<uint8_t>& file_bytes, soundsinth::memory::TrackMemory& mem, soundsinth::model::Song& song,
                   const char** error_out, BoardLoad& b);
void board_tick_observer(void* user, uint16_t order_pos, const uint16_t* indices, uint8_t count);
void board_per_block(void* user, uint32_t frames);
// Сводка после рендера: чего трек не дождался.
void board_report(const BoardLoad& board, const soundsinth::engine::TrackerEngine& engine);

} // namespace pc::app
