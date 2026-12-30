// SPDX-License-Identifier: MIT
#include "core/chiptune/opl_track.h"

#include <atomic>
#include <cstring>

#include "core/chiptune/a2m.h"
#include "core/chiptune/chiptune_log.h"
#include "core/chiptune/opl_grid.h"
#include "core/chiptune/opl_log.h"
#include "core/chiptune/rad.h"

namespace soundsinth::chiptune {

using namespace detail;
using namespace vgm::fmt;

namespace {

constexpr uint32_t kStepTicks = 32; // тиков за шаг convert_step: до 2 мс на плате
constexpr uint32_t kOpl2Hz = 3579545, kOpl3Hz = 14318180;
constexpr const char* kNoRoom = "the module log does not fit PSRAM";

// Проигрыватель модуля и журнал - в арене трека: пишут его и по ходу игры.
template <class P>
struct OplModule : Conversion {
    P player;
    OplLog log;
    Writer w;
    std::atomic<uint32_t> ready{0}; // байт журнала готово плееру
    memory::TrackMemory* mem = nullptr;
    uint32_t fade_from       = 0;
};

// Ещё ticks тиков: песня, ещё раз её петля и время затухания. Журнал, который
// дошёл до края PSRAM, кончается последним целым тиком.
template <class P>
bool write_ticks(OplModule<P>& m, uint32_t ticks) {
    Writer& w   = m.w;
    P& p        = m.player;
    OplLog& log = m.log;
    for (; ticks != 0; --ticks) {
        if (p.loops() >= vgm::kTrackLoops) {
            if (m.fade_from == 0) m.fade_from = log.samples() + 1u;
            if (log.samples() >= m.fade_from + kFadeSeconds * vgm::kRate) return false;
        }
        if (log.samples() >= kMaxSeconds * vgm::kRate) return false;
        const uint32_t whole = w.at;
        p.tick();
        log.tick(p.period());
        if (w.at > w.cap) {
            w.at = whole;
            return false;
        }
    }
    return true;
}

// Журнал весь: конец, длина, временная память загрузки - обратно.
template <class P>
void finish(OplModule<P>& m) {
    Writer& w = m.w;
    ++w.cap; // место конца держали отдельно
    w.put(kCmdEnd);
    const uint32_t samples = m.log.samples();
    w.le32(kHdrSamples, samples);
    w.le32(kHdrEof, w.at - kHdrEof);
    m.ready.store(w.at, std::memory_order_release);
    memory::psram_track_close(m.mem->psram, w.at);
    memory::psram_freeze_track_data(m.mem->psram);
    m.track.frames    = static_cast<uint32_t>((static_cast<uint64_t>(samples) << 16) / m.player.period());
    m.track.log_bytes = w.at;
    m.track.player->set_total_samples(samples);
}

template <class P>
bool step(Conversion& c) {
    auto& m         = static_cast<OplModule<P>&>(c);
    const bool more = write_ticks(m, kStepTicks);
    if (more) {
        m.ready.store(m.w.at, std::memory_order_release);
    } else {
        finish(m);
    }
    return more;
}

// Модуль открыт - начало журнала и плеер. Конец журнала дописывает step.
template <class P>
const char* build(OplModule<P>& m, uint8_t layout, util::ServiceFn service, void* user) {
    P& p        = m.player;
    Writer& w   = m.w;
    Track& out  = m.track;
    out.version = static_cast<uint16_t>(p.version());
    copy_text(out.format, sizeof(out.format), p.format());
    w.out = memory::psram_track_open(m.mem->psram, &w.cap);
    if (w.cap < kLogHeader * 2u) return kNoRoom;
    std::memset(w.out, 0, kLogHeader);
    w.at = kLogHeader;
    gd3(w, p.title(), "IBM PC", p.author());
    const uint32_t data = w.at;
    --w.cap;
    const OplLog::Chip chip = p.chip();
    m.log.start(w, chip);
    p.start(m.log);
    const uint32_t period = p.period(); // у A2M известен после start
    vgm_header(w, kLogHeader, data, 0, static_cast<uint32_t>((vgm::kRate * 65536ull + period / 2u) / period), false);
    if (chip == OplLog::Chip::Opl3) {
        w.le32(kHdrOpl3Clock, kOpl3Hz);
    } else {
        w.le32(kHdrOpl2Clock, kOpl2Hz | (chip == OplLog::Chip::DualOpl2 ? kClockDual : 0u));
    }
    m.ready.store(w.at, std::memory_order_relaxed);
    if (const char* why = make_player(out, w.out, w.cap, 0, vgm::Feed{}, layout, *m.mem, nullptr, 0, &m.ready); why != nullptr) return why;
    m.step = &step<P>;
    while (m.log.samples() < kStartSamples) {
        if (service != nullptr) service(user);
        if (!step<P>(m)) {
            m.step = nullptr;
            break;
        }
    }
    return nullptr;
}

template <class P>
OplModule<P>* place(memory::TrackMemory& mem) {
    auto* const m = memory::arena_new<OplModule<P>>(mem.resident);
    if (m != nullptr) m->mem = &mem;
    return m;
}

} // namespace

bool opl_sniff(const uint8_t* d, uint32_t avail, uint32_t /*size*/) {
    return Rad::sniff(d, avail) || OplGrid::sniff(d, avail) || A2m::sniff(d, avail);
}

SOUNDSINTH_COLD bool load_opl(const uint8_t* file, uint32_t len, memory::TrackMemory& mem, uint8_t layout, Track& out, const char** error,
                              util::ServiceFn service, void* user) {
    const char* why = "no room for the module player";
    Conversion* c   = nullptr;
    const OplGrid::Room psram{
        [](void* self, uint32_t bytes) -> void* { return memory::psram_temp_new<uint8_t>(*static_cast<memory::PsramStore*>(self), bytes); }, &mem.psram};
    if (Rad::sniff(file, len)) {
        if (auto* const m = place<Rad>(mem); m != nullptr) {
            c   = m;
            why = m->player.open(file, len) ? build(*m, layout, service, user) : "the RAD module is damaged";
        }
    } else if (A2m::sniff(file, len)) {
        if (auto* const m = place<A2m>(mem); m != nullptr) {
            c   = m;
            why = m->player.open(file, len, psram, service, user);
            if (why == nullptr) why = build(*m, layout, service, user);
        }
    } else if (auto* const m = place<OplGrid>(mem); m != nullptr) {
        c   = m;
        why = m->player.open(file, len, psram);
        if (why == nullptr) why = build(*m, layout, service, user);
    }
    if (why != nullptr) return fail(error, why);
    c->track.packer = out.packer;
    out             = c->track;
    out.conversion  = c->step != nullptr ? c : nullptr;
    return true;
}

} // namespace soundsinth::chiptune
