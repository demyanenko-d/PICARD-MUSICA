// SPDX-License-Identifier: MIT
#include "core/vgm/vgm_track.h"

#include <atomic>
#include <cinttypes>
#include <cstring>

#include "platform/log.h"
#include "util/inflate.h"
#include "util/le_bytes.h"

#include "core/memory/arena.h"
#include "core/memory/psram_store.h"

namespace soundsinth::vgm {

namespace {

using util::le32;

constexpr uint32_t kGzipTail = 8; // CRC32 и длина распакованного в конце gzip

bool gzip(const uint8_t* head) {
    return head[0] == 0x1f && head[1] == 0x8b;
}

// Длина журнала из хвоста gzip (ISIZE) правдоподобна: не короче заголовка
// VGM и не больше, чем deflate даёт из файла len (предел сжатия 1032:1).
// Иначе хвост испорчен, и выделять память по нему нельзя.
bool isize_plausible(uint32_t size, uint32_t len) {
    return size >= 0x40u && size <= static_cast<uint64_t>(len) * 1032u;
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

namespace {

// Хвост загрузки после разбора заголовка: ОЗУ сэмплов RF5C68/RF5C164 в PSRAM
// рядом с журналом (данные трека - до заморозки зоны), заморозка зоны (у
// .vgz временный сжатый файл уходит вместе с хвостом блока), окно сменного
// кода под обвязку YM2151, память чипов и Player в арене; open(play, chips,
// need) открывает плеер. nullptr - отказ, причина в error.
template <class Open>
Player* make_player(memory::TrackMemory& mem, const Info& info, const char** error, Open&& open) {
    auto fail = [error](const char* why) -> Player* {
        *error = why;
        return nullptr;
    };
    uint8_t* ram           = nullptr;
    const size_t ram_bytes = Player::ram_need(info);
    if (ram_bytes != 0) {
        ram = memory::psram_resident_new<uint8_t>(mem.psram, static_cast<uint32_t>(ram_bytes));
        if (ram == nullptr) return fail("no PSRAM for the sample memory of the VGM chips");
    }
    memory::psram_freeze_track_data(mem.psram);
    for (uint32_t i = 0; i < info.count; i++) {
        // SID - чип своего журнала: его код ставит в окно загрузчик .sid.
        if (info.chips[i].kind == Chip::Sid) return fail("SID in a VGM file is not supported");
        if (info.chips[i].kind != Chip::Ym2151) continue;
        if (!memory::track_memory_hot_code(mem, platform::HotCode::Opm)) return fail("no room for the YM2151 code");
        break;
    }
    const size_t need  = Player::memory_need(info);
    void* const chips  = memory::arena_alloc(mem.resident, need, 8);
    Player* const play = memory::arena_new<Player>(mem.resident);
    if (play != nullptr) play->set_chip_ram(ram, ram_bytes);
    if (chips == nullptr || play == nullptr || !open(*play, chips, need)) return fail("no memory for the chips of the VGM file");
    return play;
}

} // namespace

Player* load_track(io::ByteSource src, memory::TrackMemory& mem, const char** error, util::ServiceFn service, void* user) {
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
        if (!isize_plausible(size, len)) return fail("the gzip tail is damaged");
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
    // Петля журнала идёт без конца: трек кончает кадр конца с затуханием.
    return make_player(mem, info, error,
                       [&](Player& play, void* chips, size_t need) { return play.open(log, size, chips, need, looped(info) ? 0 : 1, service, user); });
}

struct Loading {
    std::atomic<uint32_t> ready{0}; // байт журнала готово
    uint8_t* log       = nullptr;   // журнал целиком
    uint32_t size      = 0;         // длина журнала
    uint8_t* packed    = nullptr;   // .vgz: файл целиком
    uint32_t file_size = 0, file_got = 0;
    uint32_t deflate_at = 0, deflate_end = 0; // поток deflate в файле
    bool done = false, bad = false;
    // Распаковка .vgz - своим куском арены, только у .vgz (1062 Б).
    struct Gzip {
        util::Inflater z{};
        util::InflateWork work{};
    };
    Gzip* gz = nullptr;
};

namespace {

// Конец блоков данных (0x67) подряд с начала журнала; 0 - их конец ещё не
// готов. at - докуда блоки уже пройдены (сначала начало данных): шаг
// загрузки продолжает с него, а не обходит блоки заново.
uint32_t leading_blocks_end(const Loading& l, uint32_t& at) {
    const uint32_t ready = l.ready.load(std::memory_order_relaxed);
    while (at + fmt::kDataBlockHeadBytes <= ready && l.log[at] == fmt::kCmdDataBlock) {
        at += fmt::kDataBlockHeadBytes + (le32(l.log + at + 3) & fmt::kDataBlockSizeMask);
    }
    return at <= ready && (at + fmt::kDataBlockHeadBytes <= ready || l.done || at >= l.size) ? at : 0u;
}

} // namespace

Player* load_track_loading(io::ByteSource src, memory::TrackMemory& mem, Loading** loading, const char** error, util::ServiceFn service, void* user) {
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
        l->size = le32(tail);
        if (!isize_plausible(l->size, len)) return fail("the gzip tail is damaged");
        l->gz = memory::arena_new<Loading::Gzip>(mem.resident);
        if (l->gz == nullptr) return fail("no arena for the VGM loading");
        l->packed = memory::psram_resident_new<uint8_t>(mem.psram, len);
        l->log    = memory::psram_resident_new<uint8_t>(mem.psram, l->size);
        if (l->packed == nullptr || l->log == nullptr) return fail("the VGM file does not fit PSRAM");
        util::inflater_init(l->gz->z, l->log, l->size, l->gz->work);
        // Заголовок gzip - до 64 КБ с именем и комментарием: читается кусками.
        size_t at = 0;
        while (!util::gzip_header(l->packed, l->file_got, at)) {
            if (l->file_got >= len || !loading_step(*l, src)) return fail("the gzip header is damaged");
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
        if (!loading_step(*l, src)) break;
        if (service != nullptr) service(user);
    }
    Info info;
    if (!parse(l->log, l->size, info)) return fail("not a VGM file");
    if (info.count == 0) return fail("the VGM file has no chips the player knows");
    // Тег GD3 у .vgm - заранее: он в конце файла. У .vgz он в конце потока;
    // по нему parse правит громкость OKIM6295 (CP System), такой файл
    // грузится целиком до старта.
    const uint32_t gd3 = le32(l->log + fmt::kHdrGd3) != 0 ? fmt::kHdrGd3 + le32(l->log + fmt::kHdrGd3) : 0u;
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
    uint32_t blocks_at = info.data_start;
    for (;;) {
        const uint32_t ready  = l->ready.load(std::memory_order_relaxed);
        const uint32_t blocks = leading_blocks_end(*l, blocks_at);
        const uint32_t start  = info.data_start + kLoadingStartBytes;
        if (l->done || (!whole && blocks != 0 && ready >= blocks && ready >= (start < l->size ? start : l->size))) break;
        loading_step(*l, src);
        if (service != nullptr) service(user);
    }
    if (l->bad) return fail("the VGM file was not read to the end or the gzip stream is damaged");
    if (whole && !parse(l->log, l->size, info)) return fail("not a VGM file");
    Player* const play = make_player(
        mem, info, error, [&](Player& p, void* chips, size_t need) { return p.open_loading(l->log, l->size, &l->ready, chips, need, looped(info) ? 0 : 1); });
    if (play != nullptr) *loading = l;
    return play;
}

// Ещё кусок файла по месту и распаковка; граница готового - после.
bool loading_step(Loading& l, io::ByteSource src) {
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
    const util::InflateStatus st = util::inflate_run(l.gz->z, l.packed + l.deflate_at, have - l.deflate_at);
    l.ready.store(static_cast<uint32_t>(l.gz->z.out), std::memory_order_release);
    l.done = st != util::InflateStatus::More || got == 0;
    l.bad  = st == util::InflateStatus::Bad || (st == util::InflateStatus::Done && l.gz->z.out != l.size) || (st == util::InflateStatus::More && got == 0);
    return !l.done;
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
