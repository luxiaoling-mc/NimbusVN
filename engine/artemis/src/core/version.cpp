#include "core/version.h"

#include <cstdio>

namespace oa {
void log_build_info() {
    std::printf("[artemis] version %s\n", kVersion);
}
} // namespace oa
