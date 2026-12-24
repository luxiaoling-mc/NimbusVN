// POSIX platform file helpers (see platform/PlatformFile.h).
#include "platform/PlatformFile.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <string>

namespace nimbus::platform {

uint16_t file_attributes(std::string_view path) {
    const std::string p(path);
    struct stat st;
    if (stat(p.c_str(), &st) != 0) return 0xFFFF;
    uint16_t attr = 0;
    if (S_ISDIR(st.st_mode)) attr |= 0x10;
    if (access(p.c_str(), W_OK) != 0) attr |= 0x01;
    return attr;
}

bool set_file_attributes(std::string_view path, uint16_t attr, uint16_t mask) {
    const std::string p(path);
    struct stat st;
    if (stat(p.c_str(), &st) != 0) return false;
    mode_t mode = st.st_mode;
    if (mask & 0x01) {
        if (attr & 0x01)
            mode &= ~(S_IWUSR | S_IWGRP | S_IWOTH);
        else
            mode |= (S_IWUSR | S_IWGRP | S_IWOTH);
    }
    return chmod(p.c_str(), mode) == 0;
}

bool truncate_file(std::string_view path, uint64_t size) {
    const std::string p(path);
    const int fd = open(p.c_str(), O_WRONLY);
    if (fd < 0) return false;
    const bool ok = ftruncate(fd, static_cast<off_t>(size)) == 0;
    close(fd);
    return ok;
}

bool set_modification_time(std::string_view path, int64_t unix_secs) {
    const std::string p(path);
    timeval mt[2];
    mt[0].tv_sec = static_cast<time_t>(unix_secs);
    mt[0].tv_usec = 0;
    mt[1].tv_sec = static_cast<time_t>(unix_secs);
    mt[1].tv_usec = 0;
    return utimes(p.c_str(), mt) == 0;
}

} // namespace nimbus::platform
