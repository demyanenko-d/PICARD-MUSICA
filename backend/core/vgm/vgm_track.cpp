// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_track.h"

#include <atomic>
#include <cinttypes>
#include <cstring>

#include "platform/log.h"
#include "util/inflate.h"

#include "core/memory/arena.h"
#include "core/memory/psram_store.h"

namespace soundsinth::vgm {

namespace memory = soundsinth::memory;

namespace {

constexpr uint32_t kGzipTail = 8; // CRC32 и длина распакованного в конце gzip

uint32_t le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool gzip(const uint8_t* head) {
    return head[0] == 0x1f && head[1] == 0x8b;
}

bool render_add(void* self, int32_t* l, int32_t* r, uint32_t n) {
    return static_cast<Player*>(self)->render_add(l, r, n);
}

uint32_t skip(void* self, uint32_t n) {
    static_cast<Player*>(self)->skip(n);
    return n;
}

uint32_t heard(const void* self) {
    return static_cast<const Player*>(self)->heard();
}

// Кусков счёта на 64 отсчёта, десятые: 10 на чип - рендер не дробится записями.
void log_end(const void* self, const soundsinth::audio::StreamEnd& e) {
    const Player& p = *static_cast<const Player*>(self);
    debug_logf("vgm: played %" PRIu32 " frames%s%s, render %" PRIu32 "%% of the core, underruns +%" PRIu32 ", FM pieces %" PRIu32 "/10 per 64\n", e.frames,
               e.ended ? ", the log ended" : "", p.broken() ? " at an unknown command" : "", e.core_pct, e.underruns,
               static_cast<uint32_t>(static_cast<uint64_t>(p.fm_pieces()) * 640u / (e.frames | 1u)));
}

} // namespace

soundsinth::audio::StreamTrack* stream_track(Player& p, memory::TrackMemory& mem) {
    soundsinth::audio::StreamTrack* const s = memory::arena_new<soundsinth::audio::StreamTrack>(mem.resident);
    if (s == nullptr) return nullptr;
    s->self       = &p;
    s->render_add = &render_add;
    s->skip       = &skip;
    s->heard      = &heard;
    s->log_end    = &log_end;
    return s;
}

bool sniff(const uint8_t* head, uint32_t bytes) {
    return bytes >= 4 && (std::memcmp(head, "Vgm ", 4) == 0 || gzip(head));
}

Player* load_track(soundsinth::io::ByteSource src, memory::TrackMemory& mem, const char** error, void (*service)(void*), void* user, RhythmRomFn rhythm_rom) {
    auto fail = [error](const char* why) -> Player* {
        *error = why;
        return nullptr;
    };
    memory::track_memory_reset_for_new_track(mem);
    const uint32_t len = src.size(src.self);
    uint8_t head[4];
    if (!src.seek(src.self, 0) || src.read(src.self, head, sizeof(head)) != sizeof(head)) return fail("the file is shorter than a VGM header");
    const bool packed   = gzip(head);
    uint8_t* const file = packed ? memory::psram_temp_new<uint8_t>(mem.psram, len) : memory::psram_resident_new<uint8_t>(mem.psram, len);
    if (file == nullptr) return fail("the VGM file does not fit PSRAM");
    if (!src.seek(src.self, 0) || src.read(src.self, file, len) != len) return fail("the VGM file was not read to the end");

    const uint8_t* log = file;
    uint32_t size      = len;
    if (packed) {
        size_t at = 0;
        if (!util::gzip_parse(file, len, at, size)) return fail("the gzip header is damaged");
        uint8_t* const out = memory::psram_resident_new<uint8_t>(mem.psram, size);
        if (out == nullptr) return fail("the unpacked VGM log does not fit PSRAM");
        auto* const work = reinterpret_cast<util::InflateWork*>(memory::scratch_take(mem.scratch, memory::Scratch::Unpack, sizeof(util::InflateWork)));
        if (work == nullptr) return fail("no room for the unpacker tables");
        const size_t got = util::inflate(file + at, len - at - kGzipTail, out, size, *work, service, user);
        memory::scratch_leave(mem.scratch, memory::Scratch::Unpack);
        if (got != size) return fail("the gzip stream is damaged");
        log = out;
    }
    Info info;
    if (!parse(log, size, info)) return fail("not a VGM file");
    if (info.count == 0) return fail("the VGM file has no chips the player knows");
    // ОЗУ сэмплов RF5C68/RF5C164 - в PSRAM, рядом с журналом: данные трека
    // выделяются до заморозки зоны.
    uint8_t* ram           = nullptr;
    const size_t ram_bytes = Player::ram_need(info);
    if (ram_bytes != 0) {
        ram = memory::psram_resident_new<uint8_t>(mem.psram, static_cast<uint32_t>(ram_bytes));
        if (ram == nullptr) return fail("no PSRAM for the sample memory of the VGM chips");
    }
    // Сжатый файл больше не нужен: временное уходит вместе с хвостом блока.
    memory::psram_freeze_pattern_zone(mem.psram);
    if (rhythm_rom != nullptr) {
        for (uint32_t i = 0; i < info.count; i++) {
            if (info.chips[i].kind != Chip::Ym2608) continue;
            set_rhythm_rom(rhythm_rom(mem));
            break;
        }
    }
    // Обвязка YM2151 исполняется из окна сменного кода.
    for (uint32_t i = 0; i < info.count; i++) {
        if (info.chips[i].kind != Chip::Ym2151) continue;
        if (!memory::track_hot_code(mem, platform::HotCode::Opm)) return fail("no room for the YM2151 code");
        break;
    }
    const size_t need  = Player::memory_need(info);
    void* const chips  = memory::arena_alloc(mem.resident, need, 8);
    Player* const play = memory::arena_new<Player>(mem.resident);
    if (play != nullptr) play->set_chip_ram(ram, ram_bytes);
    // Петля журнала идёт без конца: трек кончает кадр конца с затуханием.
    if (chips == nullptr || play == nullptr || !play->open(log, size, chips, need, looped(info) ? 0 : 1, service, user)) {
        return fail("no memory for the chips of the VGM file");
    }
    return play;
}

struct Loading {
    std::atomic<uint32_t> ready{0}; // байт журнала готово
    uint8_t* log       = nullptr;   // журнал целиком
    uint32_t size      = 0;         // длина журнала
    uint8_t* packed    = nullptr;   // .vgz: файл целиком
    uint32_t file_size = 0, file_got = 0;
    uint32_t deflate_at = 0, deflate_end = 0; // поток deflate в файле
    bool done = false, bad = false;
    util::Inflater z{};
    util::InflateWork work{};
};

namespace {

// Ещё кусок файла по месту и распаковка; граница готового - после.
bool step(Loading& l, soundsinth::io::ByteSource src) {
    if (l.done) return false;
    const uint32_t want  = l.file_size - l.file_got < kLoadingStepBytes ? l.file_size - l.file_got : kLoadingStepBytes;
    uint8_t* const to    = (l.packed != nullptr ? l.packed : l.log) + l.file_got;
    const uint32_t got   = want != 0 && src.seek(src.self, l.file_got) ? src.read(src.self, to, want) : 0u;
    l.file_got          += got;
    if (l.packed == nullptr) {
        l.ready.store(l.file_got, std::memory_order_release);
        l.done = l.file_got == l.file_size || got == 0;
        l.bad  = got == 0 && l.file_got != l.file_size;
        return !l.done;
    }
    const uint32_t have          = l.file_got < l.deflate_end ? l.file_got : l.deflate_end;
    const util::InflateStatus st = util::inflate_run(l.z, l.packed + l.deflate_at, have - l.deflate_at);
    l.ready.store(static_cast<uint32_t>(l.z.out), std::memory_order_release);
    l.done = st != util::InflateStatus::More || got == 0;
    l.bad  = st == util::InflateStatus::Bad || (st == util::InflateStatus::Done && l.z.out != l.size) || (st == util::InflateStatus::More && got == 0);
    return !l.done;
}

// Конец блоков данных (0x67) подряд с начала журнала; 0 - их конец ещё не готов.
uint32_t leading_blocks_end(const Loading& l, uint32_t data_start) {
    const uint32_t ready = l.ready.load(std::memory_order_relaxed);
    uint32_t at          = data_start;
    while (at + 7u <= ready && l.log[at] == 0x67) {
        at += 7u + (le32(l.log + at + 3) & 0x7fffffffu);
    }
    return at <= ready && (at + 7u <= ready || l.done || at >= l.size) ? at : 0u;
}

} // namespace

Player* load_track_loading(soundsinth::io::ByteSource src, memory::TrackMemory& mem, Loading** loading, const char** error, void (*service)(void*), void* user,
                           RhythmRomFn rhythm_rom) {
    auto fail = [error](const char* why) -> Player* {
        *error = why;
        return nullptr;
    };
    memory::track_memory_reset_for_new_track(mem);
    const uint32_t len = src.size(src.self);
    uint8_t head[4];
    if (len < 0x40 || !src.seek(src.self, 0) || src.read(src.self, head, sizeof(head)) != sizeof(head)) return fail("the file is shorter than a VGM header");
    Loading* const l = memory::arena_new<Loading>(mem.resident);
    if (l == nullptr) return fail("no arena for the VGM loading");
    l->file_size = len;
    if (gzip(head)) {
        // Длина журнала - из хвоста gzip: одно чтение с конца до начала загрузки.
        uint8_t tail[4];
        if (!src.seek(src.self, len - 4u) || src.read(src.self, tail, sizeof(tail)) != sizeof(tail)) return fail("the gzip tail was not read");
        l->size   = le32(tail);
        l->packed = memory::psram_resident_new<uint8_t>(mem.psram, len);
        l->log    = memory::psram_resident_new<uint8_t>(mem.psram, l->size);
        if (l->packed == nullptr || l->log == nullptr) return fail("the VGM file does not fit PSRAM");
        util::inflater_init(l->z, l->log, l->size, l->work);
        // Заголовок gzip - до 64 КБ с именем и комментарием: читается кусками.
        size_t at = 0;
        while (!util::gzip_header(l->packed, l->file_got, at)) {
            if (l->file_got >= len || !step(*l, src)) return fail("the gzip header is damaged");
        }
        l->deflate_at  = static_cast<uint32_t>(at);
        l->deflate_end = len - kGzipTail;
    } else {
        l->size = len;
        l->log  = memory::psram_resident_new<uint8_t>(mem.psram, len);
        if (l->log == nullptr) return fail("the VGM file does not fit PSRAM");
    }
    // Заголовок журнала.
    while (l->ready.load(std::memory_order_relaxed) < (l->size < 0x100u ? l->size : 0x100u)) {
        if (!step(*l, src)) break;
        if (service != nullptr) service(user);
    }
    Info info;
    if (!parse(l->log, l->size, info)) return fail("not a VGM file");
    if (info.count == 0) return fail("the VGM file has no chips the player knows");
    // Тег GD3 у .vgm - заранее: он в конце файла. У .vgz он в конце потока;
    // по нему parse правит громкость OKIM6295 (CP System), такой файл
    // грузится целиком до старта.
    const uint32_t gd3 = le32(l->log + 0x14) != 0 ? 0x14u + le32(l->log + 0x14) : 0u;
    bool whole         = false;
    if (gd3 > l->ready.load(std::memory_order_relaxed) && gd3 < l->size) {
        if (l->packed == nullptr) {
            const uint32_t n = l->size - gd3;
            if (!src.seek(src.self, gd3) || src.read(src.self, l->log + gd3, n) != n || !parse(l->log, l->size, info)) return fail("the GD3 tag was not read");
        } else {
            for (uint32_t i = 0; i < info.count; i++) {
                whole = whole || info.chips[i].kind == Chip::Okim6295;
            }
        }
    }
    // Старт: блоки данных перед первой командой и запас журнала.
    for (;;) {
        const uint32_t ready  = l->ready.load(std::memory_order_relaxed);
        const uint32_t blocks = leading_blocks_end(*l, info.data_start);
        const uint32_t start  = info.data_start + kLoadingStartBytes;
        if (l->done || (!whole && blocks != 0 && ready >= blocks && ready >= (start < l->size ? start : l->size))) break;
        step(*l, src);
        if (service != nullptr) service(user);
    }
    if (l->bad) return fail("the VGM file was not read to the end or the gzip stream is damaged");
    if (whole && !parse(l->log, l->size, info)) return fail("not a VGM file");
    uint8_t* ram           = nullptr;
    const size_t ram_bytes = Player::ram_need(info);
    if (ram_bytes != 0) {
        ram = memory::psram_resident_new<uint8_t>(mem.psram, static_cast<uint32_t>(ram_bytes));
        if (ram == nullptr) return fail("no PSRAM for the sample memory of the VGM chips");
    }
    memory::psram_freeze_pattern_zone(mem.psram);
    if (rhythm_rom != nullptr) {
        for (uint32_t i = 0; i < info.count; i++) {
            if (info.chips[i].kind != Chip::Ym2608) continue;
            set_rhythm_rom(rhythm_rom(mem));
            break;
        }
    }
    // Обвязка YM2151 исполняется из окна сменного кода.
    for (uint32_t i = 0; i < info.count; i++) {
        if (info.chips[i].kind != Chip::Ym2151) continue;
        if (!memory::track_hot_code(mem, platform::HotCode::Opm)) return fail("no room for the YM2151 code");
        break;
    }
    const size_t need  = Player::memory_need(info);
    void* const chips  = memory::arena_alloc(mem.resident, need, 8);
    Player* const play = memory::arena_new<Player>(mem.resident);
    if (play != nullptr) play->set_chip_ram(ram, ram_bytes);
    if (chips == nullptr || play == nullptr || !play->open_loading(l->log, l->size, &l->ready, chips, need, looped(info) ? 0 : 1)) {
        return fail("no memory for the chips of the VGM file");
    }
    *loading = l;
    return play;
}

bool loading_step(Loading& l, soundsinth::io::ByteSource src) {
    return step(l, src);
}

uint32_t loading_file_bytes(const Loading& l) {
    return l.file_got;
}

uint32_t loading_file_size(const Loading& l) {
    return l.file_size;
}

bool loading_bad(const Loading& l) {
    return l.bad;
}

} // namespace soundsinth::vgm
