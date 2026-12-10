        .module wc_txtpr
        .area _CODE
WC_ENTRY = 0x6006
        .globl _wc_txtpr
_wc_txtpr::
        push    ix              ; (1) сохранить IX вызывающего
        push    hl              ; (2) сохранить указатель win (HL = 1-й аргумент)
        push    de              ; (3) сохранить указатель str (DE = 2-й аргумент)
        ld      ix, #0
        add     ix, sp
        ld      d, 9(ix)        ; D = x (второй байт на стеке)
        ld      e, 8(ix)        ; E = y
        ld      l, 0(ix)
        ld      h, 1(ix)        ; HL = указатель str
        exx                     ; в теневых: HL'=str, D'=x, E'=y
        ld      l, 2(ix)
        ld      h, 3(ix)        ; HL = указатель win
        push    hl
        pop     ix              ; IX = указатель win
        exx                     ; вернуть HL=str, D=x, E=y
        ld      a, #0x0B
        call    WC_ENTRY
        ld      a, d            ; A = возврат: следующий Y
        pop     de              ; (3) вернуть DE
        pop     hl              ; (2) вернуть HL
        pop     ix              ; (1) вернуть IX
        pop     hl              ; HL = адрес возврата
        inc     sp              ; } снять push bc вызывающего (2 байта: y, x)
        inc     sp              ; }
        jp      (hl)            ; возврат (аргументы со стека снимает функция)
