        .module wc_load512
        .area _CODE
WC_ENTRY = 0x6006
        .globl _wc_load512
_wc_load512::
        push    ix
        ld      ix, #0
        add     ix, sp
        ld      b, 4(ix)                ; B = blocks (1 байт на стеке)
        ; HL = dest (sdcccall(1): первый uint16 -> HL)
        ld      a, #0x30
        call    WC_ENTRY
        pop     ix
        pop     hl                      ; HL = адрес возврата
        inc     sp                      ; снять 1-байтный аргумент blocks
        jp      (hl)                    ; возврат (аргумент со стека снимает функция)
