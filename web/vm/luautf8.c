/*
** POBWEB: the 'lua-utf8' module (starwing/luautf8, vendored unmodified in
** luautf8/), renamed so it does not clash with Lua 5.4's own 'utf8' library.
*/
#define luaopen_utf8 luaopen_luautf8
#include "luautf8/lutf8lib.c"
