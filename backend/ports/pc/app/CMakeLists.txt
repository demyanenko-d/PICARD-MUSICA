add_executable(pc_player
    main.cpp
    args.cpp
    song_load.cpp
    image_list.cpp
    render.cpp
    render_pool.cpp
    board_load.cpp
    stream_play.cpp
    reports.cpp
    sine_source.cpp
)

target_link_libraries(pc_player PRIVATE soundsinth_core platform_pc)
