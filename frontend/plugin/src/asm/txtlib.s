;------------------------------------------------------------------------------
; txtlib.s - буферы строк на Z80, ABI под прототипы inc/txtlib.h.
;
; Буфер: buf[0] = ёмкость, buf[1] = длина, buf[2..] = символы.
;
; sdcccall(1): 1-й ptr/u16 -> HL, 2-й ptr/u16 -> DE, 1-й u8 -> A, 2-й u8
; при первом u8 -> L, остальное на стек (чистит вызванный).
; Возврат u8 -> A, u16 -> HL.
;------------------------------------------------------------------------------

        .module txtlib_mod

        .globl  _buf_append_str
        .globl  _buf_append_char
        .globl  _buf_append_u8_hex
        .globl  _buf_append_u16_dec
        .globl  _buf_append_u32_dec
        .globl  _buf_append_mmss
        .globl  _print_line

        .globl  _wc_prsrw_attr

        .area   _CODE

;----------------------------------------------------------------------
; Полубайт (0-15 в A) -> символ ASCII ('0'-'F') в A
;----------------------------------------------------------------------
_nib2asc:
        cp      a, #10
        jr      c, 001$
        add     a, #7
001$:   add     a, #0x30
        ret

;======================================================================
; uint8_t buf_append_str(char *buf, const char *src)
;   HL=buf  DE=src  ->  A=добавлено     (параметров на стеке нет)
;======================================================================
_buf_append_str::
        ld      c, (hl)                 ; C = max
        inc     hl
        ld      b, (hl)                 ; B = curlen
        ld      a, c
        sub     a, b                    ; A = остаток места
        jr      z, bas_z
        jr      c, bas_z
        push    hl                      ; сохранить &buf[1]
        ld      c, a                    ; C = остаток места
        inc     hl                      ; HL -> buf[2]
        ld      a, b
        add     a, l
        ld      l, a
        jr      nc, bas_nc
        inc     h
bas_nc: ld      b, #0                   ; B = добавлено
bas_lp: ld      a, (de)
        or      a, a
        jr      z, bas_dn
        ld      (hl), a
        inc     hl
        inc     de
        inc     b
        dec     c
        jr      nz, bas_lp
bas_dn: pop     hl                      ; &buf[1]
        ld      a, (hl)
        add     a, b
        ld      (hl), a
        ld      a, b
        ret
bas_z:  xor     a, a
        ret

;======================================================================
; uint8_t buf_append_char(char *buf, char c)
;   HL=buf  стек: c(1)  ->  A=0|1      1 байт со стека снимает функция
;======================================================================
_buf_append_char::
        push    ix
        ld      ix, #0
        add     ix, sp
        ; 4(ix) = c
        ld      c, (hl)                 ; max
        inc     hl
        ld      a, (hl)                 ; curlen
        cp      a, c
        jr      nc, bac_f
        ld      e, a
        inc     a
        ld      (hl), a                 ; buf[1]++
        inc     hl                      ; -> buf[2]
        ld      a, e
        add     a, l
        ld      l, a
        jr      nc, bac_nc
        inc     h
bac_nc: ld      a, 4 (ix)
        ld      (hl), a
        ld      a, #1
        jr      bac_r
bac_f:  xor     a, a
bac_r:  pop     ix
        pop     hl
        inc     sp                      ; пропустить c (1 байт)
        jp      (hl)

;======================================================================
; uint8_t buf_append_u8_hex(char *buf, uint8_t val)
;   HL=buf  стек: val(1)  ->  A=0|2    1 байт со стека снимает функция
;======================================================================
_buf_append_u8_hex::
        push    ix
        ld      ix, #0
        add     ix, sp
        ; 4(ix) = val
        ld      c, (hl)                 ; max
        inc     hl
        ld      a, c
        sub     a, (hl)                 ; остаток места
        cp      a, #2
        jr      c, bh8_f
        ld      b, (hl)                 ; curlen
        ld      a, b
        add     a, #2
        ld      (hl), a                 ; buf[1] += 2
        inc     hl
        ld      a, b
        add     a, l
        ld      l, a
        jr      nc, bh8_nc
        inc     h
bh8_nc: ld      a, 4 (ix)
        rrca
        rrca
        rrca
        rrca
        and     a, #0x0F
        call    _nib2asc
        ld      (hl), a
        inc     hl
        ld      a, 4 (ix)
        and     a, #0x0F
        call    _nib2asc
        ld      (hl), a
        ld      a, #2
        jr      bh8_r
bh8_f:  xor     a, a
bh8_r:  pop     ix
        pop     hl
        inc     sp
        jp      (hl)

;----------------------------------------------------------------------
; Общая подпрограмма: вывести одну десятичную цифру.
;   A  = цифра (0-9)
;   B  = счётчик добавленных (0 - вывод не начат, ведущий 0 не пишется)
;   C  = остаток места в буфере
;   IY = куда писать (сдвигается при записи)
;----------------------------------------------------------------------
_emit_digit:
        push    af
        or      a, b                    ; Z, если цифра 0 и вывод не начат
        jr      z, ed_skip
        ld      a, c
        or      a, a
        jr      z, ed_skip              ; нет места
        dec     c
        pop     af
        add     a, #0x30
        ld      0 (iy), a
        inc     iy
        inc     b
        ret
ed_skip:
        pop     af
        ret

;----------------------------------------------------------------------
; Общая подпрограмма: одна десятичная цифра 32-битного числа
; повторным вычитанием 4-байтной константы из данных сразу за CALL.
;
; Вызов:   call _d32_digit
;          .db  lo, b1, b2, hi   ; 32-битное вычитаемое, младший байт первым
;
; Контракт: пишет -3(ix) кадра вызывающего (IX - его кадр), читает 4 байта
; данных сразу за CALL и возвращается за них.
; Вход:  DEHL = 32-битное число, -3(ix) = рабочий байт,
;        B = начат/добавлено, C = остаток места, IY = куда писать
; Выход: DEHL = остаток, цифра выведена через _emit_digit
;----------------------------------------------------------------------
_d32_digit:
        ex      (sp), hl                ; HL = адрес данных за CALL, (SP)=val_lo
        ld      a, (hl)
        ld      (d32c0 + 1), a
        inc     hl
        ld      a, (hl)
        ld      (d32c1 + 1), a
        inc     hl
        ld      a, (hl)
        ld      (d32c2 + 1), a
        inc     hl
        ld      a, (hl)
        ld      (d32c3 + 1), a
        inc     hl                       ; HL за данными = настоящий адрес возврата
        ex      (sp), hl                ; (SP)=настоящий возврат, HL=val_lo восстановлен
        ld      -3 (ix), #0xFF
d32d_lp:inc     -3 (ix)
        push    de
        push    hl
        ld      a, l
d32c0:  sub     a, #0x00                ; подставляется: байт 0 вычитаемого
        ld      l, a
        ld      a, h
d32c1:  sbc     a, #0x00                ; подставляется: байт 1
        ld      h, a
        ld      a, e
d32c2:  sbc     a, #0x00                ; подставляется: байт 2
        ld      e, a
        ld      a, d
d32c3:  sbc     a, #0x00                ; подставляется: байт 3
        ld      d, a
        jr      c, d32d_un
        pop     af
        pop     af
        jr      d32d_lp
d32d_un:pop     hl
        pop     de
        ld      a, -3 (ix)
        jp      _emit_digit             ; переход вместо вызова: ret вернёт за данные

;----------------------------------------------------------------------
; Общее десятичное деление 16 бит: 10000/1000/100/10/единицы.
; Вход _div_10k_ones: все разряды 16 бит (10000..1).
; Вход _div_1k_ones:  без 10000, разряды 1000..1.
; Вход:  DE=число, B=счётчик добавленных, C=остаток места, IY=dst.
; Выход: B обновлён, DE=остаток. A, HL портятся.
;----------------------------------------------------------------------
_div_10k_ones:
        ;-- 10000 (с обратным знаком 0xD8F0) --
        ld      a, #0xFF
_d10k:  inc     a
        ld      hl, #0xD8F0
        add     hl, de
        jr      nc, _d10ke
        ex      de, hl
        jr      _d10k
_d10ke: call    _emit_digit
_div_1k_ones:
        ;-- 1000 (с обратным знаком 0xFC18) --
        ld      a, #0xFF
_d1k:   inc     a
        ld      hl, #0xFC18
        add     hl, de
        jr      nc, _d1ke
        ex      de, hl
        jr      _d1k
_d1ke:  call    _emit_digit
        ;-- 100 (с обратным знаком 0xFF9C) --
        ld      a, #0xFF
_d100:  inc     a
        ld      hl, #0xFF9C
        add     hl, de
        jr      nc, _d100e
        ex      de, hl
        jr      _d100
_d100e: call    _emit_digit
        ;-- 10 (с обратным знаком 0xFFF6) --
        ld      a, #0xFF
_d10:   inc     a
        ld      hl, #0xFFF6
        add     hl, de
        jr      nc, _d10e
        ex      de, hl
        jr      _d10
_d10e:  call    _emit_digit
        ;-- единицы (выводятся всегда) --
        ld      a, c
        or      a, a
        ret     z
        ld      a, e
        add     a, #0x30
        ld      0 (iy), a
        inc     iy
        inc     b
        ret

;======================================================================
; uint8_t buf_append_u16_dec(char *buf, uint16_t val)
;   HL=buf  DE=val  ->  A=добавлено     (параметров на стеке нет)
;======================================================================
_buf_append_u16_dec::
        push    iy
        ld      c, (hl)
        inc     hl
        ld      a, c
        sub     a, (hl)
        jr      z, d16_z
        jr      c, d16_z
        ld      c, a                    ; C = остаток места
        ld      b, (hl)                 ; B = curlen (временно)
        push    hl                      ; сохранить &buf[1]
        inc     hl
        ld      a, b
        add     a, l
        ld      l, a
        jr      nc, d16_nc
        inc     h
d16_nc: push    hl
        pop     iy                      ; IY = dst
        ld      b, #0                   ; B = добавлено/начат
        call    _div_10k_ones
        pop     hl                      ; &buf[1]
        ld      a, (hl)
        add     a, b
        ld      (hl), a
        ld      a, b
        pop     iy
        ret
d16_z:  xor     a, a
        pop     iy
        ret

;======================================================================
; uint8_t buf_append_u32_dec(char *buf, uint32_t val)
;   HL=buf  стек: val(4)  ->  A=добавлено  4 байта со стека снимает функция
;   4(ix)=байт0 (младший)  5(ix)=байт1  6(ix)=байт2  7(ix)=байт3 (старший)
;======================================================================
_buf_append_u32_dec::
        push    ix
        ld      ix, #0
        add     ix, sp
        push    iy                      ; -2,-1(ix)
        push    af                      ; -4,-3(ix) рабочие
        push    af                      ; -6,-5(ix) рабочие
        ; -3(ix) - счётчик цифры разряда
        ld      c, (hl)
        inc     hl
        ld      a, c
        sub     a, (hl)
        jp      z, d32_z
        jp      c, d32_z
        ld      c, a                    ; C = остаток места
        ld      b, (hl)                 ; B = curlen (временно)
        push    hl                      ; сохранить &buf[1] -> -8,-7(ix)
        inc     hl
        ld      a, b
        add     a, l
        ld      l, a
        jr      nc, d32_nc
        inc     h
d32_nc: push    hl
        pop     iy                      ; IY = dst
        ; 32-битное val - в DEHL
        ld      l, 4 (ix)
        ld      h, 5 (ix)
        ld      e, 6 (ix)
        ld      d, 7 (ix)
        ld      b, #0                   ; B = добавлено/начат
        ;-- 10^9 .. 10^4 общей подпрограммой: старший разряд 10^9, цифра не больше 4 --
        call    _d32_digit
        .db     0x00, 0xCA, 0x9A, 0x3B  ; 1,000,000,000
        call    _d32_digit
        .db     0x00, 0xE1, 0xF5, 0x05  ; 100,000,000
        call    _d32_digit
        .db     0x80, 0x96, 0x98, 0x00  ; 10,000,000
        call    _d32_digit
        .db     0x40, 0x42, 0x0F, 0x00  ; 1,000,000
        call    _d32_digit
        .db     0xA0, 0x86, 0x01, 0x00  ; 100,000
        call    _d32_digit
        .db     0x10, 0x27, 0x00, 0x00  ; 10,000
        ;-- остаток < 10000 помещается в HL, переносим в DE --
        ex      de, hl
        call    _div_1k_ones
        pop     hl                      ; &buf[1]
        ld      a, (hl)
        add     a, b
        ld      (hl), a
        ld      a, b                    ; возвращаемое значение
d32_exit:
        ; снять локальные, восстановить, снять 4 байта параметров
        pop     de                      ; снять -6,-5
        pop     de                      ; снять -4,-3
        pop     iy
        pop     ix
        pop     hl                      ; адрес возврата
        pop     de                      ; пропустить val, младшие байты
        pop     de                      ; пропустить val, старшие байты
        jp      (hl)
d32_z:  xor     a, a
        jr      d32_exit

;======================================================================
; void print_line(wc_window_t *win, uint8_t y, const char *buf,
;                 uint8_t attr)
;   HL=win  стек: y(1) buf(2) attr(1)  4 байта со стека снимает функция
;   Печатает buf и добивает пробелами до ширины содержимого окна.
;======================================================================
_print_line::
        push    ix
        ld      ix, #0
        add     ix, sp
        ; 4(ix)=y  5,6(ix)=buf  7(ix)=attr
        push    af                      ; -2,-1(ix): cw в -1, slen в -2
        push    hl                      ; -4,-3(ix): win
        ;-- cw = get_content_width(win) --
        ld      de, #4
        add     hl, de
        ld      a, (hl)
        or      a, a
        jr      nz, pl_nz
        ld      a, #96
pl_nz:  sub     a, #4
        ld      -1 (ix), a
        ;-- slen = buf[1] --
        ld      l, 5 (ix)
        ld      h, 6 (ix)
        inc     hl
        ld      a, (hl)
        ld      -2 (ix), a
        ;-- print_len = min(slen, cw) --
        cp      a, -1 (ix)
        jr      c, pl_min
        ld      a, -1 (ix)
pl_min: ld      c, a                    ; C = print_len
        ;-- первый wc_prsrw_attr(win, data, y, 2, print_len, attr) --
        ld      a, 7 (ix)
        push    af
        inc     sp
        ld      b, #0
        push    bc
        ld      h, #2
        ld      l, 4 (ix)
        push    hl
        ; DE = buf + 2
        ld      a, 5 (ix)
        add     a, #2
        ld      e, a
        ld      a, 6 (ix)
        adc     a, #0
        ld      d, a
        ; HL = win
        ld      l, -4 (ix)
        ld      h, -3 (ix)
        call    _wc_prsrw_attr
        ;-- нужно ли добивать? --
        ld      a, -2 (ix)
        cp      a, -1 (ix)
        jr      nc, pl_done
        ; pad = cw - slen
        ld      a, -1 (ix)
        sub     a, -2 (ix)
        ld      c, a
        ; Заполнить buf[2..2+pad-1] пробелами 0x20
        ld      l, 5 (ix)
        ld      h, 6 (ix)
        inc     hl
        inc     hl                      ; HL = &buf[2]
        ld      b, c                    ; B = число пробелов
        ld      a, #0x20
pf_fill:ld      (hl), a
        inc     hl
        djnz    pf_fill                 ; B=0 после цикла
        ;-- второй wc_prsrw_attr(win, &buf[2], y, 2+slen, pad, attr) --
        ld      a, 7 (ix)
        push    af
        inc     sp
        push    bc                      ; len=pad (B=0, C=pad)
        ld      a, -2 (ix)
        add     a, #2
        ld      h, a                    ; x = 2 + slen
        ld      l, 4 (ix)              ; y
        push    hl
        ld      e, 5 (ix)
        ld      d, 6 (ix)
        inc     de
        inc     de                      ; DE = &buf[2]
        ld      l, -4 (ix)
        ld      h, -3 (ix)
        call    _wc_prsrw_attr
pl_done:
        ld      sp, ix
        pop     ix
        pop     hl
        pop     af
        pop     af                      ; снять 4 байта параметров
        jp      (hl)

;----------------------------------------------------------------------
; buf_append_mmss(buf, sec) - дописать "MM:SS" (5 символов) в буфер
;
; sdcccall(1):  HL = buf,  DE = sec (uint16_t, 0..5999)
; Без деления, циклы вычитания.
;
; IX обязан вернуться в целости: SDCC держит в нём кадр вызывающей
; функции (___sdcc_enter_ix). Остальные подпрограммы файла его сохраняют.
;----------------------------------------------------------------------
_buf_append_mmss:
        push    ix              ; кадр вызывающего - вернуть в целости
        push    hl
        pop     ix              ; IX = buf
        ; DE = всего секунд. Деление на 60 вычитанием -> B=минуты, E=секунды
        ld      b, #0
mmss_d60:
        ld      a, e
        sub     a, #60
        ld      c, a
        ld      a, d
        sbc     a, #0
        jr      c, mmss_d60_done
        ld      d, a
        ld      e, c
        inc     b
        jr      mmss_d60
mmss_d60_done:
        ; B = минуты, E = секунды
        push    de              ; сохранить секунды (mmss_2dig портит DE)
        ld      a, b
        call    mmss_2dig       ; дописывает 2 цифры из A
        ; Дописать ':'
        ld      a, 1 (ix)
        ld      c, a
        ld      b, #0
        inc     a
        ld      1 (ix), a
        push    ix
        pop     hl
        add     hl, bc
        inc     hl              ; пропустить buf[0] (max)
        inc     hl              ; пропустить buf[1] (len)
        ld      (hl), #0x3A     ; ':'
        ; Дописать секунды
        pop     de              ; вернуть E = секунды
        ld      a, e
        call    mmss_2dig
        pop     ix              ; вернуть кадр вызывающего
        ret

; Подпрограмма: дописать 2 цифры ASCII из A (0..99) в буфер по IX
; Портит A, B, C, DE, HL
mmss_2dig:
        ld      c, #0x30        ; цифра десятков = '0'
mmss_t10:
        sub     a, #10
        jr      c, mmss_t10_done
        inc     c
        jr      mmss_t10
mmss_t10_done:
        add     a, #10          ; отменить последнее вычитание
        add     a, #0x30        ; единицы -> ASCII
        ld      b, a            ; сохранить единицы
        ; Дописать десятки (C), затем единицы (B)
        ld      a, 1 (ix)       ; len
        ld      l, a
        ld      h, #0
        add     a, #2
        ld      1 (ix), a       ; len += 2
        push    ix
        pop     de              ; DE = начало буфера
        add     hl, de
        inc     hl              ; пропустить buf[0] (max)
        inc     hl              ; пропустить buf[1] (len)
        ld      (hl), c         ; десятки
        inc     hl
        ld      (hl), b         ; единицы
        ret
