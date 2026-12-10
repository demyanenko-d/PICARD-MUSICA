# Конфигуратор платы (режим setup): меню настроек на сетке терминала,
# раздел TOOLS и редактор геймпадов. Поверх плеера: настройки и тестовый тон
# берёт у него, плеер о конфигураторе не знает - обработчик режима ставит
# прошивка.
add_library(soundsinth_setup STATIC
    config_mode.cpp
    config_term_service.cpp
    config_ui.cpp
    ui/config_term.cpp
    ui/term_draw.cpp
    ui/tool_screen.cpp
    ui/ui_dialogs.cpp
    ui/file_dialog.cpp
    tools/info_view.cpp
    tools/tool_audio.cpp
    tools/tool_check.cpp
    tools/tool_hid.cpp
    tools/tool_info.cpp
    tools/tool_log.cpp
    tools/tool_pads.cpp
    tools/tool_pads_screen.cpp
    tools/tool_psram.cpp
    tools/tool_speed.cpp
    tools/tool_wifi.cpp
    tools/tools_service.cpp
    tools/tools_view.cpp
)

target_include_directories(soundsinth_setup PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(soundsinth_setup PUBLIC soundsinth_machine)
# FatFs - сохранение журнала и USB_HID.TXT, проверка томов; публично: FATFS
# и FIL - члены диалога файла в открытом заголовке.
target_link_libraries(soundsinth_setup PUBLIC fatfs)
target_compile_features(soundsinth_setup PUBLIC cxx_std_17)

# Без исключений и RTTI.
target_compile_options(soundsinth_setup PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/GR->
    $<$<AND:$<NOT:$<CXX_COMPILER_ID:MSVC>>,$<COMPILE_LANGUAGE:CXX>>:-fno-exceptions;-fno-unwind-tables;-fno-rtti>
)
# -Os: в режиме setup звука нет. -O3 у теста звукового выхода и замера
# скорости носителей: скорость кода входит в результат.
target_compile_options(soundsinth_setup PRIVATE $<$<CXX_COMPILER_ID:GNU>:-Os>)
set_source_files_properties(tools/tool_audio.cpp tools/tool_speed.cpp PROPERTIES COMPILE_OPTIONS "$<$<CXX_COMPILER_ID:GNU>:-O3>")
