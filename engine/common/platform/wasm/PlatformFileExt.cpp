// Emscripten platform file helpers (see platform/PlatformFile.h).
#include "platform/PlatformFile.h"

#include <unistd.h>

#include <string>

namespace nimbus::platform {

uint16_t file_attributes(std::string_view /*path*/) { return 0; }

bool set_file_attributes(std::string_view /*path*/, uint16_t /*attr*/, uint16_t /*mask*/) {
    return true;
}

bool truncate_file(std::string_view path, uint64_t size) {
    const std::string p(path);
    return truncate(p.c_str(), static_cast<off_t>(size)) == 0;
}

bool set_modification_time(std::string_view /*path*/, int64_t /*unix_secs*/) {
    // Virtual filesystem does not support utime reliably; keep legacy no-op.
    return true;
}

} // namespace nimbus::platform
