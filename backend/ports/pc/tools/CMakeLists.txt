# Инструменты, НЕ часть автоматического тестового набора, запускаются
# вручную. Линкуются так же, как soundsinth_tests - platform_pc, не
# soundsinth_core напрямую (см. backend/ports/pc/tests/CMakeLists.txt, тот же
# повод: platform::mem_* живёт в platform_pc).

# Массовый прогон загрузчиков по внешней библиотеке.
add_executable(mass_load_scan mass_load_scan.cpp)
target_link_libraries(mass_load_scan PRIVATE platform_pc)
target_compile_features(mass_load_scan PRIVATE cxx_std_17)

# Образец файла настроек тем же кодом, каким его пишет плата.
add_executable(config_example config_example.cpp)
target_link_libraries(config_example PRIVATE soundsinth_machine platform_pc)
target_compile_features(config_example PRIVATE cxx_std_17)

add_executable(sf2bake sf2bake.cpp bank_runs.cpp)
target_link_libraries(sf2bake PRIVATE soundsinth_core platform_pc)
target_compile_features(sf2bake PRIVATE cxx_std_17)

# Выгрузка сэмплов банка в том виде, в каком они лежат в PSRAM у платы:
# резидентным потоком Dpcm8/Raw8. Скриптом это не сделать - прогоны сжаты
# моделью (bank_codec.h), и распаковщик нужен настоящий.
add_executable(bank_export bank_export.cpp)
target_link_libraries(bank_export PRIVATE platform_pc)
target_compile_features(bank_export PRIVATE cxx_std_17)

add_executable(_sizecheck _sizecheck.cpp)
target_link_libraries(_sizecheck PRIVATE soundsinth_core platform_pc)
target_compile_features(_sizecheck PRIVATE cxx_std_17)

# Хэш того, что строит конвертер .mid (Song, арена, зона паттернов PSRAM) -
# сторож перестроек загрузчика: хэш до правки и после обязан совпасть.
add_executable(midi_song_hash midi_song_hash.cpp)
target_link_libraries(midi_song_hash PRIVATE platform_pc)
target_compile_features(midi_song_hash PRIVATE cxx_std_17)

# Стенд Z-Player: гоняет настоящий плеер на ядре Z80 из Unreal против
# GsDevice и пишет журнал обращений к портам с указанием PC. Цель
# заводится, только когда исходники стенда на месте.
set(ZPLAYER_TOOLS ${CMAKE_CURRENT_SOURCE_DIR}/../../../../ZPlayer/tools)
if(EXISTS ${ZPLAYER_TOOLS}/zp_gs_run.cpp AND EXISTS ${ZPLAYER_TOOLS}/z80core/z80_cpu.cpp)
    add_executable(zp_gs_run
        ${ZPLAYER_TOOLS}/zp_gs_run.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../devices/gs/gs_device.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../devices/gs/gs_blob.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../devices/gs/gs_fx.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../devices/gs/gs_firmware.cpp
        ${ZPLAYER_TOOLS}/z80core/z80_cpu.cpp
        ${ZPLAYER_TOOLS}/z80core/tables.cpp
        ${ZPLAYER_TOOLS}/z80core/op_noprefix.cpp
        ${ZPLAYER_TOOLS}/z80core/op_cb.cpp
        ${ZPLAYER_TOOLS}/z80core/op_dd.cpp
        ${ZPLAYER_TOOLS}/z80core/op_ddcb.cpp
        ${ZPLAYER_TOOLS}/z80core/op_ed.cpp
        ${ZPLAYER_TOOLS}/z80core/op_fd.cpp
        ${ZPLAYER_TOOLS}/z80core/daa_table.cpp)
    target_include_directories(zp_gs_run PRIVATE
        ${ZPLAYER_TOOLS}/z80core
        ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
    target_compile_definitions(zp_gs_run PRIVATE Z80_STANDALONE_BUILD)
    target_compile_features(zp_gs_run PRIVATE cxx_std_17)
else()
    message(STATUS "zp_gs_run: каталога ZPlayer/tools нет, стенд не собирается")
endif()

# Мост ESP32-C3 (esp32bridge) через COM: замер порта, канал AT.
if(WIN32)
    add_executable(bridge_tool bridge_tool.cpp)
    target_link_libraries(bridge_tool PRIVATE soundsinth_net platform_pc ws2_32 winmm)
    target_compile_features(bridge_tool PRIVATE cxx_std_17)
    # Окно Bluetooth - C#, компилятор есть в каждой Windows; с модулем говорит
    # помощник рядом.
    add_executable(bridge_bt_link bridge_bt_link.cpp)
    target_link_libraries(bridge_bt_link PRIVATE soundsinth_net soundsinth_devices platform_pc winmm)
    target_compile_features(bridge_bt_link PRIVATE cxx_std_17)
    file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/bridge_bt.cs" BRIDGE_BT_SOURCE)
    add_custom_command(TARGET bridge_bt_link POST_BUILD
        COMMAND $ENV{SystemRoot}/Microsoft.NET/Framework64/v4.0.30319/csc.exe /nologo /codepage:65001 /target:winexe
                /out:$<SHELL_PATH:$<TARGET_FILE_DIR:bridge_bt_link>/bridge_bt.exe> ${BRIDGE_BT_SOURCE}
        VERBATIM)
    set_property(TARGET bridge_bt_link APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/bridge_bt.cs)
endif()
