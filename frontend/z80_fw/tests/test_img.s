;; test_img.s - каталог образа TR-DOS кодом Ugly Player (trdos/img.s): первая
;; запись корня - образ, его каталог - в список, список - в порт платы.
;;
;; Поток в порт 0x67: число записей (2), затем записи: атрибуты (1),
;; начало (4), длина (4), имя, ноль.
;;
;; Код ошибки по 0xA000: 0 успех, 1 карта, 2 монтирование, 3 страницы,
;; 4 чтение, 5 каталог образа.

        .module test_img
        .globl  tc_open_root
        .globl  _fat_dir_load
        .globl  _fat_dir_hook
        .globl  _fat_dir_get
        .globl  _fat_dir_count
        .globl  _fat_ent_attr
        .globl  _img_load
        .globl  start

RESULT  .equ    0xA000
PORT    .equ    0x67

        .area   _DATA
ti_i:           .ds     2

        .area   _CODE

start::
        ld      sp, #0x9F00
        ld      a, #1
        ld      b, #4
        call    tc_open_root
        jp      c, ti_fail
        ld      hl, #0
        ld      (_fat_dir_hook), hl
        call    _fat_dir_load
        ld      a, #4
        jp      c, ti_fail
        ld      hl, #0
        call    _fat_dir_get
        ld      a, #4
        jp      c, ti_fail
        push    ix
        call    _img_load
        pop     ix
        or      a
        ld      a, #5
        jr      nz, ti_fail

        ld      a, (_fat_dir_count)
        out     (PORT), a
        ld      a, (_fat_dir_count + 1)
        out     (PORT), a
        ld      hl, #0
        ld      (ti_i), hl
ti_loop:
        ld      hl, (ti_i)
        ld      de, (_fat_dir_count)
        or      a
        sbc     hl, de
        jr      nc, ti_done
        ld      hl, (ti_i)
        call    _fat_dir_get
        ld      a, #4
        jr      c, ti_fail
        ld      hl, #_fat_ent_attr
        ld      b, #9
ti_hdr:
        ld      a, (hl)
        out     (PORT), a
        inc     hl
        djnz    ti_hdr
ti_name:
        ld      a, (hl)
        out     (PORT), a
        inc     hl
        or      a
        jr      nz, ti_name
        ld      hl, (ti_i)
        inc     hl
        ld      (ti_i), hl
        jr      ti_loop
ti_done:
        xor     a
ti_fail:
        ld      (RESULT), a
        halt
