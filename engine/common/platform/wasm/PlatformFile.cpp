// Emscripten platform file backend (see platform/PlatformFile.h).
// Local files use the Emscripten FS (MEMFS / IDBFS). Missing non-save reads
// fall back to HTTP Range requests so game packages can be fetched on demand.
#include "platform/PlatformFile.h"

#include <SDL3/SDL_error.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_stdinc.h>

#include <emscripten.h>

#include <sys/types.h>

#include <algorithm>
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

bool under_path(const std::string& path, const char* root) {
    const size_t n = std::char_traits<char>::length(root);
    if (path.compare(0, n, root) != 0) return false;
    return path.size() == n || path[n] == '/';
}

bool is_local_only_path(const std::string& path) {
    return under_path(path, "/save") || under_path(path, "/savedata") ||
           under_path(path, "/games");
}

std::string to_url(const std::string& path) {
    if (path.empty()) return "";
    if (path[0] == '/') return "." + path;
    return path;
}

// ---------------------------------------------------------------------------
// HTTP Range bridge (game data reads when not present in MEMFS)
// ---------------------------------------------------------------------------
EM_ASYNC_JS(uint32_t, wasm_file_get_size, (const char* url), {
    try {
        var resp = await fetch(UTF8ToString(url), { method: 'HEAD' });
        if (!resp.ok) return 0;
        var len = parseInt(resp.headers.get('Content-Length'));
        return Number.isNaN(len) ? 0 : len;
    } catch (e) { return 0; }
});

EM_ASYNC_JS(int, wasm_file_read_range, (const char* url, int64_t offset, int32_t size,
                                        void* buf), {
    try {
        var u = UTF8ToString(url);
        var off = Number(offset);
        var end = off + size - 1;
        var resp = await fetch(u, {
            headers: { 'Range': 'bytes=' + off + '-' + end }
        });
        if (!resp.ok && resp.status !== 206) return -1;
        var ab = await resp.arrayBuffer();
        var n = Math.min(ab.byteLength, size);
        HEAP8.set(new Uint8Array(ab, 0, n), buf);
        return n;
    } catch (e) { return -1; }
});

EM_ASYNC_JS(int, wasm_file_exists, (const char* url), {
    try {
        var resp = await fetch(UTF8ToString(url), { method: 'HEAD' });
        return resp.ok ? 1 : 0;
    } catch (e) { return 0; }
});

struct WasmFileHandle {
    FILE* fp = nullptr;
    bool http = false;
    std::string url;
    int64_t pos = 0;
    int64_t size = -1;
    bool size_known = false;
};

WasmFileHandle* as_handle(void* h) { return static_cast<WasmFileHandle*>(h); }

bool mode_is_read_only(const char* mode) {
    if (!mode) return false;
    const bool read = std::strchr(mode, 'r') != nullptr;
    const bool plus = std::strchr(mode, '+') != nullptr;
    const bool write = std::strchr(mode, 'w') != nullptr || std::strchr(mode, 'a') != nullptr;
    return read && !plus && !write;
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

    FILE* fp = std::fopen(p.c_str(), m.c_str());
    if (fp) {
        auto* h = new WasmFileHandle();
        h->fp = fp;
        return File(h);
    }
    if (mode_is_read_only(m.c_str()) && !is_local_only_path(p)) {
        auto* h = new WasmFileHandle();
        h->http = true;
        h->url = to_url(p);
        return File(h);
    }
    return File();
}

File File::open_read(std::string_view path) { return open(path, "rb"); }
File File::open_write(std::string_view path) { return open(path, "wb"); }
File File::open_append(std::string_view path) { return open(path, "ab"); }

bool File::close() {
    if (!handle_) return true;
    WasmFileHandle* h = as_handle(handle_);
    handle_ = nullptr;
    bool ok = true;
    if (h->fp) ok = std::fclose(h->fp) == 0;
    delete h;
    return ok;
}

int64_t File::size() const {
    if (!handle_) return -1;
    WasmFileHandle* h = as_handle(handle_);
    if (h->http) {
        if (!h->size_known) {
            h->size = static_cast<int64_t>(wasm_file_get_size(h->url.c_str()));
            h->size_known = true;
        }
        return h->size >= 0 ? h->size : -1;
    }
    if (!h->fp) return -1;
    const long cur = std::ftell(h->fp);
    if (cur < 0) return -1;
    if (std::fseek(h->fp, 0, SEEK_END) != 0) return -1;
    const long end = std::ftell(h->fp);
    std::fseek(h->fp, cur, SEEK_SET);
    return end < 0 ? -1 : static_cast<int64_t>(end);
}

int64_t File::seek(int64_t offset, Whence whence) {
    if (!handle_) return -1;
    WasmFileHandle* h = as_handle(handle_);
    if (h->http) {
        int64_t base = 0;
        if (whence == Whence::Cur) base = h->pos;
        else if (whence == Whence::End) base = size();
        if (base < 0) base = 0;
        h->pos = std::max<int64_t>(0, base + offset);
        return h->pos;
    }
    if (!h->fp) return -1;
    int w = SEEK_SET;
    if (whence == Whence::Cur) w = SEEK_CUR;
    else if (whence == Whence::End) w = SEEK_END;
    if (fseeko(h->fp, static_cast<off_t>(offset), w) != 0) return -1;
    const off_t pos = ftello(h->fp);
    return pos < 0 ? -1 : static_cast<int64_t>(pos);
}

int64_t File::tell() const {
    if (!handle_) return -1;
    WasmFileHandle* h = as_handle(handle_);
    if (h->http) return h->pos;
    if (!h->fp) return -1;
    const long pos = std::ftell(h->fp);
    return pos < 0 ? -1 : static_cast<int64_t>(pos);
}

size_t File::read(void* buf, size_t len) {
    if (!handle_ || len == 0) return 0;
    WasmFileHandle* h = as_handle(handle_);
    if (h->http) {
        const int n = wasm_file_read_range(h->url.c_str(), h->pos,
                                           static_cast<int32_t>(len), buf);
        if (n <= 0) return 0;
        h->pos += n;
        return static_cast<size_t>(n);
    }
    if (!h->fp) return 0;
    return std::fread(buf, 1, len, h->fp);
}

bool File::read_exact(void* buf, size_t len) {
    if (len == 0) return true;
    if (!handle_) return false;
    size_t done = 0;
    while (done < len) {
        const size_t n = read(static_cast<uint8_t*>(buf) + done, len - done);
        if (n == 0) return false;
        done += n;
    }
    return true;
}

bool File::write(const void* data, size_t len) {
    if (len == 0) return true;
    if (!handle_ || !data) return false;
    WasmFileHandle* h = as_handle(handle_);
    if (h->http || !h->fp) return false;
    return std::fwrite(data, 1, len, h->fp) == len;
}

bool File::flush() {
    if (!handle_) return false;
    WasmFileHandle* h = as_handle(handle_);
    if (h->http) return true;
    return h->fp && std::fflush(h->fp) == 0;
}

// ---------------------------------------------------------------------------
// Path metadata
// ---------------------------------------------------------------------------

std::optional<PathInfo> path_info(std::string_view path) {
    if (path.empty()) return std::nullopt;
    const std::string p = to_string(path);
    SDL_PathInfo pi{};
    if (SDL_GetPathInfo(p.c_str(), &pi)) {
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
    if (!is_local_only_path(p) && wasm_file_exists(to_url(p).c_str()) == 1) {
        PathInfo out;
        out.type = PathType::File;
        out.size = static_cast<uint64_t>(wasm_file_get_size(to_url(p).c_str()));
        return out;
    }
    return std::nullopt;
}

bool exists(std::string_view path) {
    if (path.empty()) return false;
    return path_info(path).has_value();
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
    return SDL_RenamePath(to_string(from).c_str(), to_string(to).c_str());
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
    const auto info = path_info(e.path);
    if (info) {
        e.is_dir = info->type == PathType::Directory;
        e.size = info->size;
    }
    (*cb)(e);
    return SDL_ENUM_CONTINUE;
}

} // namespace

bool list_directory(std::string_view path, const std::function<void(const DirEntry&)>& cb) {
    if (path.empty() || !cb) return false;
    const std::string p = to_string(path);
    return SDL_EnumerateDirectory(p.c_str(), list_directory_cb,
                                  const_cast<std::function<void(const DirEntry&)>*>(&cb));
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
    char* raw = SDL_GetCurrentDirectory();
    if (!raw) return "/";
    std::string out(raw);
    SDL_free(raw);
    return out;
}

std::string base_path() {
    const char* p = SDL_GetBasePath();
    return p ? std::string(p) : std::string("/");
}

std::string absolute_path(std::string_view path) {
    if (path.empty() || path_is_absolute(path)) return std::string(path);
    const std::string cwd = current_directory();
    if (cwd.empty()) return std::string(path);
    return join_path(cwd, path);
}

std::string default_file_dir() { return "/"; }

std::string default_save_root(std::string_view /*data_path*/, bool /*data_is_dir*/) {
    return "/save";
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
    const char* e = SDL_GetError();
    return e ? std::string(e) : std::string();
}

} // namespace nimbus::platform
