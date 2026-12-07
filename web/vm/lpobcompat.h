/*
** POBWEB: LuaJIT 2.1 library compatibility for Path of Building.
*/

#ifndef lpobcompat_h
#define lpobcompat_h

#include "lua.h"

/* open the standard libraries as Path of Building sees them on LuaJIT */
LUALIB_API void (luaL_openpoblibs) (lua_State *L);

LUAMOD_API int (luaopen_bit) (lua_State *L);
LUAMOD_API int (luaopen_jit) (lua_State *L);

#endif
