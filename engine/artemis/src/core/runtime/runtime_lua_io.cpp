// Platform-backed Lua 5.1 io library (see runtime_lua_io.h).
//
// Mirrors the parts of liolib.c Lua scripts rely on (open/close/read/write/
// lines/seek/flush/type/setvbuf) while routing every path through oa::plat
// (UTF-8) so Chinese paths work. Only console stdin/stdout/stderr use
// the platform console helpers.

#include "core/runtime/runtime_lua_io.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <utility>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

#include "core/runtime/runtime_lua.h"
#include "platform/PlatformFile.h"

namespace oa::runtime {

namespace {

constexpr const char* kFileMeta = "oa.lua.file";
constexpr const char* kRegInput = "oa.io.input";
constexpr const char* kRegOutput = "oa.io.output";

struct LuaFile {
    enum class Std { None, In, Out, Err };
    nimbus::platform::File file;
    Std std = Std::None;
    bool closed = false;
    std::string ungot; // LIFO pushback (from ungetc-like operations)

    ~LuaFile() {
        if (std == Std::None) file.close();
    }
};

LuaFile* check_ud(lua_State* L, int idx) {
    return static_cast<LuaFile*>(luaL_checkudata(L, idx, kFileMeta));
}

LuaFile* to_file(lua_State* L, int idx) {
    LuaFile* f = check_ud(L, idx);
    if (f->closed) luaL_error(L, "attempt to use a closed file");
    return f;
}

/// Create a file userdata (default-constructed) on the stack.
LuaFile* push_file(lua_State* L) {
    void* mem = lua_newuserdata(L, sizeof(LuaFile));
    LuaFile* f = new (mem) LuaFile();
    luaL_getmetatable(L, kFileMeta);
    lua_setmetatable(L, -2);
    return f;
}

int fail(lua_State* L, const std::string& msg) {
    lua_pushnil(L);
    lua_pushlstring(L, msg.data(), msg.size());
    lua_pushinteger(L, 0);
    return 3;
}

int ok_bool(lua_State* L) {
    lua_pushboolean(L, 1);
    return 1;
}

// ---------------------------------------------------------------------------
// Low-level byte I/O over LuaFile
// ---------------------------------------------------------------------------

int raw_getc(LuaFile* f) {
    if (!f->ungot.empty()) {
        const int c = static_cast<unsigned char>(f->ungot.back());
        f->ungot.pop_back();
        return c;
    }
    if (f->std == LuaFile::Std::In) return nimbus::platform::read_stdin_byte();
    if (f->std != LuaFile::Std::None) return -1;
    unsigned char c = 0;
    return f->file.read(&c, 1) == 1 ? int(c) : -1;
}

void raw_ungetc(LuaFile* f, int c) {
    if (c >= 0) f->ungot.push_back(static_cast<char>(c));
}

/// Regular files: put pushed-back bytes back into the stream position so a
/// following write/seek starts at the logical position.
void sync_ungot(LuaFile* f) {
    if (f->std == LuaFile::Std::None && !f->ungot.empty()) {
        f->file.seek(-int64_t(f->ungot.size()), nimbus::platform::File::Whence::Cur);
        f->ungot.clear();
    }
}

size_t raw_read_some(LuaFile* f, char* buf, size_t want) {
    size_t got = 0;
    while (got < want && !f->ungot.empty()) {
        buf[got++] = f->ungot.back();
        f->ungot.pop_back();
    }
    if (got == want) return got;
    if (f->std == LuaFile::Std::In) {
        while (got < want) {
            const int c = nimbus::platform::read_stdin_byte();
            if (c < 0) break;
            buf[got++] = static_cast<char>(c);
        }
    } else if (f->std == LuaFile::Std::None) {
        got += f->file.read(buf + got, want - got);
    }
    return got;
}

bool raw_write(LuaFile* f, const void* data, size_t len) {
    if (len == 0) return true;
    if (f->std == LuaFile::Std::Out) return nimbus::platform::write_stdout(data, len) == len;
    if (f->std == LuaFile::Std::Err) return nimbus::platform::write_stderr(data, len) == len;
    if (f->std != LuaFile::Std::None) return false;
    sync_ungot(f);
    return f->file.write(data, len);
}

/// Read one line without the trailing newline. False at EOF with no bytes.
bool read_line(LuaFile* f, std::string* out) {
    out->clear();
    bool any = false;
    bool saw_newline = false;
    for (;;) {
        const int c = raw_getc(f);
        if (c < 0) break;
        any = true;
        if (c == '\n') {
            saw_newline = true;
            break;
        }
        out->push_back(static_cast<char>(c));
    }
    if (!any) return false;
    if (saw_newline && !out->empty() && out->back() == '\r') {
        out->pop_back(); // text line ending (CRLF -> LF)
    }
    return true;
}

/// Read up to n bytes (n == max means "all"). Always pushes one string;
/// returns true when something was read (or n was zero).
bool read_chars(lua_State* L, LuaFile* f, uint64_t n) {
    std::string out;
    char buf[4096];
    while (n > 0) {
        const size_t want =
            static_cast<size_t>(std::min<uint64_t>(n, sizeof(buf)));
        const size_t got = raw_read_some(f, buf, want);
        if (got > 0) {
            out.append(buf, got);
            n -= got;
        }
        if (got < want) break;
    }
    const bool nonempty = !out.empty();
    lua_pushlstring(L, out.data(), out.size());
    return nonempty || n == 0;
}

bool test_eof(lua_State* L, LuaFile* f) {
    const int c = raw_getc(f);
    raw_ungetc(f, c);
    lua_pushlstring(L, "", 0);
    return c >= 0;
}

/// strtod-style number scan (%lf), pushing back the first non-number byte.
bool read_number(LuaFile* f, double* out) {
    int c = -1;
    do {
        c = raw_getc(f);
    } while (c >= 0 && std::isspace(static_cast<unsigned char>(c)));
    if (c < 0) return false;

    auto candidate = [](int ch) {
        return (ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.' ||
               ch == 'e' || ch == 'E';
    };
    if (!candidate(c)) {
        raw_ungetc(f, c);
        return false;
    }

    std::string buf;
    size_t good_len = 0;
    bool have = false;
    double value = 0.0;
    while (c >= 0 && candidate(c)) {
        buf.push_back(static_cast<char>(c));
        char* end = nullptr;
        const double v = std::strtod(buf.c_str(), &end);
        const size_t used = static_cast<size_t>(end - buf.c_str());
        if (used > 0) {
            good_len = used;
            value = v;
            have = true;
        }
        c = raw_getc(f);
    }
    if (c >= 0) raw_ungetc(f, c);

    if (!have) {
        for (size_t i = buf.size(); i > 0; --i) {
            raw_ungetc(f, static_cast<unsigned char>(buf[i - 1]));
        }
        return false;
    }
    for (size_t i = buf.size(); i > good_len; --i) {
        raw_ungetc(f, static_cast<unsigned char>(buf[i - 1]));
    }
    *out = value;
    return true;
}

// ---------------------------------------------------------------------------
// Read / write helpers (liolib argument conventions)
// ---------------------------------------------------------------------------

int do_read(lua_State* L, LuaFile* f, int first) {
    const int top = lua_gettop(L);
    int pushed = 0;

    if (top < first) { // no format arguments: read one line
        std::string line;
        if (read_line(f, &line)) {
            lua_pushlstring(L, line.data(), line.size());
            return 1;
        }
        lua_pushnil(L);
        return 1;
    }

    bool success = true;
    for (int i = first; i <= top && success; ++i) {
        const int t = lua_type(L, i);
        if (t == LUA_TNUMBER) {
            const lua_Integer li = lua_tointeger(L, i);
            if (li == 0) {
                if (test_eof(L, f)) {
                    ++pushed;
                } else {
                    lua_pop(L, 1);
                    lua_pushnil(L);
                    ++pushed;
                    success = false;
                }
            } else {
                const uint64_t n = li < 0
                                       ? std::numeric_limits<uint64_t>::max()
                                       : uint64_t(li);
                bool any = read_chars(L, f, n);
                if (!any) {
                    lua_pop(L, 1);
                    lua_pushnil(L);
                    success = false;
                }
                ++pushed;
            }
        } else if (t == LUA_TSTRING) {
            const char* p = lua_tostring(L, i);
            if (!p || p[0] != '*') return luaL_argerror(L, i, "invalid option");
            switch (p[1]) {
                case 'n': {
                    double d = 0.0;
                    if (read_number(f, &d)) {
                        lua_pushnumber(L, d);
                    } else {
                        lua_pushnil(L);
                        success = false;
                    }
                    ++pushed;
                    break;
                }
                case 'l': {
                    std::string line;
                    if (read_line(f, &line)) {
                        lua_pushlstring(L, line.data(), line.size());
                    } else {
                        lua_pushnil(L);
                        success = false;
                    }
                    ++pushed;
                    break;
                }
                case 'a': {
                    read_chars(L, f, std::numeric_limits<uint64_t>::max());
                    ++pushed;
                    break;
                }
                default:
                    return luaL_argerror(L, i, "invalid format");
            }
        } else {
            return luaL_argerror(L, i, "invalid option");
        }
    }
    return pushed;
}

int do_write(lua_State* L, LuaFile* f, int first) {
    const int top = lua_gettop(L);
    std::string err;
    for (int i = first; i <= top; ++i) {
        if (lua_type(L, i) == LUA_TNUMBER) {
            char buf[64];
            const int n = std::snprintf(buf, sizeof(buf), LUA_NUMBER_FMT,
                                        static_cast<double>(lua_tonumber(L, i)));
            const size_t len =
                n < 0 ? 0 : (size_t(n) < sizeof(buf) ? size_t(n) : sizeof(buf) - 1);
            if (len == 0 && n < 0) return fail(L, "format error");
            if (!raw_write(f, buf, len)) {
                err = nimbus::platform::last_error();
                if (err.empty()) err = "write failed";
                return fail(L, err);
            }
        } else {
            size_t len = 0;
            const char* s = luaL_checklstring(L, i, &len);
            if (!raw_write(f, s, len)) {
                err = nimbus::platform::last_error();
                if (err.empty()) err = "write failed";
                return fail(L, err);
            }
        }
    }
    return ok_bool(L);
}

LuaFile* registry_file(lua_State* L, const char* key) {
    lua_getfield(L, LUA_REGISTRYINDEX, key);
    LuaFile* f = static_cast<LuaFile*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return f;
}

// ---------------------------------------------------------------------------
// Path resolution (save-root redirect for relative io.open paths)
// ---------------------------------------------------------------------------

std::string resolve_path(LuaBridge* bridge, const char* path, const char* mode) {
    std::string resolved(path ? path : "");
    if (bridge && bridge->host().save_root) {
        const std::string root = bridge->host().save_root();
        const bool absolute =
            !resolved.empty() &&
            (resolved[0] == '/' || resolved[0] == '\\' ||
             (resolved.size() > 1 && resolved[1] == ':'));
        if (!root.empty() && !absolute) {
            resolved = nimbus::platform::join_path(root, resolved);
            if (mode && (mode[0] == 'w' || mode[0] == 'a' || std::strchr(mode, '+'))) {
                const std::string parent = nimbus::platform::parent_path(resolved);
                if (!parent.empty()) nimbus::platform::create_directories(parent);
            }
        }
    }
    return resolved;
}

// ---------------------------------------------------------------------------
// File methods
// ---------------------------------------------------------------------------

int f_close(lua_State* L);

int close_file(lua_State* L, LuaFile* f) {
    if (f->std != LuaFile::Std::None) return fail(L, "cannot close standard file");
    const bool ok = f->file.close();
    f->closed = true;
    if (!ok) {
        const std::string err = nimbus::platform::last_error();
        return fail(L, err.empty() ? "close failed" : err);
    }
    return ok_bool(L);
}

int f_close(lua_State* L) { return close_file(L, to_file(L, 1)); }

int io_close(lua_State* L) {
    if (lua_gettop(L) == 0) {
        LuaFile* f = registry_file(L, kRegOutput);
        if (!f) return fail(L, "standard output file is closed");
        return close_file(L, f);
    }
    return f_close(L);
}

int f_read(lua_State* L) {
    LuaFile* f = to_file(L, 1);
    return do_read(L, f, 2);
}

int io_read(lua_State* L) {
    LuaFile* f = registry_file(L, kRegInput);
    if (!f || f->closed) return luaL_error(L, "standard input file is closed");
    return do_read(L, f, 1);
}

int f_write(lua_State* L) {
    LuaFile* f = to_file(L, 1);
    return do_write(L, f, 2);
}

int io_write(lua_State* L) {
    LuaFile* f = registry_file(L, kRegOutput);
    if (!f || f->closed) return luaL_error(L, "standard output file is closed");
    return do_write(L, f, 1);
}

int f_flush(lua_State* L) {
    LuaFile* f = to_file(L, 1);
    bool ok = true;
    if (f->std == LuaFile::Std::Out) {
        ok = nimbus::platform::flush_stdout();
    } else if (f->std == LuaFile::Std::None) {
        ok = f->file.flush();
    }
    if (!ok) {
        const std::string err = nimbus::platform::last_error();
        return fail(L, err.empty() ? "flush failed" : err);
    }
    return ok_bool(L);
}

int io_flush(lua_State* L) {
    LuaFile* f = registry_file(L, kRegOutput);
    if (!f || f->closed) return luaL_error(L, "standard output file is closed");
    if (f->std == LuaFile::Std::Out) {
        if (!nimbus::platform::flush_stdout()) return fail(L, "flush failed");
        return ok_bool(L);
    }
    if (f->std == LuaFile::Std::None && !f->file.flush()) {
        return fail(L, "flush failed");
    }
    return ok_bool(L);
}

int f_seek(lua_State* L) {
    LuaFile* f = to_file(L, 1);
    const char* w = luaL_optstring(L, 2, "cur");
    nimbus::platform::File::Whence whence = nimbus::platform::File::Whence::Cur;
    if (std::strcmp(w, "set") == 0) {
        whence = nimbus::platform::File::Whence::Set;
    } else if (std::strcmp(w, "cur") == 0) {
        whence = nimbus::platform::File::Whence::Cur;
    } else if (std::strcmp(w, "end") == 0) {
        whence = nimbus::platform::File::Whence::End;
    } else {
        return luaL_argerror(L, 2, "invalid option");
    }
    const lua_Integer offset = luaL_optinteger(L, 3, 0);
    if (f->std != LuaFile::Std::None) return fail(L, "cannot seek on standard stream");
    sync_ungot(f);
    const int64_t pos = f->file.seek(int64_t(offset), whence);
    if (pos < 0) {
        const std::string err = nimbus::platform::last_error();
        return fail(L, err.empty() ? "seek failed" : err);
    }
    lua_pushinteger(L, lua_Integer(pos));
    return 1;
}

int f_setvbuf(lua_State* L) {
    to_file(L, 1);
    static const char* const modes[] = {"no", "full", "line", nullptr};
    luaL_checkoption(L, 2, nullptr, modes);
    (void)luaL_optinteger(L, 3, 0);
    return ok_bool(L);
}

int io_readline(lua_State* L) {
    LuaFile* f = static_cast<LuaFile*>(lua_touserdata(L, lua_upvalueindex(1)));
    const bool toclose = lua_toboolean(L, lua_upvalueindex(2)) != 0;
    if (!f || f->closed) return luaL_error(L, "file is already closed");
    std::string line;
    if (read_line(f, &line)) {
        lua_pushlstring(L, line.data(), line.size());
        return 1;
    }
    if (toclose && f->std == LuaFile::Std::None && !f->closed) {
        f->file.close();
        f->closed = true;
    }
    return 0;
}

int f_lines(lua_State* L) {
    to_file(L, 1);
    lua_pushvalue(L, 1);
    lua_pushboolean(L, 0);
    lua_pushcclosure(L, io_readline, 2);
    return 1;
}

int io_open(lua_State* L) {
    LuaBridge* bridge =
        static_cast<LuaBridge*>(lua_touserdata(L, lua_upvalueindex(1)));
    const char* filename = luaL_checkstring(L, 1);
    const char* mode = luaL_optstring(L, 2, "r");
    const std::string resolved = resolve_path(bridge, filename, mode);
    nimbus::platform::File file = nimbus::platform::File::open(resolved, mode);
    if (!file) {
        const std::string err = nimbus::platform::last_error();
        return fail(L, std::string(filename) + ": " + (err.empty() ? "open failed" : err));
    }
    LuaFile* f = push_file(L);
    f->file = std::move(file);
    return 1;
}

int io_lines(lua_State* L) {
    if (lua_isnoneornil(L, 1)) {
        lua_getfield(L, LUA_REGISTRYINDEX, kRegInput);
        LuaFile* f = static_cast<LuaFile*>(lua_touserdata(L, -1));
        if (!f || f->closed) {
            lua_pop(L, 1);
            return luaL_error(L, "standard input file is closed");
        }
        lua_pushboolean(L, 0);
        lua_pushcclosure(L, io_readline, 2);
        return 1;
    }
    LuaBridge* bridge =
        static_cast<LuaBridge*>(lua_touserdata(L, lua_upvalueindex(1)));
    const char* filename = luaL_checkstring(L, 1);
    const std::string resolved = resolve_path(bridge, filename, "r");
    nimbus::platform::File file = nimbus::platform::File::open(resolved, "r");
    if (!file) {
        const std::string err = nimbus::platform::last_error();
        return luaL_error(L, "%s: %s", filename, err.empty() ? "open failed" : err.c_str());
    }
    LuaFile* f = push_file(L);
    f->file = std::move(file);
    lua_pushboolean(L, 1);
    lua_pushcclosure(L, io_readline, 2);
    return 1;
}

int io_type(lua_State* L) {
    luaL_checkany(L, 1);
    void* ud = lua_touserdata(L, 1);
    if (!ud || lua_type(L, 1) != LUA_TUSERDATA || !lua_getmetatable(L, 1)) {
        lua_pushnil(L);
        return 1;
    }
    luaL_getmetatable(L, kFileMeta);
    const bool same = lua_rawequal(L, -1, -2) != 0;
    lua_pop(L, 2);
    if (!same) {
        lua_pushnil(L);
        return 1;
    }
    LuaFile* f = static_cast<LuaFile*>(ud);
    if (f->closed) {
        lua_pushliteral(L, "closed file");
    } else {
        lua_pushliteral(L, "file");
    }
    return 1;
}

int f_gc(lua_State* L) {
    LuaFile* f = static_cast<LuaFile*>(lua_touserdata(L, 1));
    if (!f) return 0;
    if (f->std == LuaFile::Std::None && !f->closed) {
        f->file.close();
        f->closed = true;
    }
    f->~LuaFile();
    return 0;
}

int f_tostring(lua_State* L) {
    LuaFile* f = static_cast<LuaFile*>(lua_touserdata(L, 1));
    if (!f || f->closed) {
        lua_pushliteral(L, "file (closed)");
    } else {
        lua_pushfstring(L, "file (%p)", static_cast<void*>(f));
    }
    return 1;
}

void set_funcs(lua_State* L, int table_idx, const luaL_Reg* regs) {
    for (const luaL_Reg* r = regs; r->name != nullptr; ++r) {
        lua_pushcfunction(L, r->func);
        lua_setfield(L, table_idx, r->name);
    }
}

void clear_registry(lua_State* L, const char* key) {
    lua_pushnil(L);
    lua_setfield(L, LUA_REGISTRYINDEX, key);
}

} // namespace

void install_lua_io(lua_State* L, LuaBridge* bridge) {
    // File metatable.
    luaL_newmetatable(L, kFileMeta);
    const int mt = lua_gettop(L);
    lua_pushvalue(L, mt);
    lua_setfield(L, mt, "__index");
    static const luaL_Reg file_methods[] = {
        {"close", f_close},      {"flush", f_flush},   {"lines", f_lines},
        {"read", f_read},        {"seek", f_seek},     {"setvbuf", f_setvbuf},
        {"write", f_write},      {"__gc", f_gc},       {"__tostring", f_tostring},
        {nullptr, nullptr},
    };
    set_funcs(L, mt, file_methods);
    lua_pop(L, 1);

    // Fresh io table (drop the old liolib table; block-list already removed
    // popen/tmpfile/input/output).
    lua_newtable(L);
    const int io_idx = lua_gettop(L);

    auto make_std = [&](LuaFile::Std s) -> LuaFile* {
        LuaFile* f = push_file(L);
        f->std = s;
        return f;
    };
    // stdin
    make_std(LuaFile::Std::In);
    lua_pushvalue(L, -1);
    lua_setfield(L, io_idx, "stdin");
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kRegInput);
    lua_pop(L, 1);
    // stdout
    make_std(LuaFile::Std::Out);
    lua_pushvalue(L, -1);
    lua_setfield(L, io_idx, "stdout");
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kRegOutput);
    lua_pop(L, 1);
    // stderr
    make_std(LuaFile::Std::Err);
    lua_setfield(L, io_idx, "stderr");

    static const luaL_Reg iolib[] = {
        {"close", io_close}, {"flush", io_flush}, {"read", io_read},
        {"type", io_type},   {"write", io_write}, {nullptr, nullptr},
    };
    set_funcs(L, io_idx, iolib);

    // open/lines need the bridge upvalue for the save-root redirect.
    lua_pushlightuserdata(L, bridge);
    lua_pushcclosure(L, io_open, 1);
    lua_setfield(L, io_idx, "open");

    lua_pushlightuserdata(L, bridge);
    lua_pushcclosure(L, io_lines, 1);
    lua_setfield(L, io_idx, "lines");

    lua_setglobal(L, LUA_IOLIBNAME);
    clear_registry(L, "oa.io.open"); // legacy wrapper slot from the old redirect
}

} // namespace oa::runtime
