// SPDX-License-Identifier: MIT
#include "core/sequencer/sequencer.h"

#include "platform/compiler.h"
#include "platform/hot_path.h"

#include "core/codec/pattern_reader.h"
#include "core/engine_tick.h"

namespace soundsinth::engine {

using soundsinth::model::Effect;
using soundsinth::model::Pattern;
using soundsinth::model::PatternCell;
using soundsinth::model::Song;

namespace {

struct ResolveResult {
    bool found         = false;
    uint16_t order_pos = 0;
};

// Следующая воспроизводимая позиция order начиная с start_pos
// (включительно): пропускает kOrderSkip и битые индексы паттерна, на
// kOrderEnd и за концом order уходит на restart_position. Не больше
// order_count+1 попыток: у вырожденного файла без воспроизводимых
// позиций - "не найдено", а не зависание.
ResolveResult resolve_next_order_pos(const Song& song, uint16_t start_pos) {
    if (song.order_count == 0) return {};
    uint16_t pos = start_pos;
    for (uint32_t guard = 0; guard <= static_cast<uint32_t>(song.order_count); ++guard) {
        if (pos >= song.order_count) {
            pos = song.restart_position;
            continue;
        }
        const uint16_t pat = song.order[pos];
        if (pat == soundsinth::model::kOrderEnd) {
            pos = song.restart_position;
            continue;
        }
        if (pat == soundsinth::model::kOrderSkip || pat >= song.pattern_count) {
            ++pos;
            continue;
        }
        return {true, pos};
    }
    return {};
}

// Pattern Loop канала loop_ch с параметром param. Во флеше: строка с SBx/E6x
// бывает редко, а SRAM горячего пути на счету.
SOUNDSINTH_NOINLINE void pattern_loop(const Song& song, PlayState& ps, uint8_t loop_ch, uint8_t param) {
    uint8_t& counter = ps.loop_counter[loop_ch];
    if (param == 0) {
        ps.loop_start_row[loop_ch] = ps.row; // точка возврата, не прыгать
        return;
    }
    // kFlowLoopOneAtATime: первый заход при чужой идущей петле не считается.
    if (counter == 0 && (song.flow_mode & soundsinth::model::kFlowLoopOneAtATime) != 0) {
        for (uint8_t c : ps.loop_counter) {
            if (c != 0) return;
        }
    }
    // Первый заход заводит счётчик, следующие его уменьшают; на нуле
    // Pattern Loop исчерпан, дальше как обычно.
    counter = (counter == 0) ? param : static_cast<uint8_t>(counter - 1u);
    if (counter > 0) {
        ps.pending_pattern_loop   = true;
        ps.pattern_loop_channel   = loop_ch;
        ps.next_pattern_start_row = ps.loop_start_row[loop_ch];
        if ((song.flow_mode & soundsinth::model::kFlowLoopClearsLeftJump) != 0) ps.pending_position_jump = false;
        // FT2: Dxx левее E6x получает цель петли.
        if (ps.pending_pattern_break && (song.flow_mode & soundsinth::model::kFlowFt2JumpBeatsLoop) != 0) {
            ps.pattern_break_row = static_cast<uint8_t>(ps.loop_start_row[loop_ch]);
        }
    } else if ((song.flow_mode & soundsinth::model::kFlowLoopEndAdvancesRow) != 0) {
        ps.loop_start_row[loop_ch] = static_cast<uint16_t>(ps.row + 1u);
    }
}

// T0x/T1x: шаг слайда темпа строки, каналы суммируются. Во флеше - редкая команда.
SOUNDSINTH_NOINLINE void add_tempo_slide(PlayState& ps, uint8_t param) {
    const int8_t step = static_cast<int8_t>(param & 0x0fu);
    ps.tempo_slide    = static_cast<int8_t>(ps.tempo_slide + ((param & 0xf0u) == 0x10u ? step : -step));
}

// Читает строку ps.row текущего паттерна из PSRAM (PatternReader),
// отдаёт её через on_new_row и разбирает в ней только эффекты хода
// воспроизведения, остальные пропускает. Выставляет pending_* (применяет
// advance_row_or_pattern), speed, frame_delay, pattern_delay_rows_left
// (читает sequencer_tick) и tempo (compute_tick_samples этого же тика, у MOD
// - со второго). Вызывается на каждой смене строки из sequencer_tick, на
// горячем пути тика: в SRAM, не делит QMI с кодом из флеша.
void SOUNDSINTH_HOT_PATH(read_row_and_scan)(const Song& song, memory::PsramStore& psram, PlayState& ps, RowCallback on_new_row, void* user) {
    const Pattern& pat = song.patterns[ps.pattern_idx];
    // Без умолчаний: ячейки целиком пишет read_song_row, а заполнение 64
    // ячеек стоило бы около 830 команд на каждой строке.
    union Row {
        Row() {}
        PatternCell c[soundsinth::model::kMaxPatternChannels];
    } row;
    PatternCell* const cells = row.c;

    codec::read_song_row(song, psram, ps.pattern_idx, ps.row, pat.channel_count, cells);

    if (on_new_row) on_new_row(user, cells, pat.channel_count);

    // Сбрасывается только здесь, при переходе на новую строку; повторы
    // Pattern Delay read_row_and_scan не вызывают.
    ps.frame_delay = 0;
    ps.tempo_slide = 0;

    const bool global_loop_target = (song.flow_mode & soundsinth::model::kFlowLoopGlobalTarget) != 0;

    for (uint8_t ch = 0; ch < pat.channel_count; ++ch) {
        const auto& effect = cells[ch].effect;
        switch (effect.type) {
            case Effect::PositionJump:
                ps.pending_position_jump  = true;
                ps.position_jump_target   = effect.param;
                ps.next_pattern_start_row = 0;
                break;
            case Effect::PatternBreak:
                ps.pending_pattern_break  = true;
                ps.pattern_break_row      = effect.param; // BCD S3M уже развёрнут загрузчиком
                ps.next_pattern_start_row = 0;
                break;
            case Effect::PatternLoop:
                pattern_loop(song, ps, global_loop_target ? 0 : ch, effect.param);
                break;
            case Effect::SetSpeed:
                if (effect.param > 0) ps.speed = effect.param;
                break;
            case Effect::SetTempo:
                // Длительность тика пересчитывает sequencer_tick: с тика 0
                // этой строки, у MOD - со второго (kQuirkModTempoOnSecondTick).
                // Меньше kMinTempo - слайд темпа: T1x вверх, T0x вниз (S3M, IT).
                if (effect.param >= soundsinth::model::kMinTempo) {
                    ps.tempo = effect.param;
                } else {
                    add_tempo_slide(ps, effect.param);
                }
                break;
            case Effect::PatternDelay:
                if (effect.param > 0) ps.pattern_delay_rows_left = effect.param;
                break;
            case Effect::FinePatternDelay:
                // S6x/X6x разных каналов одной строки суммируются.
                ps.frame_delay += effect.param;
                break;
            default:
                break; // остальные эффекты здесь не разбираются
        }
    }
}

// Переходы строки применены или отброшены.
void clear_pending_flow(PlayState& ps) {
    ps.pending_position_jump = false;
    ps.pending_pattern_break = false;
    ps.pending_pattern_loop  = false;
}

// Переход строки с переходами хода: петля, Bxx/Dxx или конец паттерна. Во
// флеше: случается раз на паттерн или на петлю. false - воспроизводимой
// позиции нет, song_ended.
SOUNDSINTH_NOINLINE bool advance_flow(const Song& song, PlayState& ps) {
    uint16_t next_pattern_idx = ps.pattern_idx;
    uint16_t next_row;

    // kFlowLoopDelaysSameRowBreak: Position Jump на строке сработавшего
    // Pattern Loop побеждает его (петля в этот раз не срабатывает). Pattern
    // Break без Position Jump на исход не влияет. kFlowFt2JumpBeatsLoop: у
    // FT2 побеждают и Bxx, и Dxx.
    const bool jump_overrides_loop =
        ((song.flow_mode & soundsinth::model::kFlowLoopDelaysSameRowBreak) != 0 && ps.pending_position_jump) ||
        ((song.flow_mode & soundsinth::model::kFlowFt2JumpBeatsLoop) != 0 && (ps.pending_position_jump || ps.pending_pattern_break));
    // Цель петли за концом паттерна (начало осталось от прошлого паттерна) -
    // следующая позиция со строки 0, как у OpenMPT.
    const uint16_t row_count = song.patterns[ps.pattern_idx].row_count;
    const bool loop_wanted   = ps.pending_pattern_loop && !jump_overrides_loop;
    const bool loop_past_end = loop_wanted && ps.loop_start_row[ps.pattern_loop_channel] >= row_count;
    const bool loop          = loop_wanted && !loop_past_end;
    if (loop) {
        next_row = ps.loop_start_row[ps.pattern_loop_channel];
    } else {
        const bool natural_pattern_end = static_cast<uint32_t>(ps.row) + 1 >= row_count || loop_past_end;
        // Position Jump уходит в конце своей строки и без Pattern Break.
        if (ps.pending_pattern_break || ps.pending_position_jump || natural_pattern_end) {
            const uint16_t target_start  = ps.pending_position_jump ? ps.position_jump_target : static_cast<uint16_t>(ps.order_pos + 1);
            const ResolveResult resolved = resolve_next_order_pos(song, target_start);
            if (!resolved.found) {
                ps.song_ended = true;
                clear_pending_flow(ps);
                return false;
            }
            ps.order_pos     = resolved.order_pos;
            next_pattern_idx = song.order[ps.order_pos];
            if ((song.flow_mode & soundsinth::model::kFlowLoopResetOnPattern) != 0) ps.loop_start_row[0] = 0;
            // Строка за концом целевого паттерна - 0, как у OpenMPT.
            next_row = (ps.pending_pattern_break && ps.pattern_break_row < song.patterns[next_pattern_idx].row_count) ? ps.pattern_break_row : 0;
            if (natural_pattern_end && !loop_past_end && !ps.pending_pattern_break && !ps.pending_position_jump &&
                (song.flow_mode & soundsinth::model::kFlowFt2E60Restart) != 0) {
                // За концом короче паттерна - с начала, как у OpenMPT.
                next_row                  = ps.next_pattern_start_row < song.patterns[next_pattern_idx].row_count ? ps.next_pattern_start_row : 0;
                ps.next_pattern_start_row = 0;
            }
        } else {
            next_row = static_cast<uint16_t>(ps.row + 1);
        }
    }

    ps.pattern_idx = next_pattern_idx;
    ps.row         = next_row;
    clear_pending_flow(ps);
    return true;
}

// Слайд темпа T0x/T1x на тике строки после первого, как у OpenMPT: в
// пределах 32..255, у S3M - 33..255 (нижний темп Scream Tracker 0x21). Во
// флеше: на горячем пути только проверка tempo_slide.
SOUNDSINTH_NOINLINE void apply_tempo_slide(const Song& song, PlayState& ps) {
    const bool s3m      = soundsinth::model::is_s3m_or_it_rules(song.quirks) && !soundsinth::model::is_it_rules(song.quirks);
    const int32_t floor = s3m ? soundsinth::model::kMinTempo + 1 : soundsinth::model::kMinTempo;
    const int32_t t     = static_cast<int32_t>(ps.tempo) + ps.tempo_slide;
    ps.tempo            = static_cast<uint16_t>(t < floor ? floor : (t > 255 ? 255 : t));
}

// Тики строки истекли, Pattern Delay больше не держит: следующая строка или
// паттерн. Обычная следующая строка - здесь, остальное - advance_flow.
bool SOUNDSINTH_HOT_PATH(advance_row_or_pattern)(const Song& song, PlayState& ps) {
    if (ps.pending_pattern_loop || ps.pending_pattern_break || ps.pending_position_jump ||
        static_cast<uint32_t>(ps.row) + 1 >= song.patterns[ps.pattern_idx].row_count) {
        return advance_flow(song, ps);
    }
    ps.row = static_cast<uint16_t>(ps.row + 1);
    return true;
}

// Длительность тика в отсчётах. Зовётся ровно раз на тик, включая тик 0
// строки 0: на тике с новой строкой - после её чтения (Txx с тика 0), у MOD -
// до (со второго тика).
void SOUNDSINTH_HOT_PATH(compute_tick_samples)(PlayState& ps) {
    // Тик - 2.5 / tempo секунды (правило ProTracker): rate * 5 / (tempo * 2),
    // дробь отбрасывается, как у OpenMPT (Sndfile.cpp GetTickDuration, Classic):
    // при нецелом тике иначе трек уходит от эталона на 0.03-0.1% длины.
    ps.last_tick_samples = engine_tick_samples(ps.tempo);
}

// Тик 0 строки и, если new_row, чтение новой строки. Длительность тика: у
// S3M, XM, IT - темпом этой строки (Txx с тика 0), у MOD - прежним
// (kQuirkModTempoOnSecondTick, Txx со второго тика).
SOUNDSINTH_ALWAYS_INLINE void read_row_timed(const Song& song, memory::PsramStore& psram, PlayState& ps, RowCallback on_new_row, void* user, bool new_row) {
    const bool tempo_on_second_tick = (song.quirks & soundsinth::model::kQuirkModTempoOnSecondTick) != 0;
    if (tempo_on_second_tick) compute_tick_samples(ps);
    if (new_row) read_row_and_scan(song, psram, ps, on_new_row, user);
    if (!tempo_on_second_tick) compute_tick_samples(ps);
}

} // namespace

void sequencer_live_tick(PlayState& ps) {
    ps.tick_in_row = 0; // тик и есть строка
    ++ps.row;
    compute_tick_samples(ps);
}

bool sequencer_init(const Song& song, memory::PsramStore& psram, PlayState& ps, RowCallback on_new_row, void* user, uint16_t start_order) {
    ps       = PlayState{};
    ps.speed = (song.default_speed == 0 || song.default_speed > UINT8_MAX) ? soundsinth::model::kDefaultSpeed : static_cast<uint8_t>(song.default_speed);
    ps.tempo = song.default_tempo != 0 ? song.default_tempo : soundsinth::model::kDefaultTempo; // предел - забота загрузчика
    ps.global_volume = song.default_global_volume;

    ResolveResult resolved = resolve_next_order_pos(song, start_order);
    if (!resolved.found && start_order != 0) resolved = resolve_next_order_pos(song, 0);
    if (!resolved.found) {
        ps.song_ended = true;
        return false;
    }
    ps.order_pos   = resolved.order_pos;
    ps.pattern_idx = song.order[ps.order_pos];
    ps.row         = 0;
    // Тик 0 строки 0 - такой же тик, как прочие: его длительность считается
    // здесь, чтобы движок его отыграл, а не проскочил (иначе строка 0 на тик
    // короче и трек идёт на тик впереди трекеров).
    read_row_timed(song, psram, ps, on_new_row, user, true);
    return true;
}

// Каждый тик воспроизведения (13-102 в секунду): в SRAM, не делит QMI с
// кодом из флеша.
bool SOUNDSINTH_HOT_PATH(sequencer_tick)(const Song& song, memory::PsramStore& psram, PlayState& ps, RowCallback on_new_row, void* user) {
    if (ps.song_ended) return false;

    ++ps.tick_in_row;
    // speed + frame_delay (FinePatternDelay S6x/X6x), а не только speed
    if (ps.tick_in_row < static_cast<uint32_t>(ps.speed) + ps.frame_delay) {
        if (ps.tempo_slide != 0) apply_tempo_slide(song, ps);
        compute_tick_samples(ps);
        return true;
    }
    ps.tick_in_row = 0;

    if (ps.pattern_delay_rows_left > 0) {
        --ps.pattern_delay_rows_left;
        if (ps.tempo_slide != 0) apply_tempo_slide(song, ps);
        compute_tick_samples(ps);
        return true; // повтор текущей строки без повторного чтения
    }

    // advance_row_or_pattern темп не трогает: длительность тика MOD можно
    // считать и после перехода.
    const bool advanced = advance_row_or_pattern(song, ps);
    read_row_timed(song, psram, ps, on_new_row, user, advanced);
    return advanced;
}

} // namespace soundsinth::engine
