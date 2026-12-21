// SPDX-License-Identifier: MIT
#pragma once

// Трек в памяти: память трека, банки, песня. Общие для обоих ядер.

#include <atomic>
#include <cstdint>

#include "core/midi/bank_reader.h"
#include "core/model/song.h"
#include "core/memory/track_memory.h"

#include "player/player.h"

namespace player::state {

// Глобальная: десятки КБ (page_next - 16 КБ), больше стеков обоих ядер;
// создаётся один раз до запуска Core1.
inline constexpr auto& g_track_memory = detail::g_track_memory;

// Банк инструментов для .mid: вид на таблицы во флеше (по XIP) или в
// хвосте PSRAM (банк с карты), без копирования. Таблицы после открытия не
// пишет никто, читают оба ядра. bank_make_resident - только Core1: он
// зовёт обслуживание шины и карты этого ядра (g_bank.serve), страницы
// выделяет один писатель.
extern soundsinth::midi::bank::Bank g_bank;
// Банк во флеше - для живого MIDI: сэмплы подгружаются в PSRAM отсюда, не
// с карты. Открывается при старте всегда, независимо от g_bank.
extern soundsinth::midi::bank::Bank g_flash_bank;
// Оба банка открыты (banks_open на Core1, через сотни мс после старта
// Core0): до этого "банка нет" ничего не значит. release после полей банков.
extern std::atomic<bool> g_banks_ready;
inline constexpr auto& g_song = detail::g_song;

} // namespace player::state
