// SPDX-License-Identifier: MIT
#include "core/midi/midi.h"

#include <cstring>
#include <iterator>
#include <new>

#include "platform/compiler.h"
#include "platform/memory.h"
#include "util/le_bytes.h"

#include "core/midi/midi_codes.h"
#include "core/midi/midi_convert.h"
#include "core/midi/midi_sysex.h"
#include "core/memory/sample_cache_catalog.h"
#include "core/codec/pattern_cell_codec.h"
#include "core/codec/pattern_packer.h"

namespace soundsinth::midi {

using model::Effect;
using model::Envelope;
using model::Instrument;
using model::KeymapRange;
using model::SampleDescriptor;
using model::Song;

namespace {

using model::Pattern;

constexpr uint16_t kRowsPerPattern = 128;  // как у OpenMPT при импорте
constexpr uint32_t kMaxPatterns    = 4096; // предел трека по сетке
// Темп SMF до первой смены темпа - 120 BPM.
constexpr uint32_t kSmfDefaultTempoUs = 500000;
// Длина доли в микросекундах -> BPM.
constexpr double bpm_of(uint32_t us) {
    return 6e7 / us;
}
// Сколько миллисекунд доигрывать после последнего события файла: ровно
// столько рендерит эталон (SpessaSynth), длительности сходятся.
constexpr uint32_t kTailMs = 2000;
// Долей после последней ноты, дольше которых трек не тянется. Шестьдесят
// четыре доли - полминуты на 120 BPM: отпускание самой долгой ноты в них
// укладывается, а трёхчасовой хвост битого файла отсекается.
constexpr uint32_t kTailBeats = 64;
constexpr uint32_t kMaxTracks = 64;
// Потолок карты темпа. Держит сортировку вставками при разборе: по набору
// из 726 .mid медиана одна смена, 99-й процентиль 400, максимум 963
// (SWARS.MID). Смены сверх потолка теряются: файл до конца играет на темпе
// последней взятой.
constexpr uint32_t kMaxTempoChanges = 1024;

// Сетка: темп трекера = BPM * строк_на_долю * тиков_на_строку / 24, в
// пределах 32..255. Порядок - от мелкой к грубой: при равной ошибке выбора
// остаётся более мелкая.
// Сетки 32 и 16 строк на долю - для медленных файлов: при 25 BPM строка
// сетки 8/6 длится 0.3 с, и короткая нота держится втрое дольше.
// clang-format off
constexpr Grid kGrids[] = {
    {32, 6}, {32, 5}, {32, 4}, {32, 3},
    {16, 6}, {16, 5}, {16, 4}, {16, 3},
    {8, 6},  {8, 5},  {8, 4},  {8, 3},
    {4, 6},  {4, 5},  {4, 4},  {4, 3}, {4, 2},
};
// clang-format on

// Темп трекера из BPM на сетке g, неокруглённый: по нему сетка выбирается.
double tracker_tempo_exact(double bpm, const Grid& g) {
    return bpm * g.rows_per_beat * g.ticks_per_row / 24.0;
}

// Темп движка: округлённый, в пределах kMinTempo..255.
uint8_t engine_tempo(double exact) {
    int32_t t = static_cast<int32_t>(exact + 0.5);
    if (t < model::kMinTempo) t = model::kMinTempo;
    if (t > 255) t = 255;
    return static_cast<uint8_t>(t);
}

// Деление SMPTE (кадров в секунду, долей кадра) -> условные тики на долю.
inline uint16_t ppqn_from_smpte(uint16_t division) {
    const uint32_t frames = 256u - (division >> 8);
    const uint32_t sub    = division & 0xffu;
    return static_cast<uint16_t>(frames * sub / 2);
}

// Переменная длина SMF: до четырёх байт, старший бит - "есть продолжение".
uint32_t read_varint(const uint8_t* buf, uint32_t& pos, uint32_t end) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4 && pos < end; ++i) {
        const uint8_t b = buf[pos++];
        v               = (v << 7) | (b & 0x7fu);
        if (!(b & 0x80u)) break;
    }
    return v;
}

// Курсор по дорожке в сыром файле: событие разбирается в момент выборки,
// источник событий у загрузки и игры один. Резидентно держится файл
// (медиана 18.8 КБ), а не Event на сообщение (42.5 КБ).
struct TrackCursor {
    uint32_t start  = 0; // начало чанка дорожки, для возврата к началу трека
    uint32_t end    = 0;
    uint32_t pos    = 0;
    uint32_t tick   = 0; // абсолютный тик MIDI
    uint8_t running = 0; // running status: его заводят только сообщения канала
    bool has_head   = false;
    Event head{}; // ближайшее событие дорожки, тик уже со сдвигом lead
};

// Проход разбора при загрузке: карта темпа, края трека, стандарт и имя. Разборщик у загрузки и воспроизведения один; при игре
// наблюдателя нет.
struct Scan {
    uint32_t* tempo_ticks = nullptr;
    uint32_t* tempo_us    = nullptr;
    uint32_t tempo_count  = 0;
    // Для хоста: сброс GS или XG важнее GM, который часто стоит рядом.
    model::MidiStandard standard = model::MidiStandard::Plain;
    uint32_t lead_tick           = 0xffffffffu; // первая нота
    uint32_t last_note_tick      = 0;
    bool has_note                = false;
    uint32_t max_tick            = 0; // последнее сообщение канала
    uint32_t events              = 0;
    // Имя первой дорожки (meta 0x03) - по обычаю название песни.
    const uint8_t* name = nullptr;
    uint32_t name_len   = 0;

    SOUNDSINTH_NOINLINE void tempo(uint32_t tick, uint32_t us);
    SOUNDSINTH_NOINLINE void sysex(const SysexEvent& e);
    SOUNDSINTH_NOINLINE void track_name(const uint8_t* data, uint32_t len);
    // Все сообщения канала, и отобранные, и нет: длина трека считается по
    // любому из них. kind - старшая тетрада статуса (status & kKindMask).
    SOUNDSINTH_NOINLINE void channel(uint32_t tick, uint8_t kind, uint8_t d2, bool wanted);
};

// Голова дорожки - сообщение SysEx: события из него достаёт шаг строки, здесь
// только место в файле. Сброс и ударность каналов на равном тике идут раньше
// сообщений канала других дорожек: сброс в последней дорожке стёр бы программы
// первых.
constexpr uint8_t kSysexHead      = kSysex;
constexpr uint8_t kSysexFirstHead = kSysexEnd;
constexpr uint32_t kMaxFileBytes  = 1u << 24; // место - в 24 разрядах события

// События SysEx, лежащего в файле с pos (длина и тело); pos - за сообщение.
uint32_t sysex_at(const uint8_t* file, uint32_t& pos, uint32_t end, SysexEvent* out) {
    uint32_t len        = read_varint(file, pos, end);
    const uint8_t* body = file + pos;
    if (len > end - pos) {
        pos = end;
        return 0;
    }
    pos += len;
    if (len != 0 && body[len - 1u] == kSysexEnd) --len;
    return sysex_events(body, len, out);
}

// Слияние дорожек по тику поверх курсоров. В поток идёт только то, что
// влияет на звук; остальное видит наблюдатель.
struct EventSource {
    const uint8_t* file  = nullptr;
    TrackCursor* cur     = nullptr;
    uint16_t track_count = 0;
    uint32_t lead        = 0;           // срезанная пауза до первой ноты
    uint32_t tail_cap    = 0xffffffffu; // за хвостом последней ноты дорожки нет
    Scan* scan           = nullptr;     // только на проходе разбора при загрузке

    // Ближайшее событие дорожки, тик со сдвигом lead.
    void set_head(TrackCursor& c, uint8_t status, uint8_t d1, uint8_t d2) const {
        c.head     = Event{c.tick > lead ? c.tick - lead : 0, status, d1, d2, 0};
        c.has_head = true;
    }

    // Разобрать дорожку до ближайшего события, которое влияет на звук.
    void advance(TrackCursor& c) {
        c.has_head = false;
        while (c.pos < c.end) {
            // Тик дорожки не убывает: перенос uint32 (битый файл, дельты под
            // 0x0fffffff) обрывает дорожку - на неубывании стоят слияние
            // дорожек и выбор сетки.
            const uint32_t delta = read_varint(file, c.pos, c.end);
            if (c.tick + delta < c.tick) return;
            c.tick += delta;
            if (c.tick > tail_cap) return;
            if (c.pos >= c.end) return;
            uint8_t status = file[c.pos];
            if (status & kStatusBit) {
                ++c.pos;
                if (status < kSysex) c.running = status;
            } else {
                status = c.running;
            }
            if (status == kMeta) {
                if (c.pos >= c.end) return;
                const uint8_t meta  = file[c.pos++];
                const uint32_t mlen = read_varint(file, c.pos, c.end);
                if (meta == kMetaTempo && mlen == 3 && c.pos + 2 < c.end && scan != nullptr) {
                    const uint32_t us = (static_cast<uint32_t>(file[c.pos]) << 16) | (static_cast<uint32_t>(file[c.pos + 1]) << 8) | file[c.pos + 2];
                    scan->tempo(c.tick, us);
                }
                if (meta == kMetaTrackName && &c == cur && c.pos + mlen <= c.end && scan != nullptr) scan->track_name(file + c.pos, mlen);
                c.pos += mlen;
                continue;
            }
            if (status == kSysex || status == kSysexEnd) {
                const uint32_t at = c.pos;
                SysexEvent ev[kMaxSysexEvents];
                const uint32_t n = sysex_at(file, c.pos, c.end, ev);
                if (n == 0) continue;
                if (scan != nullptr) scan->sysex(ev[0]);
                bool first = false;
                for (uint32_t i = 0; i < n; ++i) {
                    first = first || ev[i].status == kResetStatus || ev[i].status == kDrumChannelStatus;
                }
                set_head(c, first ? kSysexFirstHead : kSysexHead, static_cast<uint8_t>(at), static_cast<uint8_t>(at >> 8));
                c.head.pad = static_cast<uint8_t>(at >> 16);
                return;
            }
            const uint8_t kind = status & kKindMask;
            if (c.pos >= c.end) return;
            const uint8_t d1 = file[c.pos++] & kDataMask;
            uint8_t d2       = 0;
            if (channel_data_bytes(status) == 2u) {
                if (c.pos >= c.end) return;
                d2 = file[c.pos++] & kDataMask;
            }
            const bool wanted = kind == kStatusNoteOn || kind == kStatusNoteOff || kind == kStatusProgram || kind == kStatusChannelPressure ||
                                kind == kStatusPitchBend || (kind == kStatusControl && controller_handled(d1));
            if (scan != nullptr) scan->channel(c.tick, kind, d2, wanted);
            if (wanted) {
                set_head(c, status, d1, d2);
                return;
            }
        }
    }

    // К началу трека: каждая дорожка - на своё начало.
    void rewind() {
        for (uint32_t t = 0; t < track_count; ++t) {
            TrackCursor& c = cur[t];
            c.pos          = c.start;
            c.tick         = 0;
            c.running      = 0;
            advance(c);
        }
    }

    // Ближайшее событие по тику файла (у срезанной паузы тик события - ноль);
    // при равенстве - сброс и ударность, затем по номеру дорожки, как у OpenMPT.
    bool pull(Event& out_ev) {
        uint32_t best      = 0xffffffffu;
        uint32_t best_tick = 0xffffffffu;
        for (uint32_t t = 0; t < track_count; ++t) {
            if (!cur[t].has_head) continue;
            const uint32_t tick = cur[t].tick;
            const bool first    = cur[t].head.status == kSysexFirstHead;
            if (tick < best_tick || (tick == best_tick && first && cur[best].head.status != kSysexFirstHead)) {
                best_tick = tick;
                best      = t;
            }
        }
        if (best == 0xffffffffu) return false;
        out_ev = cur[best].head;
        advance(cur[best]);
        return true;
    }
};

// Состояние потокового чтения последнего загруженного .mid: файл, курсоры,
// карта темпа и конвертер живут в PSRAM и переживают загрузку, здесь только
// указатель. Трек в памяти один, второго не бывает.
struct Replay;
Replay* s_replay = nullptr;

bool s_trim_lead_silence = true;
bool s_trim_tail_silence = true;
Grid s_forced_grid       = {0, 0};
// Пишет load; повтор пишет в s_replay_stats.
LoadStats s_stats;
// Трасса для проверок на ПК; на плате nullptr.
ConvertTrace* s_trace = nullptr;

void Scan::tempo(uint32_t tick, uint32_t us) {
    if (tempo_count >= kMaxTempoChanges) {
        ++s_stats.tempo_dropped;
        return;
    }
    // Нулевой темп битого файла - 120 BPM: дальше темп только делитель.
    tempo_ticks[tempo_count] = tick;
    tempo_us[tempo_count]    = us ? us : kSmfDefaultTempoUs;
    ++tempo_count;
}

void Scan::sysex(const SysexEvent& e) {
    if (e.status != kResetStatus) return;
    const auto kind = static_cast<ResetKind>(e.d1);
    using model::MidiStandard;
    const MidiStandard found = kind == ResetKind::Xg   ? MidiStandard::Xg
                               : kind == ResetKind::Gs ? MidiStandard::Gs
                               : e.d2 != 0             ? MidiStandard::Gm2
                                                       : MidiStandard::Gm;
    if (found > standard) standard = found;
}

void Scan::track_name(const uint8_t* data, uint32_t len) {
    if (name != nullptr) return;
    name     = data;
    name_len = len;
}

void Scan::channel(uint32_t tick, uint8_t kind, uint8_t d2, bool wanted) {
    if (wanted) {
        if (kind == kStatusNoteOn && d2 > 0) {
            if (tick < lead_tick) lead_tick = tick;
            if (tick > last_note_tick) last_note_tick = tick;
            has_note = true;
        }
        ++events;
    }
    if (tick > max_tick) max_tick = tick;
}

// Имя первой дорожки в название песни: без хвостовых пробелов; "untitled"
// названием не считается.
inline void copy_title(Song& out, const uint8_t* name, uint32_t len) {
    uint32_t n = len < sizeof(out.title) - 1 ? len : sizeof(out.title) - 1;
    while (n > 0 && name[n - 1] == ' ') {
        --n;
    }
    bool untitled = n == 8;
    for (uint32_t i = 0; untitled && i < n; ++i) {
        untitled = (name[i] | 0x20) == "untitled"[i];
    }
    if (n != 0 && !untitled) std::memcpy(out.title, name, n);
}

// Шаг "события -> строка": слияние дорожек по тику, карта темпа и общая
// громкость. Им же идут строки при игре, состояние переживает загрузку.
struct RowStepper {
    Converter* cv    = nullptr;
    EventSource* src = nullptr;

    const uint32_t* tempo_ticks = nullptr;
    const uint32_t* tempo_us    = nullptr;
    uint32_t tempo_count        = 0;
    uint32_t tempo_cursor       = 0;
    uint64_t tempo_row          = 0; // строка следующей смены темпа, в 64 битах

    uint16_t division = 96;
    Grid grid{};
    uint32_t kmul = 0; // строк_на_долю * тиков_на_строку

    Event e{};
    bool have_event    = false;
    uint32_t ev_mt     = 0; // тик модуля события
    uint32_t ev_row    = 0; // его строка
    uint8_t cur_global = 0;

    void fetch_event() {
        have_event = src->pull(e);
        if (!have_event) return;
        // Тик модуля и строка - раз при выборке, в 32 битах:
        // (tick / division) * K + (tick % division) * K / division - то же, что
        // tick * K / division, без 64-битного деления: у M33 его нет, это вызов
        // библиотеки на каждом событии.
        ev_mt  = (e.tick / division) * kmul + (e.tick % division) * kmul / division;
        ev_row = ev_mt / grid.ticks_per_row;
    }

    void aim_tempo() {
        if (tempo_cursor < tempo_count) {
            tempo_row = static_cast<uint64_t>(tempo_ticks[tempo_cursor]) * kmul / division / grid.ticks_per_row;
        }
    }

    // К началу трека: курсоры дорожек, первое событие и первая смена темпа.
    void rewind(uint8_t global_volume) {
        src->rewind();
        tempo_cursor = 0;
        cur_global   = global_volume;
        fetch_event();
        aim_tempo();
    }

    // SysEx строки: его события исполняются по порядку.
    SOUNDSINTH_NOINLINE void handle_sysex(uint8_t delay) {
        uint32_t pos = e.d1 | e.d2 << 8 | e.pad << 16;
        SysexEvent ev[kMaxSysexEvents];
        const uint32_t n = sysex_at(src->file, pos, kMaxFileBytes, ev);
        for (uint32_t i = 0; i < n; ++i) {
            handle(Event{e.tick, ev[i].status, ev[i].d1, ev[i].d2, 0}, delay);
        }
    }

    void handle(const Event& x, uint8_t delay) {
        if (s_trace && s_trace->event) s_trace->event(s_trace->user, x.status, x.d1, x.d2, delay);
        cv->handle(x, ev_mt, delay);
    }

    // Собрать строку row_abs в cv->cells.
    void step(uint32_t row_abs) {
        cv->begin_row();

        while (have_event) {
            if (ev_row > row_abs) break;
            const uint8_t delay = static_cast<uint8_t>(ev_mt - ev_row * grid.ticks_per_row);
            if (e.status == kSysexHead || e.status == kSysexFirstHead) {
                handle_sysex(delay);
            } else {
                handle(e, delay);
            }
            fetch_event();
        }

        // Смена темпа - в свободную колонку эффекта этой строки; с 64 каналами
        // свободная почти всегда есть, а смены темпа редки.
        while (tempo_cursor < tempo_count && tempo_row <= row_abs) {
            const uint8_t want = engine_tempo(tracker_tempo_exact(bpm_of(tempo_us[tempo_cursor]), grid));
            if (want != cv->cur_tempo) {
                if (!cv->write_row_effect(Effect::SetTempo, want)) { // все заняты - на следующей строке
                    ++cv->stats->tempo_deferred;
                    break;
                }
                cv->set_tempo(want);
                if (s_trace) ++s_trace->row_effects;
            }
            ++tempo_cursor;
            aim_tempo();
        }

        // Общая громкость - после темпа и по тому же правилу: первая свободная
        // колонка эффекта, иначе на следующей строке.
        if (cv->want_global != cur_global && cv->write_row_effect(Effect::SetGlobalVolume, cv->want_global)) {
            cur_global = cv->want_global;
            if (s_trace) ++s_trace->row_effects;
        }

        cv->finish_row(static_cast<uint64_t>(row_abs) * grid.ticks_per_row);
        if (s_trace && s_trace->row_done) s_trace->row_done(s_trace->user, cv->cells);
    }
};

// Всё, что нужно, чтобы выдать строки трека заново, не перечитывая файл с
// карты. Лежит в PSRAM рядом с файлом.
struct Replay {
    EventSource events;
    RowStepper step;
    uint32_t row          = 0;
    uint32_t total_rows   = 0;
    uint8_t start_tempo   = 0;
    uint8_t global_volume = 0;
    // Длительность трека и кадр начала каждого паттерна - посчитаны при разборе.
    uint32_t total_frames             = 0;
    const uint32_t* frames_at_pattern = nullptr;
    uint32_t pattern_count            = 0;
};

// Счётчики повтора: конвертер пишет потери раскладки на каждом проходе, а
// повторов за трек сколько угодно - без отдельного места числа загрузки
// удваивались бы с каждой перемоткой.
LoadStats s_replay_stats;

// К началу трека, нумерация инструментов и сэмплов сохраняется.
SOUNDSINTH_COLD void rewind_replay(Replay& r) {
    s_replay_stats   = LoadStats{};
    r.step.cv->stats = &s_replay_stats;
    r.step.cv->reset_for_replay(r.start_tempo, r.global_volume);
    r.step.rewind(r.global_volume);
    r.row = 0;
}

// Строка для секвенсора. Он ведёт позицию сам и просит строки по порядку;
// назад - только перемоткой, и тогда трек прогоняется с начала: состояние
// каналов иначе не восстановить, прыжок дал бы чужой тембр и высоту.
void fetch_row(uint16_t pattern_idx, uint16_t row, model::PatternCell* out, uint8_t channels) {
    replay_row_at(static_cast<uint32_t>(pattern_idx) * kRowsPerPattern + row, out, channels);
}

using util::be16;
using util::be32;

// Сетка под темп - по времени, а не по крайним темпам: крайний темп может
// держаться мгновение. Ошибка сетки - сумма по отрезкам карты: вес отрезка
// на (d - 1), d - отношение требуемого темпа к достижимому, большего к
// меньшему. При равной ошибке остаётся первая, более мелкая сетка.
Grid choose_grid(EventSource& src, const uint32_t* tempo_ticks, const uint32_t* tempo_us, uint32_t tempo_count, uint32_t max_tick) {
    Grid grid = kGrids[0];
    // Снаружи отрезки темпа, внутри - вес курсорами дорожек и все сетки разом:
    // карта упорядочена, тики дорожек не убывают, поэтому хватает одного
    // прохода по событиям.
    constexpr uint32_t kGridCount = std::size(kGrids);
    double errs[kGridCount]       = {};
    // Файл без смены темпа - один отрезок в 120 BPM, умолчание SMF. Без него
    // ошибки всех сеток нулевые и выигрывает первая (32/6): темп 960 упирается
    // в 255, трек идёт вчетверо медленнее.
    const uint32_t seg_count = tempo_count ? tempo_count : 1u;
    auto seg_tick            = [&](uint32_t i) -> uint32_t { return tempo_count ? tempo_ticks[i] : 0u; };
    auto seg_us              = [&](uint32_t i) -> uint32_t { return tempo_count ? tempo_us[i] : kSmfDefaultTempoUs; };
    src.rewind();
    Event ne{};
    bool have = src.pull(ne);
    for (uint32_t i = 0; i < seg_count; ++i) {
        const uint64_t until = (i + 1 < seg_count) ? seg_tick(i + 1) : max_tick;
        uint32_t weight      = 0;
        while (have && ne.tick < until) {
            if ((ne.status & kKindMask) == kStatusNoteOn && ne.d2 != 0 && ne.tick >= seg_tick(i)) ++weight;
            have = src.pull(ne);
        }
        for (uint32_t gi = 0; gi < kGridCount; ++gi) {
            const Grid& g = kGrids[gi];
            // Вес отрезка - число нот в нём плюс длительность в тиках MIDI / 64:
            // одни ноты дают нулевой вес пустому отрезку, одно время - перевес
            // короткому вступлению.
            // Последний отрезок бывает отрицательным: темп стоит после последнего
            // события канала (мета в max_tick не входят). Такой отрезок пуст, иначе
            // беззнаковая разность заворачивается, и он один выбирает сетку.
            const uint64_t length = until > seg_tick(i) ? until - seg_tick(i) : 0;
            const double span     = static_cast<double>(weight) + static_cast<double>(length) / 64.0;
            const double want     = tracker_tempo_exact(bpm_of(seg_us(i)), g);
            // Округление до целого - часть ошибки: темп движка целый, и сетка, дающая
            // 66.67, врёт на полпроцента весь трек, а сетка с ровными 50 не врёт.
            const double got = engine_tempo(want);
            if (want > 0.0) {
                const double ratio  = want / got;
                const double d      = ratio > 1.0 ? ratio : 1.0 / ratio;
                errs[gi]           += span * (d - 1.0);
            }
        }
    }
    double best_err = 1e300;
    for (uint32_t gi = 0; gi < kGridCount; ++gi) {
        if (errs[gi] < best_err - 1e-9) {
            best_err = errs[gi];
            grid     = kGrids[gi];
        }
    }
    return grid;
}

} // namespace

void set_trim_lead_silence(bool on) {
    s_trim_lead_silence = on;
}

void set_trim_tail_silence(bool on) {
    s_trim_tail_silence = on;
}

void set_forced_grid(uint8_t rows_per_beat, uint8_t ticks_per_row) {
    s_forced_grid = Grid{rows_per_beat, ticks_per_row};
}

void set_convert_trace(ConvertTrace* trace) {
    s_trace = trace;
}

const LoadStats& last_load_stats() {
    return s_stats;
}

uint32_t replay_row_count() {
    return s_replay != nullptr ? s_replay->total_rows : 0u;
}

void replay_rewind() {
    if (s_replay != nullptr) rewind_replay(*s_replay);
}

void replay_row_at(uint32_t abs_row, model::PatternCell* out, uint8_t channels) {
    if (s_replay == nullptr) return;
    Replay& r = *s_replay;
    if (abs_row < r.row) rewind_replay(r);
    while (r.row <= abs_row && r.row < r.total_rows) {
        r.step.step(r.row++);
    }
    if (abs_row >= r.total_rows) return; // за концом трека строк нет
    const uint8_t n = channels < kMaxChannels ? channels : kMaxChannels;
    for (uint8_t c = 0; c < n; ++c) {
        out[c] = r.step.cv->cells[c];
    }
}

uint32_t last_total_frames() {
    return s_replay != nullptr ? s_replay->total_frames : 0u;
}

uint16_t order_positions_in_frames(uint32_t frames) {
    if (s_replay == nullptr || s_replay->frames_at_pattern == nullptr) return 1;
    const Replay& r = *s_replay;
    uint16_t n      = 1;
    while (n < r.pattern_count && r.frames_at_pattern[n] < frames) {
        ++n;
    }
    return n;
}

const model::PatternCell* replay_next_row() {
    if (s_replay == nullptr) return nullptr;
    Replay& r = *s_replay;
    if (r.row >= r.total_rows) return nullptr;
    r.step.step(r.row++);
    return r.step.cv->cells;
}

bool sniff(const uint8_t* head, uint32_t bytes) {
    return bytes >= 4 && std::memcmp(head, "MThd", 4) == 0;
}

SOUNDSINTH_COLD bool load(io::ByteSource src, uint32_t file_length, memory::TrackMemory& mem, const bank::Bank& bank, Song& out, const char** error_out,
                          bool metadata_only) {
    auto fail = [&](const char* why) {
        if (error_out) *error_out = why;
        return false;
    };
    if (error_out) *error_out = nullptr;
    s_stats = LoadStats{};
    // Прошлый трек снесён вместе с памятью: указатель в неё держать нельзя.
    s_replay = nullptr;
    if (!bank.valid()) return fail("instrument bank not loaded");
    if (file_length < 14) return fail("file shorter than the MThd header");
    if (file_length > kMaxFileBytes) return fail("the .mid file does not fit PSRAM");

    // Файл целиком кладётся в PSRAM: разбор снуёт по дорожкам, а через шину
    // это были бы сотни мелких перемоток. Резидентно, а не во временное:
    // события читаются курсором в момент выборки, строки делаются по ходу
    // игры.
    uint8_t* file = memory::psram_resident_new<uint8_t>(mem.psram, file_length);
    if (!file) return fail("the .mid file does not fit PSRAM");
    if (!src.seek(src.self, 0)) return fail("seek of .mid to the start failed");
    if (src.read(src.self, file, file_length) != file_length) return fail("the .mid file was not read to the end");

    if (!sniff(file, file_length)) return fail("not a Standard MIDI File");
    const uint32_t header_len  = be32(file + 4);
    const uint16_t format      = be16(file + 8);
    const uint16_t track_count = be16(file + 10);
    uint16_t division          = be16(file + 12);
    if (format > 1) return fail("SMF format 2 is not supported");
    if (division & 0x8000u) division = ppqn_from_smpte(division);
    if (division == 0) division = 96;
    if (track_count == 0 || track_count > kMaxTracks) return fail("no tracks or too many of them");

    // --- Разбор дорожек ---

    // Курсоры дорожек: границы чанка и позиция разбора. Событий массивом нет
    // вовсе - они читаются из файла в момент выборки. Резидентно, вместе с
    // файлом: по ним трек читается и во время игры.
    TrackCursor* tracks = memory::psram_resident_new<TrackCursor>(mem.psram, kMaxTracks);
    if (!tracks) return fail(".mid track cursors do not fit PSRAM");
    for (uint32_t t = 0; t < kMaxTracks; ++t) {
        tracks[t] = TrackCursor{};
    }
    // Проход разбора: границы чанков, карта темпа, стандарт файла, первая и последняя нота. События потом читает курсор из того же файла,
    // со сдвигом на первую ноту. Настройки и темп до первой ноты прижимаются
    // к тику 0, на нём - по номеру дорожки; карта темпа сдвигается после
    // сортировки по сырым тикам, чтобы побеждал последний темп перед нотой.
    uint32_t lead = 0;
    // Хвост после последней ноты ограничен kTailBeats долями: у битого файла
    // за песней лежат выключения нот с испорченными дельтами, и трек тянулся
    // бы часами. Тики внутри дорожки не убывают: обрыву хватает выхода из чтения.
    uint32_t tail_cap = 0xffffffffu;
    // Карта темпа под потолок сразу: он мал (1024 смены, 8 КБ), а второй
    // проход только ради точного размера стоил бы полного разбора файла.
    // Резидентно: смены темпа выписываются в строки по ходу игры.
    uint32_t* tempo_ticks = memory::psram_resident_new<uint32_t>(mem.psram, kMaxTempoChanges);
    uint32_t* tempo_us    = memory::psram_resident_new<uint32_t>(mem.psram, kMaxTempoChanges);
    if (!tempo_ticks || !tempo_us) return fail(".mid tempo map does not fit PSRAM");

    // Источник событий поверх курсоров: один на проход разбора, выбор сетки и
    // сборку строк.
    EventSource events;
    events.file          = file;
    events.cur           = tracks;
    uint16_t chunk_count = 0;
    {
        uint32_t pos = 8 + header_len;
        for (uint16_t t = 0; t < track_count; ++t) {
            // Файл кончился раньше заявленных дорожек - играем те, что есть:
            // таких в наборе из 126 тысяч .mid 0.3%, и они звучат. Чужой чанк среди дорожек -
            // отказ, как у OpenMPT: дальше по файлу дорожки уже не найти, а
            // молча потерять половину трека хуже, чем не играть его вовсе.
            if (pos + 8 > file_length) break;
            if (std::memcmp(file + pos, "MTrk", 4) != 0) return fail("foreign chunk among the .mid tracks");
            const uint32_t len   = be32(file + pos + 4);
            const uint32_t start = pos + 8;
            const uint32_t end   = start + len > file_length ? file_length : start + len;
            pos                  = start + len;

            // Границы чанка - курсору: разбирает дорожку он, здесь только
            // находятся чанки.
            tracks[t].start = start;
            tracks[t].end   = end;
            ++chunk_count;
        }
    }
    // Дорожек в заголовке бывает больше, чем чанков в файле: играем те, что
    // нашлись, чужие курсоры к разбору не допускаются.
    events.track_count = chunk_count;

    Scan scan;
    scan.tempo_ticks = tempo_ticks;
    scan.tempo_us    = tempo_us;
    events.scan      = &scan;
    events.rewind();
    {
        Event ev;
        while (events.pull(ev)) {
        }
    }
    events.scan = nullptr;

    const uint32_t tempo_count = scan.tempo_count;
    uint32_t max_tick          = scan.max_tick;
    s_stats.events             = scan.events;
    s_stats.events_bytes       = scan.events * static_cast<uint32_t>(sizeof(Event));

    if (s_trim_lead_silence && scan.lead_tick != 0xffffffffu) lead = scan.lead_tick;
    if (s_trim_tail_silence && scan.has_note) {
        const uint32_t room = 0xffffffffu - scan.last_note_tick;
        const uint32_t tail = kTailBeats * division;
        tail_cap            = tail < room ? scan.last_note_tick + tail : 0xffffffffu;
    }
    // Разбор считал максимум и по событиям за хвостом; сетка выбирается по
    // длине трека.
    if (max_tick > tail_cap) max_tick = tail_cap;
    if (max_tick == 0) return fail("no events in the file");

    // Карта собрана по дорожкам подряд - упорядочить по тику, устойчиво (равный
    // тик - по номеру дорожки, как у OpenMPT). Иначе записи следующей дорожки
    // срабатывают пачкой SetTempo на одной строке. Вставками: дорожка даёт
    // упорядоченный кусок, у файла с одной дорожкой темпа сдвигов нет.
    for (uint32_t i = 1; i < tempo_count; ++i) {
        const uint32_t tick = tempo_ticks[i];
        const uint32_t us   = tempo_us[i];
        uint32_t j          = i;
        while (j > 0 && tempo_ticks[j - 1] > tick) {
            tempo_ticks[j] = tempo_ticks[j - 1];
            tempo_us[j]    = tempo_us[j - 1];
            --j;
        }
        tempo_ticks[j] = tick;
        tempo_us[j]    = us;
    }

    if (lead > 0) {
        for (uint32_t i = 0; i < tempo_count; ++i) {
            tempo_ticks[i] = tempo_ticks[i] > lead ? tempo_ticks[i] - lead : 0;
        }
        max_tick = max_tick > lead ? max_tick - lead : 0;
        if (max_tick == 0) return fail("no events in the file after the first note");
    }

    // --- Сетка под темп ---
    // Края трека найдены - теперь тот же источник отдаёт события уже со
    // сдвигом начала и обрывом хвоста.
    events.lead     = lead;
    events.tail_cap = tail_cap;

    const bool forced             = s_forced_grid.rows_per_beat && s_forced_grid.ticks_per_row;
    const Grid grid               = forced ? s_forced_grid : choose_grid(events, tempo_ticks, tempo_us, tempo_count, max_tick);
    const uint32_t start_tempo_us = tempo_count ? tempo_us[0] : kSmfDefaultTempoUs;
    const double start_bpm        = bpm_of(start_tempo_us);
    const uint8_t tracker_tempo   = engine_tempo(tracker_tempo_exact(start_bpm, grid));

    // Тик модуля = тик MIDI * строк_на_долю * тиков_на_строку / PPQN.
    const uint64_t mod_ticks = (static_cast<uint64_t>(max_tick) * grid.rows_per_beat * grid.ticks_per_row + division - 1) / division;
    // Хвост после последнего события (kTailMs). Без него релиз огибающей и
    // хвост ревербератора срезаются на полном уровне, и в конце слышен щелчок.
    // Строки хвоста - по темпу в конце трека: на нём хвост и играется.
    const uint32_t end_tempo_us = tempo_count ? tempo_us[tempo_count - 1] : kSmfDefaultTempoUs;
    const double end_bpm        = bpm_of(end_tempo_us);
    const uint32_t tail_rows    = static_cast<uint32_t>(kTailMs * end_bpm * grid.rows_per_beat / 60000.0 + 0.5);
    // Строки - в 64 битах и проверка до сужения: у битого файла (division
    // единицы, тики в сотни миллионов) частное больше 2^32, и усечённое
    // прошло бы проверку.
    // После проверки строки, тики модуля и строки событий - в 32 битах.
    const uint64_t rows64 = mod_ticks / grid.ticks_per_row + 1 + tail_rows;
    if (rows64 > static_cast<uint64_t>(kMaxPatterns) * kRowsPerPattern) return fail("track too long for the grid");
    const uint32_t total_rows    = static_cast<uint32_t>(rows64);
    const uint32_t pattern_count = (total_rows + kRowsPerPattern - 1) / kRowsPerPattern;
    // Последний паттерн - ровно столько строк, сколько занято, а не 128:
    // иначе в конце трека до 127 строк тишины, и плата позже переходит к
    // следующему треку.
    auto rows_in = [&](uint32_t pat) -> uint16_t {
        const uint32_t rest = total_rows - pat * kRowsPerPattern;
        return static_cast<uint16_t>(rest < kRowsPerPattern ? rest : kRowsPerPattern);
    };

    init_song_header(out, grid, tracker_tempo);
    out.format_version = format;
    // Для хоста: заголовок файла и имя первой дорожки, кроме "untitled".
    {
        const uint16_t raw_division = be16(file + 12);
        out.midi_header[0]          = events.track_count;
        out.midi_header[1]          = raw_division & 0x8000u ? 0 : raw_division;
        out.midi_header[2]          = static_cast<uint16_t>(start_bpm + 0.5);
        out.midi_standard           = scan.standard;
        static_assert(sizeof(bank.header->name) == Song::kMidiBankName, "the bank name length is shared with the host strings");
        out.midi_bank          = bank.header->name;
        out.midi_bank_external = bank.pcm == nullptr; // PCM не в памяти - банк с карты
        copy_title(out, scan.name, scan.name_len);
    }
    // Тиков в секунду с округлением: перевод огибающих и затухания из
    // миллисекунд банка.
    const uint32_t ticks_per_second_rounded = engine_ticks_per_second_rounded(tracker_tempo);

    // --- Служебные карты в PSRAM ---
    // В PSRAM, не в SRAM (у GeneralUser GS около 26 КБ): инструмент банка ->
    // инструмент песни, сэмпл банка -> сэмпл песни, held [канал MIDI][нота]
    // [слой] -> канал трекера (kNoTrackerChannel - нет), pending, кэш слоёв. Резидентно:
    // конвертер читает их при каждой выдаче строк по ходу игры, а временное
    // заморозка отдаёт страницам сэмплов.
    //
    // Инструмент песни - на инструмент банка, а не на слой: слои одного
    // инструмента банка различаются только полосой velocity для выбора, а
    // Instrument, огибающие и keymap у них одни.
    uint16_t* song_inst_of        = memory::psram_resident_new<uint16_t>(mem.psram, bank.header->instrument_count);
    uint16_t* bank_to_song_sample = memory::psram_resident_new<uint16_t>(mem.psram, bank.header->sample_count);
    uint8_t* held                 = memory::psram_resident_new<uint8_t>(mem.psram, kHeldBytes);
    // "Нота отпущена, но держится педалью" - отдельным флагом, а не меткой
    // внутри held: там номера каналов, и метка путалась бы с номером.
    uint8_t* pending = memory::psram_resident_new<uint8_t>(mem.psram, kPendingBytes);
    // Кэш выбора слоёв: ключ - пресет, клавиша и полоса силы удара. Прямое
    // отображение, 24 КБ PSRAM; ключ 0 невозможен (полоса силы
    // удара с нуля не начинается), поэтому нулевая память - пустой кэш.
    LayerCacheEntry* layer_cache = memory::psram_resident_new<LayerCacheEntry>(mem.psram, kLayerCacheSlots);
    if (!song_inst_of || !bank_to_song_sample || !held || !pending || !layer_cache) {
        return fail("helper maps do not fit PSRAM");
    }

    // Файл уже в PSRAM, источник больше не читается: долгие проходы разбора
    // сами обслуживают шину и карту хоста, иначе тот на секунды остаётся без
    // ответа. На ПК serve пуст.
    auto serve = [&]() {
        if (bank.serve) bank.serve(bank.serve_user);
    };

    // Номера слоям (инструмент песни на инструмент банка) и сэмплам банка
    // даёт конвертер в момент постановки ноты: отдельного прохода для выбора
    // слоёв нет, инструменты песни строятся после паттернов. Резидентно,
    // вместе с файлом и курсорами: строки делаются по ходу игры.
    auto* cv_mem = memory::psram_resident_new<Converter>(mem.psram, 1);
    if (!cv_mem) return fail(".mid converter state does not fit PSRAM");
    Converter& cv = *new (cv_mem) Converter{}; // умолчания полей
    cv.bank       = bank;
    cv.stats      = &s_stats;
    cv.grid       = grid;
    gm_drum_default(cv.drum_channel);
    cv.held                = held;
    cv.pending             = pending;
    cv.layer_cache         = layer_cache;
    cv.song_inst_of        = song_inst_of;
    cv.bank_to_song_sample = bank_to_song_sample;
    cv.clear_maps(bank.header->instrument_count, bank.header->sample_count);
    cv.cur_tempo     = tracker_tempo;
    cv.vibrato_speed = vibrato_speed_at(tracker_tempo);
    cv.want_global   = out.default_global_volume;
    // Числа слоёв в LoadStats - до сборки инструментов: они нужны и для
    // невлезшего файла.
    auto note_layer_stats = [&]() {
        uint32_t km   = 0;
        uint32_t envs = 0;
        for (uint16_t i = 0; i < cv.used_instrument_count; ++i) {
            const bank::BankInstrument& bi  = bank.instruments[cv.used_instruments[i]];
            km                             += bi.keymap_count;
            if (bi.env_volume != bank::kNoIndex) ++envs;
            if (bi.env_filter != bank::kNoIndex) ++envs;
        }
        s_stats.layers_known  = true;
        s_stats.instruments   = cv.used_instrument_count;
        s_stats.samples       = cv.used_sample_count;
        s_stats.keymap_ranges = km;
        s_stats.envelopes     = envs;
        // Верхняя оценка на случай отказа (огибающие по ссылкам, арена их делит);
        // при успешной загрузке ниже - настоящие числа арены.
        s_stats.arena_bytes = static_cast<uint32_t>(cv.used_instrument_count * sizeof(Instrument) + cv.used_sample_count * sizeof(SampleDescriptor) +
                                                    km * sizeof(KeymapRange) + envs * sizeof(Envelope));
    };

    // --- Паттерны ---
    uint16_t* order   = memory::arena_new<uint16_t>(mem.resident, pattern_count);
    Pattern* patterns = memory::arena_new<Pattern>(mem.resident, pattern_count);
    if (!order || !patterns) return fail("resident memory overflowed (patterns)");
    for (uint32_t i = 0; i < pattern_count; ++i) {
        order[i] = static_cast<uint16_t>(i);
    }
    out.order         = order;
    out.order_count   = static_cast<uint16_t>(pattern_count);
    out.patterns      = patterns;
    out.pattern_count = static_cast<uint16_t>(pattern_count);

    // Кадр начала каждого паттерна - для упреждения загрузки (сколько позиций
    // order играется за первые N секунд).
    uint32_t* frames_at_pattern = memory::psram_resident_new<uint32_t>(mem.psram, pattern_count);
    if (!frames_at_pattern) return fail(".mid frame map does not fit PSRAM");

    // Шаг объявлен снаружи блока: его слепок уходит в Replay, по нему строки
    // идут при игре.
    RowStepper step;
    uint32_t total_frames_out = 0;
    {
        // Общая громкость: выписанная - у шага, запрошенная (SysEx Master
        // Volume) - у конвертера. Пока файл её не шлёт, обе равны умолчанию и
        // колонку эффекта не занимают.
        step.cv          = &cv;
        step.src         = &events;
        step.tempo_ticks = tempo_ticks;
        step.tempo_us    = tempo_us;
        step.tempo_count = tempo_count;
        step.division    = division;
        step.grid        = grid;
        step.kmul        = static_cast<uint32_t>(grid.rows_per_beat) * grid.ticks_per_row;
        // Границы 32 бит у тика модуля: r * K < 65535 * 65025 < 2^32; тик
        // модуля события не больше тика модуля трека, а тот меньше
        // 4096 x 128 x 255 (проверка числа строк выше).
        step.rewind(out.default_global_volume);

        // Проход по всем строкам: конвертер раздаёт номера инструментов и
        // записей сэмплов в момент постановки ноты, здесь же считается
        // длительность по темпу каждой строки. Строки не упаковываются: трек
        // играет тот же шаг, из файла.
        // Кадры на строку - тиков на строку по формуле тика движка
        // (compute_tick_samples), с тем же округлением.
        uint64_t frames = 0;
        for (uint32_t p = 0; p < pattern_count; ++p) {
            serve();
            frames_at_pattern[p] = frames > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(frames);
            for (uint32_t r = 0; r < rows_in(p); ++r) {
                step.step(p * kRowsPerPattern + r);
                const uint32_t tick_samples  = cv.cur_tempo != 0 ? engine_tick_samples(cv.cur_tempo) : 0u;
                frames                      += static_cast<uint64_t>(tick_samples) * grid.ticks_per_row;
            }
            patterns[p].row_count     = rows_in(p);
            patterns[p].channel_count = kMaxChannels;
            // Данных в зоне паттернов нет: строку даёт row_fetch.
            patterns[p].psram_offset = Pattern::kInvalidOffset;
        }
        total_frames_out = frames > 0xffffffffu ? 0xffffffffu : static_cast<uint32_t>(frames);
    }

    // Ревербератор включает конвертер: посыл выписывается на строке, а флаг
    // песни читает движок при создании.
    if (cv.used & model::kMidiReverb) out.reverb_enabled = true;
    if (cv.used & model::kMidiChorus) out.chorus_enabled = true;
    out.midi_used     = cv.used;
    out.channel_sends = cv.sends;
    // Не влезла - трек играет без эха.
    if (cv.used & model::kMidiDelay) out.delay_line = memory::psram_resident_new<int16_t>(mem.psram, model::kDelayLineLen);
    out.delay_enabled = out.delay_line != nullptr;
    out.delay         = cv.delay;

    // Состояние выдачи строк при игре: само оно в PSRAM, здесь слепок
    // указателей и курсоров.
    {
        Replay* r = memory::psram_resident_new<Replay>(mem.psram, 1);
        if (!r) return fail(".mid repeat state does not fit PSRAM");
        new (r) Replay{};
        r->events            = events;
        r->step              = step;
        r->step.src          = &r->events; // на свою копию источника, не на стековую
        r->total_rows        = total_rows;
        r->start_tempo       = tracker_tempo;
        r->global_volume     = out.default_global_volume;
        r->total_frames      = total_frames_out;
        r->frames_at_pattern = frames_at_pattern;
        r->pattern_count     = pattern_count;
        s_replay             = r;
        // Строки трек берёт из файла.
        out.row_fetch = &fetch_row;
        replay_rewind();
    }

    if (cv.used_instrument_count == 0) return fail("no bank instrument matched");
    note_layer_stats();

    // --- Инструменты и сэмплы песни ---
    uint32_t env_copies = 0; // огибающих в арене - для LoadStats
    if (const char* why = build_instruments(out, mem, bank, cv.used_instruments, cv.used_instrument_count, cv.used_sample_count, bank_to_song_sample,
                                            ticks_per_second_rounded, env_copies)) {
        return fail(why);
    }

    // Сколько PCM нужно песне: прогон, общий у нескольких записей, - один раз.
    // До заморозки зоны паттернов.
    uint32_t need = 0;
    for (uint32_t i = 0; i < out.sample_count; ++i) {
        const uint32_t pcm = bank.samples[out.samples[i].file_offset].pcm_offset;
        bool dup           = false;
        for (uint32_t j = 0; j < i && !dup; ++j) {
            dup = bank.samples[out.samples[j].file_offset].pcm_offset == pcm;
        }
        if (!dup) need += bank.samples[out.samples[i].file_offset].pcm_bytes;
    }
    if (const char* why = ensure_decode_table(bank, mem)) return fail(why);

    // Зона данных трека заморожена - остаток PSRAM сэмплам, временное
    // загрузчика тоже: дальше оно не читается. Строго после последней записи
    // в зону и до первой страницы.
    const uint32_t free_pages = memory::psram_freeze_track_data(mem.psram);
    {
        s_stats.psram_known     = true;
        s_stats.arena_bytes     = static_cast<uint32_t>(memory::arena_used(mem.resident));
        s_stats.envelopes       = env_copies;
        s_stats.free_pages      = free_pages;
        s_stats.samples_need_kb = need / 1024u;
        s_stats.patterns_kb     = mem.psram.track_data_end / 1024u;
    }

    if (metadata_only) return true;

    // --- Сэмплы: распаковка блоков банка в страницы PSRAM ---
    for (uint32_t i = 0; i < out.sample_count; ++i) {
        if (!load_sample_from_bank(mem, bank, out, static_cast<uint16_t>(i), error_out)) return false;
    }

    return true;
}

bool load_sample_from_bank(memory::TrackMemory& mem, const bank::Bank& bank, const Song& song, uint16_t index, const char** error_out) {
    if (error_out) *error_out = nullptr;
    if (index >= song.sample_count) return true;
    if (memory::sample_cache_find(mem.sample_cache, index) != nullptr) return true; // уже резидентен

    const uint16_t bs = static_cast<uint16_t>(song.samples[index].file_offset);
    if (!bank.valid() || bs >= bank.header->sample_count) {
        if (error_out) *error_out = ".mid sample points outside the bank";
        return false;
    }

    // Записи сэмпла с общим блоком PCM (разные затухание, панорама, частота)
    // берут одну цепочку страниц: при игре она только читается. Без этого на
    // Bohemian Rhapsody 9 МБ вместо полутора.
    uint16_t first    = memory::kPageChainEnd;
    uint16_t cp_page  = memory::kPageChainEnd;
    bool shared_chain = false;
    for (uint32_t other = 0; other < song.sample_count; ++other) {
        if (other == index) continue;
        if (song.samples[other].file_offset >= bank.header->sample_count) continue;
        if (bank.samples[song.samples[other].file_offset].pcm_offset != bank.samples[bs].pcm_offset) continue;
        const memory::SampleCacheEntry* e = memory::sample_cache_find(mem.sample_cache, static_cast<uint16_t>(other));
        if (e) {
            first        = e->first_page;
            cp_page      = e->checkpoint_first_page;
            shared_chain = true;
            break;
        }
    }
    if (first == memory::kPageChainEnd) {
        bool read_failed = false;
        first            = bank::bank_make_resident(bank, mem.bank_table, bs, mem.psram, &cp_page, &read_failed);
        if (first == memory::kPageChainEnd) {
            if (error_out) *error_out = read_failed ? bank::kBankReadError : kSamplesDoNotFit;
            return false;
        }
    }
    if (!memory::sample_cache_alloc_slot(mem.sample_cache, index, first, cp_page)) {
        // Цепочка, распакованная этим вызовом, иначе жила бы до смены трека,
        // а повтор после вытеснения распаковал бы её заново. Общую с другой
        // записью не трогать - она той записи.
        if (!shared_chain) memory::psram_free_chain(mem.psram, first);
        if (error_out) *error_out = memory::kSampleCatalogFull;
        return false;
    }
    return true;
}

} // namespace soundsinth::midi
