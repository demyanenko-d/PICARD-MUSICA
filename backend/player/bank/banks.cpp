// SPDX-License-Identifier: MIT
// Банк инструментов .mid.

#include "player/bank/banks.h"

#include <cinttypes>

#include "platform/log.h"

#include "core/midi/bank_reader.h"
#include "core/memory/psram_store.h"

#include "player/bank/bank_sd.h"
#include "player/state/track.h"
#include "player/load/session_loader.h"

namespace player::bank {

void banks_set_service(void (*service)()) {
    bank_sd_set_service(service);
}

void banks_open(const uint8_t* flash_blob, uint32_t flash_bytes) {
    const char* bank_err = nullptr;
    // Флеш-банк - всегда: живой MIDI подгружает сэмплы только из него.
    // bank_open проверяет сигнатуру, версию и CRC таблиц, PCM - нет.
    if (soundsinth::midi::bank::bank_open(flash_blob, flash_bytes, player::state::g_flash_bank, &bank_err)) {
        // Контрольные суммы - чтобы отличить залитый банк от собранного на ПК:
        // имя и счётчики у пересобранного те же.
        // Двумя вызовами, одной строкой: имя банка до 28 байт, а буфер
        // debug_logf короткий.
        debug_logf("boot: flash bank %s, instruments %u, samples %u", player::state::g_flash_bank.header->name,
                   static_cast<unsigned>(player::state::g_flash_bank.header->instrument_count),
                   static_cast<unsigned>(player::state::g_flash_bank.header->sample_count));
        debug_logf(", table crc %08" PRIX32 ", PCM %08" PRIX32 "\n", player::state::g_flash_bank.header->table_crc32,
                   player::state::g_flash_bank.header->pcm_crc32);
    } else {
        debug_logf("boot: no bank in flash (%s)\n", bank_err ? bank_err : "reason not given");
    }
    bank_err = nullptr;
    if (bank_sd_open(player::state::g_bank)) {
        load::session_loader_set_bank(&player::state::g_bank);
        // Таблицы банка лежат в конце чипа (kBankTableOffset): хранилище
        // трека ужимается ниже них. Пока трек не загружен, это безопасно:
        // список свободных страниц пересобирается, выделять из него ещё
        // некому.
        soundsinth::memory::psram_set_track_bytes(player::state::g_track_memory.psram, soundsinth::memory::kBankTableOffset);
        // Треку - всё ниже таблиц, кроме постоянных блоков (кэш носителей,
        // Beta Disk, диск ZX-Art, кольца): печатается остаток, а не граница.
        const auto& psram   = player::state::g_track_memory.psram;
        const uint32_t left = (soundsinth::memory::psram_sample_page_count(psram) + psram.track.pages) * soundsinth::memory::kPsramPageBytes;
        debug_logf("boot: track storage %" PRIu32 " KB below bank tables at %" PRIu32 " KB%s\n", left / 1024u, soundsinth::memory::kBankTableOffset / 1024u,
                   psram.alloc.kept_lost != 0 ? ", PERMANENT BLOCK LOST" : "");
    } else if (soundsinth::midi::bank::bank_open(flash_blob, flash_bytes, player::state::g_bank, &bank_err)) {
        load::session_loader_set_bank(&player::state::g_bank);
        debug_logf("boot: bank %s, instruments %u, samples %u\n", player::state::g_bank.header->name,
                   static_cast<unsigned>(player::state::g_bank.header->instrument_count), static_cast<unsigned>(player::state::g_bank.header->sample_count));
    } else {
        debug_logf("boot: no bank (%s) - .mid unavailable, the rest works\n", bank_err ? bank_err : "reason not given");
    }
    player::state::g_banks_ready.store(true, std::memory_order_release);
}

} // namespace player::bank
