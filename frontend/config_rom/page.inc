;; page.inc - страница конфигуратора глазами машины: экран-терминал.
;;
;; Смещения - из backend/setup/ui/config_term.h платы: obj/config_term.inc
;; выдаёт генератор mkcdefs. Порядок байт у обоих младшим вперёд.

        .include "obj/config_term.inc"

PAGE            .equ    0x2000
TM_CHARS        .equ    PAGE + TM_CHARS_AT
TM_ATTRS        .equ    PAGE + TM_ATTRS_AT
TM_STARTS       .equ    PAGE + TM_STARTS_AT     ; счётчик стартов: пишет только ПЗУ
