# Общие утилиты нижнего уровня: числа little-endian, CRC32, FNV-1a, CP866,
# inflate, сжатие блоков журнала, тест памяти. Ни от чего в backend не
# зависят: их берут и ядро синтезатора, и эмуляторы устройств, не зная
# друг о друге.
add_library(soundsinth_util STATIC
    cp866.cpp
    inflate.cpp
    log_history.cpp
    lz_block.cpp
)

# Корень включений - backend/: пути вида "util/crc32.h".
target_include_directories(soundsinth_util PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(soundsinth_util PUBLIC cxx_std_17)
# Исключений и RTTI в коде нет.
target_compile_options(soundsinth_util PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/GR->
    $<$<AND:$<NOT:$<CXX_COMPILER_ID:MSVC>>,$<COMPILE_LANGUAGE:CXX>>:-fno-exceptions;-fno-rtti>
)
