#pragma once
// Shared file layer (nimbus::platform) — the single seam for OS filesystem /
// file I/O used by krkr and artemis.
//
// Every path is a UTF-8 string. SDL3 converts UTF-8 to the native encoding
// (UTF-16 wide APIs on Windows), so non-ASCII / Chinese paths work on every
// platform. Core code must not use std::filesystem or stdio file APIs directly.
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nimbus::platform {

/// Move-only binary file stream backed by SDL_IOStream.
class File {
public:
    enum class Whence { Set, Cur, End };

    File() noexcept = default;
    ~File();
    File(File&& other) noexcept;
    File& operator=(File&& other) noexcept;
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    /// Open with an fopen-like mode ("rb", "wb", "ab", "r+b", ...).
    static File open(std::string_view path, std::string_view mode);
    static File open_read(std::string_view path);
    static File open_write(std::string_view path);
    static File open_append(std::string_view path);

    explicit operator bool() const noexcept { return handle_ != nullptr; }
    bool is_open() const noexcept { return handle_ != nullptr; }
    /// Close the stream; true on success (also true if already closed).
    bool close();

    /// Total byte size, or -1 on error.
    int64_t size() const;
    /// Seek and return the new absolute position, or -1 on error.
    int64_t seek(int64_t offset, Whence whence = Whence::Set);
    int64_t tell() const;

    size_t read(void* buf, size_t len);
    bool read_exact(void* buf, size_t len);
    bool write(const void* data, size_t len);
    bool write(std::string_view text) { return write(text.data(), text.size()); }
    bool flush();

private:
    explicit File(void* handle) noexcept : handle_(handle) {}
    void* handle_ = nullptr;
};

enum class PathType { None, File, Directory, Other };

struct PathInfo {
    PathType type = PathType::None;
    uint64_t size = 0;
    int64_t modify_time_secs = -1; // UTC seconds since epoch; -1 when unknown
    int64_t access_time_secs = -1;
    int64_t create_time_secs = -1;
};

struct DirEntry {
    std::string name; // UTF-8 leaf name (original case)
    std::string path; // UTF-8 full path
    bool is_dir = false;
    uint64_t size = 0;
};

std::optional<PathInfo> path_info(std::string_view path);
bool exists(std::string_view path);
bool is_file(std::string_view path);
bool is_dir(std::string_view path);

/// Whole-file helpers (nullopt / false on failure).
std::optional<std::vector<uint8_t>> read_file(std::string_view path);
bool write_file(std::string_view path, const void* data, size_t len);
bool write_file(std::string_view path, const std::vector<uint8_t>& data);
bool write_text(std::string_view path, std::string_view text);
bool append_text(std::string_view path, std::string_view text);

/// Creates the directory and any missing parents (true if it already exists).
bool create_directories(std::string_view path);
/// Remove a file or an empty directory.
bool remove_path(std::string_view path);
/// Recursively remove a file or directory tree.
bool remove_tree(std::string_view path);
bool rename_path(std::string_view from, std::string_view to);
/// Copy one file or a directory tree to `to` (parents of `to` must exist).
bool copy_file(std::string_view from, std::string_view to);
bool copy_path(std::string_view from, std::string_view to);

/// Platform metadata / mutation helpers (win/, unix/, wasm/ backends).
/// Attribute bits follow the Win32 DOS mask used by legacy storage code:
/// bit 0 = read-only, bit 4 (0x10) = directory; 0xFFFF = query failed.
uint16_t file_attributes(std::string_view path);
bool set_file_attributes(std::string_view path, uint16_t attr, uint16_t mask);
bool truncate_file(std::string_view path, uint64_t size);
bool set_modification_time(std::string_view path, int64_t unix_secs);

/// Enumerate direct children. Returns false on enumeration failure.
bool list_directory(std::string_view path, const std::function<void(const DirEntry&)>& cb);

/// Lexical UTF-8 path helpers ('/' and '\\' are both separators).
std::string parent_path(std::string_view path);
std::string filename(std::string_view path);
std::string join_path(std::string_view a, std::string_view b);
std::string current_directory();
std::string base_path();
std::string absolute_path(std::string_view path);
/// Writable/default engine data directory for this platform.
std::string default_file_dir();
/// Platform default save root for a project/data path (artemis etc).
std::string default_save_root(std::string_view data_path, bool data_is_dir);

/// Console streams (not file paths): kept here so core code never calls
/// stdio directly.
size_t write_stdout(const void* data, size_t len);
size_t write_stderr(const void* data, size_t len);
bool flush_stdout();
/// Next byte from stdin, or -1 at EOF.
int read_stdin_byte();

/// SDL_GetError() text for the last failed call (possibly empty).
std::string last_error();

} // namespace nimbus::platform
