# Плеер: загрузка трека по фазам в память трека, звуковая цепочка (движок,
# рендер, микшер, вывод), банки .mid, живой MIDI, настройки плеера и общее
# состояние между ядрами. Платформонезависимо и без машины на шине: её
# сеанс, устройства и звук - библиотека machine поверх плеера.
add_library(soundsinth_player STATIC
    audio/buffer_pool.cpp
    load/session_loader.cpp
    load/sample_prefetch.cpp
    load/progressive_loader.cpp
    load/sample_streams.cpp
    load/start_gate.cpp
    audio/render_task.cpp
    audio/test_tone.cpp
    state/shared_state.cpp
    audio/audio_chain.cpp
    session/track_session.cpp
    session/track_stream.cpp
    session/track_log.cpp
)

# Корень включений - родительский каталог: пути вида
# "player/state/playback.h" разрешаются от backend/.
target_include_directories(soundsinth_player PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
# Носители - напрямую: банк с карты читает том сам.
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

soundsinth_no_exceptions(soundsinth_player)

# Загрузка, журнал трека, банки .mid и общее состояние - разовый код или
# задача app раз в 5 мс: по размеру. track_stream.cpp - нет: в нём stream_feed
# витка Core1.
set_source_files_properties(session/track_log.cpp load/session_loader.cpp state/shared_state.cpp bank/banks.cpp bank/bank_sd.cpp
                            PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-Os>")
