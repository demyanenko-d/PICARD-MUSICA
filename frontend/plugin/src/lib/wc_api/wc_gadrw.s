        .module wc_gadrw
        .area _CODE
WC_ENTRY = 0x6006
        .globl _wc_gadrw
_wc_gadrw::
        push    ix
        push    hl                      ; сохранить win (HL = 1-й аргумент)
        ld      ix, #0
        add     ix, sp
        ld      d, 6(ix)                ; D = y
        ld      e, 7(ix)                ; E = x
        ld      l, 0(ix)
        ld      h, 1(ix)                ; HL = win
        push    hl
        pop     ix                      ; IX = win
        ld      a, #0x05
        call    WC_ENTRY                ; HL = адрес результата
        ex      de, hl                  ; DE = результат (sdcccall(1): uint16)
        pop     hl                      ; снять сохранённый win (через HL, DE не трогать)
        pop     ix                      ; вернуть IX вызывающего
        ; 2 байта (y+x) со стека снимает функция; DE - возвращаемое значение, не трогать
        pop     hl                      ; HL = адрес возврата
        inc     sp
        inc     sp                      ; снять y(1)+x(1)
        jp      (hl)                    ; возврат, DE = результат
