# Архив zxart.ee каталогами на виртуальном томе FAT32. Платформонезависимо;
# транспорт реализует порт. Разметку FAT берёт из devices.
add_library(soundsinth_net STATIC
    vdisk/vdisk.cpp
    vdisk/fat_names.cpp
    zxart/json_stream.cpp
    zxart/zxart.cpp
)

target_include_directories(soundsinth_net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(soundsinth_net PUBLIC platform soundsinth_util soundsinth_devices)
target_compile_features(soundsinth_net PUBLIC cxx_std_17)

target_compile_options(soundsinth_net PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/GR->
    $<$<AND:$<NOT:$<CXX_COMPILER_ID:MSVC>>,$<COMPILE_LANGUAGE:CXX>>:-fno-exceptions;-fno-unwind-tables;-fno-rtti>
)
