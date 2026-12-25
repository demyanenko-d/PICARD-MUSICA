// SPDX-License-Identifier: MIT
#pragma once

// Прогоны PCM банка у sf2bake: вложенные прогоны, выбор кодов Dpcm8 по цене
// в битах, модель сжатия и укладка в зону PCM.

#include <cstdint>
#include <string>
#include <vector>

#include "core/codec/dpcm8.h"
#include "core/midi/bank_codec.h"
#include "core/midi/bank_format.h"

namespace sf2bake {

struct BankRun {
    std::vector<uint8_t> codes; // байт на отсчёт
    // У Raw8 пусто.
    std::vector<soundsinth::codec::dpcm8::Dpcm8Checkpoint> points;
    std::vector<uint8_t> tables; // таблица дельт на страницу PSRAM
    std::vector<int16_t> source; // отсчёты, из которых получены коды
    bool raw8 = false;
    // Из прогона берутся вложенные: их страницы не совпадают с его, поэтому
    // таблица на все страницы одна.
    bool one_table = false;

    // Чем определены отсчёты: сэмпл .sf2, его партнёр по стереопаре, начало и
    // частота. verbatim - отсчёты не пересчитывались: у прогонов с общим
    // концом совпадают один в один.
    int sample     = -1;
    int partner    = -1;
    uint32_t start = 0;
    uint32_t rate  = 0;
    bool verbatim  = false;

    // Вложенный прогон: чей хвост и с какого отсчёта; коды и точки у него
    // полные, как после загрузки.
    int host      = -1;
    uint32_t skip = 0;

    uint32_t length() const { return static_cast<uint32_t>(codes.size()); }
};

// Прогон в PSRAM: тело, добивка до страницы, контрольные точки.
uint32_t resident_bytes(uint32_t length, uint32_t points);
std::vector<uint8_t> resident_image(const BankRun& run);

// Dpcm8 из source: таблица каждой страницы - с наименьшей ошибкой на ней.
void encode_run(BankRun& run);

// Прогоны, которые целиком лежат в другом: ставит им host и skip, хозяева
// перекодируются одной таблицей. Коды вложенных - позже, copy_nested.
void find_nested(std::vector<BankRun>& runs);

// Перевыбор таблиц и кодов: ошибка^2 + trade * шум * биты; шум - у нулевой
// таблицы на том же месте. Биты - по самому банку, несколько проходов.
void trade_noise_for_bits(std::vector<BankRun>& runs, double trade);

// Средний шум против одной нулевой таблицы, дБ.
double noise_change(const std::vector<BankRun>& runs);

// Коды вложенных прогонов из хозяйских. Звать после последнего выбора кодов.
// Возвращает их число: не сошедшийся с хозяином становится обычным.
uint32_t copy_nested(std::vector<BankRun>& runs);

// Частоты по телам Dpcm8, кроме вложенных.
soundsinth::midi::bank::BankModel build_model(const std::vector<BankRun>& runs);

struct PackedZone {
    std::vector<uint8_t> bytes;
    // По прогонам: поля pcm_offset, pcm_packed_bytes и флаги записи сэмпла.
    std::vector<uint32_t> offset;
    std::vector<uint32_t> body_bytes;
    std::vector<uint8_t> flags;
};
// Raw8 лежит как есть: у него своё распределение, а сжатие дало бы 10%.
// Пустая error - успех.
PackedZone pack_runs(const std::vector<BankRun>& runs, const soundsinth::midi::bank::BankModel& model, bool compress, std::string& error);

} // namespace sf2bake
