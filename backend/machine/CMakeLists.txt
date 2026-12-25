# Машина на шине поверх плеера: сеанс с хостом по протоколу платы, General
# Sound, живые AY/SAA/Covox и их звук, отвод записей и живой MIDI с порта
# AY, навигатор образов BDI, настройки платы (файл, блок флеша, страница
# конфигуратора) и их применение к устройствам.
# Устройство без шины берёт плеер без этой библиотеки.
add_library(soundsinth_machine STATIC
    config/config.cpp
    config/config_store.cpp
    config/config_ini.cpp
    config/config_page.cpp
    config/config_service.cpp
    config/rom_areas.cpp
    config/config_apply.cpp
    host.cpp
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
    session/session_log.cpp
    session/session_watch.cpp
)
if(SOUNDSINTH_WITH_MIDI)
    target_sources(soundsinth_machine PRIVATE live/ay_midi_tap.cpp)
endif()

# Настройки платы (файл, блок флеша, страница конфигуратора) - при загрузке,
# записи и в конфигураторе: по размеру, не по скорости.
set_source_files_properties(config/config.cpp config/config_store.cpp config/config_ini.cpp config/config_page.cpp config/config_service.cpp
                            config/rom_areas.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

# Навигатор образов - со скоростью человека, вне горячего пути.
set_source_files_properties(nav/nav.cpp nav/nav_board.cpp nav/nav_run.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

# Кадр сведений о треке для экрана - раз на трек и по запросу хоста.
set_source_files_properties(protocol/track_meta.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

target_include_directories(soundsinth_machine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(soundsinth_machine PUBLIC soundsinth_player soundsinth_devices)
# FatFs - ПЗУ ударных YM2608 с карты; FM-часть живого TurboSound FM - ymfm.
target_link_libraries(soundsinth_machine PRIVATE fatfs ymfm)
target_compile_features(soundsinth_machine PUBLIC cxx_std_17)

soundsinth_no_exceptions(soundsinth_machine)

# Хост целиком для точки сборки: машина и устройства шины, без носителя
# (soundsinth_media берёт и плеер). Каталоги на месте; точка сборки
# включает только machine/host.h.
add_library(soundsinth_host INTERFACE)
target_link_libraries(soundsinth_host INTERFACE soundsinth_machine soundsinth_devices)
