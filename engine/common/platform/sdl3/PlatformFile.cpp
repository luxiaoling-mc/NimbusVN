// SDL3 implementation of the shared file layer (see PlatformFile.h).
#include "platform/PlatformFile.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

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

SDL_IOStream* as_sdl(void* h) { return static_cast<SDL_IOStream*>(h); }

SDL_IOWhence to_sdl_whence(File::Whence w) {
    switch (w) {
        case File::Whence::Set: return SDL_IO_SEEK_SET;
        case File::Whence::Cur: return SDL_IO_SEEK_CUR;
        case File::Whence::End: return SDL_IO_SEEK_END;
    }
    return SDL_IO_SEEK_SET;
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
    return File(SDL_IOFromFile(p.c_str(), m.c_str()));
}

File File::open_read(std::string_view path) { return open(path, "rb"); }
File File::open_write(std::string_view path) { return open(path, "wb"); }
File File::open_append(std::string_view path) { return open(path, "ab"); }

bool File::close() {
    if (!handle_) return true;
    SDL_IOStream* h = as_sdl(handle_);
    handle_ = nullptr;
    return SDL_CloseIO(h);
}

int64_t File::size() const {
    if (!handle_) return -1;
    const Sint64 n = SDL_GetIOSize(as_sdl(handle_));
    return n < 0 ? -1 : int64_t(n);
}

int64_t File::seek(int64_t offset, Whence whence) {
    if (!handle_) return -1;
    const Sint64 r = SDL_SeekIO(as_sdl(handle_), Sint64(offset), to_sdl_whence(whence));
    return r < 0 ? -1 : int64_t(r);
}

int64_t File::tell() const {
    if (!handle_) return -1;
    const Sint64 r = SDL_TellIO(as_sdl(handle_));
    return r < 0 ? -1 : int64_t(r);
}

size_t File::read(void* buf, size_t len) {
    if (!handle_ || len == 0) return 0;
    return SDL_ReadIO(as_sdl(handle_), buf, len);
}

bool File::read_exact(void* buf, size_t len) {
    if (len == 0) return true;
    if (!handle_) return false;
    return SDL_ReadIO(as_sdl(handle_), buf, len) == len;
}

bool File::write(const void* data, size_t len) {
    if (len == 0) return true;
    if (!handle_ || !data) return false;
    return SDL_WriteIO(as_sdl(handle_), data, len) == len;
}

bool File::flush() {
    if (!handle_) return false;
    return SDL_FlushIO(as_sdl(handle_));
}

// ---------------------------------------------------------------------------
// Path metadata
// ---------------------------------------------------------------------------

std::optional<PathInfo> path_info(std::string_view path) {
    if (path.empty()) return std::nullopt;
    const std::string p = to_string(path);
    SDL_PathInfo pi{};
    if (!SDL_GetPathInfo(p.c_str(), &pi)) return std::nullopt;
    PathInfo out;
    switch (pi.type) {
        case SDL_PATHTYPE_FILE: out.type = PathType::File; break;
        case SDL_PATHTYPE_DIRECTORY: out.type = PathType::Directory; break;
        case SDL_PATHTYPE_OTHER: out.type = PathType::Other; break;
        default: out.type = PathType::None; break;
    }
    out.size = pi.size;
    out.modify_time_secs = pi.modify_time >= 0 ? int64_t(pi.modify_time / 1000000000LL) : -1;
    out.access_time_secs = pi.access_time >= 0 ? int64_t(pi.access_time / 1000000000LL) : -1;
    out.create_time_secs = pi.create_time >= 0 ? int64_t(pi.create_time / 1000000000LL) : -1;
    return out;
}

bool exists(std::string_view path) {
    if (path.empty()) return false;
    const std::string p = to_string(path);
    return SDL_GetPathInfo(p.c_str(), nullptr);
}

bool is_file(std::string_view path) {
    const auto info = path_info(path);
    return info && info->type == PathType::File;
}

bool is_dir(std::string_view path) {
    const auto info = path_info(path);
    return info && info->type == PathType::Directory;
}

// ---------------------------------------------------------------------------
// Whole-file helpers
// ---------------------------------------------------------------------------

std::optional<std::vector<uint8_t>> read_file(std::string_view path) {
    if (!is_file(path)) return std::nullopt;
    File f = File::open_read(path);
    if (!f) return std::nullopt;
    const int64_t n = f.size();
    if (n < 0 || uint64_t(n) > std::numeric_limits<size_t>::max()) return std::nullopt;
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
    const std::string p = to_string(path);
    return SDL_CreateDirectory(p.c_str());
}

bool remove_path(std::string_view path) {
    if (path.empty() || !exists(path)) return false;
    const std::string p = to_string(path);
    return SDL_RemovePath(p.c_str());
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
    const std::string a = to_string(from);
    const std::string b = to_string(to);
    return SDL_RenamePath(a.c_str(), b.c_str());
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

namespace {

SDL_EnumerationResult SDLCALL list_directory_cb(void* userdata, const char* dirname,
                                                const char* fname) {
    auto* cb = static_cast<const std::function<void(const DirEntry&)>*>(userdata);
    if (!fname) return SDL_ENUM_CONTINUE;
    if (std::strcmp(fname, ".") == 0 || std::strcmp(fname, "..") == 0)
        return SDL_ENUM_CONTINUE;

    DirEntry e;
    e.name = fname;
    e.path = dirname ? std::string(dirname) : std::string();
    e.path += fname;
    SDL_PathInfo pi{};
    if (SDL_GetPathInfo(e.path.c_str(), &pi)) {
        e.is_dir = pi.type == SDL_PATHTYPE_DIRECTORY;
        e.size = pi.size;
    }
    (*cb)(e);
    return SDL_ENUM_CONTINUE;
}

} // namespace

bool list_directory(std::string_view path,
                    const std::function<void(const DirEntry&)>& cb) {
    if (path.empty() || !cb) return false;
    const std::string p = to_string(path);
    return SDL_EnumerateDirectory(p.c_str(), list_directory_cb,
                                  const_cast<std::function<void(const DirEntry&)>*>(&cb));
}

// ---------------------------------------------------------------------------
// Lexical path helpers (UTF-8, '/' and '\\' separators)
// ---------------------------------------------------------------------------

std::string filename(std::string_view p) {
    if (p.empty()) return {};
    if (is_sep(p.back())) return {}; // "dir/" / "/" have no leaf name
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
    // Trailing separator: the path names a directory; its parent is the
    // path without the trailing separators ("a/b/" -> "a/b", "a/" -> "a").
    if (p.size() > 1 && is_sep(p.back())) {
        size_t end = p.size();
        while (end > 1 && is_sep(p[end - 1])) --end;
        // Path consisting only of separators (e.g. "//") -> root.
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
    char* raw = SDL_GetCurrentDirectory();
    if (!raw) return {};
    std::string out(raw);
    SDL_free(raw);
    return out;
}

std::string base_path() {
    const char* p = SDL_GetBasePath();
    return p ? std::string(p) : std::string();
}

std::string absolute_path(std::string_view path) {
    if (path.empty() || path_is_absolute(path)) return std::string(path);
    const std::string cwd = current_directory();
    if (cwd.empty()) return std::string(path);
    return join_path(cwd, path);
}

std::string default_file_dir() {
#if defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
    if (const char* home = std::getenv("HOME")) return std::string(home) + "/Documents";
#endif
    return current_directory();
}

std::string default_save_root(std::string_view data_path, bool data_is_dir) {
#if defined(__EMSCRIPTEN__)
    (void)data_path;
    (void)data_is_dir;
    return "/save";
#elif defined(__IPHONEOS__)
    (void)data_path;
    (void)data_is_dir;
    std::string root = default_file_dir();
    if (root.empty()) root = ".";
    return join_path(root, "saves");
#else
    std::string root =
        data_is_dir ? std::string(data_path) : parent_path(data_path);
    if (root.empty()) root = ".";
    return root;
#endif
}

std::string last_error() {
    const char* e = SDL_GetError();
    return e ? std::string(e) : std::string();
}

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

} // namespace nimbus::platform
