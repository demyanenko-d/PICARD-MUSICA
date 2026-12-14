        .module wc_key
        .area _CODE
WC_ENTRY = 0x6006
        .globl _wc_key
; u8 wc_key(u8 fn): опрос клавиши функцией WC fn (номер в A по sdcccall 1).
_wc_key::
        push    ix
        call    WC_ENTRY
        pop     ix
        ; WC отдаёт клавишу флагом Z (NZ - нажата), в A мусор: переводим в 0/1.
        ld      a, #0x00
        ret     z
        inc     a
        ret
