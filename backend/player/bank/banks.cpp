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

void banks_set_service(util::ServiceFn service, void* user) {
    bank_sd_set_service(service, user);
}

void banks_open(const uint8_t* flash_blob, uint32_t flash_bytes) {
    const char* bank_err = nullptr;
    // Флеш-банк - всегда: живой MIDI подгружает сэмплы только из него.
    // bank_open проверяет сигнатуру, версию и CRC таблиц, PCM - нет.
    if (soundsinth::midi::bank::bank_open(flash_blob, flash_bytes, state::g_flash_bank, &bank_err)) {
        // Контрольные суммы - чтобы отличить залитый банк от собранного на ПК:
        // имя и счётчики у пересобранного те же.
        // Двумя вызовами, одной строкой: имя банка до 28 байт, а буфер
        // debug_logf короткий.
        debug_logf("boot: flash bank %s, instruments %u, samples %u", state::g_flash_bank.header->name,
                   static_cast<unsigned>(state::g_flash_bank.header->instrument_count), static_cast<unsigned>(state::g_flash_bank.header->sample_count));
        debug_logf(", table crc %08" PRIX32 ", PCM %08" PRIX32 "\n", state::g_flash_bank.header->table_crc32, state::g_flash_bank.header->pcm_crc32);
    } else {
        debug_logf("boot: no bank in flash (%s)\n", bank_err != nullptr ? bank_err : "reason not given");
    }
    if (bank_sd_open(state::g_bank)) {
        load::session_loader_set_bank(&state::g_bank);
        // Таблицы банка лежат в конце чипа (kBankTableOffset): хранилище
        // трека ужимается ниже них. Пока трек не загружен, это безопасно:
        // список свободных страниц пересобирается, выделять из него ещё
        // некому.
        soundsinth::memory::psram_set_track_bytes(state::g_track_memory.psram, soundsinth::memory::kBankTableOffset);
        // Треку - всё ниже таблиц, кроме постоянных блоков (кэш носителей,
        // Beta Disk, диск ZX-Art, кольца): печатается остаток, а не граница.
        const auto& psram   = state::g_track_memory.psram;
        const uint32_t left = (soundsinth::memory::psram_sample_page_count(psram) + psram.track.pages) * soundsinth::memory::kPsramPageBytes;
        debug_logf("boot: track storage %" PRIu32 " KB below bank tables at %" PRIu32 " KB%s\n", left / 1024u, soundsinth::memory::kBankTableOffset / 1024u,
                   psram.alloc.kept_lost != 0 ? ", PERMANENT BLOCK LOST" : "");
    } else if (state::g_flash_bank.valid()) {
        // Тот же флеш-банк, уже проверенный: вид из указателей, копия дешёвая.
        state::g_bank = state::g_flash_bank;
        load::session_loader_set_bank(&state::g_bank);
        debug_logf("boot: bank %s, instruments %u, samples %u\n", state::g_bank.header->name, static_cast<unsigned>(state::g_bank.header->instrument_count),
                   static_cast<unsigned>(state::g_bank.header->sample_count));
    } else {
        debug_logf("boot: no bank (%s) - .mid unavailable, the rest works\n", bank_err != nullptr ? bank_err : "reason not given");
    }
    state::g_banks_ready.store(true, std::memory_order_release);
}

} // namespace player::bank
