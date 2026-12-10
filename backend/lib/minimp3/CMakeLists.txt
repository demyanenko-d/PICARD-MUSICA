# minimp3 (lieff, CC0, LICENSE рядом): декодер MPEG-1/2/2.5 Layer III.
# Взят из github.com/lieff/minimp3, 1428237 (2026-11-18), только minimp3.h.
# minimp3.c - свой: единица трансляции с реализацией.
#
# Правки, помечены SoundSinth:
# - minimp3.h: рабочий буфер кадра (mp3dec_scratch_t, около 16 КБ) -
#   аргументом mp3dec_decode_frame, а не на стеке; размер даёт
#   mp3dec_scratch_bytes(). Плата кладёт его в арену трека.
#
# Всё остальное - как в верховьях, чтобы обновление оставалось сравнением
# файлов.
add_library(minimp3 STATIC
    minimp3.c
)
target_include_directories(minimp3 SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# Только Layer III. Без SIMD: на ПК тот же скалярный путь, что на плате, и
# выход один.
target_compile_definitions(minimp3 PUBLIC MINIMP3_ONLY_MP3=1 MINIMP3_NO_SIMD=1)
target_compile_options(minimp3 PRIVATE
    $<$<C_COMPILER_ID:MSVC>:/W0>
    $<$<NOT:$<C_COMPILER_ID:MSVC>>:-ffunction-sections;-fdata-sections;-w>
)
