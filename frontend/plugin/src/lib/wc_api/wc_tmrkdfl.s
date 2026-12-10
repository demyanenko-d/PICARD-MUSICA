        .module wc_tmrkdfl
        .area _CODE
WC_ENTRY = 0x6006
        .globl _wc_tmrkdfl
_wc_tmrkdfl::
        push    ix
        push    hl                      ; сохранить panel (HL = 1-й аргумент)
        push    de                      ; сохранить filenum (DE = 2-й аргумент)
        ld      ix, #0
        add     ix, sp
        ld      e, 8(ix)
        ld      d, 9(ix)                ; DE = namebuf (со стека)
        ld      l, 0(ix)
        ld      h, 1(ix)                ; HL = filenum (из сохранённого DE)
        exx
        ld      l, 2(ix)
        ld      h, 3(ix)                ; HL = panel (из сохранённого HL)
        push    hl
        pop     ix                      ; IX = panel
        exx                             ; HL=filenum, DE=namebuf
        ld      a, #0x36
        call    WC_ENTRY
        pop     de                      ; снять сохранённый filenum
        pop     hl                      ; снять сохранённый panel
        pop     ix
        ; 2 байта (namebuf) со стека снимает функция
        pop     hl
        inc     sp
        inc     sp
        jp      (hl)
