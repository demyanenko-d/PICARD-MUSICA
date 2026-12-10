# Плеер: загрузка трека по фазам в память трека, звуковая цепочка (движок,
# рендер, микшер, вывод), банки .mid, живой MIDI, настройки и общее
# состояние между ядрами. Платформонезависимо и без машины на шине: её
# сеанс, устройства и звук - библиотека machine поверх плеера.
add_library(soundsinth_player STATIC
    config/config.cpp
    config/config_store.cpp
    config/config_ini.cpp
    config/config_page.cpp
    config/config_service.cpp
    config/rom_areas.cpp
    audio/buffer_pool.cpp
    load/session_loader.cpp
    load/sample_prefetch.cpp
    load/progressive_loader.cpp
    audio/render_task.cpp
    audio/test_tone.cpp
    audio/sequencer_task.cpp
    state/shared_state.cpp
    audio/audio_chain.cpp
)

# Настройки - при загрузке, записи и в конфигураторе: по размеру, не по
# скорости.
set_source_files_properties(config/config.cpp config/config_store.cpp config/config_ini.cpp config/config_page.cpp config/config_service.cpp
                            config/rom_areas.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")

# Корень включений - родительский каталог: пути вида
# "player/state/shared_state.h" разрешаются от backend/.
target_include_directories(soundsinth_player PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
# Носители - напрямую: банк с карты и настройки читают тома сами.
target_link_libraries(soundsinth_player PUBLIC platform soundsinth_core soundsinth_media)
# FatFs - банку с карты: файл .ssb открывается через файловую систему.
target_link_libraries(soundsinth_player PRIVATE fatfs)
target_compile_features(soundsinth_player PUBLIC cxx_std_17)

# Без MIDI: живого режима и банков нет - заглушки *_off.cpp.
if(SOUNDSINTH_WITH_MIDI)
    target_sources(soundsinth_player PRIVATE live/live_session.cpp bank/banks.cpp bank/bank_sd.cpp)
else()
    target_sources(soundsinth_player PRIVATE live/live_session_off.cpp bank/banks_off.cpp)
endif()

# Исключений и RTTI в этом коде нет, а на МК они стоят
# unwind-таблиц и type_info.
target_compile_options(soundsinth_player PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/GR->
    $<$<AND:$<NOT:$<CXX_COMPILER_ID:MSVC>>,$<COMPILE_LANGUAGE:CXX>>:-fno-exceptions;-fno-unwind-tables;-fno-rtti>
)
