// SPDX-License-Identifier: MIT
#include "core/midi/midi_convert.h"

#include <cmath>
#include <new>
#include <type_traits>

#include "platform/compiler.h"
#include "core/midi/midi_live.h"

namespace soundsinth::midi {

using model::Effect;
using model::Envelope;
using model::FxParam;
using model::Instrument;
using model::KeymapRange;
using model::kFxParamDefault;
using model::kNoteNone;
using model::kNoteOff;
using model::PatternCell;
using model::SampleDescriptor;
using model::SlideRate;
using model::Song;
using model::VolumeColumnType;

// Слабый удар: ниже 48 громкость линейна по velocity (20 lg), выше - по
// квадрату. По квадрату на всей шкале velocity 12 тише полной на 41 дБ, и
// тихое вступление не слышно; у синтезаторов GM/XG оно звучит. В таблице -
// velocity с той же громкостью по квадрату: round(sqrt(48 * v)).
constexpr uint8_t kSoftVelocity = 48;
// clang-format off
constexpr uint8_t kHeardVelocity[kSoftVelocity] = {
    0, 7, 10, 12, 14, 15, 17, 18, 20, 21, 22, 23, 24, 25, 26, 27,
    28, 29, 29, 30, 31, 32, 32, 33, 34, 35, 35, 36, 37, 37, 38, 39,
    39, 40, 40, 41, 42, 42, 43, 43, 44, 44, 45, 45, 46, 46, 47, 47,
};
// clang-format on

// Громкость ячейки: velocity (слабая - по таблице выше), CC7 и CC11 - все три
// по квадрату (40 lg), как модуляторы SF2 по умолчанию и рекомендация GM. 64 -
// только при velocity 127 и полных контроллерах.
// Колонка - round(p^2 * 64 / 127^6), p = velocity * cc7 * cc11, потолок 64.
// С округлением: внизу шкалы шаг крупный (1 -> 2 - это 6 дБ), отбрасывание
// опускает тихие места на 1-1.5 дБ.
//
// Порогами, а не формулой: p^2 не влезает в 32 бита, а 64-битного деления у
// M33 нет - вызов библиотеки на каждую выписанную громкость.
// kVolumeSteps[k - 1] - наименьшее p с громкостью не меньше k; таблица сверена
// с формулой перебором всех p от 0 до 127^3.
// clang-format off
constexpr uint32_t kVolumeSteps[64] = {
    181054, 313594, 404848, 479022, 543160, 600486, 652797, 701216,
    746502, 789193, 829690, 868301, 905266, 940780, 975002, 1008062,
    1040072, 1071126, 1101304, 1130677, 1159307, 1187246, 1214542, 1241239,
    1267373, 1292979, 1318088, 1342727, 1366922, 1390696, 1414071, 1437066,
    1459698, 1481985, 1503941, 1525582, 1546920, 1567967, 1588736, 1609236,
    1629479, 1649474, 1669228, 1688752, 1708053, 1727138, 1746014, 1764689,
    1783168, 1801457, 1819563, 1837490, 1855244, 1872829, 1890251, 1907514,
    1924622, 1941580, 1958390, 1975058, 1991586, 2007977, 2024237, 2040366,
};
// clang-format on

uint8_t cell_volume(uint8_t velocity, uint8_t cc7, uint8_t cc11) {
    const uint32_t heard = velocity < kSoftVelocity ? kHeardVelocity[velocity] : velocity;
    const uint32_t p     = heard * cc7 * cc11; // 0..127^3
    if (p == 0) return 0;
    uint32_t lo = 0;
    uint32_t hi = 64;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        if (kVolumeSteps[mid] <= p) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    // Минимум 1 - только тихой ноте, а не заглушённому каналу: CC7 или CC11
    // = 0 - тишина, как у SF2 (-96 дБ), а не 1/64 колонки.
    return static_cast<uint8_t>(lo == 0 ? 1 : lo);
}

// Скорость вибрато для CC1. Фаза идёт по 64 шагам и продвигается на
// vibrato_speed за тик, значит частота = тиков_в_секунду * speed / 64.
// Цель 5 Гц - столько даёт freqVibLFO банка
// (медиана -851 абсолютный цент). Нибл, поэтому 1..15.
// Считается по текущему темпу трекера: при SetTempo по ходу трека
// выписывается заново.
uint8_t vibrato_speed_at(uint32_t tempo) {
    const uint32_t tps = engine_ticks_per_second(tempo);
    uint32_t vs        = (64u * 5u + tps / 2u) / tps;
    if (vs < 1) vs = 1;
    if (vs > 15) vs = 15;
    return static_cast<uint8_t>(vs);
}

SOUNDSINTH_COLD void init_song_header(Song& out, Grid grid, uint32_t tracker_tempo) {
    // Song заново, на месте: копия Song{} стояла бы в кадре на стеке
    // Core1 (около 250 байт). Деструктор тривиален.
    static_assert(std::is_trivially_destructible_v<Song>, "Song is constructed over the previous one");
    new (&out) Song();
    out.frequency_model = model::FrequencyModel::Linear;
    // Плавная смена громкости за 5 мс вместо 1.
    out.volume_ramp_samples  = 220;
    out.quirks              |= model::kQuirkItLinearC5Reference;
    out.quirks              |= model::kQuirkFadeoutExponential;
    out.quirks              |= model::kQuirkEnvelopeDecibel;
    // Интерполяция линейная: эрмитова на DREAM.MID с SGM на слух не
    // отличается, а стоит копии цикла рендера в SRAM и тактов на отсчёт; по
    // замеру зеркала сэмплов на 22050 Гц выше 10 кГц в тихих местах -83 дБFS
    // против -95.
    // Огибающие и затухание переводятся из миллисекунд ниже по стартовому темпу;
    // при смене темпа по ходу трека движок их пересчитывает.
    out.envelopes_in_real_time = true;
    out.default_speed          = grid.ticks_per_row;
    out.default_tempo          = static_cast<uint16_t>(tracker_tempo);
    out.default_global_volume  = 128;
    // Панорама по корню (синус-косинус SF2-синтезаторов): центр 0.707 в каждую
    // сторону вместо 0.5, края те же; по восьми файлам с эталоном (SpessaSynth) отклонение
    // RMS 1.00 дБ против 3.34 у линейной. Без квирка FT2: половины стереопары
    // банка стоят на -500/+500 и обязаны попасть в края целиком.
    out.pan_law = Song::PanLaw::Sqrt;
    // Общий уровень - как у эталонного синтезатора (голос x 0.6, без нормировки
    // и лимитера): 80/128 = 0.625. При 64 тише эталона на 2.0 дБ (SGM), 2.35
    // (GeneralUser без его +6 дБ при выпечке), 0.8 (Timbres of Heaven); десять
    // файлов, первые 60 с, RMS.
    out.sample_preamp       = 80;
    out.filter_follows_note = true;
    // Шкала среза банка - 16 делений на октаву, отклик фильтра как в SF2.
    out.filter_units_per_octave = model::kFilterUnitsMid;
    out.filter_sf2_response     = true;
    // Общий ревербератор нужен только здесь: у трекерных форматов посылов нет,
    // и движок не трогает ни шину, ни ревербератор. Включает его первый
    // ненулевой посыл, выписанный в ячейки: без CC91 > 0 (половина набора из 126 тысяч .mid) шина
    // и линии нулевые, и рендер тот же.
    out.reverb_enabled = false;
    out.chorus_enabled = false; // так же по CC93
    // Без лимитера и компрессора, как у эталона: уровень не ужимается. Перегруз
    // не обрезается полкой, а мягко насыщается: до 0.75 шкалы сигнал не тронут,
    // выше загибается к шкале. Громкий банк перегружает сумму, как и у эталона:
    // у Timbres of Heaven эталон уходит за шкалу на 11.5..13.7 дБ пика.
    out.limiter_enabled   = false;
    out.soft_clip_enabled = true;
}

// Инструмент банка -> поля Instrument: громкость, фильтр, NNA, панорама,
// затухание из миллисекунд по частоте тиков трека. Огибающие и keymap -
// у вызывающего: у них своя память (арена трека, пул живого входа).
void instrument_from_bank(const bank::BankInstrument& bi, uint32_t ticks_per_second_rounded, Instrument& ins) {
    ins.global_volume = bi.global_volume;
    // Фильтр банка. Движок включает его по старшему биту (соглашение IT), банк
    // хранит 0..127 - бит ставится здесь. Срез банка - пик хода; огибающая
    // фильтра (из огибающей модуляции SF2 на срез) опускает его, поэтому с ней
    // фильтр включается и при срезе 127 - это верх шкалы, от которого она
    // отсчитывает. Без огибающей срез ниже 21 деления (около 330 Гц) глушит
    // инструмент - такой фильтр не включается; в GeneralUser GS 2.0.3 таких
    // инструментов 8 из 3807.
    constexpr uint8_t kMinUsableCutoff = 21;
    const bool filter_on               = bi.env_filter != bank::kNoIndex || (bi.filter_cutoff < 127 && bi.filter_cutoff >= kMinUsableCutoff);
    if (filter_on) {
        ins.filter_cutoff    = static_cast<uint8_t>(bi.filter_cutoff | 0x80u);
        ins.filter_resonance = static_cast<uint8_t>(bi.filter_resonance | 0x80u);
        // Яркость от силы удара (Instrument::velocity_to_cutoff) - только при
        // включённом фильтре: открытому срезу двигать нечего.
        ins.velocity_to_cutoff = bi.velocity_to_cutoff;
    } else {
        ins.filter_cutoff    = 127;
        ins.filter_resonance = 0;
    }
    // NNA Off: голос, на канал которого легла новая нота, уходит в фоновый
    // пул и доигрывает релиз, а не обрывается (с Cut хор на смене аккорда
    // теряет хвосты). Банк хранит Cut. Исключение - инструменты с
    // exclusiveClass: их обрыв конвертер пишет командой NoteCut в канал, до
    // хвоста в фоновом пуле она не дотянется.
    ins.nna                = bi.exclusive_class != 0 ? static_cast<model::NewNoteAction>(bi.nna) : model::NewNoteAction::Off;
    ins.dct                = static_cast<model::DuplicateCheckType>(bi.dct);
    ins.dca                = static_cast<model::DuplicateCheckAction>(bi.dca);
    ins.instrument_panning = bi.instrument_panning;

    // Затухание: банк держит миллисекунды, частота тиков зависит от темпа
    // файла и приходит параметром.
    if (bi.fadeout_ms) {
        // Затухание по децибелам: за fadeout_ms пройти от 65536 до порога 256
        // (-48 дБ), множитель на тик - корень степени ticks из 256/65536. Число
        // тиков дробное, не округлять: на релизе в 3.2 тика округление до 3 гасит
        // хвост на 7% быстрее.
        const double ticks = static_cast<double>(bi.fadeout_ms) * static_cast<double>(ticks_per_second_rounded) / 1000.0;
        ins.fadeout_rate   = ticks > 0.0 ? static_cast<uint32_t>(65536.0 * std::pow(256.0 / 65536.0, 1.0 / ticks) + 0.5) : 0u;
        if (ins.fadeout_rate >= 65536u) ins.fadeout_rate = 65535u;
    }
}

void envelope_from_bank(const bank::BankEnvelope& be, uint32_t ticks_per_second_rounded, Envelope& env) {
    env.enabled         = (be.flags & bank::kEnvEnabledBit) != 0;
    env.sustain_enabled = (be.flags & bank::kEnvSustainBit) != 0;
    env.loop_enabled    = (be.flags & bank::kEnvLoopBit) != 0;
    env.carry           = (be.flags & bank::kEnvCarryBit) != 0;
    // Точки, попавшие в один тик, сливаются: поздняя заменяет раннюю по
    // значению, тик остаётся общим. Атака короче тика выходит мгновенной, а
    // длиннее - ложится по времени с точностью до тика. Разводить такие точки
    // по соседним тикам нельзя: сдвиги копятся и растягивают атаку, а равные
    // тики движок не играет. Номера точек сустейна и петли - на новые места.
    uint8_t remap[model::kMaxEnvelopePoints] = {};
    uint8_t written                          = 0;
    for (uint8_t k = 0; k < be.point_count && k < model::kMaxEnvelopePoints; ++k) {
        // Миллисекунды в тики: банк от темпа файла не зависит.
        const uint32_t ms_ticks = (static_cast<uint32_t>(be.points[k].ms) * ticks_per_second_rounded + 500u) / 1000u;
        const uint16_t tick     = static_cast<uint16_t>(ms_ticks > 65535u ? 65535u : ms_ticks);
        if (written && tick <= env.points[written - 1].tick) {
            env.points[written - 1].value = be.points[k].value;
            remap[k]                      = static_cast<uint8_t>(written - 1);
            continue;
        }
        env.points[written].tick  = tick;
        env.points[written].value = be.points[k].value;
        remap[k]                  = written;
        ++written;
    }
    env.point_count   = written;
    auto moved        = [&](uint8_t point) { return point < be.point_count && point < model::kMaxEnvelopePoints ? remap[point] : point; };
    env.sustain_point = moved(be.sustain_point);
    env.sustain_end   = moved(be.sustain_end);
    env.loop_start    = moved(be.loop_start);
    env.loop_end      = moved(be.loop_end);
}

// Запись сэмпла песни из сэмпла банка bs; PCM не трогается.
void sample_from_bank(const bank::Bank& bank, uint16_t bs, SampleDescriptor& d) {
    const bank::BankSample& src_s = bank.samples[bs];
    d.resident_encoding           = static_cast<model::ResidentEncoding>(src_s.resident_encoding);
    d.channels                    = 1;
    d.length_samples              = src_s.length_samples;
    d.loop_enabled                = (src_s.flags & bank::kSampleLoopBit) != 0;
    d.loop_start                  = src_s.loop_start;
    d.loop_end                    = src_s.loop_end;
    d.c5_speed                    = src_s.c5_speed; // корневая нота и подстройка сложены при сборке банка
    d.relative_note               = 0;
    d.finetune                    = 0;
    d.default_volume              = src_s.default_volume;
    d.global_volume               = src_s.global_volume;
    d.level_cap                   = src_s.level_cap;
    d.default_panning             = src_s.default_panning;
    // file_offset у .mid - индекс сэмпла банка: по нему догрузка находит, что
    // распаковывать; порядок догрузки по этому полю у .mid безразличен.
    d.file_offset = bs;
}

SOUNDSINTH_COLD const char* build_instrument(Song& out, memory::TrackMemory& mem, const bank::Bank& bank, const uint16_t* used_instruments, uint16_t i,
                                             const uint16_t* bank_to_song_sample, uint32_t ticks_per_second_rounded, uint32_t& env_copies) {
    const bank::BankInstrument& bi = bank.instruments[used_instruments[i]];
    Instrument& ins                = out.instruments[i];
    instrument_from_bank(bi, ticks_per_second_rounded, ins);

    // Огибающая банка - одна копия на все инструменты с тем же индексом
    // (индексы громкости, фильтра и питча из одной таблицы банка): в GeneralUser GS
    // 2.0.3 их 785 на 3807 инструментов, копия каждому (106 байт) переполняет
    // арену. Копия ищется в построенных; у этого инструмента заполнены не все
    // поля, пустые пропускаются.
    auto copy_envelope = [&](uint16_t bank_index) -> const Envelope* {
        for (uint16_t k = 0; k <= i; ++k) {
            const bank::BankInstrument& bk = bank.instruments[used_instruments[k]];
            const Instrument& built        = out.instruments[k];
            if (bk.env_volume == bank_index && built.volume_envelope) return built.volume_envelope;
            if (bk.env_filter == bank_index && built.filter_envelope) return built.filter_envelope;
            if (bk.env_pitch == bank_index && built.pitch_envelope) return built.pitch_envelope;
        }
        Envelope env;
        envelope_from_bank(bank.envelopes[bank_index], ticks_per_second_rounded, env);
        const Envelope* stored = model::envelope_store(mem.resident, env);
        if (stored) ++env_copies;
        return stored;
    };
    auto attach = [&](uint16_t bank_index, const Envelope*& field) {
        if (bank_index != bank::kNoIndex) field = copy_envelope(bank_index);
        return bank_index == bank::kNoIndex || field != nullptr;
    };
    if (!attach(bi.env_volume, ins.volume_envelope) || !attach(bi.env_filter, ins.filter_envelope) || !attach(bi.env_pitch, ins.pitch_envelope)) {
        return "resident memory overflowed (envelopes)";
    }

    KeymapRange* km = memory::psram_resident_init<KeymapRange>(mem.psram, bi.keymap_count);
    if (!km) return "PSRAM track data overflowed (keymap)";
    attach_keymap(bank, bi, bank_to_song_sample, km, ins);
    return nullptr;
}

void attach_keymap(const bank::Bank& bank, const bank::BankInstrument& bi, const uint16_t* bank_to_song_sample, KeymapRange* km, Instrument& ins) {
    fill_keymap(bank, bi, bank_to_song_sample, km);
    ins.note_to_sample_ranges      = km;
    ins.note_to_sample_range_count = static_cast<uint8_t>(bi.keymap_count > 255 ? 255 : bi.keymap_count);
    ins.default_sample_index       = 0;
}

SOUNDSINTH_COLD const char* ensure_decode_table(const bank::Bank& bank, memory::TrackMemory& mem) {
    if (!bank.packed || mem.bank_table != nullptr) return nullptr;
    bank::BankDecodeTable* table = memory::arena_new<bank::BankDecodeTable>(mem.resident);
    if (!table) return "resident memory overflowed (bank decode table)";
    bank::bank_build_decode_table(*bank.model, *table);
    mem.bank_table = table;
    return nullptr;
}

// Keymap копируется с перенумерацией сэмплов банка в сэмплы песни.
void fill_keymap(const bank::Bank& bank, const bank::BankInstrument& bi, const uint16_t* bank_to_song_sample, KeymapRange* km) {
    for (uint16_t k = 0; k < bi.keymap_count; ++k) {
        const bank::BankKeymapRange& r = bank.keymap[bi.keymap_first + k];
        km[k].start_note               = r.start_note;
        km[k].note_offset              = static_cast<int8_t>(r.note_offset_s8);
        const uint16_t song            = r.sample_index == bank::kNoSample ? kNoSongIndex : bank_to_song_sample[r.sample_index];
        km[k].sample_index             = song == kNoSongIndex ? model::kNoSample : song;
    }
}

SOUNDSINTH_COLD const char* build_instruments(Song& out, memory::TrackMemory& mem, const bank::Bank& bank, const uint16_t* used_instruments,
                                              uint16_t used_instrument_count, uint16_t used_sample_count, const uint16_t* bank_to_song_sample,
                                              uint32_t ticks_per_second_rounded, uint32_t& env_copies) {
    out.channel_count    = kMaxChannels;
    out.instrument_count = used_instrument_count;
    out.sample_count     = used_sample_count;
    out.instruments      = memory::psram_resident_init<Instrument>(mem.psram, used_instrument_count);
    out.samples          = memory::psram_resident_init<SampleDescriptor>(mem.psram, used_sample_count);
    if (!out.instruments || !out.samples) return "PSRAM track data overflowed (instruments/samples)";

    for (uint32_t bs = 0; bs < bank.header->sample_count; ++bs) {
        const uint16_t si = bank_to_song_sample[bs];
        if (si == kNoSongIndex) continue;
        sample_from_bank(bank, static_cast<uint16_t>(bs), out.samples[si]);
    }

    env_copies = 0;
    for (uint16_t i = 0; i < used_instrument_count; ++i) {
        if (const char* why = build_instrument(out, mem, bank, used_instruments, i, bank_to_song_sample, ticks_per_second_rounded, env_copies)) {
            return why;
        }
    }
    return nullptr;
}

void Converter::clear_maps(uint16_t bank_instruments, uint16_t bank_samples) {
    std::memset(song_inst_of, 0xff, bank_instruments * sizeof(uint16_t));
    std::memset(bank_to_song_sample, 0xff, bank_samples * sizeof(uint16_t));
    std::memset(held, kNoTrackerChannel, kHeldBytes);
    std::memset(pending, 0, kPendingBytes);
    std::memset(layer_cache, 0, sizeof(LayerCacheEntry) * kLayerCacheSlots);
}

SOUNDSINTH_COLD void Converter::reset_for_replay(uint8_t start_tempo, uint8_t global_volume) {
    for (uint32_t i = 0; i < kChannels; ++i) {
        mch[i] = MidiChannel{};
    }
    for (uint32_t i = 0; i < kMaxChannels; ++i) {
        tch[i] = TrackerChannel{};
    }
    for (uint32_t i = 0; i < kMaxChannels; ++i) {
        cells[i] = PatternCell{};
    }
    if (held != nullptr) std::memset(held, kNoTrackerChannel, kHeldBytes);
    if (pending != nullptr) std::memset(pending, 0, kPendingBytes);
    age           = 0;
    mt            = 0;
    cur_tempo     = start_tempo;
    vibrato_speed = vibrato_speed_at(start_tempo);
    mode          = ResetKind::None;
    gm_drum_default(drum_channel);
    want_global    = global_volume;
    global_default = global_volume;
    for (uint32_t i = 0; i < static_cast<uint32_t>(FxParam::Count); ++i) {
        want_fx[i] = kFxParamDefault;
        cur_fx[i]  = kFxParamDefault;
    }
    used = 0;
    fx_blocks.reset(ResetKind::None);
    fx_dirty = true;
    for (model::ChannelSends& s : sends) {
        s = {};
    }
}

void Converter::put_pan(uint32_t c, uint8_t pan) {
    if (cells[c].volume.type == VolumeColumnType::None) {
        cells[c].volume.type  = VolumeColumnType::SetPanning;
        cells[c].volume.param = pan;
        tch[c].pend_pan       = kNoPan;
    } else {
        tch[c].pend_pan = pan;
    }
}

void Converter::refresh_volume(uint32_t c) {
    if (cells[c].volume.type != VolumeColumnType::None) {
        tch[c].pend_vol = true;
        return;
    }
    cells[c].volume.type  = VolumeColumnType::SetVolume;
    cells[c].volume.param = cell_volume(tch[c].vel, mch[tch[c].midi].cc7, mch[tch[c].midi].cc11);
    tch[c].pend_vol       = false;
}

void Converter::put_bend(uint32_t c, int32_t units) {
    // Чужой фильтр снимается раньше бенда: плавный бенд занимал бы колонку
    // каждую строку. На строке ноты бенд первый.
    if (!model::note_is_real(cells[c].note) && stale_filter(c, tch[c].midi)) return;
    // Панорама строки ноты уступает бенду и доезжает колонкой громкости
    // следующей строкой: промах панорамы на строку тише промаха высоты.
    if (cells[c].effect.type == Effect::SetPanning) {
        defer_effect_pan(c);
        cells[c].effect.type = Effect::None;
    }
    // Свой же SetPitchOffset этой строки переписывается: в ячейку идёт
    // последнее событие строки, а не первое. У плавного бенда события
    // идут чаще строки, и первое отстаёт от файла на строку.
    if (cells[c].effect.type != Effect::None && cells[c].effect.type != Effect::SetPitchOffset) {
        return;
    }
    // Множитель поднимается, только если значение не влезает в -128..128:
    // +128 (бывает при нечётном диапазоне) лучше обрезать до +127, чем
    // переходить на вчетверо более грубый шаг ради одной 1/64 полутона.
    // Округление к ближайшему: отбрасывание вниз даёт ошибку до 98 центов
    // на шаге 64, округление - вдвое меньше и без смещения вниз.
    auto scaled = [units](int32_t bits) {
        if (bits == 0) return units;
        const int32_t step = 1 << bits;
        return units >= 0 ? (units + step / 2) / step : -((-units + step / 2) / step);
    };
    int32_t shift = 0;
    int32_t v     = units;
    while ((v < -128 || v > 128) && shift < 3) {
        ++shift;
        v = scaled(shift * 2);
    }
    if (v < -128) {
        v = -128;
    } else if (v > 127) {
        v = 127;
    }
    cells[c].effect.type  = Effect::SetPitchOffset;
    cells[c].effect.rate  = static_cast<SlideRate>(shift);
    cells[c].effect.param = static_cast<uint8_t>(v + 128);
    // Запоминается запрошенное значение, а не округлённое: догон сверяет
    // tch[c].bend с бендом канала MIDI, и при +128 или ненулевых младших битах
    // (shift > 0) переписывал бы SetPitchOffset на каждой строке, пока
    // звучит нота, занимая колонку эффекта.
    tch[c].bend = static_cast<int16_t>(units);
}

constexpr bool sets_filter(Effect e) {
    return e == Effect::SetChannelFilter || e == Effect::SetChannelFilterNoBend;
}

void Converter::put_filter(uint32_t c, uint16_t filter) {
    // Свой же фильтр этой строки переписывается: в ячейку идёт последний.
    // Нулевой бенд идёт с фильтром одной командой, на строке ноты - и малый: его
    // досылает следующая строка, центы одну строку тише чужого фильтра.
    const Effect busy  = cells[c].effect.type;
    const int32_t near = model::note_is_real(cells[c].note) ? kBendSnap : 0;
    if (busy == Effect::None) {
        cells[c].effect.type = Effect::SetChannelFilter;
    } else if (busy == Effect::SetPitchOffset && tch[c].bend <= near && tch[c].bend >= -near) {
        cells[c].effect.type = Effect::SetChannelFilterNoBend;
        tch[c].bend          = 0;
    } else if (!sets_filter(busy)) {
        return;
    }
    if (filter != kChannelFilterOff) used |= model::kMidiFilter;
    cells[c].effect.param = static_cast<uint8_t>(filter & 0xffu);
    cells[c].effect.rate  = static_cast<SlideRate>(filter >> 8);
    tch[c].filter         = filter;
}

void Converter::put_note_effect(uint32_t c, Effect type, uint8_t param) {
    if (cells[c].effect.type == Effect::SetPitchOffset) {
        tch[c].bend          = kBendUnwritten;
        cells[c].effect.rate = SlideRate::PerTick;
    } else if (sets_filter(cells[c].effect.type)) {
        if (cells[c].effect.type == Effect::SetChannelFilterNoBend) tch[c].bend = kBendUnwritten;
        tch[c].filter        = kFilterUnwritten;
        cells[c].effect.rate = SlideRate::PerTick;
    } else if (cells[c].effect.type == Effect::SetPanning) {
        defer_effect_pan(c);
    }
    cells[c].effect.type  = type;
    cells[c].effect.param = param;
}

void Converter::release_channel(uint8_t c, uint8_t at_delay, bool hard) {
    if (cells[c].note == kNoteNone) {
        cells[c].note = hard ? model::kNoteCut : kNoteOff;
        // Задержка снятия - тайминг ноты: она вытесняет бенд и панораму
        // этой строки и фильтр, у всех есть догон.
        // Иначе снятие уходит на тик 0 - раньше файла почти на строку.
        const Effect busy = cells[c].effect.type;
        if (at_delay && (busy == Effect::None || busy == Effect::SetPitchOffset || busy == Effect::SetPanning || sets_filter(busy))) {
            put_note_effect(c, Effect::NoteDelay, at_delay);
        } else if (at_delay) {
            ++stats->off_delay_lost;
        }
    } else {
        // В ячейке уже стоит нота: взята на этой же строке и снимается раньше
        // конца строки. Колонка ноты одна, снятие откладывается на следующую
        // строку: нота длиннее не более чем на строку, но не зависает навсегда.
        tch[c].pend_off = true;
    }
    tch[c].rel_note = tch[c].note; // чья клавиша доигрывает - для её повтора
    tch[c].note     = kNoNote;
    if (hard) {
        tch[c].quiet_at = mt + 1u; // голос снят, релиза нет
    } else if (tch[c].inst < used_instrument_count) {
        tch[c].quiet_at = mt + ms_to_engine_ticks(tch[c].rel_ms, cur_tempo) + 1u;
    }
    // excl не сбрасывается: у ударных note-off идёт сразу за note-on, а звон
    // длится секунды. Класс живёт до нового занятия канала; лишний обрыв
    // замолчавшего голоса безвреден.
}

void Converter::release_note(uint8_t midi_ch, uint8_t note, uint8_t at_delay, bool hard) {
    uint8_t* slot = held_slot(midi_ch, note);
    for (uint32_t k = 0; k < kMaxLayers; ++k) {
        const uint8_t c = slot[k];
        if (c >= kMaxChannels) continue;
        release_channel(c, at_delay, hard);
        slot[k] = kNoTrackerChannel;
    }
    pending_at(midi_ch, note) = 0;
}

void Converter::forget_channel(uint32_t c) {
    if (tch[c].midi >= kChannels || tch[c].note >= kNotes) return;
    uint8_t* other = held_slot(tch[c].midi, tch[c].note);
    for (uint32_t k = 0; k < kMaxLayers; ++k) {
        if (other[k] == c) other[k] = kNoTrackerChannel;
    }
}

void Converter::begin_row() {
    // До событий - один проход: каждый шаг трогает только ячейку и состояние
    // своего канала.
    for (uint32_t c = 0; c < kMaxChannels; ++c) {
        cells[c] = PatternCell{};
        // Снятия, не влезшие в прошлую строку.
        if (tch[c].pend_off) {
            cells[c].note   = kNoteOff;
            tch[c].pend_off = false;
        }
        // Отложенная панорама: CC10 на строке, где колонку громкости заняла
        // velocity, и панорама ноты, не взявшая колонку эффекта (задержка,
        // крайнее правое, бенд). Доезжает строкой позже, 30-75 мс по темпу и
        // сетке.
        if (tch[c].pend_pan != kNoPan) {
            cells[c].volume.type  = VolumeColumnType::SetPanning;
            cells[c].volume.param = tch[c].pend_pan;
            tch[c].pend_pan       = kNoPan;
        }
        // Отложенная громкость - в колонку, которую не заняла панорама; значение
        // по текущим CC7/CC11, а не по тем, что были при откладывании.
        if (tch[c].pend_vol) {
            if (tch[c].midi >= kChannels || (tch[c].note == kNoNote && tch[c].quiet_at <= mt)) {
                tch[c].pend_vol = false;
            } else {
                refresh_volume(c);
            }
        }
    }
}

bool Converter::assign_song_instrument(uint16_t bi, bool& capped) {
    if (song_inst_of[bi] != kNoSongIndex) return true;
    uint16_t slot;
    if (live) {
        // Живой вход: номер выдаёт он, при нужде вытесняя молчащий.
        slot = live->alloc_instrument();
        if (slot == kNoSongIndex) {
            capped = true;
            return false;
        }
    } else {
        if (used_instrument_count >= kMaxInstruments) {
            capped = true;
            return false;
        }
        slot = used_instrument_count++;
    }
    song_inst_of[bi]       = slot;
    used_instruments[slot] = bi;
    if (live && !live->on_new_instrument(slot)) {
        song_inst_of[bi] = kNoSongIndex;
        capped           = true;
        return false;
    }
    return true;
}

bool Converter::assign_song_sample(uint16_t bs, bool& capped) {
    if (bank_to_song_sample[bs] != kNoSongIndex) return true;
    // Живой вход: запись выдаёт он. У файла потолка нет: сэмплов банка
    // меньше kNoSample.
    const uint16_t rec = live ? live->alloc_sample(bs) : used_sample_count++;
    if (rec == kNoSongIndex) {
        capped = true;
        return false;
    }
    bank_to_song_sample[bs] = rec;
    return true;
}

uint32_t Converter::acquire_layers(uint8_t bank_no, uint8_t program, uint8_t note, uint8_t velocity, bank::NoteLayer (&picked)[kMaxLayers], bool& capped) {
    const bank::BankPreset& preset = bank::bank_preset(bank, bank_no, program);
    // Выбор слоёв повторяется: одна и та же клавиша с той же полосой силы
    // удара звучит в треке сотни раз, а перебор идёт по всем слоям пресета
    // в PSRAM. Ключ - пресет, клавиша и полоса. Строка пишется только при
    // выборе без отказа: иначе отказанный слой не вернулся бы до её
    // перезаписи.
    const uint32_t layer_key = (static_cast<uint32_t>(bank_no) << 24) | (static_cast<uint32_t>(program) << 16) | (static_cast<uint32_t>(note) << 8) |
                               bank::quantize_velocity(velocity);
    auto accept_layer = [&](uint16_t li, uint16_t bs) {
        const uint16_t bi = bank.layers[li].instrument;
        if (!assign_song_instrument(bi, capped) || !assign_song_sample(bs, capped)) return false;
        if (live) live->on_sample(song_inst_of[bi], bs);
        return true;
    };
    uint32_t picked_count = 0;
    // Номер строки - перемешанный ключ: остаток от деления кладёт все ноты
    // одной полосы в одну строку, и кэш не попадает ни разу.
    constexpr uint32_t kHashMul = 2654435761u; // золотое сечение 2^32
    const uint32_t cache_slot   = (layer_key * kHashMul) >> (32 - kLayerCacheBits);
    LayerCacheEntry& slot_cache = layer_cache[cache_slot];
    if (slot_cache.key == layer_key) {
        for (uint8_t k = 0; k < slot_cache.count; ++k) {
            const bank::NoteLayer& nl = slot_cache.items[k];
            if (accept_layer(nl.layer, nl.bank_sample)) picked[picked_count++] = nl;
        }
    } else {
        picked_count = bank::select_note_layers(bank, preset, note, velocity, accept_layer, picked);
        if (!capped) {
            slot_cache.key   = layer_key;
            slot_cache.count = static_cast<uint8_t>(picked_count);
            for (uint32_t k = 0; k < picked_count; ++k) {
                slot_cache.items[k] = picked[k];
            }
        }
    }
    return picked_count;
}

void Converter::handle(const Event& e, uint32_t at_mt, uint8_t delay) {
    mt                 = at_mt;
    const uint8_t kind = e.status & kKindMask;
    const uint8_t ch   = e.status & kChannelMask;
    if (e.status == kMasterVolumeStatus) {
        // Общая громкость 0..127 -> шкала движка 0..128, по квадрату (40 lg),
        // как velocity и CC7/CC11 в громкости ячейки. Линейная шкала даёт
        // вдвое более мелкое затухание, чем у эталона. Выписывает её проход
        // строки, там же, где темп: канала у неё нет.
        const uint32_t mv = e.d1;
        want_global       = static_cast<uint8_t>((mv * mv * 128u + kMidiMax * kMidiMax / 2u) / (kMidiMax * kMidiMax));
    } else if (e.status == kEffectParamStatus) {
        if (e.d1 < static_cast<uint32_t>(FxParam::Count)) want_fx[e.d1] = static_cast<uint8_t>(e.d2 & 0x7fu);
    } else if (e.status == kResetStatus) {
        // Педаль отпускает удержанное, каналы - к умолчанию (программа и банк
        // тоже, как у SpessaSynth); звучащим громкость - сразу, бенд - догоном.
        for (uint8_t c = 0; c < kChannels; ++c) {
            release_sustained(c, delay);
            set_key_shift(c, kTuningCenter, delay);
            mch[c] = MidiChannel{};
            refresh_channel_volumes(c);
        }
        gm_drum_default(drum_channel);
        mode        = static_cast<ResetKind>(e.d1);
        want_global = global_default;
        for (uint8_t& fx : want_fx) {
            fx = kFxParamDefault;
        }
        fx_blocks.reset(mode);
        fx_dirty = true;
    } else if (e.status == kEffectBlockStatus) {
        fx_blocks.set(e.d1, e.d2);
        fx_dirty = true;
    } else if (e.status == kDrumChannelStatus) {
        if (e.d1 < kChannels) {
            const bool was     = plays_drums(e.d1);
            drum_channel[e.d1] = e.d2 != 0;
            drums_changed(e.d1, was, delay);
        }
    } else if (e.status == kKeyShiftStatus) {
        if (e.d1 < kChannels) set_key_shift(e.d1, e.d2, delay);
    } else if (kind == kStatusPitchBend) {
        on_pitch_bend(ch, e.d1, e.d2);
    } else if (kind == kStatusChannelPressure) {
        mch[ch].pressure = e.d1;
    } else if (kind == kStatusProgram) {
        const bool was = plays_drums(ch);
        mch[ch].choice.select(e.d1);
        drums_changed(ch, was, delay);
    } else if (kind == kStatusControl) {
        on_control(ch, e.d1, e.d2, delay);
    } else if ((kind == kStatusNoteOn && e.d2 == 0) || kind == kStatusNoteOff) {
        // Под педалью нота не гаснет, а ждёт её отпускания.
        if (mch[ch].sustain) {
            pending_at(ch, shifted_key(ch, e.d1)) = 1;
        } else {
            release_note(ch, shifted_key(ch, e.d1), delay);
        }
    } else if (kind == kStatusNoteOn) {
        on_note_on(ch, shifted_key(ch, e.d1), e.d2, delay);
    }
}

void Converter::on_pitch_bend(uint8_t ch, uint8_t lsb, uint8_t msb) {
    // Питч-бенд: 14 бит со смещением 8192 -> 1/64 полутона; величина
    // абсолютная - SetPitchOffset, а не портаменто.
    const int32_t raw = (static_cast<int32_t>(msb) << 7 | static_cast<int32_t>(lsb)) - kBendCenter;
    set_bend(ch, raw * static_cast<int32_t>(mch[ch].bend_range) * kPitchUnitsPerSemitone / kBendCenter + mch[ch].tune);
}

void Converter::set_bend(uint8_t ch, int32_t units) {
    mch[ch].bend = static_cast<int16_t>(units);
    // И отпущенным, пока звучит релиз: бенд SF2 гнёт все голоса канала,
    // а канал трекера держит смещение до следующей ноты - иначе новая нота с
    // задержкой (колонка эффекта занята) начинается со старого бенда.
    for (uint32_t c = 0; c < kMaxChannels; ++c) {
        if (tch[c].midi != ch || (tch[c].note == kNoNote && tch[c].quiet_at <= mt)) continue;
        if (tch[c].bend != mch[ch].bend) put_bend(c, mch[ch].bend);
    }
}

// Ударные не сдвигаются: клавиша набора - инструмент.
uint8_t Converter::shifted_key(uint8_t ch, uint8_t note) const {
    int32_t key = static_cast<int32_t>(note) + (plays_drums(ch) ? 0 : mch[ch].shift);
    while (key < 0) {
        key += 12;
    }
    while (key >= static_cast<int32_t>(kNotes)) {
        key -= 12;
    }
    return static_cast<uint8_t>(key);
}

// Держатся ноты по сдвинутым клавишам: с новым сдвигом снятие их не нашло бы.
void Converter::release_keys(uint8_t ch, uint8_t delay) {
    for (uint32_t n = 0; n < kNotes; ++n) {
        release_note(ch, static_cast<uint8_t>(n), delay);
    }
}

void Converter::set_key_shift(uint8_t ch, uint8_t value, uint8_t delay) {
    const int8_t shift = static_cast<int8_t>(static_cast<int32_t>(value) - kTuningCenter);
    if (shift == mch[ch].shift) return;
    if (!plays_drums(ch)) release_keys(ch, delay);
    mch[ch].shift = shift;
}

// Канал стал ударным или перестал: сдвиг партии снят или вернулся.
void Converter::drums_changed(uint8_t ch, bool was, uint8_t delay) {
    if (mch[ch].shift != 0 && was != plays_drums(ch)) release_keys(ch, delay);
}

void Converter::on_control(uint8_t ch, uint8_t cc, uint8_t value, uint8_t delay) {
    MidiChannel& m = mch[ch];
    switch (cc) {
        case cc::kBankSelect:
            m.choice.next_bank = value;
            break;
        case cc::kPan:
            m.cc10 = value;
            for (uint32_t c = 0; c < kMaxChannels; ++c) {
                if (!sounding_from(c, ch)) continue;
                put_pan(c, channel_pan(c, value));
            }
            break;
        case cc::kModulation:
            m.cc1 = value;
            break;
        case cc::kBrightness:
            m.cutoff = value;
            break;
        case cc::kResonance:
            m.resonance = value;
            break;
        case cc::kReverb:
            m.cc91   = value;
            fx_dirty = true;
            break;
        case cc::kChorus:
            m.cc93   = value;
            fx_dirty = true;
            break;
        case cc::kVariation:
            m.cc94   = value;
            fx_dirty = true;
            break;
        case cc::kPortamentoTime:
            m.porta_time = value;
            break;
        case cc::kPortamento:
            m.porta_on = value >= 64 ? 1 : 0;
            break;
        case cc::kRpnLsb:
            m.rpn_lsb  = value;
            m.nrpn_msb = kRpnNone;
            break;
        case cc::kRpnMsb:
            m.rpn_msb  = value;
            m.nrpn_msb = kRpnNone;
            break;
        // Выбор NRPN снимает выбор RPN (как OpenMPT) и наоборот: Data Entry
        // параметра NRPN иначе переписывал бы диапазон бенда.
        case cc::kNrpnLsb:
        case cc::kNrpnMsb:
            m.rpn_msb                                      = kRpnNone;
            m.rpn_lsb                                      = kRpnNone;
            (cc == cc::kNrpnMsb ? m.nrpn_msb : m.nrpn_lsb) = value;
            break;
        case cc::kDataEntry:
            if (m.nrpn_msb == kNrpnMsbSound && m.nrpn_lsb == kNrpnCutoff) m.cutoff = value;
            if (m.nrpn_msb == kNrpnMsbSound && m.nrpn_lsb == kNrpnResonance) m.resonance = value;
            // RPN 0 - диапазон питч-бенда в полутонах. Умолчание GM 2; без чтения
            // широкий бенд играл бы узким. Ноль означает ноль: канал с ним
            // бенду не поддаётся, как у эталонного SF2-синтезатора.
            if (m.rpn_msb != kRpnMsbTuning) break;
            if (m.rpn_lsb == kRpnPitchBendRange) {
                m.bend_range = value;
            } else if (m.rpn_lsb == kRpnFineTune && !plays_drums(ch)) {
                const int32_t wheel = m.bend - m.tune;
                m.tune              = static_cast<int8_t>(static_cast<int32_t>(value) - kTuningCenter);
                set_bend(ch, wheel + m.tune);
            } else if (m.rpn_lsb == kRpnCoarseTune) {
                set_key_shift(ch, value, delay);
            }
            break;
        case cc::kVolume:
            m.cc7 = value;
            refresh_channel_volumes(ch);
            break;
        case cc::kExpression:
            m.cc11 = value;
            refresh_channel_volumes(ch);
            break;
        case cc::kSustain: {
            const bool on = value >= 64;
            if (m.sustain && !on) release_sustained(ch, delay);
            m.sustain = on ? 1 : 0;
            break;
        }
        case cc::kResetAll:
            // Reset All Controllers. Педаль снимается здесь: удержанные ноты
            // уходят, как при её отпускании.
            m.reset_controllers();
            if (m.sustain) {
                m.sustain = 0;
                release_sustained(ch, delay);
            }
            // Сброшенную экспрессию - звучащим каналам.
            refresh_channel_volumes(ch);
            break;
        case cc::kAllSoundOff:
        case cc::kAllNotesOff: {
            // CC120 глушит сразу, CC123 отпускает с релизом; снимается каждая
            // нота канала, и под педалью. Слои снимаются поштучно (обрыв по
            // классу, скольжение), поэтому проверка первого слоя оставила бы
            // висеть второй.
            const bool hard = cc == cc::kAllSoundOff;
            for (uint32_t n = 0; n < kNotes; ++n) {
                release_note(ch, static_cast<uint8_t>(n), delay, hard);
            }
            break;
        }
        default:
            break;
    }
}

void Converter::on_note_on(uint8_t ch, uint8_t note, uint8_t velocity, uint8_t delay) {
    // Клавиша снова нажата - пометка pending снимается: иначе следующее
    // отпускание педали гасит свежую ноту с нажатой клавишей (педаль
    // перехватывают мгновенно: CC64=0 и через миллисекунду 127).
    pending_at(ch, note)   = 0;
    uint8_t key            = note; // клавиша пресета; держится нота по нажатой
    const PresetRef preset = pick_preset(bank, mch[ch].choice, drum_channel[ch], mode, key);
    uint8_t* slot          = held_slot(ch, note);
    // Прежние каналы клавиши: повторное нажатие без снятия (две дорожки
    // удваивают партию) берёт новые каналы, а слот перезаписывается.
    uint8_t prev_slot[kMaxLayers];
    std::memcpy(prev_slot, slot, kMaxLayers);
    uint32_t taken = 0;
    bool capped    = false;
    bank::NoteLayer picked[kMaxLayers];
    const uint32_t picked_count = acquire_layers(preset.bank, preset.program, key, velocity, picked, capped);
    if (picked_count == 0) {
        if (capped) {
            ++stats->notes_over_cap;
        } else {
            ++stats->notes_no_zone;
        }
    }
    if (picked_count != 0) mark_preset(preset, mch[ch].choice.bank);
    for (uint32_t k = 0; k < picked_count; ++k) {
        const bank::BankLayer& layer = bank.layers[picked[k].layer];
        const uint16_t inst          = song_inst_of[layer.instrument];
        const uint16_t bs_idx        = picked[k].bank_sample;
        const int8_t sample_pan      = bank.samples[bs_idx].default_panning;
        uint32_t pick                = find_glide_channel(ch, note, inst, bs_idx);
        const bool glide             = pick != kMaxChannels;
        if (!glide) pick = pick_channel(ch, note, delay != 0);
        // Нота с задержкой занимает колонку эффекта, и бенд встанет только
        // строкой позже. Чужой бенд больше 50 центов - задержка снимается:
        // ошибка во времени до строки меньше ошибки высоты в полутоны.
        uint8_t note_delay  = delay;
        const int32_t stale = tch[pick].bend - mch[ch].bend;
        if (note_delay && !glide && (stale > kBendSnap || stale < -kBendSnap)) note_delay = 0;
        // Чужой фильтр - так же: первая строка ноты звучала бы другим тембром.
        const uint16_t filter = filter_of(ch);
        if (note_delay && !glide && stale_filter(pick, ch)) note_delay = 0;
        // Обрыв по exclusiveClass выписывает конвертер: DCT трекера ищет дубликаты
        // в одном канале, а класс действует на весь канал MIDI, и слои одной ноты
        // лежат на разных каналах.
        const uint8_t excl = glide ? 0 : bank.instruments[layer.instrument].exclusive_class;
        if (excl) cut_exclusive_class(ch, excl, pick, delay);

        if (tch[pick].midi != ch || tch[pick].note != note) forget_channel(pick);
        cells[pick].note = key;
        // При портаменто колонка инструмента пустая: с ней движок перезапустил бы
        // сэмпл и огибающую.
        if (!glide) {
            cells[pick].instrument = static_cast<uint16_t>(inst + 1); // в ячейке индекс с единицы
        } else {
            start_glide(pick, ch, note);
        }
        cells[pick].volume.type  = VolumeColumnType::SetVolume;
        cells[pick].volume.param = cell_volume(velocity, mch[ch].cc7, mch[ch].cc11);
        tch[pick].pend_vol       = false; // velocity новой ноты уже по текущим CC7/CC11
        // При скольжении колонку уже занял TonePorta - он и есть смысл ноты,
        // подстройка на долю строки для легатной ноты значит меньше.
        if (note_delay && !glide) put_note_effect(pick, Effect::NoteDelay, note_delay);
        tch[pick].midi   = ch;
        tch[pick].note   = note;
        tch[pick].excl   = excl;
        tch[pick].vel    = velocity;
        tch[pick].inst   = inst;
        tch[pick].rel_ms = bank.instruments[layer.instrument].fadeout_ms;
        tch[pick].bs     = bs_idx;
        tch[pick].span   = static_cast<uint8_t>(sample_pan < 0 ? 32 : sample_pan);
        // Канал трекера мог прийти от другого канала MIDI со своим бендом:
        // bend_offset движка живёт, пока не переуказан, поэтому сверка всегда.
        if (tch[pick].bend != mch[ch].bend) {
            if (note_delay && !glide) ++stats->notes_bend_late;
            put_bend(pick, mch[ch].bend);
        }
        if (tch[pick].filter != filter) put_filter(pick, filter);
        // Панорама канала MIDI - поверх панорамы зоны банка: у ударных набор
        // разведён по стерео самим банком.
        // На строке ноты без задержки - колонкой эффекта: она идёт после
        // постановки ноты, и панорама встаёт с тика 0, а не строкой позже.
        // Эффект делит на 4 и держит 0..63: крайнее правое 64 (целый край
        // стереопары) и задержанная нота - колонкой громкости следующей
        // строкой.
        if (mch[ch].cc10 != 64) {
            const uint8_t pv = channel_pan(pick, mch[ch].cc10);
            if (!note_delay && pv < 64 && cells[pick].effect.type == Effect::None) {
                cells[pick].effect.type  = Effect::SetPanning;
                cells[pick].effect.param = static_cast<uint8_t>(pv * 4);
                tch[pick].pend_pan       = kNoPan;
            } else {
                put_pan(pick, pv);
            }
        }
        tch[pick].age = ++age;
        slot[taken++] = static_cast<uint8_t>(pick);
    }
    keep_previous_channels(slot, prev_slot, taken, ch, note, delay);
    // Откуда тянуть следующую ноту при портаменто. Ставится всегда: портаменто
    // могут включить между двумя нотами.
    mch[ch].last_note = note;
}

void Converter::mark_preset(const PresetRef& preset, uint8_t asked_bank) {
    if (preset.bank == bank::kDrumBank || bank::preset_is_fallback(bank::bank_preset(bank, preset.bank, preset.program))) return;
    if (mode != ResetKind::Gs && (asked_bank == kXgSfxBank || asked_bank == kXgSfxKitBank)) {
        used |= model::kMidiSfx;
    } else if (preset.bank != 0) {
        used |= model::kMidiBanks;
    }
}

uint32_t Converter::find_glide_channel(uint8_t ch, uint8_t note, uint16_t inst, uint16_t bs_idx) const {
    if (!mch[ch].porta_on || mch[ch].last_note == kNoNote || mch[ch].last_note == note) return kMaxChannels;
    for (uint32_t c = 0; c < kMaxChannels; ++c) {
        if (tch[c].midi != ch || tch[c].note != mch[ch].last_note) continue;
        if (tch[c].inst != inst || cells[c].note != kNoteNone) continue;
        // Обе ноты обязан обслуживать один сэмпл. TonePorta сэмпл не переключает, а
        // инструменты банка мультисэмпловые: у соседней зоны свой строй, и движок
        // увёл бы высоту к цели, посчитанной по чужой зоне (скольжение C4->C5
        // доезжает до 405 Гц вместо 523). Переход шире одной зоны keymap играется
        // обычной нотой.
        if (tch[c].bs != bs_idx) continue;
        return c;
    }
    return kMaxChannels;
}

uint32_t Converter::pick_channel(uint8_t ch, uint8_t note, bool delayed) {
    // Первым - канал, где эта нота того же канала MIDI ещё звучит (взята
    // заново без снятия); кандидаты копятся в том же проходе и нужны, только
    // если такого нет - звучащий канал в свободные не попадает.
    //
    // "Свободен" - клавиша отпущена, но голос ещё может доигрывать релиз.
    // Взятый канал уводит этот релиз в фоновый пул NNA, где на канал не больше
    // одного хвоста (второй увод обрывает первый) и всего 32 слота; у
    // инструментов с exclusiveClass релиз обрывается сразу.
    // Порядок: та же клавиша, ещё в релизе; канал, где релиз отзвучал (свой
    // канал MIDI, потом любой, внутри - самый давний); где релиз кончится
    // раньше всех; если свободных нет - самый давний вообще.
    // Внутри разряда - канал, где меньше переставлять: колонка эффекта на строке
    // ноты одна, и нота звучала бы с чужим фильтром или бендом до следующей. Один
    // бенд без задержки в неё встаёт.
    uint32_t same         = kMaxChannels;
    uint32_t any_free     = kMaxChannels;
    uint32_t loud         = kMaxChannels;
    uint32_t oldest       = 0;
    uint32_t rel_same     = kMaxChannels;
    const uint16_t filter = filter_of(ch);
    const auto stale      = [&](uint32_t c) {
        const bool bend = tch[c].bend != mch[ch].bend;
        return tch[c].filter != filter ? 1u + bend : static_cast<uint32_t>(delayed && bend);
    };
    // Лучший в разряде: меньше чужого, при равенстве - меньше key (тик тишины или возраст).
    const auto better = [&](uint32_t c, uint32_t best, uint32_t key, uint32_t best_key) {
        if (best == kMaxChannels) return true;
        const uint32_t a = stale(c), b = stale(best);
        return a != b ? a < b : key < best_key;
    };
    for (uint32_t c = 0; c < kMaxChannels; ++c) {
        if (tch[c].midi == ch && tch[c].note == note && cells[c].note == kNoteNone) return c;
        if (tch[c].note == kNoNote && cells[c].note == kNoteNone) {
            if (tch[c].quiet_at > mt) {
                // Та же клавиша того же канала MIDI, ещё доигрывающая релиз:
                // её повтор кладём сюда же. Иначе каждый удар тремоло уходит
                // на новый канал, и одна клавиша копит десятки хвостов.
                if (tch[c].midi == ch && tch[c].rel_note == note) {
                    if (rel_same == kMaxChannels || tch[c].age > tch[rel_same].age) rel_same = c;
                } else {
                    if (better(c, loud, tch[c].quiet_at, tch[loud % kMaxChannels].quiet_at)) loud = c;
                }
            } else if (tch[c].midi == ch) {
                if (better(c, same, tch[c].age, tch[same % kMaxChannels].age)) same = c;
            } else {
                if (better(c, any_free, tch[c].age, tch[any_free % kMaxChannels].age)) any_free = c;
            }
        }
        if (tch[c].age < tch[oldest].age) oldest = c;
    }
    const uint32_t pick = rel_same != kMaxChannels   ? rel_same
                          : same != kMaxChannels     ? same
                          : any_free != kMaxChannels ? any_free
                          : loud != kMaxChannels     ? loud
                                                     : oldest;
    if (pick == rel_same) ++stats->note_restacks;
    if (tch[pick].note != kNoNote) ++stats->steals; // все заняты - самый давний
    return pick;
}

void Converter::cut_exclusive_class(uint8_t ch, uint8_t excl, uint32_t pick, uint8_t delay) {
    for (uint32_t c = 0; c < kMaxChannels; ++c) {
        if (c == pick || tch[c].midi != ch || tch[c].excl != excl) continue;
        // Настоящая нота этой строки (второй слой той же ноты или нота того
        // же тика) не обрывается и остаётся на учёте: иначе её note-off не
        // дошёл бы, и следующий удар класса её не оборвал.
        if (model::note_is_real(cells[c].note)) continue;
        // Обрыв - нотой kNoteCut на задержке новой ноты, снятие этой строки
        // (kNoteOff) он поглощает. Канал с ней на этой строке занят: следующий
        // слой не ляжет поверх и не будет оборван на тике 1, как с NoteCut в
        // колонке эффекта.
        cells[c].note = model::kNoteCut;
        if (delay) {
            put_note_effect(c, Effect::NoteDelay, delay);
        } else if (cells[c].effect.type == Effect::NoteDelay) {
            cells[c].effect = model::EffectCommand{};
        }
        forget_channel(c);
        tch[c].note     = kNoNote;
        tch[c].excl     = 0;
        tch[c].quiet_at = mt; // оборван: тихо сразу
    }
}

void Converter::start_glide(uint32_t pick, uint8_t ch, uint8_t note) {
    used |= model::kMidiGlide;
    // Скорость в 1/64 полутона за тик = param*4. CC5 -> 600 / (CC5 + 1)
    // полутонов в секунду, 0 - мгновенно; точной шкалы у CC5 нет ни в GM,
    // ни в GS.
    // Тиков в секунду - по текущему темпу, а не стартовому: иначе после
    // смены темпа скольжение шло бы быстрее или медленнее задуманного.
    const uint32_t rate = 600u / (static_cast<uint32_t>(mch[ch].porta_time) + 1u);
    uint32_t pp         = rate * 16u / engine_ticks_per_second(cur_tempo);
    if (pp < 1) pp = 1;
    if (pp > 255) pp = 255;
    put_note_effect(pick, Effect::TonePorta, static_cast<uint8_t>(pp));
    // Скорость pp*4 единиц 1/64 полутона за тик - отсюда число строк, на
    // которых команду придётся повторять.
    const uint8_t last   = mch[ch].last_note;
    const uint32_t dist  = static_cast<uint32_t>((note > last ? note - last : last - note)) * 64u;
    const uint32_t ticks = (dist + pp * 4u - 1u) / (pp * 4u);
    uint32_t rows        = (ticks + grid.ticks_per_row - 1u) / grid.ticks_per_row;
    if (rows > 0xffffu) rows = 0xffffu;
    tch[pick].glide = static_cast<uint16_t>(rows);
    // Канал переезжает со старой ноты на новую, иначе снятие старой погасило
    // бы новую.
    uint8_t* prev = held_slot(ch, last);
    for (uint32_t k = 0; k < kMaxLayers; ++k) {
        if (prev[k] == pick) prev[k] = kNoTrackerChannel;
    }
}

void Converter::keep_previous_channels(uint8_t* slot, const uint8_t* prev_slot, uint32_t used, uint8_t ch, uint8_t note, uint8_t delay) {
    // Прежние каналы клавиши, не взятые заново, не теряются: иначе они не
    // получили бы note-off и висели до следующего нажатия той же клавиши.
    // Дописываются в слот, пока есть место, - первый note-off снимет оба
    // экземпляра, как эталонный синтезатор; лишние снимаются сразу. Только
    // каналы, всё ещё звучащие этой клавишей: украденный уже чужой.
    for (uint32_t k = 0; k < kMaxLayers; ++k) {
        const uint8_t c = prev_slot[k];
        if (c >= kMaxChannels || tch[c].midi != ch || tch[c].note != note) continue;
        bool taken = false;
        for (uint32_t j = 0; j < used; ++j) {
            taken = taken || slot[j] == c;
        }
        if (taken) continue;
        if (used < kMaxLayers) {
            slot[used++] = c;
        } else {
            release_channel(c, delay);
        }
    }
    for (uint32_t k = used; k < kMaxLayers; ++k) {
        slot[k] = kNoTrackerChannel;
    }
}

void Converter::refresh_sends() {
    fx_dirty = false;
    for (uint8_t ch = 0; ch < kChannels; ++ch) {
        fx_sends[ch] = fx_blocks.sends(ch, mch[ch].cc91, mch[ch].cc93, mch[ch].cc94);
        // Живому входу эхо меняют на ходу; у файла параметры уже в песне.
        if (live != nullptr && fx_sends[ch].delay != 0) delay_block = fx_sends[ch].delay_block;
    }
    if (live != nullptr) delay = fx_blocks.delay(delay_block, beat_time());
}

// Четверть в 0.1 мс: тик модуля - 2.5 с / темп. У живого входа долей нет,
// темп хоста неизвестен - 120 BPM.
uint32_t Converter::beat_time() const {
    const uint32_t ticks = static_cast<uint32_t>(grid.rows_per_beat) * grid.ticks_per_row;
    return ticks == 0 || cur_tempo == 0 ? 5000u : ticks * 25000u / cur_tempo;
}

void Converter::put_sends(uint32_t c, const FxSends& s) {
    sends[c] = {s.reverb, s.chorus, s.delay};
    if (s.reverb != 0) used |= model::kMidiReverb;
    if (s.chorus != 0) used |= model::kMidiChorus;
    if (s.delay == 0 || (used & model::kMidiDelay) != 0) return;
    used |= model::kMidiDelay;
    if (live == nullptr) delay = fx_blocks.delay(s.delay_block, beat_time());
}

void Converter::finish_row(uint64_t row_mt) {
    if (fx_dirty) refresh_sends();
    // Параметры общих эффектов - первыми: меняются раз за трек, обычно в
    // начале, и строку промаха у ноты здесь не отнимают. Колонка - первая
    // свободная, иначе на следующей строке.
    for (uint32_t i = 0; i < static_cast<uint32_t>(FxParam::Count); ++i) {
        if (want_fx[i] != cur_fx[i] && write_row_effect(Effect::SetEffectParam, want_fx[i], static_cast<SlideRate>(i))) cur_fx[i] = want_fx[i];
    }
    // После событий и смены темпа - один проход, для канала по порядку: посылы,
    // скольжение, бенд, вибрато. Каждый шаг трогает только
    // ячейку и состояние своего канала.
    for (uint32_t c = 0; c < kMaxChannels; ++c) {
        const bool sounding = tch[c].midi < kChannels && tch[c].note != kNoNote;
        const bool audible  = tch[c].midi < kChannels && (tch[c].note != kNoNote || tch[c].quiet_at > row_mt);
        // Посылы - и снятой на этой же строке ноте: релиз звучит. Свободный
        // канал держит прежние.
        if (audible) put_sends(c, fx_sends[tch[c].midi]);

        // Ведение скольжения - до бенда и вибрато: это
        // сама высота ноты, бенд её смещает, вибрато качает. Параметр 0 -
        // повторить запомненную скорость, как Gxx без параметра. Счётчик строк
        // убывает только на строке, где TonePorta выписан: на строке с занятой
        // колонкой эффекта скольжение стоит, иначе оно обрывается до цели.
        if (tch[c].glide != 0) {
            if (tch[c].note == kNoNote) {
                tch[c].glide = 0;
            } else if (cells[c].effect.type == Effect::None) {
                --tch[c].glide;
                cells[c].effect.type  = Effect::TonePorta;
                cells[c].effect.param = 0;
            }
        }

        // Догон бенда - после всех событий строки. Очередь на колонку эффекта:
        // тайминг ноты (задержка, обрыв, снятие) важнее бенда - промах по времени
        // слышен, промах по высоте на одну строку нет. Занятую колонку закроет
        // следующая строка: бенд абсолютный, пропасть не может. Сверка по
        // последнему выписанному значению.
        if (audible && tch[c].bend != mch[tch[c].midi].bend) {
            put_bend(c, mch[tch[c].midi].bend);
        }
        // Фильтр канала - после высоты, действует и на релиз.
        if (audible) {
            if (const uint16_t want = filter_of(tch[c].midi); tch[c].filter != want) put_filter(c, want);
        }

        // Вибрато по CC1 - последним: пропуск строки - строка без покачивания, а
        // промах тайминга слышен сразу, панорама и бенд держат значение.
        // Место вибрато - колонка громкости: команду приходится повторять каждую
        // строку (vibrato_active сбрасывается построчно), а колонка эффекта нужна
        // бенду. На строке ноты колонку громкости занимает velocity - тогда колонка
        // эффекта, если свободна.
        if (!sounding) continue;
        // Размах = 255 * (param<<2) / 64 единиц 1/64 полутона, 15.94 на шаг
        // параметра. Полные 50 центов SF2 - 32 единицы, ровно param 2; у SF2
        // глубина линейна по CC1, здесь - ближайший шаг: CC1 ниже 32 - без
        // вибрато, 32..95 - 1, от 96 - 2. Шкала одна на обе колонки, иначе
        // глубина прыгала бы от строки к строке.
        // CC1 и давление канала качают высоту одинаково и складываются;
        // потолок 3 - нибл FineVibrato держит глубину до 15 (3 * 4).
        const uint32_t wheel = static_cast<uint32_t>(mch[tch[c].midi].cc1) + mch[tch[c].midi].pressure;
        const uint32_t steps = (wheel * 2u + kMidiMax / 2u) / kMidiMax;
        const uint8_t depth  = static_cast<uint8_t>(steps > 3u ? 3u : steps);
        // Ноль не выписываем, скорость тоже: без команды вибрато гаснет к
        // следующей строке.
        if (depth == 0) continue;
        if (!tch[c].vib_speed_set) {
            if (cells[c].volume.type != VolumeColumnType::None) {
                ++stats->vib_lost;
                continue;
            }
            cells[c].volume.type  = VolumeColumnType::VibratoSpeed;
            cells[c].volume.param = vibrato_speed;
            tch[c].vib_speed_set  = true;
            continue;
        }
        const bool own_volume = cells[c].note == kNoteNone && cells[c].volume.type == VolumeColumnType::SetVolume;
        if (cells[c].volume.type == VolumeColumnType::None) {
            cells[c].volume.type  = VolumeColumnType::VibratoDepth;
            cells[c].volume.param = depth;
        } else if (cells[c].effect.type == Effect::None) {
            // FineVibrato берёт глубину без сдвига: тот же размах даёт нибл depth*4.
            cells[c].effect.type  = Effect::FineVibrato;
            cells[c].effect.param = fine_vibrato_param(depth);
        } else if (cells[c].effect.type == Effect::SetPanning) {
            // Панорама уступает: промах панорамы на строку тише промаха высоты,
            // и её догоняет pend_pan.
            defer_effect_pan(c);
            cells[c].effect.type  = Effect::FineVibrato;
            cells[c].effect.param = fine_vibrato_param(depth);
        } else if (own_volume) {
            // Громкость канала (не velocity этой строки) уезжает на следующую
            // строку через pend_vol - туда же, куда её кладёт refresh_volume.
            tch[c].pend_vol       = true;
            cells[c].volume.type  = VolumeColumnType::VibratoDepth;
            cells[c].volume.param = depth;
        } else {
            ++stats->vib_lost;
        }
    }
}

} // namespace soundsinth::midi
