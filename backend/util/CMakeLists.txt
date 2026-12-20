# Общие утилиты нижнего уровня: числа little-endian, выравнивание,
# насыщение, счётчик с одним писателем, CRC32, FNV-1a, CP866, inflate,
# сжатие блоков журнала, тест памяти. Ни от чего в backend не зависят: их
# берут и ядро синтезатора, и эмуляторы устройств, не зная друг о друге.
# Без исключений и RTTI: в коде backend их нет, а на МК они стоят
# unwind-таблиц и type_info. Ключи только для C++; у MSVC /GR- снимает лишь
# RTTI. Функция общая для всех библиотек backend: util добавляется первым.
function(soundsinth_no_exceptions target)
    target_compile_options(${target} PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/GR->
        $<$<AND:$<NOT:$<CXX_COMPILER_ID:MSVC>>,$<COMPILE_LANGUAGE:CXX>>:-fno-exceptions;-fno-unwind-tables;-fno-rtti>
    )
endfunction()

add_library(soundsinth_util STATIC
    cp866.cpp
    inflate.cpp
    log_history.cpp
    lz_block.cpp
    service.cpp
)

# Корень включений - backend/: пути вида "util/crc32.h".
target_include_directories(soundsinth_util PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(soundsinth_util PUBLIC cxx_std_17)
soundsinth_no_exceptions(soundsinth_util)
