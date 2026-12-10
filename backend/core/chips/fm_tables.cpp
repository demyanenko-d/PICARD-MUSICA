// SPDX-License-Identifier: MIT
#include "core/chips/fm_tables.h"

#include "ymfm_batch.h"

namespace soundsinth::chips {

namespace {
ymfm::fm_tables s_tables;
bool s_built = false;
} // namespace

const ymfm::fm_tables& fm_tables() {
    if (!s_built) {
        ymfm::build_fm_tables(s_tables);
        s_built = true;
    }
    return s_tables;
}

} // namespace soundsinth::chips
