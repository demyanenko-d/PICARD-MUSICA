// SPDX-License-Identifier: MIT
#include "core/midi/midi_live.h"

#include <atomic>
#include <cstring>

#include "core/memory/psram_store.h"
#include "core/midi/bank_codec.h"
#include "core/midi/midi_sysex.h"

namespace soundsinth::midi {

using model::Envelope;
using model::Instrument;
using model::KeymapRange;
using model::SampleDescriptor;

namespace {

// Сколько раз на одну постройку вытеснить и повторить.
constexpr uint32_t kMaxEvictions = 8;

// Сетка живой песни: долей нет (rows_per_beat 0), строка - тики потока.
Grid live_grid(uint8_t ticks_per_row) {
    return Grid{0, ticks_per_row};
}

} // namespace

const char* LiveMidi::begin(model::Song& song, memory::TrackMemory& mem, const bank::Bank& bank, uint8_t ticks_per_row, uint8_t tempo, RequestFn request,
                            RetireFn retire, void* user) {
    if (!bank.valid()) return "instrument bank not loaded";
    song_            = &song;
    mem_             = &mem;
    request_         = request;
    retire_          = retire;
    user_            = user;
    records_free_    = kLiveMaxSamples;
    records_leaving_ = 0;
    row_             = 0;
    counters_        = LiveCounters{};
    in_prefetch_     = false;
    stats_           = LoadStats{};
    std::memset(last_row_, 0, sizeof(last_row_));
    envelope_clock_ = 0;
    keymap_used_    = 0;

    init_song_header(song, live_grid(ticks_per_row), tempo);
    song.channel_count = kMaxChannels;
    // Ревербератор включён всегда: линии заводятся при сборке движка, а будет
    // ли поток слать CC91, заранее неизвестно. При нулевых посылах шина молчит.
    song.reverb_enabled = true;
    song.chorus_enabled = true; // так же для CC93
    song.delay_enabled  = true; // линия эха - с первым посылом, take_delay_line
    delay_retry_row_    = 0;
    if (const char* why = alloc_resident(song, mem, bank)) return why;
    if (const char* why = alloc_maps(mem, bank)) return why;
    setup_converter(bank, ticks_per_row, tempo, song.default_global_volume);
    // Тиков в секунду для огибающих и затухания.
    ticks_per_second_rounded_ = engine_ticks_per_second_rounded(tempo);
    return nullptr;
}

const char* LiveMidi::alloc_resident(model::Song& song, memory::TrackMemory& mem, const bank::Bank& bank) {
    // Худший случай арены: живые чипы, постоянная часть живого входа при
    // огибающих в потолок sf2bake и ревербератор; 64 Б - выравнивание блоков.
    constexpr size_t kEnvelopeBytes =
        model::envelope_stored_bytes(bank::kBakedEnvelopePoints) + sizeof(*envelope_bank_) + sizeof(*envelope_refs_) + sizeof(*envelope_freed_);
    constexpr size_t kRecordBytes = sizeof(*record_bank_) + sizeof(*record_state_) + sizeof(*record_row_);
    static_assert(memory::kLiveKeepBytes + sizeof(Converter) + kLiveEnvelopes * kEnvelopeBytes + kLiveMaxSamples * kRecordBytes +
                          sizeof(bank::BankDecodeTable) + memory::kPlayScratchBytes + 64u <=
                      memory::kResidentMetadataBytes,
                  "the live input with the live chips and the reverb must fit the metadata pool");
    song.instruments = memory::psram_resident_init<Instrument>(mem.psram, kLiveMaxInstruments);
    song.samples     = memory::psram_resident_init<SampleDescriptor>(mem.psram, kLiveMaxSamples);
    cv_              = memory::arena_new<Converter>(mem.resident);
    // Место огибающей - по самой длинной огибающей банка, а не на 25 точек.
    uint8_t points = 0;
    for (uint16_t i = 0; i < bank.header->envelope_count; ++i) {
        if (bank.envelopes[i].point_count > points) points = bank.envelopes[i].point_count;
    }
    if (points > bank::kBakedEnvelopePoints) return "bank envelopes are longer than the live input allows";
    envelope_stride_ = static_cast<uint16_t>(model::envelope_stored_bytes(points));
    envelope_pool_   = static_cast<uint8_t*>(memory::arena_alloc_array(mem.resident, kLiveEnvelopes, envelope_stride_, alignof(Envelope)));
    envelope_bank_   = memory::arena_new<uint16_t>(mem.resident, kLiveEnvelopes);
    envelope_refs_   = memory::arena_new<uint8_t>(mem.resident, kLiveEnvelopes);
    envelope_freed_  = memory::arena_new<uint32_t>(mem.resident, kLiveEnvelopes);
    record_bank_     = memory::arena_new<uint16_t>(mem.resident, kLiveMaxSamples);
    record_state_    = memory::arena_new<RecordState>(mem.resident, kLiveMaxSamples);
    record_row_      = memory::arena_new<uint32_t>(mem.resident, kLiveMaxSamples);
    if (!song.instruments || !song.samples || !cv_ || !envelope_pool_ || !envelope_bank_ || !envelope_refs_ || !envelope_freed_ || !record_bank_ ||
        !record_state_ || !record_row_) {
        return "resident memory overflowed (live song)";
    }
    for (uint16_t i = 0; i < kLiveEnvelopes; ++i) {
        envelope_bank_[i] = bank::kNoIndex;
    }
    for (uint16_t i = 0; i < kLiveMaxSamples; ++i) {
        record_bank_[i] = bank::kNoSample;
    }
    song.instrument_count = 0;
    song.sample_count     = 0;

    if (const char* why = ensure_decode_table(bank, mem)) return why;
    keymap_pool_ = memory::psram_resident_init<KeymapRange>(mem.psram, kLiveKeymapRanges);
    if (!keymap_pool_) return "PSRAM track data overflowed (live song keymap)";
    return nullptr;
}

const char* LiveMidi::alloc_maps(memory::TrackMemory& mem, const bank::Bank& bank) {
    // Карты конвертера - в данных трека PSRAM: паттернов у живой песни нет,
    // карты живут до смены трека.
    Converter& cv          = *cv_;
    cv.song_inst_of        = memory::psram_resident_new<uint16_t>(mem.psram, bank.header->instrument_count);
    cv.bank_to_song_sample = memory::psram_resident_new<uint16_t>(mem.psram, bank.header->sample_count);
    cv.held                = memory::psram_resident_new<uint8_t>(mem.psram, kHeldBytes);
    cv.pending             = memory::psram_resident_new<uint8_t>(mem.psram, kPendingBytes);
    cv.layer_cache         = memory::psram_resident_new<LayerCacheEntry>(mem.psram, kLayerCacheSlots);
    if (!cv.song_inst_of || !cv.bank_to_song_sample || !cv.held || !cv.pending || !cv.layer_cache) {
        return "live input helper maps do not fit PSRAM";
    }
    cv.clear_maps(bank.header->instrument_count, bank.header->sample_count);
    // Остаток PSRAM - сэмплам.
    (void)memory::psram_freeze_track_data(mem.psram);
    return nullptr;
}

void LiveMidi::setup_converter(const bank::Bank& bank, uint8_t ticks_per_row, uint8_t tempo, uint8_t global_volume) {
    Converter& cv = *cv_;
    cv.bank       = bank;
    cv.stats      = &stats_;
    cv.grid       = live_grid(ticks_per_row);
    gm_drum_default(cv.drum_channel);
    cv.cur_tempo         = tempo;
    cv.vibrato_speed     = vibrato_speed_at(tempo);
    cv.want_global       = global_volume;
    cv.live              = this;
    song_->channel_sends = cv.sends;
}

void LiveMidi::take_delay_line(memory::TrackMemory& mem) {
    constexpr uint32_t kBytes      = model::kDelayLineLen * sizeof(int16_t);
    const memory::PsramBlock block = memory::psram_alloc(mem.psram.alloc, static_cast<uint16_t>(memory::psram_pages_for(kBytes)));
    if (!block.valid()) {
        delay_retry_row_ = row_ + ticks_per_second_rounded_ / cv_->grid.ticks_per_row;
        return;
    }
    auto* line = reinterpret_cast<int16_t*>(memory::psram_block_ptr(mem.psram, block));
    std::memset(line, 0, kBytes);
    // Рендер на другом ядре: указатель - после обнулённой линии.
    std::atomic_thread_fence(std::memory_order_release);
    song_->delay_line = line;
}

void LiveMidi::begin_row() {
    cv_->begin_row();
}

void LiveMidi::event(uint8_t status, uint8_t d1, uint8_t d2, uint8_t delay) {
    Event e{};
    e.status = status;
    e.d1     = d1;
    e.d2     = d2;
    cv_->handle(e, row_ * cv_->grid.ticks_per_row + delay, delay);
}

void LiveMidi::prefetch_note(const ProgramChoice& choice, bool drum, ResetKind mode, uint8_t ch, uint8_t note, uint8_t velocity) {
    bank::NoteLayer picked[bank::kMaxNoteLayers];
    bool capped = false;
    // Всё, что заведено отсюда, заведено заранее; заведённое мимо этого флага
    // родилось на тике самой ноты, и PCM за неё заказать уже поздно.
    in_prefetch_           = true;
    uint8_t key            = cv_->shifted_key(ch, note);
    const PresetRef preset = pick_preset(cv_->bank, choice, drum, mode, key);
    cv_->acquire_layers(preset.bank, preset.program, key, velocity, picked, capped);
    in_prefetch_ = false;
}

void LiveMidi::finish_row() {
    cv_->finish_row(static_cast<uint64_t>(row_) * cv_->grid.ticks_per_row);
    song_->delay = cv_->delay;
    ++row_;
}

// --- Номера инструментов и вытеснение ---

bool LiveMidi::slot_live(uint16_t slot) const {
    return slot < cv_->used_instrument_count && cv_->song_inst_of[cv_->used_instruments[slot]] == slot;
}

// Звучит нота инструмента или доигрывает релиз - с запасом в секунду: голос
// гаснет по затуханию, а не ровно в расчётный тик.
void LiveMidi::sounding_slots(uint32_t (&mask)[kLiveMaxInstruments / 32u]) const {
    const uint32_t now        = row_ * cv_->grid.ticks_per_row;
    const uint32_t one_second = ticks_per_second_rounded_;
    for (uint32_t c = 0; c < kMaxChannels; ++c) {
        const TrackerChannel& t = cv_->tch[c];
        if (t.inst >= kLiveMaxInstruments) continue;
        if (t.note != kNoNote || t.quiet_at + one_second > now) mask[t.inst >> 5] |= 1u << (t.inst & 31u);
    }
}

uint16_t LiveMidi::pick_victim(uint16_t except) const {
    uint32_t sounding[kLiveMaxInstruments / 32u] = {};
    sounding_slots(sounding);
    uint16_t victim = kNoSongIndex;
    for (uint16_t s = 0; s < cv_->used_instrument_count; ++s) {
        if (s == except || !slot_live(s) || ((sounding[s >> 5] >> (s & 31u)) & 1u) != 0) continue;
        if (victim == kNoSongIndex || last_row_[s] < last_row_[victim]) victim = s;
    }
    return victim;
}

// Номер и огибающие освобождаются, keymap уходит при уплотнении, записи
// сэмплов остаются: вернётся программа - PCM, может быть, ещё в памяти.
void LiveMidi::evict(uint16_t slot) {
    Instrument& ins = song_->instruments[slot];
    release_envelopes(ins);
    ins                                            = Instrument{};
    cv_->song_inst_of[cv_->used_instruments[slot]] = kNoSongIndex;
    ++counters_.instruments_evicted;
}

uint16_t LiveMidi::alloc_instrument() {
    Converter& cv = *cv_;
    if (cv.used_instrument_count < kLiveMaxInstruments) return cv.used_instrument_count++;
    const uint16_t victim = pick_victim(kNoSongIndex);
    if (victim == kNoSongIndex) return kNoSongIndex;
    evict(victim);
    return victim;
}

// Инструмент получил номер: строится сразу; зоны без записи сэмпла в
// keymap пусты до первой ноты (alloc_sample). Не хватило памяти - вытеснить
// молчащий и повторить.
bool LiveMidi::on_new_instrument(uint16_t song_inst) {
    model::Song& song    = *song_;
    last_row_[song_inst] = row_;
    ++counters_.instruments_built;
    if (!in_prefetch_) ++counters_.instruments_late;
    for (uint32_t tries = 0;; ++tries) {
        if (build(song_inst)) break;
        const uint16_t victim = tries < kMaxEvictions ? pick_victim(song_inst) : kNoSongIndex;
        if (victim == kNoSongIndex) {
            song.instruments[song_inst] = Instrument{};
            ++counters_.instruments_failed;
            return false;
        }
        evict(victim);
    }
    if (song.instrument_count < song_inst + 1u) song.instrument_count = static_cast<uint16_t>(song_inst + 1u);
    return true;
}

void LiveMidi::on_sample(uint16_t song_inst, uint16_t bank_sample) {
    if (song_inst < kLiveMaxInstruments) last_row_[song_inst] = row_;
    const uint16_t rec = cv_->bank_to_song_sample[bank_sample];
    if (rec < kLiveMaxSamples) record_row_[rec] = row_;
    if (request_) request_(user_, rec);
}

// --- Записи сэмплов ---

// Запись сэмплу банка: свободный номер, запись из банка, зоны этого сэмпла
// в keymap живых инструментов получают номер. Свободных нет - слой отпадает,
// отдача записей уже идёт.
uint16_t LiveMidi::alloc_sample(uint16_t bank_sample) {
    Converter& cv     = *cv_;
    model::Song& song = *song_;
    uint16_t rec      = kNoSongIndex;
    for (uint16_t r = 0; r < kLiveMaxSamples && rec == kNoSongIndex; ++r) {
        if (record_state_[r] == RecordState::Free) rec = r;
    }
    if (rec == kNoSongIndex) {
        ++counters_.samples_capped;
        retire_records();
        return kNoSongIndex;
    }
    sample_from_bank(cv.bank, bank_sample, song.samples[rec]);
    record_bank_[rec]  = bank_sample;
    record_state_[rec] = RecordState::Used;
    record_row_[rec]   = row_;
    --records_free_;
    ++counters_.records_allocated;
    if (!in_prefetch_) ++counters_.records_late;
    // Запись - до счётчика: читатель счётчика видит готовую запись.
    if (song.sample_count < rec + 1u) song.sample_count = static_cast<uint16_t>(rec + 1u);
    if (cv.used_sample_count < song.sample_count) cv.used_sample_count = song.sample_count;
    for (uint16_t s = 0; s < cv.used_instrument_count; ++s) {
        if (!slot_live(s)) continue;
        Instrument& ins = song.instruments[s];
        if (ins.note_to_sample_ranges == nullptr) continue;
        const bank::BankInstrument& bi  = cv.bank.instruments[cv.used_instruments[s]];
        auto* km                        = const_cast<KeymapRange*>(ins.note_to_sample_ranges);
        counters_.keymap_visits        += bi.keymap_count;
        for (uint16_t k = 0; k < bi.keymap_count; ++k) {
            if (cv.bank.keymap[bi.keymap_first + k].sample_index == bank_sample) km[k].sample_index = rec;
        }
    }
    if (records_free_ + records_leaving_ < kLiveRecordReserve) retire_records();
    return rec;
}

void LiveMidi::retire_records(bool one_more) {
    Converter& cv = *cv_;
    ++counters_.retire_calls;
    // Записи, на которые ссылаются keymap живых инструментов.
    uint32_t referenced[(kLiveMaxSamples + 31u) / 32u] = {};
    for (uint16_t s = 0; s < cv.used_instrument_count; ++s) {
        if (!slot_live(s)) continue;
        const Instrument& ins = song_->instruments[s];
        if (ins.note_to_sample_ranges == nullptr) continue;
        const bank::BankInstrument& bi  = cv.bank.instruments[cv.used_instruments[s]];
        counters_.retire_keymap_visits += bi.keymap_count;
        for (uint16_t k = 0; k < bi.keymap_count; ++k) {
            const uint16_t r = ins.note_to_sample_ranges[k].sample_index;
            if (r < kLiveMaxSamples) referenced[r / 32u] |= 1u << (r % 32u);
        }
    }
    for (; one_more || records_free_ + records_leaving_ < 2u * kLiveRecordReserve; one_more = false) {
        uint16_t oldest                 = kNoSongIndex;
        counters_.retire_record_visits += kLiveMaxSamples;
        for (uint16_t r = 0; r < kLiveMaxSamples; ++r) {
            if (record_state_[r] != RecordState::Used || (referenced[r / 32u] & (1u << (r % 32u)))) continue;
            if (oldest == kNoSongIndex || record_row_[r] < record_row_[oldest]) oldest = r;
        }
        if (oldest == kNoSongIndex) return;
        if (row_ - record_row_[oldest] < kRecentRows) ++counters_.records_retired_recent;
        // Новая нота этого сэмпла получит другую запись.
        cv.bank_to_song_sample[record_bank_[oldest]] = kNoSongIndex;
        record_state_[oldest]                        = RecordState::Leaving;
        ++records_leaving_;
        ++counters_.records_retired;
        if (retire_) {
            retire_(user_, oldest);
        } else {
            record_retired(oldest);
        }
    }
}

void LiveMidi::free_pcm() {
    const uint32_t before = counters_.records_retired;
    retire_records(true);
    if (counters_.records_retired != before) return;
    const uint16_t victim = pick_victim(kNoSongIndex);
    if (victim == kNoSongIndex) return;
    evict(victim);
    retire_records(true);
}

void LiveMidi::record_retired(uint16_t song_sample) {
    if (song_sample >= kLiveMaxSamples || record_state_[song_sample] != RecordState::Leaving) return;
    record_state_[song_sample] = RecordState::Free;
    record_bank_[song_sample]  = bank::kNoSample;
    --records_leaving_;
    ++records_free_;
}

// --- Память инструмента ---

// Поля инструмента, огибающие и keymap из банка; память - пулы живой
// песни. false - пул кончился, занятое возвращено.
bool LiveMidi::build(uint16_t slot) {
    Converter& cv                  = *cv_;
    const bank::BankInstrument& bi = cv.bank.instruments[cv.used_instruments[slot]];
    Instrument ins{};
    instrument_from_bank(bi, ticks_per_second_rounded_, ins);
    auto acquire = [&](uint16_t bank_index, const Envelope*& field) {
        if (bank_index != bank::kNoIndex) field = envelope_acquire(bank_index);
        return bank_index == bank::kNoIndex || field != nullptr;
    };
    KeymapRange* km = nullptr;
    if (acquire(bi.env_volume, ins.volume_envelope) && acquire(bi.env_filter, ins.filter_envelope) && acquire(bi.env_pitch, ins.pitch_envelope)) {
        km = keymap_alloc(bi.keymap_count, slot);
    }
    if (!km) {
        release_envelopes(ins);
        return false;
    }
    attach_keymap(cv.bank, bi, cv.bank_to_song_sample, km, ins);
    song_->instruments[slot] = ins;
    return true;
}

// Свободное место i лучше pick: пустое раньше занятого когда-то, из
// занятых - давнее.
bool LiveMidi::better_free_place(uint16_t i, uint16_t pick) const {
    if (pick == kNoEnvelope) return true;
    if (envelope_bank_[pick] == bank::kNoIndex) return false;
    if (envelope_bank_[i] == bank::kNoIndex) return true;
    return envelope_freed_[i] < envelope_freed_[pick];
}

const model::Envelope* LiveMidi::envelope_acquire(uint16_t bank_envelope) {
    uint16_t pick = kNoEnvelope;
    for (uint16_t i = 0; i < kLiveEnvelopes; ++i) {
        if (envelope_bank_[i] == bank_envelope) {
            ++envelope_refs_[i];
            return envelope_at(i);
        }
        if (envelope_refs_[i] == 0 && better_free_place(i, pick)) pick = i;
    }
    if (pick == kNoEnvelope) return nullptr;
    Envelope env{};
    envelope_from_bank(cv_->bank.envelopes[bank_envelope], ticks_per_second_rounded_, env);
    Envelope* const place = envelope_at(pick);
    std::memcpy(static_cast<void*>(place), &env, envelope_stride_);
    envelope_bank_[pick] = bank_envelope;
    envelope_refs_[pick] = 1;
    return place;
}

void LiveMidi::envelope_release(const model::Envelope* env) {
    if (env == nullptr) return;
    const uint32_t i = static_cast<uint32_t>((reinterpret_cast<const uint8_t*>(env) - envelope_pool_) / envelope_stride_);
    if (i >= kLiveEnvelopes || envelope_refs_[i] == 0) return;
    if (--envelope_refs_[i] == 0) envelope_freed_[i] = ++envelope_clock_;
}

void LiveMidi::release_envelopes(const model::Instrument& ins) {
    envelope_release(ins.volume_envelope);
    envelope_release(ins.filter_envelope);
    envelope_release(ins.pitch_envelope);
}

model::KeymapRange* LiveMidi::keymap_alloc(uint16_t count, uint16_t building) {
    if (keymap_used_ + count > kLiveKeymapRanges) keymap_compact(building);
    if (keymap_used_ + count > kLiveKeymapRanges) return nullptr;
    KeymapRange* km  = keymap_pool_ + keymap_used_;
    keymap_used_    += count;
    return km;
}

// Живые keymap - заново из банка подряд; дыры вытесненных уходят.
void LiveMidi::keymap_compact(uint16_t building) {
    Converter& cv = *cv_;
    keymap_used_  = 0;
    for (uint16_t s = 0; s < cv.used_instrument_count; ++s) {
        if (s == building || !slot_live(s)) continue;
        Instrument& ins = song_->instruments[s];
        if (ins.note_to_sample_ranges == nullptr) continue;
        const bank::BankInstrument& bi = cv.bank.instruments[cv.used_instruments[s]];
        KeymapRange* km                = keymap_pool_ + keymap_used_;
        fill_keymap(cv.bank, bi, cv.bank_to_song_sample, km);
        ins.note_to_sample_ranges  = km;
        keymap_used_              += bi.keymap_count;
    }
}

} // namespace soundsinth::midi
