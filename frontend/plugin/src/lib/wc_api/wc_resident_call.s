        .module wc_resident_call
        .area _CODE
        .globl _wc_resident_call
_wc_resident_call::
        ex      de, hl                  ; HL = addr (из DE, 2-й аргумент)
        ; A = page (1-й аргумент, уже в A)
        call    0x6028                  ; вызов резидента, возврат сюда
        ret
