        .module wc_key_tab
        .area _CODE
WC_ENTRY = 0x6006
        .globl _wc_key_tab
_wc_key_tab::
        push    ix
        ld      a, #0x15
        call    WC_ENTRY
        pop     ix
        ; WC отдаёт клавишу флагом Z (NZ - нажата), в A мусор: переводим в 0/1.
        ld      a, #0x00
        ret     z
        inc     a
        ret
