#pragma once
// Lua 5.1 io library backed by the shared platform file layer (UTF-8 paths).
// Replaces the vendored stdio io library after luaL_openlibs / block-list.

struct lua_State;

namespace oa::runtime {

class LuaBridge;

/// Install the platform-backed `io` table into L. `bridge` supplies the
/// save_root redirect for relative io.open paths (may be null).
void install_lua_io(lua_State* L, LuaBridge* bridge);

} // namespace oa::runtime
