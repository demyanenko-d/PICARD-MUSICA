// SPDX-License-Identifier: MIT
// Банк с карты памяти.

#include "player/bank/bank_sd.h"

#include <cinttypes>
#include <cmath> // до ff.h: на ПК он определяет isnan и isinf макросами
#include <cstdio>

#include "ff.h"

#include "platform/log.h"
#include "platform/usb_host.h"

#include "core/midi/bank_format.h"
#include "core/memory/psram_store.h"

#include "devices/storage/storage.h"
#include "devices/storage/volumes.h"

#include "player/base/config.h"
#include "player/state/track.h"

namespace player::bank {
namespace {

FATFS s_fs;
FIL s_file;
bool s_open               = false;
uint32_t s_pcm_base       = 0; // смещение зоны PCM от начала файла
util::ServiceFn s_service = nullptr;
void* s_service_user      = nullptr;

void serve() {
    if (s_service != nullptr) s_service(s_service_user);
}

// Чтение PCM по требованию распаковщика, смещение от начала зоны PCM
// (как BankSample::pcm_offset).
//
// 0 - отказ FatFs: предел чтения - конец зоны PCM, а файл не короче
// total_bytes, законного короткого чтения нет.
uint32_t pcm_read(void*, uint32_t offset, uint8_t* dst, uint32_t bytes) {
    if (!s_open) return 0;
    // Сэмпл читается страницами, а с карты это 140 КБ/с и меньше: большой
    // сэмпл идёт секунды, и без вызова usb_host_task клавиатура их теряет.
    platform::usb_host_task_in_wait();
    serve();
    const FSIZE_t want = static_cast<FSIZE_t>(s_pcm_base) + offset;
    if (f_tell(&s_file) != want && f_lseek(&s_file, want) != FR_OK) return 0;
    UINT got = 0;
    if (f_read(&s_file, dst, bytes, &got) != FR_OK) return 0;
    return got;
}

// Быстрый поиск FatFs: карта кластеров файла - в зоне таблиц за ними (зона
// с запасом, никем больше не занята). Без карты переход назад идёт по
// цепочке FAT от начала файла. Не влезла - прежний путь.
void link_map(uint8_t* tables, uint32_t used) {
    constexpr uint32_t kMapWordsMax = 4096;
    const uint32_t at               = (used + 3u) & ~3u;
    const uint32_t room             = (soundsinth::memory::kBankTableBytes - at) / sizeof(devices::storage::FileMapWord);
    auto* const map                 = reinterpret_cast<devices::storage::FileMapWord*>(tables + at);
    map[0]                          = room < kMapWordsMax ? room : kMapWordsMax;
    s_file.cltbl                    = map;
    const FRESULT r                 = f_lseek(&s_file, CREATE_LINKMAP);
    debug_logf("boot: bank cluster map %" PRIu32 " words%s\n", static_cast<uint32_t>(map[0]), r == FR_OK ? "" : ", too many fragments - plain seek");
    if (r != FR_OK) s_file.cltbl = nullptr;
}

} // namespace

void bank_sd_set_service(util::ServiceFn service, void* user) {
    s_service      = service;
    s_service_user = user;
}

bool bank_sd_open(soundsinth::midi::bank::Bank& out) {
    namespace midi_bank = soundsinth::midi::bank;
    namespace memory    = soundsinth::memory;

    if (!devices::storage::storage_present()) return false;

    // Том монтируется сразу: отложенное монтирование
    // перенесло бы отказ в первое чтение, а решение "флеш или карта"
    // нужно здесь.
    if (!devices::storage::volume_attach(devices::storage::kVolumeCard, &s_fs)) {
        debug_logf("boot: bank from card - filesystem not mounted (FAT16/32?)\n");
        return false;
    }
    if (f_open(&s_file, SOUNDSINTH_BANK_SD_PATH, FA_READ) != FR_OK) {
        debug_logf("boot: no bank on the card (%s) - taking the one in flash\n", SOUNDSINTH_BANK_SD_PATH);
        devices::storage::volume_detach(devices::storage::kVolumeCard);
        return false;
    }
    s_open = true;

    auto give_up = [&](const char* why) {
        debug_logf("boot: bank from card not taken: %s\n", why);
        f_close(&s_file);
        devices::storage::volume_detach(devices::storage::kVolumeCard);
        s_open = false;
        return false;
    };

    // Заголовок первым: в нём длина таблиц, от неё зависит, влезут ли они.
    midi_bank::BankHeader head{};
    UINT got = 0;
    if (f_read(&s_file, &head, sizeof(head), &got) != FR_OK || got != sizeof(head)) {
        return give_up("header is unreadable");
    }
    if (head.magic != midi_bank::kMagic) return give_up("not a bank: signature mismatch");
    // Версия проверяется здесь, с числами в логе: bank_open() скажет только
    // "wrong bank format version", а сигнатура SSB1 у всех версий одна, и
    // старый банк иначе не отличить от испорченного файла или сбоя чтения.
    if (head.version != midi_bank::kVersion) {
        char m[128];
        std::snprintf(m, sizeof(m), "bank version %u, need %u - rebuild the bank with sf2bake", head.version, midi_bank::kVersion);
        return give_up(m);
    }
    if (head.pcm_offset > memory::kBankTableBytes) {
        char m[128];
        std::snprintf(m, sizeof(m), "tables %" PRIu32 " KB, but %" PRIu32 " KB reserved (config.h)", head.pcm_offset / 1024u, memory::kBankTableBytes / 1024u);
        return give_up(m);
    }
    if (f_size(&s_file) < head.total_bytes) return give_up("file is shorter than the header says");

    // Таблицы - в конце чипа (kBankTableOffset); хранилище трека на них
    // ужимается при старте (psram_set_track_bytes), буфер GS - блок
    // распределителя ниже границы, пересечения нет.
    uint8_t* tables = state::g_track_memory.psram.base + memory::kBankTableOffset;
    if (f_lseek(&s_file, 0) != FR_OK) return give_up("seek to the start failed");
    uint32_t done = 0;
    while (done < head.pcm_offset) {
        // По 32 КБ: накладные у f_read на вызов, а не на объём.
        constexpr uint32_t kTableChunkBytes = 32768u;
        const uint32_t chunk                = head.pcm_offset - done < kTableChunkBytes ? head.pcm_offset - done : kTableChunkBytes;
        if (f_read(&s_file, tables + done, chunk, &got) != FR_OK || got != chunk) {
            return give_up("tables were not read to the end");
        }
        done += chunk;
        // Между кусками: перечисление USB двигается вызовом usb_host_task, и без
        // этого клавиатура ждала бы все таблицы.
        platform::usb_host_task();
        serve();
    }
    // Таблицы легли в кэшируемое окно; bank_open и движок читают тем же
    // кэшем, сброс не нужен.
    const char* err = nullptr;
    if (!midi_bank::bank_open(tables, head.pcm_offset, out, &err, /*tables_only=*/true)) {
        return give_up(err != nullptr ? err : "reason not given");
    }
    s_pcm_base     = head.pcm_offset;
    out.pcm_source = midi_bank::BankPcmSource{pcm_read, nullptr};
    link_map(tables, head.pcm_offset);

    // Десятые мегабайта целыми: без плавающей точки в объекте.
    const uint32_t tenths_mb = head.total_bytes / (1048576u / 10u);
    debug_logf("boot: bank from card %s: %" PRIu32 ".%" PRIu32 " MB, tables %" PRIu32 " KB, instruments %u, samples %u\n", SOUNDSINTH_BANK_SD_PATH,
               tenths_mb / 10u, tenths_mb % 10u, head.pcm_offset / 1024u, head.instrument_count, head.sample_count);
    return true;
}

} // namespace player::bank
