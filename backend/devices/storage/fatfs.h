// SPDX-License-Identifier: MIT
#pragma once

// ff.h для своего кода. На ПК (_WIN32) он объявляет isnan и isinf
// макросами, и <cmath> или <cstdlib> после него не собираются - здесь они
// сняты: порядок подключений тогда любой. Самой FatFs они не нужны.

#include "ff.h"

#if defined(_WIN32)
#undef isnan
#undef isinf
#endif
