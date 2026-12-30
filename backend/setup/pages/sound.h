// SPDX-License-Identifier: MIT
#pragma once

// Страница меню конфигуратора: SOUND - звуковые устройства машины, и его
// PLAYER - то, как плата играет треки сама.

#include "setup/pages/menu_item.h"

namespace setup::pages {

inline constexpr MenuItemDesc kSoundItems[] = {
    kBackItem,
    kBlankItem,
    {T::Field, "VOLUME", 0, "VOLUME", "THE BOARD AND THE PLAYER, PER CENT."},
    {T::Field, "AUTO_VOLUME", 0, "AUTO VOLUME", "LEVELS TRACKS TO ONE LOUDNESS, -12..+18 DB."},
    {T::Field, "GS", 0, "GENERAL SOUND", "GENERAL SOUND ON PORTS BBH/B3H."},
    {T::Field, "AY_EMULATION", 0, "AY MODE", "TS: TWO YM2149. TSFM: TWO YM2203 WITH FM."},
    {T::Field, "AY_STEREO", 0, "AY STEREO", "ACB AS PENTAGON."},
    {T::Field, "SAA1099", 0, "SAA1099", "MULTISOUND SAA1099 ON PORTS FFH/1FFH."},
    {T::Field, "COVOX", 0, "COVOX", "COVOX: PORT FBH, BOTH CHANNELS. SOUNDRIVE 1.05: 0FH/1FH LEFT, 4FH/5FH RIGHT."},
    kBlankItem,
    {T::Submenu, nullptr, kMenuPlayer, "PLAYER", "TRACKS THE BOARD PLAYS ITSELF: STOP ON RESET, MOD, YM2608 RHYTHM."},
    {T::Tool, nullptr, tool(ui::ToolId::AudioTest), "AUDIO TEST", "TEST SIGNALS ON THE AUDIO OUTPUT FOR AN OSCILLOSCOPE: SINE, SQUARE, SWEEP."},
};

inline constexpr MenuItemDesc kPlayerItems[] = {
    kBackItem,
    kBlankItem,
    {T::Field, "STOP_MUSIC_ON_RESET", 0, "STOP MUSIC ON RESET", "GS, MODULES AND MIDI STOP ON A MACHINE RESET."},
    {T::Field, "MOD_PANNING", 0, "MOD PANNING", "MOD STEREO WIDTH, PER CENT: 100 AS AMIGA, 0 MONO."},
    {T::Field, "MOD_INTERPOLATION", 0, "MOD INTERPOLATION", "ON: SMOOTH AS PC. OFF: STEPS AS AMIGA PAULA, BRIGHTER."},
    kBlankItem,
    {T::RomImage, nullptr, rom_area(platform::RomArea::Rhythm), "YM2608 RHYTHM", "8 KB YM2608 RHYTHM ROM. WITHOUT IT THE YM2608 DRUMS ARE SILENT."},
};

} // namespace setup::pages
