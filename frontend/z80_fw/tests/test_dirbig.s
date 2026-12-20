;; test_dirbig.s - большой каталог: загрузить, отсортировать сортировкой
;; Ugly Player (trdos/dirsort.s) и выдать список по порядку в порт платы.
;;
;; Байт по 0xA100 (кладёт полигон): 1 - список в области 1, от конца страниц.
;;
;; Поток в порт 0x67: число записей (2), _fat_dir_full (1), затем записи:
;; атрибуты (1), кластер (4), размер (4), имя, ноль.
;;
;; Код ошибки по 0xA000: 0 успех, 1 карта, 2 монтирование, 3 страницы,
;; 4 чтение.

        .module test_dirbig
        .globl  tc_open_root
        .globl  _fat_dir_load
        .globl  _fat_dir_hook
        .globl  _fat_dir_get
        .globl  _fat_dir_count
        .globl  _fat_dir_full
        .globl  _fat_ent_attr
        .globl  _fat_page_dir
        .globl  _fat_page_set
        .globl  _fat_tab_dir
        .globl  _fat_tab_lim
        .globl  _dir_sort_ptrs
        .globl  _fw_ticks
        .globl  _dir_sort_tick
        .globl  start

RESULT  .equ    0xA000
MODE    .equ    0xA100
PORT    .equ    0x67
MARK    .equ    0x33            ; метки времени: 1 чтение, 2 сортировка, 3 вывод

        .area   _DATA
_fw_ticks::     .ds     1       ; кадров нет: сортировка тик не зовёт
tb_i:           .ds     2

        .area   _CODE

start::
        ld      sp, #0x9F00
        xor     a
        ld      (_fw_ticks), a

        ld      a, #1
        ld      b, #4
        call    tc_open_root
        jp      c, tb_fail
        ld      a, (MODE)
        cp      #1
        jr      nz, tb_mode0
        ld      (_fat_tab_dir), a
        ld      hl, #0
        ld      (_fat_tab_lim), hl
tb_mode0:

        ld      hl, #0
        ld      (_fat_dir_hook), hl
        ld      a, #1
        out     (MARK), a
        call    _fat_dir_load
        ld      a, #4
        jp      c, tb_fail

        ld      hl, (_fat_dir_count)
        ld      a, h
        or      a
        jr      nz, tb_sort
        ld      a, l
        cp      #2
        jr      c, tb_out
tb_sort:
        ld      a, #2
        out     (MARK), a
        ld      a, (_fat_page_dir)
        call    _fat_page_set
        ld      hl, (_fat_dir_count)
        call    _dir_sort_ptrs

tb_out:
        ld      a, #3
        out     (MARK), a
        ld      a, (_fat_dir_count)
        out     (PORT), a
        ld      a, (_fat_dir_count + 1)
        out     (PORT), a
        ld      a, (_fat_dir_full)
        out     (PORT), a
        ld      hl, #0
        ld      (tb_i), hl
tb_loop:
        ld      hl, (tb_i)
        ld      de, (_fat_dir_count)
        or      a
        sbc     hl, de
        jr      nc, tb_done
        ld      hl, (tb_i)
        call    _fat_dir_get
        ld      a, #4
        jr      c, tb_fail
        ld      hl, #_fat_ent_attr
        ld      b, #9
tb_hdr:
        ld      a, (hl)
        out     (PORT), a
        inc     hl
        djnz    tb_hdr
tb_name:
        ld      a, (hl)
        out     (PORT), a
        inc     hl
        or      a
        jr      nz, tb_name
        ld      hl, (tb_i)
        inc     hl
        ld      (tb_i), hl
        jr      tb_loop
tb_done:
        xor     a
tb_fail:
        ld      (RESULT), a
        halt

;; Тик сортировки: страницу каталога - обратно.
_dir_sort_tick::
        ld      a, (_fat_page_dir)
        jp      _fat_page_set
