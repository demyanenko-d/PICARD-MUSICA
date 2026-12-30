;; mouse.s - стрелка мыши: рисование с сохранением того, что под ней.
;;
;; Стрелка 5 x 8 точек с обводкой слева, справа и снизу - 7 x 9, на экране
;; - два знакоместа по ширине, в столбце 31 - одно: правая часть уходит
;; за край. Острие - вторая точка рисунка. Под ней
;; рисуют и прерывание (строка чипов, строка инфо, VU, спектр), и главный
;; цикл. Прерывание стирает её само (mouse.c). Главный цикл перед каждой
;; записью в точки экрана зовёт arrow_off, стрелку возвращает переходник
;; uifar.s по arr_held. Цвета знакомест стрелка не трогает.
;;
;; Переменные - в странице интерфейса, рядом с кодом.

        .module mouse_s
        .globl  _scr
        .globl  _mouse_track

ARROW_H .equ    9               ; и в mouse.h

        .area   _UIBANK

_arr_x::        .db 124         ; где быть острию: 1..255
_arr_y::        .db 96          ; 0..191
_arr_dx::       .db 0           ; где нарисована
_arr_dy::       .db 0
_arr_want::     .db 0           ; мышь двигали недавно
_arr_drawn::    .db 0           ; стрелка на экране, под ней - arr_save
_arr_held::     .db 0           ; главный цикл рисует: стрелку не двигать
_arr_show::     .db 0           ; нужна на экране в этом кадре
arr_rows:       .db 0
arr_scr:        .dw 0
arr_save:       .ds ARROW_H * 2
_arr_tab::      .ds 8 * ARROW_H * 4     ; сдвиги 0..7: ~маска, точки, ~маска, точки

;; u8 mouse_frame(void) - начало кадра. Все три порта одинаковы - мыши нет:
;; пустая шина или джойстик, который отвечает на все порты с A5 = 0. Тогда
;; около 120 тактов, иначе - mouse_track (mouse.c).
MOUSE_PORT .equ 0xFADF          ; кнопки; X - 0xFBDF, Y - 0xFFDF
_mouse_frame::
        ld      bc, #MOUSE_PORT
        in      e, (c)
        inc     b
        in      a, (c)
        cp      e
        jp      nz, _mouse_track
        ld      b, #0xFF
        in      a, (c)
        cp      e
        jp      nz, _mouse_track
        ld      a, (_arr_drawn)
        or      a
        jp      nz, _mouse_track
        ld      (_arr_show), a
        ret

;; void arrow_put(void) - нарисовать, если в этом кадре стрелка нужна и ещё
;; не на экране.
_arrow_put::
        ld      a, (_arr_show)
        or      a
        ret     z
        ld      a, (_arr_drawn)
        or      a
        ret     nz
;; void arrow_draw(void) - стрелка в arr_dx, arr_dy, прежние байты - в
;; arr_save. У нижнего края - сколько строк влезло. Около 1900 тактов.
;;
;; Тело - чернилами, обводка - бумагой. Полоса кнопок и правая панель деки
;; залиты чернилами (фон кнопки - чернила её цвета, значок - бумага): там
;; наоборот, тело светлое. Наоборот - та же таблица между двумя CPL.
STRIP_Y .equ    52              ; стрелка большей частью на полосе кнопок
STRIP_H .equ    16
SIDE_X  .equ    221             ; правая панель
SIDE_H  .equ    60
_arrow_draw::
        ld      c, #0x2F                ; CPL
        ld      a, (_arr_dy)
        sub     #STRIP_Y
        cp      #STRIP_H
        jr      c, ad_mode
        ld      a, (_arr_dy)
        cp      #SIDE_H
        jr      nc, ad_plain
        ld      a, (_arr_dx)
        cp      #SIDE_X
        jr      nc, ad_mode
ad_plain:
        ld      c, #0x00                ; NOP
ad_mode:
        ld      a, c
        ld      (ad_inv1), a
        ld      (ad_inv2), a
        ld      (ad_inv3), a
        ld      (ad_inv4), a
        ld      a, (_arr_dy)
        ld      l, a
        ld      a, #192
        sub     l
        cp      #ARROW_H
        jr      c, ad_rows
        ld      a, #ARROW_H
ad_rows:
        ld      (arr_rows), a
        add     a, a
        add     a, a
        ld      b, a                    ; байт таблицы
        ld      a, (_arr_dx)
        dec     a                       ; обводка - левее острия
        ld      c, a
        rrca
        rrca
        rrca
        and     #0x1F
        call    _scr                    ; BC не трогает
        ld      (arr_scr), de
        ld      a, e                    ; столбец 31: правый байт не писать
        and     #0x1F
        cp      #0x1F
        ld      a, #0x12                ; LD (DE), A
        jr      nz, ad_edge
        xor     a                       ; NOP
ad_edge:
        ld      (ad_put), a
        ld      (ae_put), a
        ld      a, c
        and     #7
        add     a, a
        add     a, a
        ld      l, a                    ; HL = arr_tab + сдвиг * 36 (ARROW_H * 4)
        ld      h, #0
        ld      e, l
        ld      d, h
        add     hl, hl
        add     hl, hl
        add     hl, hl
        add     hl, de
        ld      de, #_arr_tab
        add     hl, de
        ld      a, l
        add     a, b
        ld      (ad_end), a
        ld      de, (arr_scr)
        ld      bc, #arr_save
ad_row:
        ld      a, (de)
        ld      (bc), a
        inc     bc
ad_inv1:
        nop
        and     (hl)
        inc     hl
        or      (hl)
        inc     hl
ad_inv2:
        nop
        ld      (de), a
        inc     e
        ld      a, (de)
        ld      (bc), a
        inc     bc
ad_inv3:
        nop
        and     (hl)
        inc     hl
        or      (hl)
        inc     hl
ad_inv4:
        nop
ad_put:
        ld      (de), a
        dec     e
        inc     d
        ld      a, d
        and     #7
        jr      nz, ad_next
        ld      a, e
        add     a, #32
        ld      e, a
        jr      c, ad_next
        ld      a, d
        sub     #8
        ld      d, a
ad_next:
        ld      a, l
ad_end = . + 1
        cp      #0                      ; конец таблицы, вписан выше
        jr      nz, ad_row
        ld      a, #1
        ld      (_arr_drawn), a
        ret

;; void arrow_erase(void) - вернуть байты под стрелкой. Около 850 тактов.
_arrow_erase::
        xor     a
        ld      (_arr_drawn), a
        ld      de, (arr_scr)
        ld      hl, #arr_save
        ld      a, (arr_rows)
        ld      b, a
ae_row:
        ld      a, (hl)
        ld      (de), a
        inc     hl
        inc     e
        ld      a, (hl)
ae_put:
        ld      (de), a
        inc     hl
        dec     e
        inc     d
        ld      a, d
        and     #7
        jr      nz, ae_next
        ld      a, e
        add     a, #32
        ld      e, a
        jr      c, ae_next
        ld      a, d
        sub     #8
        ld      d, a
ae_next:
        djnz    ae_row
        ret

;; void arrow_off(u8 y, u8 h) - главный цикл сейчас запишет строки точек
;; y..y+h-1: стрелка с них уходит, и до возврата из страницы прерывание её
;; не двигает. A = y, L = h.
_arrow_off::
        ld      c, a
        add     a, l
        ld      b, a
        ld      a, #1
        ld      (_arr_held), a
        ld      a, (_arr_drawn)
        or      a
        ret     z
        ld      a, (_arr_dy)
        cp      b
        ret     nc                      ; ниже
        add     a, #ARROW_H - 1
        cp      c
        ret     c                       ; выше
        di
        ld      a, (_arr_drawn)
        or      a
        call    nz, _arrow_erase
        ei
        ret

;; Главный цикл (и far_back) дорисовал, стрелка - на место сразу, не
;; дожидаясь прерывания.
_arrow_on::
        di
        xor     a
        ld      (_arr_held), a
        ld      a, (_arr_want)
        or      a
        jr      z, on_done
        ld      a, (_arr_drawn)
        or      a
        jr      nz, on_done
        ld      hl, (_arr_x)
        ld      (_arr_dx), hl
        call    _arrow_draw
on_done:
        ei
        ret
