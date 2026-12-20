;; common.s - общий пролог тестов с библиотекой целиком.
;;
;; test_sd и test_fwd без него: им не нужны ни страницы, ни том.

        .module common
        .globl  tc_open_root
        .globl  _sd_init
        .globl  _fat_mount
        .globl  _fat_dir_open_root
        .globl  _fat_page_check
        .globl  _fat_page_work
        .globl  _fat_page_dir
        .globl  _fat_page_data
        .globl  _fat_tab_reset
        .globl  _fat_port_shadow

        .area   _CODE

;; Тень 0x7FFD, страницы, карта, том и корневой каталог.
;;
;; Вход: A - рабочая страница, B - страница указателей каталога; записи
;; каталога - в страницах 3 и 6.
;; Выход: CY=0. CY=1 - A = код ошибки: 3 страницы, 1 карта, 2 том,
;; 4 корень.
tc_open_root::
        ld      c, a
        ;; В тени бит ПЗУ (0x10): затрёт его библиотека - на железе
        ;; сменится ПЗУ.
        ld      a, #0x10
        ld      (_fat_port_shadow), a
        ld      a, c
        ld      (_fat_page_work), a
        ld      a, b
        ld      (_fat_page_dir), a
        ld      a, #3
        ld      (_fat_page_data), a
        ld      a, #6
        ld      (_fat_page_data + 1), a
        call    _fat_tab_reset
        call    _fat_page_check
        ld      a, #3
        ret     c
        call    _sd_init
        ld      a, #1
        ret     c
        call    _fat_mount
        ld      a, #2
        ret     c
        call    _fat_dir_open_root
        ld      a, #4
        ret
