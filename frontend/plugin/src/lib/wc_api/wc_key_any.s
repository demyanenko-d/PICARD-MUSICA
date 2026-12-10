        .module wc_key_any
        .area _CODE
WC_ENTRY = 0x6006
        .globl _wc_key_any
_wc_key_any::
        push    ix
        ld      a, #0x2D
        call    WC_ENTRY
        pop     ix
        ; WC отдаёт клавишу флагом Z (NZ - нажата), в A мусор: переводим в 0/1.
        ld      a, #0x00
        ret     z
        inc     a
        ret
