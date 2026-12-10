        .module wc_load256
        .area _CODE
WC_ENTRY = 0x6006
        .globl _wc_load256
_wc_load256::
        push    ix
        ld      ix, #0
        add     ix, sp
        ld      b, 4(ix)                ; B = blocks (1 байт на стеке)
        ; HL = dest (уже в HL)
        ld      a, #0x3C
        call    WC_ENTRY
        pop     ix
        pop     hl                      ; HL = адрес возврата
        inc     sp                      ; снять 1-байтный аргумент blocks
        jp      (hl)                    ; возврат (аргумент со стека снимает функция)
