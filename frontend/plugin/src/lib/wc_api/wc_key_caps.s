        .module wc_key_caps
        .area _CODE
WC_ENTRY = 0x6006
        .globl _wc_key_caps
_wc_key_caps::
        push    ix
        ld      a, #0x2C
        call    WC_ENTRY
        pop     ix
        ; WC отдаёт клавишу флагом Z (NZ - нажата), в A мусор: переводим в 0/1.
        ld      a, #0x00
        ret     z
        inc     a
        ret
