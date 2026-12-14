;; irq.s - кадровое прерывание в режиме IM 2 со своим обработчиком.
;;
;; Не IM 1: обработчик ПЗУ по 0x0038 считает FRAMES и опрашивает
;; клавиатуру, пишет системные переменные через IY.
;;
;; В IM 2 вектор берётся из ячейки (I << 8) | шина, байт с шины не
;; определён. Таблица 0xB600..0xB700 - 257 байт 0xB7 (вектор читается
;; словом и может выйти за 256): любой байт даёт переход по 0xB7B7.
;;
;; Таблица и переход обязаны лежать в памяти, которая видна всегда: прервать
;; могут в тот момент, когда в окне 0xC000 чужая страница. Страница 2
;; (0x8000..0xBFFF) на 128K не переключается - там и лежим.

        .module irq
        .globl  _fw_irq_init
        .globl  _fw_irq_stop
        .globl  _fw_ticks
        .globl  _fw_wait_frames

        .globl  _fw_kbd_scan
        .globl  _fw_irq_hook

IRQ_TABLE .equ  0xB600
IRQ_FILL  .equ  0xB7
IRQ_JUMP  .equ  IRQ_FILL * 0x101
IRQ_TABLE_LEN .equ 257 ; вектор читается и с байта 0xFF

        .area   _DATA

_fw_ticks::     .ds     2       ; кадров с _fw_irq_init
_fw_irq_hook::  .ds     2       ; 0 или подпрограмма приложения раз в кадр

        .area   _CODE

;; Поставить свой обработчик и разрешить прерывания.
_fw_irq_init::
        di

        ld      hl, #0
        ld      (_fw_ticks), hl

        ld      hl, #IRQ_TABLE
        ld      (hl), #IRQ_FILL
        ld      de, #IRQ_TABLE+1
        ld      bc, #IRQ_TABLE_LEN-1
        ldir

        ld      a, #0xC3        ; JP nn
        ld      (IRQ_JUMP), a
        ld      hl, #fw_isr
        ld      (IRQ_JUMP+1), hl

        ld      a, #IRQ_TABLE >> 8
        ld      i, a
        im      2
        ei
        ret

;; Вернуть машину как было: обработчик из ПЗУ.
;;
;; Обязательно перед выходом в TR-DOS или бейсик: иначе первое же
;; прерывание уйдёт по нашему адресу, где будет что угодно.
_fw_irq_stop::
        di
        im      1
        ld      a, #0x3F        ; как ставит ПЗУ при старте
        ld      i, a
        ei
        ret

;; -- Обработчик --
;;
;; Кадры, клавиатура, затем _fw_irq_hook при запрещённых прерываниях.
;; Хук на Си: сохраняются и IX, IY.
fw_isr:
        push    af
        push    bc
        push    de
        push    hl

        ld      hl, (_fw_ticks)
        inc     hl
        ld      (_fw_ticks), hl

        call    _fw_kbd_scan

        ld      hl, (_fw_irq_hook)
        ld      a, h
        or      l
        jr      z, fw_isr_done
        push    ix
        push    iy
        call    fw_isr_hook
        pop     iy
        pop     ix
fw_isr_done:
        pop     hl
        pop     de
        pop     bc
        pop     af
        ei
        reti

fw_isr_hook:
        jp      (hl)

;; Подождать A кадров, через HALT.
_fw_wait_frames::
        or      a
        ret     z
        ld      b, a
fw_wait_loop:
        halt
        djnz    fw_wait_loop
        ret
