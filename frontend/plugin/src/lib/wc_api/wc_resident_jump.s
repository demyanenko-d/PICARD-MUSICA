        .module wc_resident_jump
        .area _CODE
        .globl _wc_resident_jump
_wc_resident_jump::
        ex      de, hl                  ; HL = addr (из DE, 2-й аргумент)
        ; A = page (1-й аргумент, уже в A)
        jp      0x6020                  ; переход в резидент, возврата нет
