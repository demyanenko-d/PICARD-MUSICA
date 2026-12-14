// SPDX-License-Identifier: MIT
#pragma once

// Обслуживание на долгом пути: долгая работа (распаковка, разбор, ожидание
// носителя) изредка зовёт его, чтобы хост и цикл Core1 не ждали её конца.
// user - контекст, который передал тот, кто ставил функцию.

namespace util {

using ServiceFn = void (*)(void* user);

} // namespace util
