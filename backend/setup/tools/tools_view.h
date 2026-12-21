// SPDX-License-Identifier: MIT
#pragma once

// Экраны TOOLS по готовым числам: без носителя и файловой системы.

#include <cstdint>

#include "util/mem_test.h"

#include "devices/hal/media.h"
#include "devices/storage/fat_check.h"

#include "player/audio/test_tone.h"
#include "machine/config/config.h"
#include "setup/tools/info_view.h"
#include "setup/ui/tool_screen.h"

namespace setup::tools {

enum class CheckPhase : uint8_t { Scan, Done, Failed };

struct CheckView {
    CheckPhase phase;
    devices::hal::Medium medium;
    bool present; // носитель есть
    devices::storage::FatVolume vol;
    devices::storage::FatCheck c;
    uint32_t took_ms;
    bool fixed;
    bool fix_failed;
};

void tool_render_check(ui::ToolScreen& scr, const CheckView& k);

// Тест частоты карты: по строке на частоту из kSdSpeedHz.
enum class SpeedState : uint8_t { Wait, Run, Done, NoHighSpeed };

struct SpeedRow {
    SpeedState state;
    bool differs;    // данные не те, что на первой частоте без сбоев
    uint32_t errors; // сбоев обмена и неудачных чтений
    uint32_t kbps;   // чтение пачками, КиБ/с
};

struct SpeedView {
    bool present; // карта есть
    bool running;
    bool stopped;    // прерван ESC
    uint8_t setting; // частота в настройках
    uint32_t done;   // чтений сделано и всего
    uint32_t total;
    SpeedRow rows[machine::config::kSdSpeedCount];
};

void tool_render_speed(ui::ToolScreen& scr, const SpeedView& v);

// Проверка USB HID: по две строки на интерфейс.
struct HidRow {
    uint8_t addr;
    uint8_t idx;
    uint8_t role; // platform::kUsbRole*, 0 - не взят
    bool boot;
    uint16_t vid;
    uint16_t pid;
    uint16_t top_page;
    uint16_t top_usage;
    uint16_t last_len; // 0 - отчётов ещё не было
    bool decoded;
    int32_t x; // мышь - приращение, геймпад - значение оси
    int32_t y;
    uint16_t buttons; // разряд на кнопку карты
    uint8_t keys[2];  // клавиатура: модификаторы и первый код
};

inline constexpr uint32_t kHidRows = 6;

enum class HidSave : uint8_t { None, Saved, Failed };

struct HidView {
    uint8_t count;
    HidRow rows[kHidRows];
    HidSave save;
};

void tool_render_hid(ui::ToolScreen& scr, const HidView& v);

// Байты строкой шестнадцатеричных пар "12 AB "; не больше, чем влезает в
// cap с нулём на конце.
void hex_text(char* out, uint32_t cap, const uint8_t* p, uint32_t n);

// Тест PSRAM: сетка подбора частоты и сдвига выборки, затем весь чип.
enum class PsramCell : uint8_t { Wait, Run, Pass, Fail };
enum class PsramPhase : uint8_t { Idle, Search, Full, Done, Stopped };
inline constexpr uint32_t kPsramRxFirst = 1; // RXDELAY 1..7
inline constexpr uint32_t kPsramRxCells = machine::config::kPsramRxMax;

struct PsramView {
    PsramPhase phase;
    bool nonstop; // полный тест по кругу до ESC
    uint32_t sys_hz;
    uint32_t chip_bytes;
    uint8_t now_div; // тайминг с загрузки
    uint8_t now_rx;
    PsramCell grid[machine::config::kPsramClockCount][kPsramRxCells];
    bool has_best;
    uint8_t best_clock; // номер в kPsramClockDiv
    uint8_t best_rx;
    uint8_t full_div; // тайминг полного теста
    uint8_t full_rx;
    util::MemStep step;
    uint32_t permille;
    uint32_t passes; // полных проходов без ESC
    uint32_t errors;
    uint32_t bad_bits;
    util::MemFault first;
};

void tool_render_psram(ui::ToolScreen& scr, const PsramView& v);

// Проверка звукового выхода: строки параметров (номер - строка экрана) и
// курсор.
enum AudioRow : uint8_t { kAudioSignal, kAudioFreq, kAudioLevel, kAudioChannels, kAudioRows };

struct AudioView {
    player::audio::ToneParams p;
    uint8_t row;
    bool on;
};

void tool_render_audio(ui::ToolScreen& scr, const AudioView& v);

} // namespace setup::tools