// SPDX-License-Identifier: MIT
#include "machine/live/machine_sound.h"

#include "platform/boot_mode.h"

#include "core/audio/mixbus.h"
#include "core/chips/ay_chip.h"

#include "player/player.h"

#include "machine/build_config.h"
#include "machine/config/config_service.h"
#include "machine/events.h"
#include "machine/gs/fx_player.h"
#include "machine/gs/gs_bridge.h"
#include "machine/live/ay_live.h"
#include "machine/live/dac_live.h"
#include "machine/live/live_clock.h"
#include "machine/live/live_tap.h"
#include "machine/live/saa_live.h"

namespace machine::live {

// Холостая пауза цикла цепочки короче ёмкости отвода AY: поток начинается
// под играющим треком, и пауза длиннее теряет его начало.
static_assert(player::audio::kAudioPollIdleMs < kTapSpanMs, "the idle pause is longer than the AY tap ring: the first writes of the stream will be lost");

namespace {

// Один раз на всю работу, мимо паузы, конца и уровня трека. Эффекты GS - в
// рендере, в одной шкале времени с модулем, чей канал они глушат; живые
// чипы - на последней ступени вывода, с короткой задержкой.
void attach(soundsinth::audio::MixBus& mix) {
    mix.add_machine_source(gs::fx_player().as_sound_source());
    mix.add_live_source(ay_live_source());
    mix.add_live_source(saa_live_source());
    mix.add_live_source(dac_live_source());
}

uint32_t heard() {
    return ay_live_heard() + saa_live_heard();
}

bool active() {
    return ay_live_enabled() || saa_live_enabled() || dac_live_enabled() || gs::fx_player().wants_render();
}

// Громкость модуля GS (#2A/#35) - усилением трека. Эффекты GS звучат своими
// голосами поверх музыки модуля, каналов у неё не отнимают.
uint16_t track_gain() {
    return gs::bridge_track_gain();
}

const player::audio::SoundProvider kBus = {&attach, &live_chips_configure, &live_clock_set_out_rate, &heard, &active, &track_gain};

} // namespace

const player::audio::SoundProvider& bus_machine_sound() {
    return kBus;
}

void live_chips_configure(bool on) {
    // В Setup Utility машина в ПЗУ платы: звука машины нет, начало арены -
    // утилитам.
    on            = on && !platform::config_rom_active();
    const auto& s = machine::config::settings();
    ay_live_configure(on ? s.ay_emulation : 0, soundsinth::chips::kAyClockHz, s.ay_stereo, player::track_memory().resident);
    saa_live_configure(on && s.saa1099 != 0, player::track_memory().resident);
    dac_live_configure(on && (s.dac & static_cast<uint8_t>(machine::config::Dac::Covox)) != 0,
                       on && (s.dac & static_cast<uint8_t>(machine::config::Dac::Soundrive)) != 0, on ? SOUNDSINTH_BEEPER : 0u,
                       player::track_memory().resident);
}

void sound_after_program_change(MusicStop why) {
    ay_live_machine_reset();
    saa_live_machine_reset();
    if (machine::config::settings().stop_music_on_reset != 0) {
        machine::music_stop_request(why);
    } else {
        machine::gs::bridge_machine_reset_light();
    }
}

void sound_reset() {
    ay_live_machine_reset();
    saa_live_machine_reset();
    machine::music_stop_request(MusicStop::MachineReset);
}

} // namespace machine::live
