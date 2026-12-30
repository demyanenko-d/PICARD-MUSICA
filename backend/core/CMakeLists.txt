# Ядро синтезатора: общая основа и модули. Каждый модуль - своя
# статическая библиотека; soundsinth_core - сборная, подключает включённые
# модули и выставляет SOUNDSINTH_WITH_*=0/1 для выбора форматов в плеере.
#
#   soundsinth_core_common  audio, memory, codec, model, io
#   soundsinth_voice        голоса, микшер голосов, фильтр, хорус, реверб
#   soundsinth_sequencer    секвенсер, эффекты, каналы, tracker_engine
#   soundsinth_tracker      MOD, S3M, XM, IT
#   soundsinth_midi         .mid, конвертер, банк SoundFont, живой MIDI
#   soundsinth_chips        ядра PSG и PCM-чипов, таблицы FM
#   soundsinth_vgm          плеер VGM и обвязка чипов
#   soundsinth_chiptune     форматы чиптюна, распаковщики, Z80, 6502, 68000
#   soundsinth_mp3          MP3 (декодер minimp3)

option(SOUNDSINTH_WITH_TRACKER "MOD, S3M, XM, IT" ON)
option(SOUNDSINTH_WITH_MIDI "MIDI files, SoundFont bank, live MIDI" ON)
option(SOUNDSINTH_WITH_VGM "VGM logs" ON)
option(SOUNDSINTH_WITH_CHIPTUNE "chip tracker formats (play through VGM)" ON)
option(SOUNDSINTH_WITH_MP3 "MP3 files" ON)
if(SOUNDSINTH_WITH_CHIPTUNE AND NOT SOUNDSINTH_WITH_VGM)
    message(FATAL_ERROR "SOUNDSINTH_WITH_CHIPTUNE needs SOUNDSINTH_WITH_VGM: chip modules play as VGM logs")
endif()

# Общие свойства модуля ядра.
set(SOUNDSINTH_CORE_TARGETS "")
function(soundsinth_core_module name)
    add_library(${name} STATIC ${ARGN})
    target_compile_features(${name} PUBLIC cxx_std_17)
    soundsinth_no_exceptions(${name})
    set(SOUNDSINTH_CORE_TARGETS ${SOUNDSINTH_CORE_TARGETS} ${name} PARENT_SCOPE)
endfunction()

soundsinth_core_module(soundsinth_core_common
    audio/mixbus.cpp
    audio/meter.cpp
    memory/psram_alloc.cpp
    memory/psram_store.cpp
    memory/sample_cache_catalog.cpp
    memory/arena.cpp
    memory/track_memory.cpp
    codec/dpcm8.cpp
    codec/block_locate.cpp
    codec/sample_pack.cpp
    codec/pattern_packer.cpp
    codec/pattern_reader.cpp
    model/amiga_period.cpp
    model/envelope.cpp
    codec/loop_unroll.cpp
)
# Корень включений - родительский каталог: .h и .cpp лежат рядом, пути
# вида "core/voice/voice.h" разрешаются от backend/. Заголовки все
# публичные, оба потребителя (прошивка и ПК-плеер) собираются из этого
# дерева, отдельный include/ не нужен.
target_include_directories(soundsinth_core_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
# FatFs ядру не нужен: носитель и банк с карты подключает прошивка.
target_link_libraries(soundsinth_core_common PUBLIC platform soundsinth_util)
# Основа - в цикле с реализацией платформы (platform_rp2350), и модули ядра
# ссылаются на неё после себя: компоновщик берёт архивы по разу слева
# направо, поэтому основа повторяется в строке компоновки.
set_property(TARGET soundsinth_core_common APPEND PROPERTY LINK_INTERFACE_MULTIPLICITY 3)

soundsinth_core_module(soundsinth_voice
    voice/resonant_filter.cpp
    voice/reverb.cpp
    voice/chorus.cpp
    voice/delay.cpp
    voice/voice.cpp
    voice/voice_mixer.cpp
    voice/voice_link.cpp
    voice/opl_voices.cpp
)
# Чип OPL3 - инструментам AdLib модулей S3M.
target_link_libraries(soundsinth_voice PUBLIC soundsinth_chips)

soundsinth_core_module(soundsinth_sequencer
    sequencer/sequencer.cpp
    sequencer/effect_dispatch.cpp
    sequencer/tracker_engine.cpp
    sequencer/voice_arbiter.cpp
    sequencer/song_duration.cpp
)
target_link_libraries(soundsinth_sequencer PUBLIC soundsinth_voice)
# Цикл по каналам в apply_continuous_effects GCC раздваивает по признакам
# песни (модель частоты, таблица LFO IT), и копии лежат в SRAM. Без
# раздвоения код тика в SRAM меньше, цена - проверка признаков на канал.
set_source_files_properties(sequencer/effect_dispatch.cpp PROPERTIES COMPILE_OPTIONS
    "$<$<CXX_COMPILER_ID:GNU>:-fno-unswitch-loops>")

soundsinth_core_module(soundsinth_tracker
    tracker/effect_decode.cpp
    tracker/pack_file_pcm.cpp
    tracker/sample_stream.cpp
    tracker/mod.cpp
    tracker/s3m.cpp
    tracker/xm.cpp
    tracker/it_decompress.cpp
    tracker/it.cpp
)
target_link_libraries(soundsinth_tracker PUBLIC soundsinth_core_common)

soundsinth_core_module(soundsinth_midi
    midi/bank_reader.cpp
    midi/preset_pick.cpp
    midi/midi.cpp
    midi/midi_convert.cpp
    midi/midi_live.cpp
    midi/midi_sysex.cpp
    midi/midi_fx.cpp
    midi/ay_midi.cpp
)
target_link_libraries(soundsinth_midi PUBLIC soundsinth_core_common)

soundsinth_core_module(soundsinth_chips
    chips/blep.cpp
    chips/ay_chip.cpp
    chips/ay_chip_st.cpp
    chips/sn_chip.cpp
    chips/saa_chip.cpp
    chips/scc_chip.cpp
    chips/nes_apu.cpp
    chips/nes_cart.cpp
    chips/sid_chip.cpp
    chips/sid_out.cpp
    chips/sid_voice.cpp
    chips/huc6280.cpp
    chips/gb_apu.cpp
    chips/oki_adpcm.cpp
    chips/okim6295.cpp
    chips/okim6258.cpp
    chips/k054539.cpp
    chips/c140.cpp
    chips/x1_010.cpp
    chips/ga20.cpp
    chips/k053260.cpp
    chips/vsu.cpp
    chips/ws_audio.cpp
    chips/rf5c.cpp
    chips/segapcm.cpp
    chips/c352.cpp
    chips/multipcm.cpp
    chips/ymz280b.cpp
    chips/pokey.cpp
    chips/pokey_hw.cpp
    chips/fm_tables.cpp
    chips/opl3_chip.cpp
)
# FM-ядра: таблицы FM и обвязка VGM.
target_link_libraries(soundsinth_chips PUBLIC soundsinth_core_common ymfm)

soundsinth_core_module(soundsinth_vgm
    vgm/vgm.cpp
    vgm/vgm_header.cpp
    vgm/vgm_unit.cpp
    vgm/vgm_psg.cpp
    vgm/vgm_wave.cpp
    vgm/vgm_pcm.cpp
    vgm/vgm_opn.cpp
    vgm/vgm_fm.cpp
    vgm/vgm_track.cpp
)
target_link_libraries(soundsinth_vgm PUBLIC soundsinth_chips)

soundsinth_core_module(soundsinth_chiptune
    chiptune/ay_tables.cpp
    chiptune/pt2.cpp
    chiptune/pt3.cpp
    chiptune/stc.cpp
    chiptune/asc.cpp
    chiptune/stp.cpp
    chiptune/psm.cpp
    chiptune/gtr.cpp
    chiptune/pt1.cpp
    chiptune/sqt.cpp
    chiptune/psc.cpp
    chiptune/ftc.cpp
    chiptune/etracker.cpp
    chiptune/ice.cpp
    chiptune/mtc.cpp
    chiptune/ym_fx.cpp
    chiptune/tfe.cpp
    chiptune/dump.cpp
    chiptune/lh5.cpp
    cpu/z80.cpp
    chiptune/ayemul.cpp
    chiptune/kss.cpp
    cpu/m6502.cpp
    chiptune/sap.cpp
    chiptune/nsf.cpp
    chiptune/sid.cpp
    chiptune/opl_track.cpp
    chiptune/rad.cpp
    chiptune/opl_grid.cpp
    chiptune/opl_grid_files.cpp
    chiptune/cff_unpack.cpp
    chiptune/a2m.cpp
    chiptune/a2m_file.cpp
    chiptune/a2m_unpack.cpp
    chiptune/s98.cpp
    cpu/m68k.cpp
    chiptune/sndh.cpp
    chiptune/tfm.cpp
    chiptune/unpack.cpp
    chiptune/chiptune_track.cpp
    chiptune/chiptune_emu.cpp
)
target_link_libraries(soundsinth_chiptune PUBLIC soundsinth_vgm)
# Плееры трекеров и записей регистров работают только при загрузке (модуль
# переводится в журнал VGM, играет плеер VGM) - по размеру, не по скорости.
# Z80, .ay, KSS, 6502, 68000 и машина ST - с уровнем сборки по умолчанию:
# исполняются по ходу игры (у машины ST - таймеры MFP и записи YM до 30 тысяч
# в секунду). SAP - разбор заголовка и запись POKEY - по размеру.
set_source_files_properties(
    chiptune/asc.cpp
    chiptune/ay_tables.cpp
    chiptune/etracker.cpp
    chiptune/ice.cpp
    chiptune/mtc.cpp
    chiptune/ym_fx.cpp
    chiptune/ftc.cpp
    chiptune/gtr.cpp
    chiptune/psc.cpp
    chiptune/psm.cpp
    chiptune/pt1.cpp
    chiptune/pt2.cpp
    chiptune/pt3.cpp
    chiptune/sqt.cpp
    chiptune/stc.cpp
    chiptune/stp.cpp
    chiptune/tfe.cpp
    chiptune/tfm.cpp
    chiptune/unpack.cpp
    chiptune/dump.cpp
    chiptune/lh5.cpp
    chiptune/sap.cpp
    chiptune/nsf.cpp
    chiptune/opl_track.cpp
    chiptune/rad.cpp
    chiptune/opl_grid.cpp
    chiptune/opl_grid_files.cpp
    chiptune/cff_unpack.cpp
    chiptune/a2m.cpp
    chiptune/a2m_file.cpp
    chiptune/a2m_unpack.cpp
    chiptune/s98.cpp
    PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

# Разбор трекерных файлов - раз на трек: по размеру. Упаковка сэмплов
# (pack_file_pcm, it_decompress, sample_pack) - на скорость: идёт вместе со звуком.
set_source_files_properties(tracker/it.cpp tracker/xm.cpp tracker/mod.cpp tracker/s3m.cpp
                            PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

# Заголовок VGM, заведение чипов и загрузка - раз на трек: по размеру, не по
# скорости.
set_source_files_properties(vgm/vgm_header.cpp vgm/vgm_track.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

soundsinth_core_module(soundsinth_mp3
    mp3/mp3.cpp
    mp3/mp3_track.cpp
)
# Заголовок декодера нужен и в core/mp3/mp3.h.
target_link_libraries(soundsinth_mp3 PUBLIC soundsinth_core_common minimp3)

# Сборная: включённые модули и признаки для плеера. Голоса, секвенсер и
# чипы - всегда: движок играет и трекеры, и MIDI, и модуль GS, чипы нужны
# живым устройствам шины.
add_library(soundsinth_core INTERFACE)
target_link_libraries(soundsinth_core INTERFACE soundsinth_core_common soundsinth_sequencer soundsinth_chips)
foreach(opt TRACKER MIDI VGM CHIPTUNE MP3)
    string(TOLOWER ${opt} mod)
    if(SOUNDSINTH_WITH_${opt})
        target_link_libraries(soundsinth_core INTERFACE soundsinth_${mod})
        target_compile_definitions(soundsinth_core INTERFACE SOUNDSINTH_WITH_${opt}=1)
    else()
        target_compile_definitions(soundsinth_core INTERFACE SOUNDSINTH_WITH_${opt}=0)
    endif()
endforeach()
set(SOUNDSINTH_CORE_TARGETS ${SOUNDSINTH_CORE_TARGETS} PARENT_SCOPE)
