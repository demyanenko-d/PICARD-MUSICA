;; dirsort.s - сортировка списка каталога: каталоги вперёд, дальше по
;; имени без учёта регистра (латиница и CP866).
;;
;; Сортируются указатели области _fat_tab_dir в странице каталога (её
;; включает вызывающий): восемь байт - место записи, класс и ключ из 5
;; знаков имени в одном регистре (z80_fw/dir.s). Сравнение - только класс
;; и ключ, шесть байт на месте; в страницы данных оно не ходит.
;;
;; Уровни. Отрезок сортируется по классу и ключу; указатели, у которых они
;; равны, идут подряд - группа. Группе из двух и более записей, чьи имена
;; в ключе не кончились, ключи строятся заново по следующим 5 знакам
;; (_fat_tab_keys), и она сортируется так же. Все новые ключи группы равны
;; - сортировать нечего, сразу следующие 5 знаков: общее начало имён любой
;; длины стоит одного построения ключей на 5 знаков. Группы идут слева
;; направо: ключи правее текущей ещё уровня родителя, левее - уже не
;; нужны. После сортировки ключи - черновик.
;;
;; Отрезок: сначала проход вставками с шагом 1 с запасом копий указателя -
;; EARLY_INIT и ещё по EARLY_RATE за каждый пройденный указатель, но не
;; больше EARLY_MAX (одна вставка - не дольше кадра). На этом кончается
;; упорядоченный и почти упорядоченный список; запас вышел - проход
;; брошен, дальше шаги Шелла (Сьюра).
;;
;; У области 1 указатели идут от конца страницы вниз: по адресам список
;; обратный, и исход сравнения обратный (ds_flip1, ds_flip2).
;;
;; Раз в кадр (по _fw_ticks) - _dir_sort_tick приложения: плату надо
;; обслуживать изнутри. Он вправе переключать страницы, но обязан вернуть
;; страницу каталога. Кадр проверяется раз в 32 указателя и между
;; построениями ключей.

        .module dirsort
        .globl  _dir_sort_ptrs
        .globl  _dir_sort_rekey
        .globl  _fw_ticks
        .globl  _dir_sort_tick
        .globl  _fat_tab_dir
        .globl  _fat_tab_keys
        .globl  _fat_key_diff

SLOT      .equ  8               ; байт на указатель
SLOT_MASK .equ  0x100 - SLOT    ; младший байт адреса указателя
KEY_OFS   .equ  2               ; класс, за ним ключ
KEY_LEN   .equ  5
KEY_LAST  .equ  KEY_OFS + KEY_LEN       ; последний знак ключа
DEPTH_MAX .equ  250             ; имя до 255 знаков: глубже ключей нет
LEVELS    .equ  DEPTH_MAX / KEY_LEN + 1
KEY_CHUNK .equ  32              ; ключей между проверками кадра: 256 байт
EARLY_INIT .equ 32              ; ранний проход: копий указателя в запасе
EARLY_RATE .equ 2               ; и столько за каждый пройденный указатель
EARLY_MAX .equ  256             ; но не больше
SHELL_CAP .equ  0x7FF8          ; запас без предела: больше, чем копий в отрезке
OP_CCF    .equ  0x3F
OP_CALL   .equ  0xCD
OP_LD_BC  .equ  0x01

        .area   _DATA
ds_rekey:     .ds   1           ; 1 - ключи устарели: построить с начала имён
ds_base:      .ds   2           ; первый указатель отрезка по адресу
ds_end:       .ds   2           ; за последним
ds_n8:        .ds   2           ; длина отрезка в байтах
ds_tmp:       .ds   SLOT        ; вынутый указатель
dl_hi:        .ds   2           ; конец отрезка уровня
dl_g0:        .ds   2           ; начало группы
dl_depth:     .ds   1           ; с какого знака имени ключи уровня
dl_sp:        .ds   2           ; вершина стека уровней
dl_stack:     .ds   3 * LEVELS  ; отрезки родителей: конец (2), глубина (1)

        .area   _CODE

;; void dir_sort_ptrs(u16 n) - HL = число записей, 2 <= n <= 2047. Ключи -
;; с укладки записей: список ещё не сортировали.
;; void dir_sort_rekey(u16 n) - то же, но ключи устарели (список
;; сортировали и дочитали): сначала построить их с начала имён.
_dir_sort_rekey::
        ld      a, #1
        jr      dsp_go
_dir_sort_ptrs::
        xor     a
dsp_go:
        ld      (ds_rekey), a
        add     hl, hl
        add     hl, hl
        add     hl, hl
        ex      de, hl                  ; DE = n * 8
        ld      hl, #0xC000
        ld      a, (_fat_tab_dir)
        or      a
        jr      z, dsp_set              ; A = 0: nop
        ld      hl, #0xFFF8
        sbc     hl, de
        ld      a, #OP_CCF
dsp_set:
        ld      (ds_flip1), a
        ld      (ds_flip2), a
        ex      de, hl
        add     hl, de
        ex      de, hl                  ; HL - первый указатель, DE - за последним
        xor     a
        ld      (dl_depth), a
        ld      bc, #dl_stack
        ld      (dl_sp), bc

;; Уровень: HL - первый указатель отрезка, DE - за последним.
dl_level:
        ld      (ds_base), hl
        ld      (ds_end), de
        call    dl_set_hi
dl_keyed:
        ld      hl, #ds_rekey
        ld      a, (dl_depth)
        ld      c, a
        or      (hl)
        jr      z, dl_sort              ; начало имён, ключи свежие
        ld      (hl), #0
        push    bc
        call    dl_keys
        pop     bc
        ld      a, c
        or      a
        jr      z, dl_sort              ; с начала имён в отрезке разные классы
        ld      a, (_fat_key_diff)
        or      a
        jr      nz, dl_sort
        ;; Все ключи отрезка равны: сортировать нечего. Имена не кончились -
        ;; сразу следующие знаки.
        ld      a, c
        cp      #DEPTH_MAX
        jp      nc, dl_pop
        ld      hl, (ds_base)
        ld      de, #KEY_LAST
        add     hl, de
        ld      a, (hl)
        or      a
        jp      z, dl_pop
        ld      a, c
        add     a, #KEY_LEN
        ld      (dl_depth), a
        jr      dl_keyed
dl_sort:
        call    ds_sort
        ld      hl, (ds_base)

dl_scan:                        ; HL - первый непросмотренный указатель
        ld      de, (dl_hi)
        ld      a, l
        cp      e
        jr      nz, dl_one
        ld      a, h
        cp      d
        jp      z, dl_pop
dl_one:                         ; HL - указатель: следующий равен ему?
        ld      d, h
        ld      e, l
        ld      a, l
        add     a, #SLOT
        ld      l, a
        call    c, dl_wrap              ; раз в 32 указателя
        ld      a, l
dl_hi_lo = . + 1
        cp      #0
        jr      z, dl_edge
dl_pair:
        inc     e
        inc     e
        inc     l
        inc     l
        ld      b, #KEY_LEN + 1
dl_same:
        ld      a, (de)
        cp      (hl)
        jr      nz, dl_differ
        inc     e
        inc     l
        djnz    dl_same
        ;; Равны: группа с прошлого указателя. L ушёл на SLOT.
        ld      a, l
        sub     #SLOT
        ld      l, a
        ld      a, e
        sub     #SLOT
        ld      e, a
        ld      (dl_g0), de
        jr      dl_run
dl_differ:                      ; одиночная запись
        ld      a, l
        and     #SLOT_MASK
        ld      l, a
        jp      dl_one
dl_edge:                        ; младший байт - как у конца отрезка
        ld      a, h
dl_hi_hi = . + 1
        cp      #0
        jr      nz, dl_pair
        jp      dl_pop

dl_run:                         ; HL - последний указатель группы: следующий - в ней же?
        ld      d, h
        ld      e, l
        ld      a, l
        add     a, #SLOT
        ld      l, a
        call    c, dl_wrap
        ld      bc, (dl_hi)
        ld      a, l
        sub     c
        ld      a, h
        sbc     a, b
        jr      nc, dl_group            ; отрезок кончился
        inc     e
        inc     e
        inc     l
        inc     l
        ld      b, #KEY_LEN + 1
dl_more:
        ld      a, (de)
        cp      (hl)
        jr      nz, dl_last
        inc     e
        inc     l
        djnz    dl_more
        ld      a, l
        sub     #SLOT
        ld      l, a
        jr      dl_run
dl_last:
        ld      a, l
        and     #SLOT_MASK
        ld      l, a
dl_group:                       ; группа [dl_g0, HL), записей не меньше двух
        ex      de, hl
        ;; Пятый знак ключа - ноль: имена кончились в ключе и равны.
        ld      hl, (dl_g0)
        ld      bc, #KEY_LAST
        add     hl, bc
        ld      a, (hl)
        or      a
        jr      z, dl_skip
        ld      a, (dl_depth)
        cp      #DEPTH_MAX
        jr      nc, dl_skip
        ;; Глубже: отрезок родителя и его глубина - в стек уровней.
        ld      c, a
        ld      hl, (dl_sp)
        ld      a, (dl_hi)
        ld      (hl), a
        inc     hl
        ld      a, (dl_hi + 1)
        ld      (hl), a
        inc     hl
        ld      (hl), c
        inc     hl
        ld      (dl_sp), hl
        ld      a, c
        add     a, #KEY_LEN
        ld      (dl_depth), a
        ld      hl, (dl_g0)
        jp      dl_level
dl_skip:
        ex      de, hl
        jp      dl_scan

dl_pop:                         ; отрезок готов: дальше - отрезок родителя
        ld      hl, (dl_sp)
        ld      de, #dl_stack
        or      a
        sbc     hl, de
        ret     z                       ; уровней нет: список упорядочен
        add     hl, de
        dec     hl
        ld      a, (hl)
        ld      (dl_depth), a
        dec     hl
        ld      d, (hl)
        dec     hl
        ld      e, (hl)
        ld      (dl_sp), hl
        ld      hl, (dl_hi)             ; конец готовой группы
        call    dl_set_hi
        jp      dl_scan

;; Конец отрезка уровня DE - в память и в операнды просмотра. Портит A.
dl_set_hi:
        ld      (dl_hi), de
        ld      a, e
        ld      (dl_hi_lo), a
        ld      a, d
        ld      (dl_hi_hi), a
        ret

dl_wrap:
        inc     h
        ;; идём в ds_poll

;; Кадр сменился - тик приложения. Портит только A и флаги.
ds_poll:
        ld      a, (_fw_ticks)
ds_tick = . + 1
        cp      #0                      ; кадр прошлого тика, вписывается
        ret     z
        ld      (ds_tick), a
        push    hl
        push    de
        push    bc
        call    _dir_sort_tick
        pop     bc
        pop     de
        pop     hl
        ret

;; Ключи отрезка [ds_base, ds_end) со знака dl_depth, кусками по
;; KEY_CHUNK; между кусками - проверка кадра.
dl_keys:
        ld      hl, (ds_base)
        ld      c, #1                   ; отрезок новый
dk_chunk:
        ex      de, hl
        ld      hl, (ds_end)
        or      a
        sbc     hl, de                  ; байт осталось
        ret     z
        ld      a, h
        or      a
        ld      a, #KEY_CHUNK
        jr      nz, dk_go
        ld      a, l
        rrca
        rrca
        rrca
dk_go:
        ld      b, a
        ex      de, hl
        ld      a, (dl_depth)
        call    _fat_tab_keys           ; HL - за куском
        call    ds_poll
        ld      c, #0
        jr      dk_chunk

;; Отсортировать [ds_base, ds_end) по классу и ключу.
ds_sort:
        ld      hl, (ds_base)
        ld      a, l
        ld      (ds_lo_lo), a
        ld      a, h
        ld      (ds_lo_hi), a
        ex      de, hl
        ld      hl, (ds_end)
        ld      a, l
        ld      (ds_hi_lo), a
        ld      a, h
        ld      (ds_hi_hi), a
        or      a
        sbc     hl, de
        ld      (ds_n8), hl
        ;; Ранний проход. Запас копий - в BC, в байтах: его убавляют LDI,
        ;; пополняет ds_credit.
        ld      (ds_last), de
        ld      a, #OP_CALL
        ld      (ds_cap), a
        ld      hl, #ds_credit
        ld      (ds_cap + 1), hl
        ld      bc, #EARLY_INIT * SLOT
        ld      hl, #SLOT
        call    ds_pass
        ret     nc                      ; уложился: отрезок упорядочен
        ld      a, #OP_LD_BC            ; дальше запас без предела
        ld      (ds_cap), a
        ld      hl, #SHELL_CAP
        ld      (ds_cap + 1), hl
        ld      hl, #gaps
ds_gap:
        ld      e, (hl)
        inc     hl
        ld      d, (hl)
        inc     hl
        ld      a, d
        or      e
        ret     z
        push    hl
        ex      de, hl
        add     hl, hl
        add     hl, hl
        add     hl, hl
        ;; Шаг не меньше числа записей - проход пустой, а у области 1
        ;; "начало + шаг" перевалило бы через 0xFFFF.
        ld      de, (ds_n8)
        ld      a, l
        sub     e
        ld      a, h
        sbc     a, d
        call    c, ds_pass
        pop     hl
        jr      ds_gap

gaps:   .dw     1577, 701, 301, 132, 57, 23, 10, 4, 1, 0

;; Проход вставками с шагом HL байт по [ds_base, ds_end). CY = 1 - брошен:
;; вышел запас копий (список цел, но не упорядочен).
;;
;; Границы отрезка, шаг и предел шагов вписаны в операнды команд.
ds_pass:
        ex      de, hl
        xor     a
        sub     e
        ld      l, a
        sbc     a, a
        sub     d
        ld      h, a                    ; HL = -шаг
        ld      (ds_ng1), hl
        ld      (ds_ng2), hl
        ld      (ds_ng3), hl
        ld      hl, (ds_base)
        add     hl, de
        ex      de, hl
ds_i:                           ; DE - вставляемый указатель
        ld      a, e
ds_hi_lo = . + 1
        cp      #0
        jr      z, ds_i_rare            ; раз в 32 указателя: конец или кадр
ds_i_go:
ds_ng1 = . + 1
        ld      hl, #0
        add     hl, de                  ; HL - указатель на шаг ниже
        inc     l
        inc     l
        inc     e
        inc     e
        ;; На месте: стоит на своём - копировать незачем.
        .rept   KEY_LEN
        ld      a, (de)
        cp      (hl)
        jr      nz, ds_c0
        inc     e
        inc     l
        .endm
        ld      a, (de)
        cp      (hl)
        jr      z, ds_next              ; равны
ds_c0:
ds_flip1:
        nop                             ; у области 1 - ccf
        jr      c, ds_insert            ; вставляемый меньше: ему ниже
ds_next:
        ld      a, e
        or      #SLOT - 1
        ld      e, a
        inc     de
        jp      ds_i

ds_i_rare:
        ld      a, d
ds_hi_hi = . + 1
        cp      #0
        ret     z                       ; конец отрезка, CY = 0
        call    ds_poll
        jr      ds_i_go

ds_insert:                      ; DE - внутри вставляемого указателя
        ld      a, e
        and     #SLOT_MASK
        ld      l, a
        ld      h, d
        push    hl                      ; для внешнего цикла
        ld      de, #ds_tmp
ds_cap:
        ld      bc, #SHELL_CAP          ; в раннем проходе - call ds_credit
        .rept   SLOT
        ldi
        .endm
        pop     de
        push    de                      ; DE - освободившееся место
ds_ng2 = . + 1
        ld      hl, #0
        add     hl, de
ds_move:                        ; указатель HL - на место DE
        push    hl
        .rept   SLOT
        ldi
        .endm
        pop     de                      ; DE - освободившееся место
        jp      po, ds_capped           ; запас копий вышел
ds_ng3 = . + 1
        ld      hl, #0
        add     hl, de                  ; HL - ещё на шаг ниже
        ld      a, l
ds_lo_lo = . + 1
        sub     #0
        ld      a, h
ds_lo_hi = . + 1
        sbc     a, #0
        jr      c, ds_place             ; ниже начала отрезка
        inc     l
        inc     l
        ;; Вынутый против [HL].
        .macro  TCMP ofs
        ld      a, (ds_tmp + ofs)
        cp      (hl)
        jr      nz, ds_t0
        inc     l
        .endm
        TCMP    2
        TCMP    3
        TCMP    4
        TCMP    5
        TCMP    6
        ld      a, (ds_tmp + 7)
        cp      (hl)
        jr      z, ds_place             ; равны
ds_t0:
ds_flip2:
        nop                             ; у области 1 - ccf
        jr      nc, ds_place
        ld      a, l
        and     #SLOT_MASK
        ld      l, a
        jp      ds_move
ds_place:                       ; вынутый - на место DE
        ld      hl, #ds_tmp
        .rept   SLOT
        ldi
        .endm
        pop     de
        jp      ds_next
ds_capped:
        ld      hl, #ds_tmp
        .rept   SLOT
        ldi
        .endm
        pop     de
        scf
        ret

;; Ранний проход: к запасу BC - EARLY_RATE копий за каждый указатель,
;; пройденный с прошлой вставки. HL - вставляемый. Портит A.
ds_credit:
        push    de
        push    hl
ds_last = . + 1
        ld      de, #0                  ; прошлая вставка
        ld      (ds_last), hl
        or      a
        sbc     hl, de
        .ifne   EARLY_RATE - 2
        .error  1                       ; ниже - умножение на 2
        .endif
        add     hl, hl
        add     hl, bc
        ld      a, h
        cp      #>(EARLY_MAX * SLOT)
        jr      c, dc_set
        ld      hl, #EARLY_MAX * SLOT
dc_set:
        ld      b, h
        ld      c, l
        pop     hl
        pop     de
        ret
