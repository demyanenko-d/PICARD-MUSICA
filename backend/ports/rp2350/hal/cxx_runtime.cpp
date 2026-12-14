// SPDX-License-Identifier: MIT
// Опоры libstdc++ для прошивки без кучи.
//
// std::vector в сохранении состояния ymfm (в прошивке не зовётся) ссылается
// на std::__throw_length_error. Определение из libstdc++ приводит в образ пул
// исключений, а он при старте просит память у malloc.

#include "pico.h"

namespace std {

// Определение в std - нарочно: это и есть подмена функции libstdc++.
// NOLINTNEXTLINE(cert-dcl58-cpp)
[[noreturn]] void __throw_length_error(const char* what) {
    panic("%s", what);
}

} // namespace std

// Кучи в прошивке нет. Слабый _sbrk SDK подменён: любое выделение newlib
// (malloc, new) тянет _sbrk, а с ним ссылку на несуществующее имя - и
// образ не компонуется. Пока _sbrk никто не зовёт, секция выбрасывается
// вместе со ссылкой.
extern "C" void heap_is_not_allowed_in_firmware();
extern "C" void* _sbrk(int incr);
extern "C" void* _sbrk(int /*incr*/) {
    heap_is_not_allowed_in_firmware();
    return nullptr;
}
