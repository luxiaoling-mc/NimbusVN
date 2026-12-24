// OHOS platform file backend (POSIX / musl libc, see platform/PlatformFile.h).
#include "platform/PlatformFile.h"

#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace nimbus::platform {

namespace {

inline bool is_sep(char c) { return c == '/' || c == '\\'; }

bool has_drive(std::string_view p) {
    return p.size() >= 2 &&
           ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) &&
           p[1] == ':';
}

bool path_is_absolute(std::string_view p) {
    return (!p.empty() && is_sep(p[0])) || has_drive(p);
}

std::string to_string(std::string_view v) { return std::string(v); }

FILE* as_file(void* h) { return static_cast<FILE*>(h); }

bool mkdir_p(const std::string& path) {
    if (path.empty()) return false;
    if (is_dir(path)) return true;
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i < path.size()) {
        size_t slash = path.find_first_of("/\\", i);
        std::string part =
            slash == std::string::npos ? path.substr(i) : path.substr(i, slash - i);
        i = slash == std::string::npos ? path.size() : slash + 1;
        if (part.empty() || part == ".") continue;
        if (!cur.empty() && cur.back() != '/') cur += '/';
        cur += part;
        struct stat st;
        if (stat(cur.c_str(), &st) == 0) {
            if (!S_ISDIR(st.st_mode)) return false;
            continue;
        }
        if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
    }
    return is_dir(path);
}

} // namespace

// ---------------------------------------------------------------------------
// File
// ---------------------------------------------------------------------------

File::~File() { close(); }

File::File(File&& other) noexcept : handle_(other.handle_) { other.handle_ = nullptr; }

File& File::operator=(File&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = other.handle_;
        other.handle_ = nullptr;
    }
    return *this;
}

File File::open(std::string_view path, std::string_view mode) {
    if (path.empty() || mode.empty()) return File();
    const std::string p = to_string(path);
    const std::string m = to_string(mode);
    return File(std::fopen(p.c_str(), m.c_str()));
}

File File::open_read(std::string_view path) { return open(path, "rb"); }
File File::open_write(std::string_view path) { return open(path, "wb"); }
File File::open_append(std::string_view path) { return open(path, "ab"); }

bool File::close() {
    if (!handle_) return true;
    FILE* f = as_file(handle_);
    handle_ = nullptr;
    return std::fclose(f) == 0;
}

int64_t File::size() const {
    if (!handle_) return -1;
    FILE* f = as_file(handle_);
    const long cur = std::ftell(f);
    if (cur < 0) return -1;
    if (std::fseek(f, 0, SEEK_END) != 0) return -1;
    const long end = std::ftell(f);
    std::fseek(f, cur, SEEK_SET);
    return end < 0 ? -1 : static_cast<int64_t>(end);
}

int64_t File::seek(int64_t offset, Whence whence) {
    if (!handle_) return -1;
    int w = SEEK_SET;
    if (whence == Whence::Cur) w = SEEK_CUR;
    else if (whence == Whence::End) w = SEEK_END;
    if (fseeko(as_file(handle_), static_cast<off_t>(offset), w) != 0) return -1;
    const off_t pos = ftello(as_file(handle_));
    return pos < 0 ? -1 : static_cast<int64_t>(pos);
}

int64_t File::tell() const {
    if (!handle_) return -1;
    const off_t pos = ftello(as_file(handle_));
    return pos < 0 ? -1 : static_cast<int64_t>(pos);
}

size_t File::read(void* buf, size_t len) {
    if (!handle_ || len == 0) return 0;
    return std::fread(buf, 1, len, as_file(handle_));
}

bool File::read_exact(void* buf, size_t len) {
    if (len == 0) return true;
    if (!handle_) return false;
    size_t done = 0;
    while (done < len) {
        const size_t n = std::fread(static_cast<uint8_t*>(buf) + done, 1, len - done,
                                    as_file(handle_));
        if (n == 0) return false;
        done += n;
    }
    return true;
}

bool File::write(const void* data, size_t len) {
    if (len == 0) return true;
    if (!handle_ || !data) return false;
    return std::fwrite(data, 1, len, as_file(handle_)) == len;
}

bool File::flush() {
    if (!handle_) return false;
    return std::fflush(as_file(handle_)) == 0;
}

// ---------------------------------------------------------------------------
// Path metadata / whole-file helpers
// ---------------------------------------------------------------------------

std::optional<PathInfo> path_info(std::string_view path) {
    if (path.empty()) return std::nullopt;
    const std::string p = to_string(path);
    struct stat st;
    if (stat(p.c_str(), &st) != 0) return std::nullopt;
    PathInfo out;
    if (S_ISREG(st.st_mode)) out.type = PathType::File;
    else if (S_ISDIR(st.st_mode)) out.type = PathType::Directory;
    else out.type = PathType::Other;
    out.size = static_cast<uint64_t>(st.st_size);
    out.modify_time_secs = static_cast<int64_t>(st.st_mtime);
    out.access_time_secs = static_cast<int64_t>(st.st_atime);
    out.create_time_secs = static_cast<int64_t>(st.st_ctime);
    return out;
}

bool exists(std::string_view path) {
    if (path.empty()) return false;
    const std::string p = to_string(path);
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

bool is_file(std::string_view path) {
    const auto info = path_info(path);
    return info && info->type == PathType::File;
}

bool is_dir(std::string_view path) {
    const auto info = path_info(path);
    return info && info->type == PathType::Directory;
}

std::optional<std::vector<uint8_t>> read_file(std::string_view path) {
    if (!is_file(path)) return std::nullopt;
    File f = File::open_read(path);
    if (!f) return std::nullopt;
    const int64_t n = f.size();
    if (n < 0 || static_cast<uint64_t>(n) > std::numeric_limits<size_t>::max())
        return std::nullopt;
    std::vector<uint8_t> out(static_cast<size_t>(n));
    if (n > 0 && !f.read_exact(out.data(), out.size())) return std::nullopt;
    return out;
}

bool write_file(std::string_view path, const void* data, size_t len) {
    if (path.empty() || (len > 0 && !data)) return false;
    File f = File::open_write(path);
    if (!f) return false;
    const bool wrote = len == 0 || f.write(data, len);
    const bool closed = f.close();
    return wrote && closed;
}

bool write_file(std::string_view path, const std::vector<uint8_t>& data) {
    return write_file(path, data.data(), data.size());
}

bool write_text(std::string_view path, std::string_view text) {
    return write_file(path, text.data(), text.size());
}

bool append_text(std::string_view path, std::string_view text) {
    if (path.empty()) return false;
    File f = File::open_append(path);
    if (!f) return false;
    const bool wrote = text.empty() || f.write(text.data(), text.size());
    const bool closed = f.close();
    return wrote && closed;
}

// ---------------------------------------------------------------------------
// Directories
// ---------------------------------------------------------------------------

bool create_directories(std::string_view path) {
    if (path.empty()) return false;
    return mkdir_p(to_string(path));
}

bool remove_path(std::string_view path) {
    if (path.empty() || !exists(path)) return false;
    const std::string p = to_string(path);
    const auto info = path_info(p);
    if (info && info->type == PathType::Directory && rmdir(p.c_str()) == 0) return true;
    return std::remove(p.c_str()) == 0;
}

bool remove_tree(std::string_view path) {
    if (path.empty()) return false;
    const auto info = path_info(path);
    if (!info) return false;
    if (info->type != PathType::Directory) return remove_path(path);
    std::vector<DirEntry> children;
    if (!list_directory(path, [&](const DirEntry& e) { children.push_back(e); }))
        return false;
    for (const DirEntry& e : children) {
        if (e.is_dir) {
            if (!remove_tree(e.path)) return false;
        } else if (!remove_path(e.path)) {
            return false;
        }
    }
    return remove_path(path);
}

bool rename_path(std::string_view from, std::string_view to) {
    if (from.empty() || to.empty()) return false;
    return std::rename(to_string(from).c_str(), to_string(to).c_str()) == 0;
}

bool copy_file(std::string_view from, std::string_view to) {
    if (from.empty() || to.empty()) return false;
    File in = File::open_read(from);
    if (!in) return false;
    File out = File::open_write(to);
    if (!out) return false;
    char buf[64 * 1024];
    for (;;) {
        const size_t n = in.read(buf, sizeof(buf));
        if (n == 0) break;
        if (!out.write(buf, n)) return false;
    }
    return out.close();
}

bool copy_path(std::string_view from, std::string_view to) {
    if (from.empty() || to.empty()) return false;
    const auto info = path_info(from);
    if (!info) return false;
    if (info->type == PathType::File) return copy_file(from, to);
    if (info->type != PathType::Directory) return false;
    if (!is_dir(to) && !create_directories(to)) return false;
    std::vector<DirEntry> children;
    if (!list_directory(from, [&](const DirEntry& e) { children.push_back(e); }))
        return false;
    for (const DirEntry& e : children) {
        if (!copy_path(e.path, join_path(to, e.name))) return false;
    }
    return true;
}

bool list_directory(std::string_view path, const std::function<void(const DirEntry&)>& cb) {
    if (path.empty() || !cb) return false;
    DIR* dir = opendir(to_string(path).c_str());
    if (!dir) return false;
    const std::string base = to_string(path);
    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0)
            continue;
        DirEntry e;
        e.name = ent->d_name;
        e.path = join_path(base, e.name);
        const auto info = path_info(e.path);
        if (info) {
            e.is_dir = info->type == PathType::Directory;
            e.size = info->size;
        }
        cb(e);
    }
    closedir(dir);
    return true;
}

// ---------------------------------------------------------------------------
// Lexical path helpers
// ---------------------------------------------------------------------------

std::string filename(std::string_view p) {
    if (p.empty()) return {};
    if (is_sep(p.back())) return {};
    size_t sep = std::string_view::npos;
    for (size_t i = p.size(); i > 0; --i) {
        if (is_sep(p[i - 1])) {
            sep = i - 1;
            break;
        }
    }
    if (sep == std::string_view::npos) return std::string(p);
    return std::string(p.substr(sep + 1));
}

std::string parent_path(std::string_view p) {
    if (p.empty()) return {};
    if (p.size() > 1 && is_sep(p.back())) {
        size_t end = p.size();
        while (end > 1 && is_sep(p[end - 1])) --end;
        bool all_sep = true;
        for (size_t i = 0; i < end; ++i) {
            if (!is_sep(p[i])) {
                all_sep = false;
                break;
            }
        }
        if (all_sep) return std::string(1, p[0]);
        return std::string(p.substr(0, end));
    }
    size_t sep = std::string_view::npos;
    for (size_t i = p.size(); i > 0; --i) {
        if (is_sep(p[i - 1])) {
            sep = i - 1;
            break;
        }
    }
    if (sep == std::string_view::npos) return {};
    if (sep == 0) return std::string(1, p[0]);
    if (sep == 2 && has_drive(p) && is_sep(p[2])) return std::string(p.substr(0, 3));
    return std::string(p.substr(0, sep));
}

std::string join_path(std::string_view a, std::string_view b) {
    if (a.empty()) return std::string(b);
    if (b.empty()) return std::string(a);
    if (path_is_absolute(b)) return std::string(b);
    if (is_sep(a.back())) return std::string(a) + std::string(b);
    return std::string(a) + "/" + std::string(b);
}

std::string current_directory() {
    char buf[4096];
    if (getcwd(buf, sizeof(buf))) return std::string(buf);
    return "/";
}

std::string base_path() { return default_file_dir(); }

std::string absolute_path(std::string_view path) {
    if (path.empty() || path_is_absolute(path)) return std::string(path);
    return join_path(current_directory(), path);
}

std::string default_file_dir() { return "/data/storage/el2/base/haps/entry/files"; }

std::string default_save_root(std::string_view /*data_path*/, bool /*data_is_dir*/) {
    return default_file_dir();
}

// ---------------------------------------------------------------------------
// Console / diagnostics
// ---------------------------------------------------------------------------

size_t write_stdout(const void* data, size_t len) {
    if (len == 0) return 0;
    const size_t w = std::fwrite(data, 1, len, stdout);
    std::fflush(stdout);
    return w;
}

size_t write_stderr(const void* data, size_t len) {
    if (len == 0) return 0;
    const size_t w = std::fwrite(data, 1, len, stderr);
    std::fflush(stderr);
    return w;
}

bool flush_stdout() { return std::fflush(stdout) == 0; }

int read_stdin_byte() { return std::fgetc(stdin); }

std::string last_error() {
    const int e = errno;
    const char* s = std::strerror(e);
    return s ? std::string(s) : std::string();
}

} // namespace nimbus::platform
