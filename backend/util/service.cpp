// SPDX-License-Identifier: MIT
#include "util/service.h"

namespace util {

namespace {

ServiceFn s_long_work  = nullptr;
void* s_long_work_user = nullptr;

} // namespace

void set_long_work_service(ServiceFn fn, void* user) {
    s_long_work      = fn;
    s_long_work_user = user;
}

void serve_long_work() {
    if (s_long_work != nullptr) s_long_work(s_long_work_user);
}

} // namespace util
