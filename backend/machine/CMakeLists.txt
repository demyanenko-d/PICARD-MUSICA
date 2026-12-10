# Машина на шине поверх плеера: сеанс с хостом по протоколу платы, General
# Sound, живые AY/SAA/Covox и их звук, отвод записей и живой MIDI с порта
# AY, навигатор образов BDI, применение настроек к устройствам.
# Устройство без шины берёт плеер без этой библиотеки.
add_library(soundsinth_machine STATIC
    config/config_apply.cpp
    events.cpp
    gs/gs_bridge.cpp
    gs/gs_module.cpp
    gs/gs_bridge_log.cpp
    gs/fx_player.cpp
    gs/midi_sched.cpp
    gs/rx_layout.cpp
    nav/nav.cpp
    nav/nav_board.cpp
    nav/nav_run.cpp
    protocol/host_protocol.cpp
    protocol/bus_byte_source.cpp
    protocol/track_meta.cpp
    live/live_tap.cpp
    live/ay_live.cpp
    live/live_clock.cpp
    live/machine_sound.cpp
    live/saa_live.cpp
    live/dac_live.cpp
    session/session.cpp
    session/session_load.cpp
    session/session_log.cpp
    session/session_watch.cpp
    session/stream_load.cpp
)
if(SOUNDSINTH_WITH_MIDI)
    target_sources(soundsinth_machine PRIVATE live/ay_midi_tap.cpp)
endif()

# Навигатор образов - со скоростью человека, вне горячего пути.
set_source_files_properties(nav/nav.cpp nav/nav_board.cpp nav/nav_run.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

target_include_directories(soundsinth_machine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(soundsinth_machine PUBLIC soundsinth_player soundsinth_devices)
# FatFs - ПЗУ ударных YM2608 с карты; FM-часть живого TurboSound FM - ymfm.
target_link_libraries(soundsinth_machine PRIVATE fatfs ymfm)
target_compile_features(soundsinth_machine PUBLIC cxx_std_17)

# Исключений и RTTI нет.
target_compile_options(soundsinth_machine PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/GR->
    $<$<AND:$<NOT:$<CXX_COMPILER_ID:MSVC>>,$<COMPILE_LANGUAGE:CXX>>:-fno-exceptions;-fno-unwind-tables;-fno-rtti>
)
