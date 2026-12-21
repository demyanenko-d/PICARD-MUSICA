# Плеер без хоста под управлением задачи экрана - прообраз lilka
# (project_docs/architecture_tz.md, этап 7). Только platform_pc: сборка
# падает, если плееру понадобится хост.
add_executable(player_standalone
    main.cpp
    audio_out_pc.cpp
    mono_time_pc.cpp
)
target_link_libraries(player_standalone PRIVATE platform_pc)
