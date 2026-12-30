// SPDX-License-Identifier: MIT
#include "core/sequencer/tracker_engine.h"

#include <cstdlib> // std::abs
#include <cstring>
#include <new>
#include <type_traits>

#include "platform/clock.h"
#include "platform/log.h"
#include "platform/hot_path.h"

#include "core/voice/engine_defs.h"
#include "core/sequencer/envelope_gain.h"
#include "core/model/amiga_period.h"
#include "core/voice/voice_mixer.h"

namespace soundsinth::engine {

namespace {

constexpr uint32_t kSmoothRampMax = 1u << 11; // VOLUMERAMPPRECISION 12 у OpenMPT

// Проход NNA при запуске ноты что-то меняет: .mid (свои правила) или
// инструмент с NNA не Cut или с DCT. У MOD, S3M, XM и таких IT - нет.
bool song_needs_nna(const soundsinth::model::Song& song) {
    if (soundsinth::model::is_midi_rules(song.quirks)) return true;
    for (uint16_t i = 0; i < song.instrument_count; ++i) {
        const soundsinth::model::Instrument& ins = song.instruments[i];
        if (ins.nna != soundsinth::model::NewNoteAction::Cut || ins.dct != soundsinth::model::DuplicateCheckType::Off) return true;
    }
    return false;
}

// Шкалы громкости в Q0.16, оба множителя точные.
constexpr uint32_t kVol64ToQ16  = kQ16One / 64;  // 0..64
constexpr uint32_t kVol128ToQ16 = kQ16One / 128; // 0..128

// Сглаживание загрузки рендера: новому замеру - 1/8.
constexpr uint32_t kLoadEwmaShift = 3;

// Содержимое буфера Scratch::Play: ревербератор, хорус, эхо и их шины. Смещения
// считает компилятор.
struct PlayScratch {
    Reverb reverb;
    Chorus chorus;
    Delay delay;
    int32_t bus[SOUNDSINTH_AUDIO_BUFFER_FRAMES];
    int32_t chorus_bus[SOUNDSINTH_AUDIO_BUFFER_FRAMES];
    int32_t delay_bus[SOUNDSINTH_AUDIO_BUFFER_FRAMES];
};
static_assert(alignof(PlayScratch) <= 8, "the scratch buffer is aligned to 8");
static_assert(sizeof(PlayScratch) <= memory::kPlayScratchBytes, "the reverb with its bus does not fit its scratch");
static_assert(std::is_trivially_destructible_v<PlayScratch>, "the scratch is reused without destroying it");

// Содержимое буфера Scratch::Play у S3M с инструментами AdLib.
struct OplScratch {
    OplSound sound;
    OplVoices voices;
    OplScratch(uint8_t volume, VoiceLink* link) : sound(volume), voices(link) {}
};
static_assert(alignof(OplScratch) <= 8, "the scratch buffer is aligned to 8");
static_assert(sizeof(OplScratch) <= memory::kPlayScratchBytes, "the AdLib chip does not fit its scratch");
static_assert(std::is_trivially_destructible_v<OplScratch>, "the scratch is reused without destroying it");

// Q0.16 (65536 = 1.0) - без float на каждый голос и каждый отсчёт.
// uint64_t в промежуточном умножении: громкость канала Q0.16 на общую в
// масштабе шины (kGainQ24Bits) доходит до 2^41.
// Округление - усечение: прибавка 0x8000 до сдвига даёт UMLAL+ADC вместо
// одного UMULL.
uint32_t q16_mul(uint32_t a_q16, uint32_t b_q16) {
    return static_cast<uint32_t>((static_cast<uint64_t>(a_q16) * b_q16) >> kQ16Bits);
}

// Glissando: звучащая высота ступенями по полутонам, а period/linear_pitch
// едут плавно, как в OpenMPT.
// Действует при glissando_enabled и тон-портаменто на этой ноте
// (glissando_porta); у ProTracker (kQuirkGlissandoPtMode) - только на
// строке с тон-портаменто и не на её первом тике.
bool glissando_snaps(const ChannelState& cs, soundsinth::model::QuirkFlags quirks, uint16_t tick_in_row) {
    if (!cs.glissando_enabled) return false;
    if (quirks & soundsinth::model::kQuirkGlissandoPtMode) return cs.tone_porta_active && tick_in_row != 0;
    return cs.glissando_porta;
}

// Панорама по корню, как у FastTracker II (PanLaw): 8192*sqrt(q) для
// q = 0..64 - кривая панорамы FT2 в шкале 0..64 вместо 0..256.
constexpr uint32_t kFt2PanTable[65] = {
    0,     8192,  11585, 14189, 16384, 18318, 20066, 21674, 23170, 24576, 25905, 27170, 28378, 29537, 30652, 31727, 32768, 33776, 34756, 35708, 36636, 37540,
    38424, 39287, 40132, 40960, 41771, 42567, 43348, 44115, 44869, 45611, 46341, 47059, 47767, 48465, 49152, 49830, 50499, 51159, 51811, 52454, 53090, 53719,
    54340, 54954, 55561, 56162, 56756, 57344, 57926, 58503, 59073, 59639, 60199, 60753, 61303, 61848, 62388, 62924, 63455, 63982, 64504, 65022, 65536,
};

// Тонкий линейный шаг IT: 2^(i/768) в Q14, i = 0..127. 768 шагов на октаву =
// 1/64 полутона, единица линейной высоты движка. Для автовибрато IT на
// модели Amiga: период делится или умножается на множитель по знаку.
constexpr uint16_t kFineSlideQ14[128] = {
    16384, 16399, 16414, 16428, 16443, 16458, 16473, 16488, 16503, 16518, 16533, 16547, 16562, 16577, 16592, 16607, // 0-15
    16622, 16637, 16652, 16667, 16682, 16697, 16713, 16728, 16743, 16758, 16773, 16788, 16803, 16818, 16834, 16849, // 16-31
    16864, 16879, 16895, 16910, 16925, 16940, 16956, 16971, 16986, 17002, 17017, 17032, 17048, 17063, 17079, 17094, // 32-47
    17109, 17125, 17140, 17156, 17171, 17187, 17202, 17218, 17233, 17249, 17264, 17280, 17296, 17311, 17327, 17343, // 48-63
    17358, 17374, 17390, 17405, 17421, 17437, 17452, 17468, 17484, 17500, 17516, 17531, 17547, 17563, 17579, 17595, // 64-79
    17611, 17627, 17643, 17658, 17674, 17690, 17706, 17722, 17738, 17754, 17770, 17786, 17802, 17819, 17835, 17851, // 80-95
    17867, 17883, 17899, 17915, 17931, 17948, 17964, 17980, 17996, 18013, 18029, 18045, 18061, 18078, 18094, 18110, // 96-111
    18127, 18143, 18160, 18176, 18192, 18209, 18225, 18242, 18258, 18275, 18291, 18308, 18324, 18341, 18357, 18374, // 112-127
};

// Период, сдвинутый на units тонких шагов (units > 0 - частота выше, период
// меньше); |units| не больше 127: глубина автовибрато 0..127.
int32_t period_fine_slide(int32_t period, int32_t units) {
    const int64_t p = period;
    if (units >= 0) return static_cast<int32_t>(p * 16384 / kFineSlideQ14[units > 127 ? 127 : units]);
    units = -units;
    return static_cast<int32_t>(p * kFineSlideQ14[units > 127 ? 127 : units] / 16384);
}

// Автовибрато сэмпла: продвижение состояния канала и смещение высоты на этот
// тик в тонких шагах (положительное - выше). Правила IT и XM разные, выбор у
// вызывающего по kQuirkItVibratoTable.

// Фаза этого тика; следующая - на vib_rate дальше.
SOUNDSINTH_ALWAYS_INLINE uint8_t auto_vib_step(ChannelState& cs, const soundsinth::model::SampleDescriptor& sd) {
    const uint8_t pos = static_cast<uint8_t>(cs.auto_vib_pos);
    cs.auto_vib_pos   = static_cast<uint8_t>(cs.auto_vib_pos + sd.vib_rate);
    return pos;
}

// Форма Random, -64..63: детерминированная свёртка фазы вместо ГСЧ OpenMPT,
// выход обязан повторяться от прогона к прогону.
SOUNDSINTH_ALWAYS_INLINE int32_t auto_vib_pseudo_random(uint8_t pos) {
    return static_cast<int32_t>((static_cast<uint32_t>(pos) * 0x9e37u >> 8) & 0x7fu) - 0x40;
}

// IT (Schism/OpenMPT по ITTECH): глубина копится развёрткой по 1/256 шага за
// тик, нулевой rate - не исполняется.
int32_t SOUNDSINTH_HOT_PATH(auto_vibrato_it)(ChannelState& cs, const soundsinth::model::SampleDescriptor& sd) {
    using VibType = soundsinth::model::SampleDescriptor::VibType;
    if (sd.vib_rate == 0) return 0;
    int32_t depth = cs.auto_vib_depth + sd.vib_sweep; // 1/256 тонкого шага
    if (depth > sd.vib_depth * 256) depth = sd.vib_depth * 256;
    cs.auto_vib_depth = static_cast<uint16_t>(depth);
    const uint8_t pos = auto_vib_step(cs, sd);
    int32_t vdelta;
    switch (sd.vib_type) {
        case VibType::RampDown:
            vdelta = 64 - (pos + 1) / 2;
            break;
        case VibType::RampUp:
            vdelta = (pos + 1) / 2 - 64;
            break;
        case VibType::Square:
            vdelta = pos < 128 ? 64 : 0;
            break;
        case VibType::Random:
            vdelta = auto_vib_pseudo_random(pos);
            break;
        default:
            vdelta = kItSine[pos];
            break;
    }
    return vdelta * (depth / 256) / 64;
}

// XM - развёртка FT2: глубина растёт на полную/sweep за тик, Note-Off до
// конца развёртки прижимает её к одному шагу; формы и знаки OpenMPT.
int32_t SOUNDSINTH_HOT_PATH(auto_vibrato_xm)(ChannelState& cs, const soundsinth::model::SampleDescriptor& sd) {
    using VibType      = soundsinth::model::SampleDescriptor::VibType;
    const int32_t full = sd.vib_depth * 256;
    int32_t depth      = cs.auto_vib_depth; // 1/256 тонкого шага
    if (sd.vib_sweep == 0) {
        depth = full;
    } else {
        if (!cs.key_released && depth <= full) {
            depth             += full / sd.vib_sweep;
            cs.auto_vib_depth  = static_cast<uint16_t>(depth > 0xffff ? 0xffffu : static_cast<uint32_t>(depth));
        }
        if (depth > full) {
            depth = full;
        } else if (cs.key_released) {
            depth = full / sd.vib_sweep;
        }
    }
    const uint8_t pos = auto_vib_step(cs, sd);
    int32_t vdelta;
    switch (sd.vib_type) {
        case VibType::Square:
            vdelta = (pos & 128u) ? 64 : -64;
            break;
        case VibType::RampDown:
            vdelta = static_cast<int32_t>((0x40u - pos / 2u) & 0x7fu) - 0x40;
            break;
        case VibType::RampUp:
            vdelta = static_cast<int32_t>((0x40u + pos / 2u) & 0x7fu) - 0x40;
            break;
        case VibType::Random:
            vdelta = auto_vib_pseudo_random(pos);
            break;
        default:
            vdelta = -kItSine[pos];
            break;
    }
    // period += n/64 у OpenMPT; наша высота растёт в обратную сторону.
    return -((vdelta * depth / 256) / 64);
}

// Множители L/R одного голоса (единица 1 << kGainQ24Bits) - живого канала или
// фонового NNA, формула одна. Все входы меняются не чаще раза в тик: считаются
// раз за тик из rebuild_active_indices() в усиления голоса.
void SOUNDSINTH_HOT_PATH(compute_mix_gains)(const ChannelState& cs, uint32_t global_vol_q24, soundsinth::model::Song::PanLaw pan_law, bool envelope_db,
                                            int32_t* gain_l_q24, int32_t* gain_r_q24) {
    uint32_t channel_vol_q16 = 0;
    if (!cs.tremor_muted) { // Tremor глушит канал на этом тике целиком, поверх остальных множителей
        int32_t vol = static_cast<int32_t>(cs.volume) + cs.volume_offset; // Tremolo - временное отклонение, cs.volume не тронут
        if (vol < 0) vol = 0;
        if (vol > 64) vol = 64;
        // Множители Q0.16: громкость, огибающая, громкость канала и сэмпла -
        // 0..64, затухание - Q16.16, громкость инструмента IT - 0..128; огибающая
        // .mid - в децибелах (таблица).
        channel_vol_q16 = q16_mul(static_cast<uint32_t>(vol) * kVol64ToQ16, envelope_gain_q16(cs, envelope_db));
        channel_vol_q16 = q16_mul(channel_vol_q16, static_cast<uint32_t>(cs.channel_volume) * kVol64ToQ16);
        channel_vol_q16 = q16_mul(channel_vol_q16, cs.fadeout_level);
        channel_vol_q16 = q16_mul(channel_vol_q16, static_cast<uint32_t>(cs.instrument_global_volume) * kVol128ToQ16);
        // Как в SF2: усиление зоны вместе с громкостью ноты и канала не поднимает
        // сэмпл выше его собственного уровня.
        uint32_t sample_vol       = cs.sample_global_volume;
        const uint32_t note_level = static_cast<uint32_t>(vol) * cs.channel_volume; // 64 * 64 - единица
        if (envelope_db && cs.sample_level_cap != 0 && note_level * sample_vol > 64u * 64u * cs.sample_level_cap) {
            sample_vol = 64u * 64u * cs.sample_level_cap / note_level;
        }
        channel_vol_q16 = q16_mul(channel_vol_q16, sample_vol * kVol64ToQ16);
    }
    const uint32_t combined_vol_q24 = q16_mul(channel_vol_q16, global_vol_q24);
    // Панорама 0..64, 32 - центр. Законы: линейный (IT, MOD, S3M), корень FT2
    // (почти все XM), корень без особого правого края (.mid).
    // Огибающая панорамы (pan_envelope_value, 0..64, 32 - нейтрально) -
    // смещение, а не множитель, с глубиной, убывающей к краям:
    // finalpan = pan + (env - 32) * depth / 32, depth максимальна в центре и
    // нулевая на краях - иначе огибающая выталкивала бы панораму за 0..64.
    // Panbrello (pan_offset) - ещё одно временное смещение, без глубины к
    // краям. Арифметика целая: промежуточно *32, в конце >>5.
    const int32_t pan_depth_x32           = 32 - std::abs(static_cast<int32_t>(cs.pan) - 32); // 0..32
    const int32_t pan_envelope_offset_x32 = (static_cast<int32_t>(cs.pan_envelope_value) - 32) * pan_depth_x32;
    int32_t effective_pan                 = static_cast<int32_t>(cs.pan) + (pan_envelope_offset_x32 >> 5) + static_cast<int32_t>(cs.pan_offset);
    if (effective_pan < 0) effective_pan = 0;
    if (effective_pan > 64) effective_pan = 64;
    uint32_t pan_r_q16 = static_cast<uint32_t>(effective_pan) * kVol64ToQ16;
    uint32_t pan_l_q16 = kQ16One - pan_r_q16;
    switch (pan_law) {
        case soundsinth::model::Song::PanLaw::Sqrt:
            // Постоянная мощность без квирка FT2: край есть край, та же таблица без
            // особого случая на правом конце.
            pan_r_q16 = kFt2PanTable[effective_pan];
            pan_l_q16 = kFt2PanTable[64 - effective_pan];
            break;
        case soundsinth::model::Song::PanLaw::Ft2Sqrt:
            if (effective_pan >= 64) {
                // FT2 до конца вправо не доводит: его панорама 0..255, и крайнее значение
                // оставляет слева ненулевой остаток.
                pan_l_q16 = 4096;
                pan_r_q16 = 65408;
            } else {
                pan_r_q16 = kFt2PanTable[effective_pan];
                pan_l_q16 = kFt2PanTable[64 - effective_pan];
            }
            break;
        case soundsinth::model::Song::PanLaw::Linear:
            break;
    }
    // Громкость и панорама свёрнуты в одно число здесь, раз за тик: на отсчёт
    // остаётся одно умножение на канал.
    *gain_l_q24 = static_cast<int32_t>(q16_mul(combined_vol_q24, pan_l_q16));
    *gain_r_q24 = static_cast<int32_t>(q16_mul(combined_vol_q24, pan_r_q16));

    // Surround (S91): правый канал в противофазе, как в OpenMPT. Панорама такого
    // канала центральная (её ставит S91), левое и правое усиления равны по
    // модулю. На отсчёт это бесплатно: SMLAWB знаковый, множитель просто
    // отрицательный.
    if (cs.surround) {
        *gain_r_q24 = -*gain_l_q24;
    }
}

// Скользящее среднее загрузки: новому замеру - 1/2^kLoadEwmaShift.
// Знаковое: разность бывает отрицательной, а сдвиг отрицательного uint32 дал
// бы мусор.
void smooth_load(uint32_t& load_ewma_q8, uint32_t load_q8) {
    const int32_t prev = static_cast<int32_t>(load_ewma_q8);
    const int32_t next = prev + ((static_cast<int32_t>(load_q8) - prev) >> kLoadEwmaShift);
    load_ewma_q8       = static_cast<uint32_t>(next < 0 ? 0 : next);
}

// Загрузка рендера: время на буфер против времени его звучания. По всему
// рендеру, а не по циклу голосов: перегрузку дают и секвенсор на границе
// тика, и фильтр, и сведение. Порядок в числителе - без переполнения и
// потери точности: dt (мкс, для буфера в 256 кадров ~5000) * 256 * 44100
// (11.3 млн) влезает в uint64. Постоянная среднего ~8 буферов (~46 мс):
// замечает плотный кусок и не дёргается от одного дорогого буфера.
void update_render_load(uint32_t& load_ewma_q8, uint32_t render_t0_us, uint32_t n_frames) {
    const uint32_t dt_us = platform::time_us() - render_t0_us;
    smooth_load(load_ewma_q8, static_cast<uint32_t>((static_cast<uint64_t>(dt_us) * kQ8One * kSampleRateHz) / (static_cast<uint64_t>(n_frames) * 1000000u)));
}

// Сведение ModPlug Tracker (Song::mix_levels): поверх обычной цепочки -
// ослабление по числу каналов и на три бита более глубокое итоговое
// ослабление (4 бита против 1), вместе PreAmpTable[каналов/2] / 64, таблица
// как в OpenMPT. Предусилитель плеера при умолчании (128) сокращается.
uint32_t modplug_master_gain_q16(uint8_t channel_count) {
    static constexpr uint8_t kPreAmpTable[16] = {
        0x60, 0x60, 0x60, 0x70, 0x80, 0x88, 0x90, 0x98, 0xa0, 0xa4, 0xa8, 0xac, 0xb0, 0xb4, 0xb8, 0xbc,
    };
    uint8_t nchn = channel_count == 0 ? 1 : channel_count;
    if (nchn > 31) nchn = 31; // 1..31, как в OpenMPT
    return (64u << kQ16Bits) / kPreAmpTable[nchn / 2u];
}

} // namespace

TrackerEngine::TrackerEngine(const soundsinth::model::Song& song, memory::TrackMemory& mem, uint8_t mod_pan_percent, bool mod_steps, uint16_t start_order)
    : song_(song)
    , mem_(mem)
    , channel_count_(song.channel_count > SOUNDSINTH_MAX_CHANNELS ? SOUNDSINTH_MAX_CHANNELS : song.channel_count) {
    ramp_samples_ = song.volume_ramp_samples ? song.volume_ramp_samples : static_cast<uint32_t>(SOUNDSINTH_VOLUME_RAMP_SAMPLES);
    if (ramp_samples_ > kMaxRampSamples) ramp_samples_ = kMaxRampSamples;
    // Волновое гашение включает только формат, который сам задал длину
    // сглаживания, то есть .mid. У трекерных форматов на кону побитовая сверка с
    // эталонными плеерами.
    wave_tail_   = song.volume_ramp_samples != 0;
    envelope_db_ = (song.quirks & soundsinth::model::kQuirkEnvelopeDecibel) != 0;
    // MOD узнаётся по аппаратной панораме Amiga: её ставит только загрузчик MOD.
    // Глубина разводки и лесенка Paula - только у него.
    const bool is_mod      = (song.quirks & soundsinth::model::kQuirkModHardwarePanning) != 0;
    const bool gs          = (song.quirks & soundsinth::model::kQuirkGsModule) != 0;
    const uint8_t mod_pan  = is_mod && mod_pan_percent < 100 ? mod_pan_percent : 100;
    const bool paula_steps = (is_mod && mod_steps) || gs;
    voice_quirks_          = song.quirks | (paula_steps ? soundsinth::model::kQuirkPaulaSteps : soundsinth::model::QuirkFlags{0});
    filter_prepare(song.filter_units_per_octave);
    // Ревербератор, хорус и эхо - в буфере сценариев: от сборки движка до его сноса туда
    // никто не пишет (загрузка ждёт сноса, сэмплы .mid идут из банка мимо него).
    // Трекерные форматы буфер не берут.
    if (song.reverb_enabled || song.chorus_enabled || song.delay_enabled) {
        // Не влезло - трек играет без эффектов, а не молчит.
        uint8_t* buf = memory::scratch_take(mem.scratch, memory::Scratch::Play, memory::kPlayScratchBytes);
        if (buf != nullptr) {
            auto* ps = new (buf) PlayScratch{};
            if (song.reverb_enabled) {
                reverb_     = &ps->reverb;
                reverb_bus_ = ps->bus;
            }
            if (song.chorus_enabled) {
                chorus_     = &ps->chorus;
                chorus_bus_ = ps->chorus_bus;
            }
            if (song.delay_enabled) {
                delay_     = &ps->delay;
                delay_bus_ = ps->delay_bus;
                if (song.delay_line != nullptr) std::memset(song.delay_line, 0, soundsinth::model::kDelayLineLen * sizeof(int16_t));
            }
        } else {
            // Сухой трек на слух от замысла автора не отличить: в журнал
            // спрос и остаток арены.
            platform::debug_logf("engine: no room for the reverb, the track plays dry (needs %u B, arena has %u of %u free)\n",
                                 static_cast<unsigned>(memory::kPlayScratchBytes), static_cast<unsigned>(memory::arena_free(mem.resident)),
                                 static_cast<unsigned>(memory::kResidentMetadataBytes));
        }
    }
    mixer_.ramp_samples  = ramp_samples_;
    mixer_.filter_fir121 = song_.filter_sf2_response;
    for (bool& r : mixer_.ramp_restart) {
        r = true;
    }
    mixer_.reverb_bus = reverb_bus_;
    mixer_.chorus_bus = chorus_bus_;
    mixer_.delay_bus  = delay_bus_;
    link_.init(&mixer_, &mem_.psram);
    if (song.opl_patches != nullptr) start_opl();
    arbiter_.init(channels_, &link_, channel_count_, wave_tail_, envelope_db_);
    iface_.self       = this;
    iface_.render_add = &TrackerEngine::render_add;

    dispatch_ctx_.channels            = channels_;
    dispatch_ctx_.song                = &song_;
    dispatch_ctx_.ps                  = &ps_;
    dispatch_ctx_.fx_params           = fx_params_;
    dispatch_ctx_.mod_pan_percent     = mod_pan;
    dispatch_ctx_.nna_user            = this;
    dispatch_ctx_.on_note_trigger_nna = song_needs_nna(song_) ? &TrackerEngine::on_note_trigger_nna : nullptr;
    dispatch_ctx_.voice_playing       = &TrackerEngine::voice_playing;
    dispatch_ctx_.fast_ramp           = soundsinth::model::is_midi_rules(song_.quirks) ? nullptr : &fast_ramp_;

    for (uint32_t& m : filter_memo_) {
        m = kFilterMemoNone;
    }
    // Счётчики декодера глобальные, знаменатель сбрасывается здесь: без сброса
    // decode_per_1k_vs на втором треке - десятки миллионов.
    voice_reset_debug_counters();
    // Начальные панорама и громкость каналов (заголовок файла, разводка Paula) -
    // до sequencer_init: он отыгрывает строку 0.
    channels_init(song_, channels_, mod_pan);
    sequencer_init(song_, mem_.psram, ps_, &TrackerEngine::row_callback, this, start_order);

    master_gain_q16_ = song_.mix_levels == soundsinth::model::Song::MixLevels::Original ? modplug_master_gain_q16(channel_count_) : kQ16One;
    // Строку 0 уже прочитал sequencer_init, её тик 0 отыгрывает первый
    // advance_tick() (first_tick_pending_).
}

// Фоновые голоса NNA паттерном не адресуются: Vibrato/Tremolo/Tremor/Panbrello/
// Porta/Retrigger им не положены, только продолжение взведённой огибающей
// и затухания (advance_envelope_and_fadeout, общая с живыми каналами).
// Слот снимается, когда голос доиграл незацикленный сэмпл или огибающая и
// затухание его остановили (ChannelState::voice_active == false) - до
// переноса высоты, чтобы тот не трогал мёртвый слот.
SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::advance_nna_slot_envelopes(uint32_t envelope_time_step_q8) {
    const bool amiga_pitch_now = song_.frequency_model == soundsinth::model::FrequencyModel::Amiga;
    for (uint8_t i = 0; i < kNnaPool; ++i) {
        if (!arbiter_.slot_active(i)) continue;
        const uint8_t bg = static_cast<uint8_t>(channel_count_ + i);
        ChannelState& cs = channels_[bg];
        advance_envelope_and_fadeout(cs, amiga_pitch_now, song_.quirks, envelope_time_step_q8);
        // Огибающая доиграла до нулевой последней точки: слот освобождается.
        if (cs.stop_voice_pending) {
            cs.stop_voice_pending = false;
            link_.stop(bg);
        }
        if (!cs.voice_active || !link_.playing(bg)) arbiter_.stop_slot(bg);
    }
}

// Note-Off: голоса на петле удержания - на обычную петлю (Song::SusRelease).
// У песен без петель удержания выход по счётчику, цикла нет.
SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::release_sustained_voices() {
    if (song_.sus_release_count == 0) return;
    for (uint16_t s = 0; s < SOUNDSINTH_MAX_SLOTS; ++s) {
        if (!link_.sustain(static_cast<uint8_t>(s)) || !channels_[s].key_released) continue;
        const ChannelState& cs                         = channels_[s];
        const soundsinth::model::SampleDescriptor& sd  = song_.samples[cs.sample_index];
        const soundsinth::model::Song::SusRelease* rel = song_.sus_release_find(cs.sample_index);
        const bool loop                                = rel != nullptr && rel->loop_enabled;
        uint16_t checkpoint_first_page                 = memory::kPageChainEnd;
        if (sd.resident_encoding == soundsinth::model::ResidentEncoding::Dpcm8) {
            if (memory::SampleCacheEntry* entry = memory::sample_cache_find(mem_.sample_cache, cs.sample_index)) {
                checkpoint_first_page = entry->checkpoint_first_page;
            }
        }
        link_.release_sustain(static_cast<uint8_t>(s), loop ? rel->loop_start : 0, loop ? rel->loop_end : sd.length_samples, loop, checkpoint_first_page);
    }
}

// Retrigger и NoteCut взводятся каждый тик. Смещение 0: SampleOffset - только
// у ноты строки. До переноса высоты: voice_trigger ставит высоту ноты, перенос
// возвращает высоту канала. У MOD и XM период сохраняется, как у ProTracker и
// libxmp (OpenMPT ставит период ноты заново).
SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::apply_retrigger_and_note_cut() {
    for (uint8_t ch = 0; ch < channel_count_; ++ch) {
        ChannelState& cs = channels_[ch];
        if (cs.retrig_pending) {
            cs.retrig_pending = false;
            trigger_voice(ch, /*start_offset=*/0, /*note=*/false);
        }
        if (cs.stop_voice_pending) { // NoteCut или конец огибающей и затухания на этом тике
            cs.stop_voice_pending = false;
            stop_channel(ch);
        }
    }
}

SOUNDSINTH_ALWAYS_INLINE uint32_t TrackerEngine::amiga_voice_period(ChannelState& cs, const soundsinth::model::SampleDescriptor& sd,
                                                                    soundsinth::model::PeriodTable table) const {
    const bool glissando_nearest = (song_.quirks & soundsinth::model::kQuirkGlissandoNearest) != 0;
    const bool amiga_limits      = (song_.quirks & soundsinth::model::kQuirkAmigaLimits) != 0;
    const bool it_vibrato        = (song_.quirks & soundsinth::model::kQuirkItVibratoTable) != 0;
    const int8_t finetune        = channel_pitch_finetune(song_.quirks, cs, sd.finetune);
    uint32_t period              = cs.period;
    if (glissando_snaps(cs, song_.quirks, ps_.tick_in_row)) {
        period = glissando_amiga_period(cs, table, finetune, channel_c5(song_.quirks, cs, sd.c5_speed), glissando_nearest);
    }
    int32_t p = static_cast<int32_t>(period) + cs.pitch_offset;
    // Автовибрато: IT множит период тонким шагом, XM прибавляет
    // к периоду (period += n/64 OpenMPT, units с обратным знаком).
    if (sd.vib_depth != 0) {
        const int32_t av = it_vibrato ? auto_vibrato_it(cs, sd) : auto_vibrato_xm(cs, sd);
        if (av != 0) p = it_vibrato ? period_fine_slide(p, -av) : p - av * static_cast<int32_t>(soundsinth::model::kPeriodOne);
    }
    const soundsinth::model::PeriodBounds bounds = amiga_limits ? soundsinth::model::amiga_limit_bounds(table, finetune) : soundsinth::model::kNoPeriodBounds;
    return soundsinth::model::clamp_period(p, bounds);
}

// Высоту из канала в голос переносит только этот шаг: диспетчер эффектов
// Voice не знает. При той же высоте set_pitch_* команды не шлют. Слоты NNA - по
// тем же флагам, pitch_offset у них 0.
SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::sync_voice_pitch() {
    const uint8_t pitch_sync_limit = static_cast<uint8_t>(channel_count_ + kNnaPool);
    const bool glissando_nearest   = (song_.quirks & soundsinth::model::kQuirkGlissandoNearest) != 0;
    const bool it_vibrato          = (song_.quirks & soundsinth::model::kQuirkItVibratoTable) != 0;
    if (song_.frequency_model == soundsinth::model::FrequencyModel::Amiga) {
        const soundsinth::model::PeriodTable table = period_table(song_.quirks);
        for (uint8_t ch = 0; ch < pitch_sync_limit; ++ch) {
            ChannelState& cs = channels_[ch];
            if (cs.voice_active && link_.playing(ch)) {
                const soundsinth::model::SampleDescriptor& sd = song_.samples[cs.sample_index];
                // Шаг: у MOD - такт Paula через C5 сэмпла, у остальных C5 уже в периоде.
                link_.set_pitch_amiga(ch, amiga_voice_period(cs, sd, table), soundsinth::model::period_step_c5(table, sd.c5_speed));
            }
        }
    } else {
        for (uint8_t ch = 0; ch < pitch_sync_limit; ++ch) {
            ChannelState& cs = channels_[ch];
            if (cs.voice_active && link_.playing(ch)) {
                const soundsinth::model::SampleDescriptor& sd = song_.samples[cs.sample_index];
                // Смещения высоты складываются: эффект, огибающая IT, бенд .mid.
                int32_t pitch = cs.linear_pitch;
                if (glissando_snaps(cs, song_.quirks, ps_.tick_in_row)) {
                    pitch = glissando_linear_pitch(cs, channel_pitch_finetune(song_.quirks, cs, sd.finetune), glissando_nearest);
                }
                int32_t offset = cs.pitch_offset + cs.pitch_envelope_offset + cs.bend_offset;
                // Автовибрато - в тонких шагах IT, они же единицы высоты.
                if (sd.vib_depth != 0) offset += it_vibrato ? auto_vibrato_it(cs, sd) : auto_vibrato_xm(cs, sd);
                link_.set_pitch_linear(ch, pitch + offset, channel_c5(song_.quirks, cs, sd.c5_speed));
            }
        }
    }
}

void TrackerEngine::run_tick() {
    const uint32_t t0_us = platform::time_us();
    advance_tick();
    ++ticks_;
    const uint32_t dt_us  = platform::time_us() - t0_us;
    tick_total_us_       += dt_us;
    if (dt_us > max_tick_duration_us_) {
        max_tick_duration_us_    = dt_us;
        worst_tick_active_count_ = voice_count_; // после rebuild_active_indices() внутри advance_tick()
        worst_tick_triggers_     = voice_triggers_this_tick_;
        worst_tick_row_start_    = ps_.tick_in_row == 0;
    }
}

bool TrackerEngine::seek_to_frame(uint32_t target_frames) {
    if (live_row_ != nullptr || ps_.song_ended || target_frames <= frames_rendered_) return false;

    // Тот же порядок, что в render_add: тик на границе, дальше батч до конца
    // тика. Разница одна - батч не сводится.
    while (frames_rendered_ < target_frames && !ps_.song_ended) {
        if (samples_until_next_tick_ == 0) {
            run_tick();
            restart_tick_countdown();
        }
        // Команды тика уходят в микшер и здесь: без них состояние голосов
        // разъедется с тем, что насчитал арбитр.
        frames_rendered_ += take_batch(target_frames - frames_rendered_);
    }

    for (uint16_t s = 0; s < SOUNDSINTH_MAX_SLOTS; ++s) {
        link_.stop(static_cast<uint8_t>(s));
    }
    if (opl_ != nullptr) opl_->cut_all();
    link_.flush();
    return true;
}

SOUNDSINTH_HOT_PATH_ATTR("te_advance_tick")
void TrackerEngine::advance_tick() {
    if (ps_.song_ended) return;
    // Модели голосов сдвигаются на кадры с прошлого тика: конец сэмпла и
    // доигранное гашение тик узнаёт здесь.
    link_.begin_tick(ps_.last_tick_samples);
    // Сглаживание громкости на весь тик - пока есть запас времени рендера:
    // включается ниже 60%, выключается выше 80% (замер на плате 2026-12-16:
    // +2.5..11% ns/voice, худший тик ace-light +13%).
    if (load_ewma_q8_ > kSmoothRampOffQ8) {
        smooth_ramp_on_ = false;
    } else if (load_ewma_q8_ < kSmoothRampOnQ8) {
        smooth_ramp_on_ = true;
    }
    voice_triggers_this_tick_ = 0;
    fast_ramp_                = 0; // считает все voice_trigger() ниже, включая row_callback и NoteDelay
    if (live_row_ != nullptr) {
        // Живая песня: строку на этот тик даёт источник, порядка и паттернов нет.
        first_tick_pending_ = false;
        sequencer_live_tick(ps_);
        if (const soundsinth::model::PatternCell* cells = live_row_(live_row_user_)) {
            dispatch_row_effects(&dispatch_ctx_, cells, channel_count_);
            cells_dispatched_ = true;
        }
    } else if (first_tick_pending_) {
        // Тик 0 строки 0: строку уже применил sequencer_init, двигать секвенсор
        // нечем, но NoteDelay, непрерывные эффекты и огибающие этому тику положены.
        first_tick_pending_ = false;
    } else {
        sequencer_tick(song_, mem_.psram, ps_, &TrackerEngine::row_callback, this);
    }
    // Доезд на весь тик - длиной этого тика (секвенсор её только что
    // пересчитал по темпу), не длиннее 2048, как у OpenMPT (Sndmix.cpp:1999).
    mixer_.smooth_ramp_samples = smooth_ramp_on_ ? (ps_.last_tick_samples < kSmoothRampMax ? ps_.last_tick_samples : kSmoothRampMax) : 0;
    // NoteDelay: доигрывает ячейки, отложенные на этой строке до текущего
    // тика, - до apply_continuous_effects этого же тика, чтобы слайды и
    // вибрато доигранной ячейки применились сейчас, а не со следующего тика.
    if (dispatch_delayed_notes(&dispatch_ctx_, ps_.tick_in_row, channel_count_)) cells_dispatched_ = true;
    // Запуск и остановка голосов по разобранной строке и по NoteDelay - один
    // проход за тик; на тиках без них флаги пусты.
    if (cells_dispatched_) {
        cells_dispatched_ = false;
        sync_voices_after_dispatch();
    }
    // .mid: огибающие и затухание переведены в тики по default_tempo - при
    // смене темпа они продвигаются на отношение темпов (Song::envelopes_in_real_time).
    const uint32_t envelope_time_step_q8 =
        song_.envelopes_in_real_time && ps_.tempo != 0 ? (static_cast<uint32_t>(song_.default_tempo) * kQ8One + ps_.tempo / 2u) / ps_.tempo : kQ8One;
    // У живой песни строка равна тику: тика 1 не бывает, и слайды без этого
    // не шли бы вовсе - скольжение высоты оставляло бы ноту на высоте
    // предыдущей.
    apply_continuous_effects(ps_, channels_, channel_count_, song_, envelope_time_step_q8, live_row_ != nullptr || ps_.tick_in_row != 0);
    advance_nna_slot_envelopes(envelope_time_step_q8);
    apply_retrigger_and_note_cut();
    sync_voice_pitch();
    if (opl_ != nullptr) sync_opl_voices();
    release_sustained_voices();

    rebuild_active_indices(); // раз за тик, не за отсчёт
    link_.end_tick();
    if (voice_triggers_this_tick_ > max_voice_triggers_per_tick_) {
        max_voice_triggers_per_tick_ = voice_triggers_this_tick_;
    }

    // Наблюдатель тика - после rebuild_active_indices(): список активных
    // голосов уже соответствует тику.
    if (tick_observer_ != nullptr) {
        tick_observer_(tick_observer_user_, ps_.order_pos, sample_map_, sample_map_count_);
    }
}

SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::voice_gains(uint8_t idx, uint32_t global_vol_q24, int32_t& gain_l, int32_t& gain_r) const {
    gain_l = 0;
    gain_r = 0;
    compute_mix_gains(channels_[idx], global_vol_q24, song_.pan_law, envelope_db_, &gain_l, &gain_r);
    if (mask_muted(idx)) {
        gain_l = 0;
        gain_r = 0;
    }
}

namespace {

// Подъём резонанса каналом: на входе фильтра уровень ниже на половину подъёма
// в децибелах, чтобы пик не срезался в int16, а усиление голоса на столько же
// выше. Q15 и Q12.
constexpr int32_t kResonanceInputQ15[8]  = {32768, 26982, 22218, 18295, 15064, 12404, 10214, 8411};
constexpr int32_t kResonanceMakeupQ12[8] = {4096, 4974, 6041, 7336, 8910, 10820, 13140, 15958};

// Входы фильтра одним словом: срез, резонанс, модификатор огибающей.
SOUNDSINTH_ALWAYS_INLINE uint32_t filter_memo_key(const ChannelState& cs) {
    return static_cast<uint32_t>(cs.filter_cutoff) | (static_cast<uint32_t>(cs.filter_resonance) << 8) |
           (static_cast<uint32_t>(static_cast<uint16_t>(cs.filter_env_modifier)) << 16);
}

} // namespace

// Коэффициенты фильтра - раз в тик, рядом с громкостями: входы (срез,
// резонанс, модификатор огибающей) меняются не чаще, на отсчёт остаётся
// арифметика. У голосов без фильтра active = false, и посэмпловый цикл для
// них не запускается.
SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::update_voice_filter(uint8_t idx) {
    const ChannelState& fcs = channels_[idx];
    uint32_t& memo          = filter_memo_[idx];
    // IT: фильтр с открытым срезом (резонанса нет, срез с огибающей до верха
    // шкалы) снимается только на ноте, посреди ноты работает прежними
    // коэффициентами, как у OpenMPT. У .mid (filter_sf2_response) - сразу.
    const bool keep_open = memo != kFilterMemoNoteTrigger && !song_.filter_sf2_response && link_.filter_on(idx);
    const uint32_t key   = filter_memo_key(fcs);
    if (fcs.filter_cutoff >= kFilterCutoffOpen && fcs.filter_resonance == 0 && fcs.filter_envelope == nullptr) {
        if (!keep_open) link_.filter_off(idx); // самый частый случай - не считаем
        memo = kFilterMemoNone;                // мимо filter_compute - запомненному верить нельзя
    } else if (memo != key) {
        const FilterCoeffs computed =
            filter_compute(fcs.filter_cutoff, fcs.filter_resonance, fcs.filter_env_modifier, song_.filter_units_per_octave, song_.filter_sf2_response);
        if (computed.active() || !keep_open) link_.set_filter(idx, computed);
        memo = key;
    } // иначе входы те же - коэффициенты уже посчитаны
}

// Голос под фильтром канала MIDI (SetChannelFilter): срез - после огибающей
// инструмента, сдвиг - поверх. Ниже основного тона сдвиг вниз действует
// вполовину и без резонанса инструмента: в полную силу от ноты осталась бы
// тишина, а резонанс у самой ноты сделал бы её громче открытой. С подъёмом
// резонанса канала - в полную: у октавы ноты он выделил бы её отдельным тоном.
// Не горячий путь: таких голосов единицы.
void TrackerEngine::mix_channel_filtered(uint8_t idx, int32_t gain_l, int32_t gain_r) {
    const ChannelState& cs = channels_[idx];
    const bool own         = cs.filter_cutoff < kFilterCutoffOpen || cs.filter_envelope != nullptr;
    const int32_t base     = cs.filter_cutoff * (cs.filter_env_modifier + kFilterEnvNeutral) / (2 * kFilterEnvNeutral);
    const int32_t from     = base < kOpenCutoffUnits ? base : kOpenCutoffUnits;
    const int32_t note_cut = note_cutoff_floor(cs.last_note, song_.filter_units_per_octave);
    const int32_t lowest   = note_cut < from ? note_cut : from;
    const int32_t moved    = from + cs.channel_cutoff * kChannelCutoffStep;
    const bool half        = moved < lowest && cs.channel_resonance == 0;
    const int32_t shifted  = half ? (moved + lowest) / 2 : moved;
    const uint8_t cutoff   = static_cast<uint8_t>(shifted < 0 ? 0 : (shifted > kInaudibleCutoffUnits ? kFilterCutoffOpen : shifted));
    // У инструмента без своего фильтра голос с ним дороже, и под перегрузкой
    // арбитр такие снимает.
    if (cutoff == kFilterCutoffOpen || !(own || arbiter_.allow_filter(cutoff))) {
        link_.filter_off(idx);
        filter_memo_[idx] = kFilterMemoNone;
    } else {
        const uint8_t up        = cs.channel_resonance & 7u;
        const int32_t res       = (half ? 0 : cs.filter_resonance) + up * kChannelResonanceStep;
        const uint8_t resonance = static_cast<uint8_t>(res > 127 ? 127 : res);
        // Огибающая уже учтена, срез - из таблицы нейтральной огибающей.
        const uint32_t key = static_cast<uint32_t>(cutoff) | (static_cast<uint32_t>(resonance) << 8) | (static_cast<uint32_t>(up) << 28);
        if (filter_memo_[idx] != key) {
            FilterCoeffs computed = filter_compute(cutoff, resonance, kFilterEnvNeutral, song_.filter_units_per_octave, true);
            computed.a0           = static_cast<int32_t>((static_cast<int64_t>(computed.a0) * kResonanceInputQ15[up]) >> 15);
            link_.set_filter(idx, computed);
            filter_memo_[idx] = key;
        }
        gain_l = static_cast<int32_t>((static_cast<int64_t>(gain_l) * kResonanceMakeupQ12[up]) >> 12);
        gain_r = static_cast<int32_t>((static_cast<int64_t>(gain_r) * kResonanceMakeupQ12[up]) >> 12);
    }
    link_.set_gains_ramp(idx, gain_l, gain_r, idx < 64 && ((fast_ramp_ >> idx) & 1u) != 0);
}

SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::update_voice_mix(uint8_t idx, uint32_t global_vol_q24) {
    int32_t gain_l = 0;
    int32_t gain_r = 0;
    voice_gains(idx, global_vol_q24, gain_l, gain_r);
    if (song_.filter_sf2_response && (channels_[idx].channel_cutoff != 0 || channels_[idx].channel_resonance != 0)) {
        mix_channel_filtered(idx, gain_l, gain_r);
        return;
    }
    link_.set_gains_ramp(idx, gain_l, gain_r, idx < 64 && ((fast_ramp_ >> idx) & 1u) != 0);
    update_voice_filter(idx);
}

SOUNDSINTH_HOT_PATH_ATTR("te_rebuild_active_indices")
void TrackerEngine::rebuild_active_indices() {
    // Снятые с прошлого тика голоса гаснут (антиклик на снятии).
    link_.fade_stopped(wave_tail_);

    link_.list_clear();
    for (uint8_t ch = 0; ch < channel_count_; ++ch) {
        if (link_.playing(ch)) {
            link_.list_push(ch);
        }
    }
    // global_volume и sample_preamp меняются не чаще тика. Сдвиг на kMixFracBits - в
    // масштаб шины Q24.8 (SMLAWB кладёт 8 бит дроби). Предел 128 x 255 x master 1 -
    // 130560, после сдвига 33.4 млн, с громкостью сэмпла до 4 - 134 млн: в int32 входит.
    const uint32_t global_vol_q24 =
        q16_mul(q16_mul(static_cast<uint32_t>(ps_.global_volume) * kVol128ToQ16, static_cast<uint32_t>(song_.sample_preamp) * kVol128ToQ16), master_gain_q16_)
        << audio::kMixFracBits;

    // Хвосты NNA - на остаток потолка SOUNDSINTH_MAX_VOICES, лишние гасятся.
    arbiter_.list_tails([&](uint8_t idx) {
        int32_t gain_l = 0;
        int32_t gain_r = 0;
        voice_gains(idx, global_vol_q24, gain_l, gain_r);
        link_.set_gains(idx, gain_l, gain_r);
    });

    for (uint8_t k = 0; k < link_.list_size(); ++k) {
        update_voice_mix(link_.list_at(k), global_vol_q24);
    }

    // Перегрузка: потолок полифонии и сброс лишних. Здесь: усиления уже
    // посчитаны, "самый тихий" определяется точно, а цикл ниже подхватит
    // погашенные голоса как гаснущие.
    arbiter_.update_budget(load_ewma_q8_);
    arbiter_.cull_over_budget();

    // Волновое гашение .mid читает сэмпл, как живой голос, хоть в списке тика
    // его и нет. Замороженные хвосты не в счёт: они стоят умножения.
    voice_count_ = static_cast<uint32_t>(link_.list_size()) + (wave_tail_ ? link_.fading_count() : 0u);

    if (voice_count_ > peak_active_count_) peak_active_count_ = voice_count_;

    // Карта сэмплов для вытеснения - по всем слотам, которые читают цепочку
    // PSRAM, а не по списку: не влезший в список голос жив и вернётся в
    // него, освободить его сэмпл - доиграть чужие страницы. Строится после
    // сброса: погашенный голос цепочку уже не читает, как и гаснущий по
    // tail_remaining.
    uint32_t listed[(SOUNDSINTH_MAX_SLOTS + 31u) / 32u] = {};
    for (uint8_t k = 0; k < link_.list_size(); ++k) {
        listed[link_.list_at(k) / 32u] |= 1u << (link_.list_at(k) % 32u);
    }
    sample_map_count_ = 0;
    uint32_t unlisted = 0;
    for (uint8_t idx = 0; idx < SOUNDSINTH_MAX_SLOTS; ++idx) {
        // Гаснущий слот .mid продолжает читать сэмпл: его страницы вытеснять
        // нельзя, пока хвост не доиграл. У трекеров хвост - замороженный
        // отсчёт, данных ему не нужно.
        if (!link_.playing(idx) && !(wave_tail_ && link_.fading(idx))) continue;
        sample_map_[sample_map_count_++] = channels_[idx].sample_index;
        if ((listed[idx / 32u] & (1u << (idx % 32u))) == 0) ++unlisted;
    }
    voices_unlisted_ += unlisted;
    if (sample_map_count_ > voice_demand_peak_) voice_demand_peak_ = sample_map_count_;
    update_voice_routes();
}

// Solo: голос чужого канала считается как обычно, но сводится в discard -
// иначе он не двигался бы, и менялись бы список голосов, пул NNA и кража.
// Живой канал сравнивается по номеру, фоновый NNA - по origin_channel
// (канал до увода в фон). Посыл в ревербератор - от живого канала: фоновый
// NNA звучит посылом канала, с которого сорвался. Входы меняются только
// внутри тика.
void TrackerEngine::update_voice_routes() {
    // Без шин и solo все маршруты (0, 0, 0) - те же, что у микшера с
    // начала трека: слать нечего.
    if (reverb_bus_ == nullptr && chorus_bus_ == nullptr && delay_bus_ == nullptr && !solo_used_) return;
    for (uint8_t k = 0; k < link_.list_size(); ++k) {
        const uint8_t idx          = link_.list_at(k);
        const bool is_live_channel = idx < channel_count_;
        const uint8_t origin       = is_live_channel ? idx : arbiter_.origin_channel(static_cast<uint8_t>(idx - channel_count_));
        const bool to_discard      = solo_channel_ >= 0 && origin != static_cast<uint8_t>(solo_channel_);
        // Посыл только при заведённых линиях: без них шины нет, и голосу некуда писать.
        const soundsinth::model::ChannelSends s =
            song_.channel_sends != nullptr && !to_discard ? song_.channel_sends[origin] : soundsinth::model::ChannelSends{};
        link_.set_route(idx, to_discard, reverb_bus_ != nullptr ? s.reverb : 0, chorus_bus_ != nullptr ? s.chorus : 0, delay_bus_ != nullptr ? s.delay : 0);
    }
}

void TrackerEngine::row_callback(void* user, const soundsinth::model::PatternCell* cells, uint8_t channel_count) {
    auto* self = static_cast<TrackerEngine*>(user);
    dispatch_row_effects(&self->dispatch_ctx_, cells, channel_count);
    self->cells_dispatched_ = true;
}

SOUNDSINTH_HOT_PATH_ATTR("te_trigger_voice")
void TrackerEngine::trigger_voice(uint8_t ch, uint32_t start_offset, bool note) {
    // Выключенный канал (Song::channel_muted): нота разобрана, состояние
    // канала живёт, но голос не запускается.
    if (soundsinth::model::channel_is_muted(song_, ch)) return;
    if (opl_ != nullptr && opl_cue(ch, note ? OplCue::Note : OplCue::Retrigger)) return;
    const ChannelState& cs          = channels_[ch];
    memory::SampleCacheEntry* entry = memory::sample_cache_find(mem_.sample_cache, cs.sample_index);
    if (entry == nullptr && song_.samples[cs.sample_index].length_samples != 0) {
        missing_ring_[triggers_without_sample_ % kMissingRing] = cs.sample_index;
        ++triggers_without_sample_; // счётчик после записи: читатель берёт по нему
    }
    if (wave_tail_ && (entry == nullptr || song_.samples[cs.sample_index].length_samples == 0)) {
        link_.fade_before_missing(ch);
    }
    const uint16_t first_page            = entry ? entry->first_page : memory::kPageChainEnd;
    const uint16_t checkpoint_first_page = entry ? entry->checkpoint_first_page : memory::kPageChainEnd;
    // Шаг здесь не считается: высоту голоса выставит sync_voice_pitch этого же
    // тика, до рендера, и с учётом смещений (эффект, огибающая, бенд).
    link_.trigger(ch, song_.samples[cs.sample_index], first_page, start_offset, voice_quirks_, checkpoint_first_page);
    ++voice_triggers_this_tick_;
    if (note) {
        // Коэффициенты фильтра считаются заново, даже если входы те же.
        filter_memo_[ch] = kFilterMemoNoteTrigger;
    }
}

// Подмена сэмпла голоса канала ch (kQuirkLoneInstrumentSwap), новый сэмпл -
// cs.sample_index. У S3M позиция за концом нового сэмпла его глушит, у IT -
// заворачивается в петлю, как у OpenMPT.
void TrackerEngine::swap_voice(uint8_t ch) {
    if (soundsinth::model::channel_is_muted(song_, ch)) return;
    if (opl_ != nullptr && opl_cue(ch, OplCue::Swap)) return;
    const ChannelState& cs                = channels_[ch];
    const memory::SampleCacheEntry* entry = memory::sample_cache_find(mem_.sample_cache, cs.sample_index);
    const uint16_t first_page             = entry ? entry->first_page : memory::kPageChainEnd;
    const uint16_t checkpoint_first_page  = entry ? entry->checkpoint_first_page : memory::kPageChainEnd;
    link_.swap_sample(ch, cs.swap_from_decimated, song_.samples[cs.sample_index], first_page, voice_quirks_, checkpoint_first_page,
                      soundsinth::model::is_it_rules(song_.quirks));
}

void TrackerEngine::stop_channel(uint8_t ch) {
    link_.stop(ch);
    if (opl_ != nullptr) opl_->cut(ch);
}

SOUNDSINTH_COLD void TrackerEngine::start_opl() {
    uint8_t* buf = memory::scratch_take(mem_.scratch, memory::Scratch::Play, sizeof(OplScratch));
    if (buf == nullptr) {
        platform::debug_logf("engine: no room for the AdLib chip, its channels are silent (needs %u B)\n", static_cast<unsigned>(sizeof(OplScratch)));
        return;
    }
    auto* opl  = new (buf) OplScratch(song_.opl_volume, &link_);
    mixer_.opl = &opl->sound;
    opl_       = &opl->voices;
}

SOUNDSINTH_NOINLINE bool TrackerEngine::opl_cue(uint8_t ch, OplCue cue) {
    const uint16_t s = channels_[ch].sample_index;
    if (song_.samples[s].encoding != soundsinth::model::SampleEncoding::Opl) {
        opl_->cut(ch); // канал забрал сэмпл
        return false;
    }
    link_.stop(ch);
    // Ретриггер ноту AdLib не перезапускает, как у ST3: только громкость.
    if (cue == OplCue::Retrigger) return true;
    if (cue == OplCue::Note) opl_->key_off(ch);
    opl_->patch(ch, song_.opl_patches[s]);
    return true;
}

// Нота 8363 Гц сэмпла - до первой октавы, 261.625 Гц.
SOUNDSINTH_NOINLINE void TrackerEngine::sync_opl_voices() {
    constexpr uint64_t kMilliHzPeriod          = uint64_t{1712} * 261625u << soundsinth::model::kPeriodFracBits;
    const soundsinth::model::PeriodTable table = period_table(song_.quirks);
    for (uint8_t ch = 0; ch < channel_count_; ++ch) {
        ChannelState& cs = channels_[ch];
        if (!cs.voice_active || !opl_->holds(ch)) continue;
        const soundsinth::model::SampleDescriptor& sd = song_.samples[cs.sample_index];
        if (sd.encoding != soundsinth::model::SampleEncoding::Opl) continue;
        if (cs.key_released) {
            opl_->key_off(ch);
        } else {
            opl_->tone(ch, static_cast<uint32_t>(kMilliHzPeriod / amiga_voice_period(cs, sd, table)));
        }
        int32_t vol = cs.tremor_muted ? 0 : static_cast<int32_t>(cs.volume) + cs.volume_offset;
        vol         = vol < 0 ? 0 : vol > 64 ? 64 : vol;
        int32_t pan = static_cast<int32_t>(cs.pan) + cs.pan_offset;
        pan         = pan < 0 ? 0 : pan > 64 ? 64 : pan;
        // Чужой канал при solo и заглушённый маской - без сторон: огибающая идёт.
        const bool heard = !mask_muted(ch) && (solo_channel_ < 0 || solo_channel_ == ch);
        opl_->level(ch, static_cast<uint8_t>((vol * 63 + 32) / 64), static_cast<uint8_t>(pan), heard);
    }
    opl_->flush();
}

void TrackerEngine::sync_voices_after_dispatch() {
    for (uint8_t ch = 0; ch < channel_count_; ++ch) { // прижат к SOUNDSINTH_MAX_CHANNELS в конструкторе
        ChannelState& cs = channels_[ch];
        if (cs.triggered_this_row) {
            // Потребляется сразу: метод зовётся и на тиках NoteDelay той же
            // строки, и голос ретриггерился бы снова. SampleOffset - только на
            // Note-Trigger этой строки.
            cs.triggered_this_row = false;
            trigger_voice(ch, cs.trigger_sample_offset(), /*note=*/true);
        } else if (cs.sample_swap_pending) {
            swap_voice(ch);
            if (cs.stop_voice_pending) stop_channel(ch);
        } else if (cs.stop_voice_pending) {
            // KeyOff без огибающей - только если строка не ретриггернула голос той же
            // строкой (KeyOff и нота на одной строке: новый триггер важнее).
            stop_channel(ch);
        }
        cs.stop_voice_pending  = false;
        cs.sample_swap_pending = false;
    }
}

bool TrackerEngine::voice_playing(void* user, uint8_t channel) {
    return static_cast<TrackerEngine*>(user)->link_.playing(channel);
}

void TrackerEngine::on_note_trigger_nna(void* user, uint8_t channel, uint16_t new_instrument_1based, uint16_t new_sample_index, uint8_t new_resolved_note) {
    static_cast<TrackerEngine*>(user)->handle_note_trigger_nna(channel, new_instrument_1based, new_sample_index, new_resolved_note);
}

void TrackerEngine::handle_note_trigger_nna(uint8_t channel, uint16_t new_instrument_1based, uint16_t new_sample_index, uint8_t new_resolved_note) {
    using soundsinth::model::DuplicateCheckAction;
    using soundsinth::model::DuplicateCheckType;
    using soundsinth::model::NewNoteAction;

    const soundsinth::model::Instrument& new_ins = song_.instruments[new_instrument_1based - 1];
    const bool it_rules                          = (song_.quirks & soundsinth::model::kQuirkItEnvelopeSustainLoop) != 0;

    // DCT/DCA обрывает или освобождает голоса этого канала (живой и его хвосты
    // NNA), у которых нота, сэмпл или инструмент совпадает с новым по правилам
    // DuplicateCheckType нового инструмента. Область - голоса этого канала, не
    // весь пул.
    // Упрощение: DCT=Note сравнивает ноту после keymap (last_note хранит её);
    // сырая нота паттерна до keymap (kQuirkItDctComparesPatternNote) отдельно
    // не хранится. На обычных файлах не сказывается.
    if (new_ins.dct != DuplicateCheckType::Off) {
        auto matches = [&](const ChannelState& cand) {
            switch (new_ins.dct) {
                case DuplicateCheckType::Note:
                    return cand.last_note == new_resolved_note;
                case DuplicateCheckType::Sample:
                    if ((song_.quirks & soundsinth::model::kQuirkItDctRequiresInstrumentMatch) && cand.last_instrument != new_instrument_1based) {
                        return false;
                    }
                    return cand.sample_index == new_sample_index;
                case DuplicateCheckType::Instrument:
                    return cand.last_instrument == new_instrument_1based;
                default:
                    return false;
            }
        };
        auto apply_dca = [&](uint8_t idx) {
            switch (new_ins.dca) {
                case DuplicateCheckAction::Cut:
                    arbiter_.stop_slot(idx);
                    break;
                case DuplicateCheckAction::Off:
                    // Как KeyOff у IT: огибающие в релиз, затухание - release_note (у
                    // инструмента без огибающей громкости при нулевом fadeout нота
                    // звучит дальше).
                    release_note(channels_[idx], it_rules);
                    break;
                case DuplicateCheckAction::Fade:
                    fade_note(channels_[idx], it_rules);
                    break;
            }
        };

        if (channels_[channel].voice_active && matches(channels_[channel])) apply_dca(channel);
        // Все хвосты канала: у трекеров их может быть несколько.
        for (uint8_t i = 0; i < kNnaPool; ++i) {
            if (!arbiter_.is_tail_of(i, channel)) continue;
            const uint8_t idx = static_cast<uint8_t>(channel_count_ + i);
            if (channels_[idx].voice_active && matches(channels_[idx])) apply_dca(idx);
        }
    }

    // Увод в фон: живой голос канала, переживший DCT/DCA, уходит в фон, если у
    // его старого инструмента nna != Cut. channels_[channel] и голос канала
    // сейчас перезапишет новая нота, поэтому фон получает свою копию здесь.
    ChannelState& live = channels_[channel];
    if (!live.voice_active) return; // голоса не было, либо DCT/DCA его только что оборвал
    // Незацикленный сэмпл доиграл: голос не играет, а ChannelState::
    // voice_active у живого канала с концом сэмпла не гаснет. Уводить нечего,
    // а увод погасил бы звучащий хвост этого канала или украл слот пула. У
    // OpenMPT то же: канал без играющего сэмпла в фон не уходит.
    if (!link_.playing(channel)) return;
    // Выключенный канал голоса не запускает: уводить нечего, а пустой хвост
    // занял бы слот пула, нужный слышимым каналам.
    if (soundsinth::model::channel_is_muted(song_, channel)) return;
    if (live.last_instrument == 0 || live.last_instrument > song_.instrument_count) {
        return; // защитно: при voice_active == true не бывает
    }
    const NewNoteAction nna = song_.instruments[live.last_instrument - 1].nna;
    if (nna == NewNoteAction::Cut) return; // Note-Trigger ниже просто перезапишет канал
    // Громкость нуль: в фоне она уже не меняется, голос рендерился бы впустую
    // до конца сэмпла, а при полном пуле ещё и отобрал бы слот у слышимого.
    // OpenMPT такой фоновый канал тоже снимает. У .mid громкость фоновой ноты
    // ведут контроллеры.
    const bool silent = live.volume == 0 || live.channel_volume == 0 || live.instrument_global_volume == 0 || live.sample_global_volume == 0;
    if (silent && !wave_tail_ && link_.loudness(channel) == 0) return;

    const uint8_t bg = arbiter_.to_background(channel);
    filter_memo_[bg] = filter_memo_[channel];
    // Временные модуляторы - в нейтраль: фоновые слоты Vibrato/Tremolo/Tremor/
    // Panbrello больше не получают, и активный в момент увода tremor_muted
    // заглушил бы голос навсегда.
    channels_[bg].tremor_muted    = false;
    channels_[bg].glissando_porta = false; // фоновый голос звучит без ступеней glissando, как в OpenMPT
    channels_[bg].volume_offset   = 0;
    channels_[bg].pan_offset      = 0;
    channels_[bg].pitch_offset    = 0;

    // Off - как KeyOff у IT (release_note), Fade - затухание (fade_note).
    // Continue - голос продолжает как играл.
    if (nna == NewNoteAction::Off) release_note(channels_[bg], it_rules);
    if (nna == NewNoteAction::Fade) fade_note(channels_[bg], it_rules);
}

// last_tick_samples == 0 - вырожденный темп или пустая песня; продвинуться
// надо хотя бы на отсчёт, иначе следующий кадр снова упрётся в advance_tick().
SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::restart_tick_countdown() {
    samples_until_next_tick_ = ps_.last_tick_samples > 0 ? ps_.last_tick_samples : 1;
}

SOUNDSINTH_ALWAYS_INLINE uint32_t TrackerEngine::take_batch(uint32_t left) {
    const uint32_t batch      = samples_until_next_tick_ < left ? samples_until_next_tick_ : left;
    samples_until_next_tick_ -= batch;
    link_.flush();
    return batch;
}

SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::apply_fx_params(bool want_reverb, bool want_chorus) {
    using soundsinth::model::FxParam;
    const uint8_t* p           = fx_params_;
    uint8_t* a                 = fx_applied_;
    constexpr uint32_t kLevel  = static_cast<uint32_t>(FxParam::ReverbLevel);
    constexpr uint32_t kTime   = static_cast<uint32_t>(FxParam::ReverbTime);
    constexpr uint32_t kChorus = static_cast<uint32_t>(FxParam::ChorusLevel);
    if (want_reverb && (p[kLevel] != a[kLevel] || p[kTime] != a[kTime])) {
        reverb_->wet_q15      = reverb_wet_for_level(p[kLevel]);
        reverb_->feedback_q15 = reverb_feedback_for_time(p[kTime]);
        a[kLevel]             = p[kLevel];
        a[kTime]              = p[kTime];
    }
    if (want_chorus && p[kChorus] != a[kChorus]) {
        chorus_->wet_q15 = chorus_wet_for_level(p[kChorus]);
        a[kChorus]       = p[kChorus];
    }
}

SOUNDSINTH_ALWAYS_INLINE void TrackerEngine::measure_render_load(uint32_t render_t0_us, uint32_t n_frames) {
    // Без часов (ПК) загрузку задаёт тест через set_overload_hint_pct, пересчёт
    // её бы затёр.
    if constexpr (platform::kHasClock) {
        if (n_frames > 0) update_render_load(load_ewma_q8_, render_t0_us, n_frames);
    } else if (model_load_enabled_) {
        // Цена звучащих голосов на отсчёт против длительности отсчёта (1e9/44100 нс).
        // По самим голосам, а не по модели тика: за батч голоса могли кончиться.
        const uint64_t cost_ns = mixer_.list_cost_ns();
        smooth_load(load_ewma_q8_, static_cast<uint32_t>((cost_ns * kQ8One * kSampleRateHz) / 1000000000u));
    }
}

// Solo: голоса чужих каналов сводятся в discard, а он не длиннее
// solo_discard_frames_ - буфер режется на такие блоки.
SOUNDSINTH_HOT_PATH_ATTR("te_render_add")
void TrackerEngine::render_add(void* self_ptr, int32_t* mix_l, int32_t* mix_r, uint32_t n_frames) {
    auto* self = static_cast<TrackerEngine*>(self_ptr);
    if (self->solo_channel_ < 0 || n_frames <= self->solo_discard_frames_) {
        self->render_block(mix_l, mix_r, n_frames);
        return;
    }
    for (uint32_t off = 0; off < n_frames;) {
        const uint32_t left = n_frames - off;
        const uint32_t n    = left < self->solo_discard_frames_ ? left : self->solo_discard_frames_;
        self->render_block(mix_l + off, mix_r + off, n);
        off += n;
    }
}

SOUNDSINTH_HOT_PATH_ATTR("te_render_block")
void TrackerEngine::render_block(int32_t* mix_l, int32_t* mix_r, uint32_t n_frames) {
    frames_rendered_ += n_frames;

    // Шина реверберации обнуляется на блок. Только когда она вообще
    // нужна: у трекерных форматов ни memset, ни обработки не будет.
    // Признак - заведённые линии, а не запрос формата: места под них могло
    // не хватить, и трек тогда играет сухим.
    const bool want_reverb = reverb_bus_ != nullptr;
    const bool want_chorus = chorus_bus_ != nullptr;
    // Шина рассчитана на один блок; тесты зовут render_add напрямую с
    // произвольным n_frames, выходить за буфер нельзя.
    const uint32_t bus_frames = n_frames < SOUNDSINTH_AUDIO_BUFFER_FRAMES ? n_frames : SOUNDSINTH_AUDIO_BUFFER_FRAMES;
    if (want_reverb) std::memset(reverb_bus_, 0, bus_frames * sizeof(int32_t));
    if (want_chorus) std::memset(chorus_bus_, 0, bus_frames * sizeof(int32_t));
    if (delay_ != nullptr) std::memset(delay_bus_, 0, bus_frames * sizeof(int32_t));
    const uint32_t render_t0_us = platform::time_us();
    // Неполная группа прореживания ревербератора бывает только в последнем
    // блоке: иначе выход зависит от разбиения на блоки.
    static_assert(SOUNDSINTH_AUDIO_BUFFER_FRAMES % kReverbRateDiv == 0, "the block is a multiple of kReverbRateDiv");
    uint32_t i = 0;
    while (i < n_frames) {
        if (samples_until_next_tick_ == 0) {
            // Тик делает рендер или отдельная задача; рендер ждёт её здесь.
            run_tick();
            restart_tick_countdown();
        }
        // Внутри батча граница тика не проверяется. Звуковая сторона
        // разбирает команды тика перед сведением батча.
        const uint32_t batch = take_batch(n_frames - i);

        const uint32_t voice_loop_t0_us = platform::time_us();
        mixer_.mix(mem_.psram, mix_l, mix_r, i, batch, bus_frames);
        if (mixer_.opl != nullptr) mixer_.opl->render_add(mix_l + i, mix_r + i, batch);
        // Раз на батч, а не на голос-отсчёт: иначе таймер искажал бы то, что
        // измеряет.
        voice_loop_total_us_ += platform::time_us() - voice_loop_t0_us;
        voice_sample_count_  += static_cast<uint64_t>(batch) * voice_count_;
        i                    += batch;
    }

    // Параметры эффектов из SysEx - до обработки блока; без SysEx они
    // остаются умолчаниями, и расчёт не идёт.
    apply_fx_params(want_reverb, want_chorus);

    // Эхо - первым: часть его идёт в ревербератор. Параметры живого входа
    // меняются по ходу.
    if (delay_ != nullptr && song_.delay_line != nullptr) {
        delay_->line = song_.delay_line;
        delay_->cfg  = song_.delay;
        delay_process(*delay_, delay_bus_, mix_l, mix_r, reverb_bus_, bus_frames);
    }
    // Реверберация - после всех голосов, одним проходом на блок: ревербератор
    // один на движок.
    if (want_reverb) {
        reverb_process(*reverb_, reverb_bus_, mix_l, mix_r, bus_frames);
    }
    if (want_chorus) {
        chorus_process(*chorus_, chorus_bus_, mix_l, mix_r, bus_frames);
    }

    render_total_us_ += platform::time_us() - render_t0_us;
    measure_render_load(render_t0_us, n_frames);
}

} // namespace soundsinth::engine
