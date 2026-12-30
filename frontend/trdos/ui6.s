;; ui6.s - текст шрифтом 6x8 и адрес строки экрана.
;;
;; Шрифт (_fw_font) разложен по строкам: страница 256 байт на строку глифа
;; 1..7, код символа - младший байт адреса, глиф в битах 7..3. Строка 0 у
;; шрифта пустая и не хранится. Следующая строка глифа - inc старшего
;; байта, как и следующая строка точек экрана.

        .module ui6
        .globl  _fw_font
        .globl  _ui_font35

FONT_LINES .equ 7
LINE_COL   .equ 1               ; ui_line6: знакоместа 1..30
LINE_BYTES .equ 30

        .area   _DATA
_ui6_x::        .ds 1           ; пиксель по горизонтали, сдвигается на 6 за символ
_ui6_row::      .ds 1           ; строка знакомест 0..23
_ui6_max::      .ds 1           ; сколько символов ещё можно
_ui6_buf::      .ds 40          ; ui_line6: коды символов
line_groups:    .ds 1
line_tail:      .ds 1
line_hi:        .ds 1
_ui6_ext::      .ds 1           ; ui_line6: 1 - ещё группа знаков 36..39
_sb_bits::      .ds 1           ; sb_rows: биты x = 251..253 столбца 31
PLATE_L_CHARS .equ 24           ; и в ui.c
PLATE_R_CHARS .equ 12
_plate_want::   .ds PLATE_L_CHARS + PLATE_R_CHARS   ; коды знаков плашки
_plate_have::   .ds PLATE_L_CHARS + PLATE_R_CHARS   ; что на экране; 0xFF - не рисовано
pd_any:         .ds 1           ; plate_dec: цифра уже была

        .area   _UIBANK

;; u8 *scr(u8 col, u8 y) - A = знакоместо, L = строка пикселей; адрес в DE.
_scr::
        ld      e, a
        ld      a, l
        and     #0x38
        rlca
        rlca
        or      e
        ld      e, a
        ld      a, l
        and     #0xC0
        rrca
        rrca
        rrca
        ld      d, a
        ld      a, l
        and     #0x07
        or      d
        or      #0x40
        ld      d, a
        ret

;; void sb_rows(u8 from, u8 to) - A = from, L = to: строки полосы прокрутки
;; from..to-1 от y = SB_Y, в байте столбца 31 биты x = 251..253 - _sb_bits,
;; остальные не тронуты. Следующая строка экрана - шагом адреса, без
;; пересчёта: около 60 тактов на строку.
SB_Y       .equ 81
_sb_rows::
        sub     l
        ret     nc              ; from >= to - строк нет
        neg
        ld      b, a            ; B = to - from
        ld      a, l
        sub     b
        add     a, #SB_Y
        ld      l, a
        ld      a, #31
        call    _scr
        ex      de, hl
        ld      a, (_sb_bits)
        ld      c, a
sb_row:
        ld      a, (hl)
        and     #0xE3
        or      c
        ld      (hl), a
        inc     h               ; следующая строка пикселей знакоместа
        ld      a, h
        and     #7
        jr      nz, sb_next
        ld      a, l            ; следующее знакоместо
        add     a, #32
        ld      l, a
        jr      c, sb_next      ; новая треть: H уже на ней
        ld      a, h
        sub     #8
        ld      h, a
sb_next:
        djnz    sb_row
        ret

;; void plate_put_left(void), plate_put_right(void) - половина плашки:
;; знаки 3x5 plate_want по два на байт, белым по чёрной полосе y = 66..70
;; (байт - инверсия глифов). Слева 24 знака с знакоместа 1, справа 12 с
;; 25. Пишутся только пары, сменившиеся против plate_have: около 80 тактов
;; на пару, перерисовка пары - около 400.
PLATE_HAVE    .equ _plate_have - _plate_want
_plate_put_left::
        ld      a, #1
        ld      l, #0
        ld      b, #PLATE_L_CHARS / 2
        jr      pp_go
_plate_put_right::
        ld      a, #25
        ld      l, #PLATE_L_CHARS
        ld      b, #PLATE_R_CHARS / 2
pp_go:
        push    ix
        ld      e, a
        ld      d, #0x4A                ; y = 66: треть 1, строка точек 2
        ld      a, l
        ld      hl, #_plate_want
        add     a, l
        ld      l, a
        ld      a, h
        adc     a, #0
        ld      h, a
pp_pair:
        push    bc
        push    hl
        ld      c, (hl)
        inc     hl
        ld      b, (hl)
        ld      a, l
        add     a, #PLATE_HAVE - 1
        ld      l, a
        jr      nc, pp_have
        inc     h
pp_have:
        ld      a, (hl)
        cp      c
        jr      nz, pp_draw
        inc     hl
        ld      a, (hl)
        cp      b
        jr      z, pp_next
        dec     hl
pp_draw:
        ld      (hl), c
        inc     hl
        ld      (hl), b
        ld      a, c                    ; C = код a * 5
        add     a, a
        add     a, a
        add     a, c
        ld      c, a
        ld      a, b                    ; A = код b * 5
        add     a, a
        add     a, a
        add     a, b
        ld      ix, #_ui_font35
        ld      b, #0
        add     ix, bc
        ld      hl, #_ui_font35
        ld      c, a
        add     hl, bc
        push    de
        ld      b, #5
pp_row:
        ld      a, 0(ix)
        and     #0xF0
        ld      c, a
        ld      a, (hl)
        and     #0x0F
        or      c
        cpl
        ld      (de), a
        inc     ix
        inc     hl
        inc     d
        djnz    pp_row
        pop     de
pp_next:
        pop     hl
        inc     hl
        inc     hl
        inc     e
        pop     bc
        djnz    pp_pair
        pop     ix
        ret

;; u8 *plate_dec(u16 v, u8 *d) - HL = v, DE = d: цифры кодами шрифта 3x5
;; (0..9) без ведущих нулей, вычитаниями; в DE - за последней.
_plate_dec::
        xor     a
        ld      (pd_any), a
        ld      bc, #-10000
        call    pd_digit
        ld      bc, #-1000
        call    pd_digit
        ld      bc, #-100
        call    pd_digit
        ld      bc, #-10
        call    pd_digit
        ld      a, l
        ld      (de), a
        inc     de
        ret
pd_digit:
        ld      a, #-1
pd_sub:
        inc     a
        add     hl, bc
        jr      c, pd_sub
        sbc     hl, bc
        ld      c, a
        ld      a, (pd_any)
        or      c
        ret     z
        ld      (pd_any), a
        ld      a, c
        ld      (de), a
        inc     de
        ret

;; void ui_puts6(const char *s) - HL = строка. До нуля или ui6_max символов
;; с пикселя ui6_x. Рисует поверх (OR): поле под текстом очищает
;; вызывающий. Сдвиг глифа одинаков для всех строк символа, поэтому
;; подпрограмма сдвига выбирается один раз на символ: до 4 - вправо,
;; 5..7 - влево на 8 - сдвиг.
_ui_puts6::
puts_next:
        ld      a, (_ui6_max)
        or      a
        ret     z
        dec     a
        ld      (_ui6_max), a
        ld      a, (hl)
        or      a
        ret     z
        inc     hl
        push    hl

        ; DE = строка 1 глифа
        ld      e, a
        ld      d, #>_fw_font

        ; подпрограмма сдвига для x & 7
        ld      a, (_ui6_x)
        and     #7
        add     a, a
        ld      l, a
        ld      h, #0
        ld      bc, #sh_tab
        add     hl, bc
        ld      a, (hl)
        inc     hl
        ld      h, (hl)
        ld      l, a
        ld      (puts_fn), hl

        ; HL = адрес строки 1 знакоместа: 0x41 | row & 0x18, (row & 7) << 5 | x >> 3
        ld      a, (_ui6_row)
        ld      c, a
        and     #0x18
        or      #0x41
        ld      h, a
        ld      a, c
        and     #7
        rrca
        rrca
        rrca
        ld      l, a
        ld      a, (_ui6_x)
        rrca
        rrca
        rrca
        and     #0x1f
        or      l
        ld      l, a

        ld      b, #FONT_LINES
puts_line:
        ld      a, (de)
        inc     d
        or      a
        jr      z, puts_skip
        ld      c, #0
puts_fn = . + 1
        call    0
puts_skip:
        inc     h
        djnz    puts_line

        ld      a, (_ui6_x)
        add     a, #6
        ld      (_ui6_x), a
        pop     hl
        jr      puts_next

;; Сдвиг глифа A и OR в (HL), (HL+1). Вправо: A - старший байт, C - младший.
sh4:    srl     a
        rr      c
sh3:    srl     a
        rr      c
sh2:    srl     a
        rr      c
sh1:    srl     a
        rr      c
sh0:    or      (hl)
        ld      (hl), a
        inc     l
        ld      a, c
        or      (hl)
        ld      (hl), a
        dec     l
        ret
;; Влево на 8 - сдвиг: C - старший байт, A - младший.
sh5:    sla     a
        rl      c
sh6:    sla     a
        rl      c
sh7:    sla     a
        rl      c
        inc     l
        or      (hl)
        ld      (hl), a
        dec     l
        ld      a, c
        or      (hl)
        ld      (hl), a
        ret

sh_tab: .dw     sh0, sh1, sh2, sh3, sh4, sh5, sh6, sh7

;; void ui_chips_shift(char c, u8 mask) - A = символ, L = бит его столбца:
;; строка чипов (CHIP_ROW, CHIP_COL, CHIP_COLS в ui.c) на пиксель влево,
;; справа, в x = 221, входит столбец символа. Около 3000 тактов.
CHIPS_LAST .equ 0x4100 + 3 * 32 + 27    ; строка точек 1, последнее знакоместо
CHIPS_COLS .equ 19
_ui_chips_shift::
        ld      e, a
        ld      d, #>_fw_font
        ld      c, l
        ld      hl, #CHIPS_LAST
        ld      b, #FONT_LINES
cs_line:
        ld      l, #<CHIPS_LAST
        ld      a, (de)
        inc     d
        and     c
        sla     (hl)                    ; перенос - точка в знакоместо левее
        inc     a
        dec     a                       ; Z по A, перенос прежний
        jr      z, cs_roll
        set     2, (hl)
cs_roll:
        .rept   CHIPS_COLS - 1
        dec     l
        rl      (hl)
        .endm
        inc     h
        djnz    cs_line
        ret

;; void row_copy(u8 dst, u8 src) - A = dst, L = src, строки знакомест: точки
;; строк 1..7 и цвет знакомест 1..30. Цвет строки один на всю: пишется,
;; только если другой. Около 4000 тактов.
_row_copy::
        ld      h, a
        ld      a, l
        call    row_line
        ld      a, h
        ld      h, d
        ld      l, e                    ; HL - src
        call    row_line                ; DE - dst
        push    hl
        push    de
        ld      a, h
        call    row_attr_hi
        ld      h, a
        ld      a, d
        call    row_attr_hi
        ld      d, a
        ld      c, (hl)
        ld      a, (de)
        cp      c
        jr      z, rc_dots
        ld      a, c
        ld      b, #LINE_BYTES
rc_attr:
        ld      (de), a
        inc     e
        djnz    rc_attr
rc_dots:
        pop     de
        pop     hl
rc_line:
        .rept   LINE_BYTES
        ldi
        .endm
        ld      a, l
        sub     #LINE_BYTES
        ld      l, a
        ld      a, e
        sub     #LINE_BYTES
        ld      e, a
        inc     h
        inc     d
        ld      a, h
        and     #7
        jp      nz, rc_line
        ret

;; A - строка знакомест: DE - её строка точек 1, знакоместо 1.
row_line:
        ld      e, a
        and     #0x18
        or      #0x41
        ld      d, a
        ld      a, e
        and     #7
        rrca
        rrca
        rrca
        or      #LINE_COL
        ld      e, a
        ret

;; A - старший байт адреса точек: старший байт атрибутов, младший тот же.
row_attr_hi:
        rrca
        rrca
        rrca
        and     #3
        or      #0x58
        ret

;; void ui_line6(u8 row, u8 n) - A = строка знакомест, L = сколько символов
;; в ui6_buf (до 40). Строки точек 1..7 знакомест 1..30, текст с x = 8.
;;
;; Каждый байт пишется один раз, сразу итоговым: старое содержимое не
;; стирается заранее и пустая строка на экране не появляется. Четыре
;; символа - ровно три байта: символ 0 с бита 7 байта 0, символ 1 с бита 1
;; (биты 1..0 байта 0 и 7..5 байта 1), символ 2 с бита 3 (3..0 байта 1 и
;; бит 7 байта 2), символ 3 с бита 5. Сдвиг - циклический, биты 2..0 глифа
;; нулевые, поэтому маска нужна только на разрезанных символах.
;;
;; ui6_ext = 1: n знаков - только имя, за ним нули до знака 36 и группа
;; знаков 36..39 из ui6_buf (колонка расширения); флаг гасится.
_ui_line6::
        push    ix
        push    iy
        ld      c, a

        ; добить пробелами до кратного 4: группа - всегда 4 символа
        ld      e, l
        ld      d, #0
        ld      hl, #_ui6_buf
        add     hl, de
line_pad:
        ld      a, e
        and     #3
        jr      z, line_padded
        ld      (hl), #0x20
        inc     hl
        inc     e
        jr      line_pad
line_padded:
        ld      a, e
        rrca
        rrca
        ld      (line_groups), a        ; групп 0..10
        ld      b, a
        add     a, a
        add     a, b
        neg
        add     a, #LINE_BYTES
        ld      hl, #_ui6_ext
        sub     (hl)
        sub     (hl)
        sub     (hl)
        ld      (line_tail), a          ; 30 - 3 * групп, с колонкой ещё - 3

        ; DE = строка точек 1, знакоместо 1
        ld      a, c
        and     #0x18
        or      #0x41
        ld      d, a
        ld      (line_hi), a
        ld      a, c
        and     #7
        rrca
        rrca
        rrca
        or      #LINE_COL
        ld      e, a

        ld      ix, #_ui6_buf
        call    line_groups_draw

        ; хвост нулями до конца строки или до колонки
        ld      a, (line_tail)
        or      a
        jr      z, line_ext
        ld      c, a
        ld      a, (line_hi)
        ld      d, a
        call    zero_rows
line_ext:
        ld      a, (_ui6_ext)
        or      a
        jr      z, line_done
        ; Колонка: E за нулями, группа знаков 36..39.
        xor     a
        ld      (_ui6_ext), a
        ld      a, (line_tail)
        add     a, e
        ld      e, a
        ld      ix, #_ui6_buf + 36
        ld      a, #1
        ld      (line_groups), a
        call    line_groups_draw
line_done:
        pop     iy
        pop     ix
        ret

;; (line_groups) групп по 4 знака из IX в строку точек 1..7 с E (строка 1 -
;; line_hi); E на выходе - за последней группой. Портит A, B, C, D, HL, IX.
line_groups_draw:
        ld      a, (line_groups)
        or      a
        ret     z
line_group:
        ld      a, (line_hi)
        ld      d, a
line_font:
        ld      h, #>_fw_font
line_glyph:
        ld      l, 0(ix)
        ld      c, (hl)
        ld      l, 1(ix)
        ld      a, (hl)
        rlca
        rlca
        ld      b, a
        and     #0x03
        or      c
        ld      (de), a
        inc     e
        ld      a, b
        and     #0xE0
        ld      c, a
        ld      l, 2(ix)
        ld      a, (hl)
        rrca
        rrca
        rrca
        rrca
        ld      b, a
        and     #0x0F
        or      c
        ld      (de), a
        inc     e
        ld      a, b
        and     #0x80
        ld      c, a
        ld      l, 3(ix)
        ld      a, (hl)
        rrca
        rrca
        or      c
        ld      (de), a
        dec     e
        dec     e
        inc     h
        inc     d
        ld      a, d
        and     #7
        jr      nz, line_glyph          ; после строки 7 - снова 0

        inc     e
        inc     e
        inc     e
        ld      bc, #4
        add     ix, bc
        ld      hl, #line_groups
        dec     (hl)
        jp      nz, line_group
        ret

;; Строки точек 1..7 знакоместа: C байт нулями с DE (D - строка 1). E на
;; выходе прежний. Запись развёрнута: 11 тактов на байт; вход в серию - за
;; C пар команд до её конца. Портит A, B, C, D, HL, IY.
zero_rows:
        ld      a, c
        add     a, a
        ld      c, a
        ld      b, #0
        ld      hl, #zero_end
        or      a
        sbc     hl, bc
        push    hl
        pop     iy
        ld      b, e
zero_line:
        xor     a
        call    zero_iy
        ld      e, b
        inc     d
        ld      a, d
        and     #7
        jr      nz, zero_line
        ret
zero_iy:
        jp      (iy)
        .rept   LINE_BYTES
        ld      (de), a
        inc     e
        .endm
zero_end:
        ret
