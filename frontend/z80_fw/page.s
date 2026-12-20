;; page.s - переключение страниц памяти Spectrum 128 (порт 0x7FFD).
;;
;; Страниц библиотека себе не берёт: страницы под отрезки, указатели
;; каталога и две страницы его записей называет вызывающий до монтирования
;; тома.
;;
;; Порт 0x7FFD только для записи, поэтому библиотека ведёт теневую копию.
;; Вызывающий обязан положить в _fat_port_shadow то значение, с которым
;; работает сам: кроме номера страницы там выбор экрана, выбор ПЗУ и
;; защёлка, и затереть их - значит переключить ПЗУ посреди работы.
;;
;; Окно - 0xC000..0xFFFF: код, стек и буферы вызывающего там не лежат,
;; они уехали бы вместе со страницей. Прерывания при переключении не
;; запрещаем, иначе они закрыты на всё построение отрезков, сотни
;; миллисекунд: обработчик (ПЗУ или свой IM 2) и стек лежат ниже 0xC000.

        .module page
        .globl  _fat_page_set
        .globl  _fat_page_work
        .globl  _fat_page_dir
        .globl  _fat_page_data
        .globl  _fat_port_shadow
        .globl  _fat_page_check
        .globl  fat_page_enter
        .globl  fat_page_leave

        .include "fw_ports.inc"

        .area   _DATA

;; Четыре страницы подряд: проверка идёт по ним циклом.
_fat_page_work::   .ds  1       ; отрезки файла
_fat_page_dir::    .ds  1       ; указатели каталога
_fat_page_data::   .ds  2       ; записи каталога
_fat_port_shadow:: .ds  1       ; теневая копия 0x7FFD
fat_page_saved:    .ds  1       ; что было в окне до fat_page_enter

        .area   _CODE

;; Включить страницу A, запомнив 0x7FFD для fat_page_leave. Ячейка одна:
;; вложенных включений нет. HL и DE не портятся.
fat_page_enter::
        ld      c, a
        ld      a, (_fat_port_shadow)
        ld      (fat_page_saved), a
        ld      a, c
        ;; переходим к _fat_page_set ниже

;; Включить страницу A в окно 0xC000. Портит A, BC и флаги.
_fat_page_set::
        and     #P7FFD_PAGE_MASK
        ld      c, a
        ld      a, (_fat_port_shadow)
        and     #0xFF - P7FFD_PAGE_MASK
        or      c
fat_page_out:
        ld      (_fat_port_shadow), a
        ld      bc, #PORT_7FFD
        out     (c), a
        ret

fat_page_leave::
        ld      a, (fat_page_saved)
        jr      fat_page_out

;; Проверить, что названные страницы годятся. CY=1 - не годятся.
;;
;; Страницы 2 и 5 отвергаем: на 128K они уже видны в окнах 0x8000 и
;; 0x4000. Включённая в 0xC000, она дала бы ту же память дважды, и
;; запись отрезков легла бы поверх кода или экрана. И все четыре обязаны
;; различаться, иначе отрезки файла или записи каталога лягут друг на друга.
_fat_page_check::
        ld      hl, #_fat_page_work
        ld      c, #4
fpc_next:
        ld      a, (hl)
        call    fat_page_bad
        ret     c
        push    hl
        ld      b, c
        dec     b
        jr      z, fpc_last
fpc_cmp:
        inc     hl
        cp      (hl)
        jr      z, fpc_dup
        djnz    fpc_cmp
fpc_last:
        pop     hl
        inc     hl
        dec     c
        jr      nz, fpc_next
        or      a
        ret
fpc_dup:
        pop     hl
        scf
        ret

;; A не портит.
fat_page_bad:
        cp      #8
        jr      nc, fat_page_fail
        cp      #2
        jr      z, fat_page_fail
        cp      #5
        jr      z, fat_page_fail
        or      a
        ret
fat_page_fail:
        scf
        ret
