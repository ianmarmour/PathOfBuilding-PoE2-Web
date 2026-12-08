/*
** POBWEB: LuaJIT 2.1 library compatibility for Path of Building.
**
** Path of Building runs on LuaJIT 2.1 (Lua 5.1 libraries plus a few 5.2
** extensions). This file adapts the Lua 5.4 standard libraries to that
** environment: the 'bit' library (LuaBitOp API), a 'jit' stub, the Lua 5.1
** functions removed in 5.4, and LuaJIT behaviour where it differs
** (raw table access in 'ipairs' and the table library, LuaJIT's 'table.sort'
** so that ties are ordered as natively, '_VERSION').
** See README.md in this directory.
*/

#define lpobcompat_c
#define LUA_LIB

#include "lprefix.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "lua.h"

#include "lauxlib.h"
#include "lualib.h"
#include "lpobcompat.h"
#include "llex.h"
#include "llimits.h"
#include "lobject.h"
#include "lfunc.h"
#include "lstate.h"
#include "lvm.h"


/*
** {======================================================
** 'bit' library (LuaBitOp API, LuaJIT semantics)
** =======================================================
*/

static int tobit (lua_Number n) {
  union { double d; unsigned long long u; } x;
  x.d = (double)n + 6755399441055744.0;  /* 2^52 + 2^51 */
  return (int)(unsigned int)x.u;
}

static int checkbit (lua_State *L, int arg) {
  return tobit(luaL_checknumber(L, arg));
}

static int pushbit (lua_State *L, int b) {
  lua_pushnumber(L, (lua_Number)b);
  return 1;
}

static int bit_tobit (lua_State *L) { return pushbit(L, checkbit(L, 1)); }
static int bit_bnot (lua_State *L) { return pushbit(L, ~checkbit(L, 1)); }

static int bit_bswap (lua_State *L) {
  unsigned int b = (unsigned int)checkbit(L, 1);
  b = (b >> 24) | ((b >> 8) & 0xff00u) | ((b & 0xff00u) << 8) | (b << 24);
  return pushbit(L, (int)b);
}

#define BIT_NARY(name, op) \
  static int bit_##name (lua_State *L) { \
    int i, n = lua_gettop(L); \
    int b = checkbit(L, 1); \
    for (i = 2; i <= n; i++) b op checkbit(L, i); \
    return pushbit(L, b); \
  }

BIT_NARY(band, &=)
BIT_NARY(bor, |=)
BIT_NARY(bxor, ^=)

static int bit_lshift (lua_State *L) {
  unsigned int b = (unsigned int)checkbit(L, 1);
  int n = checkbit(L, 2) & 31;
  return pushbit(L, (int)(b << n));
}

static int bit_rshift (lua_State *L) {
  unsigned int b = (unsigned int)checkbit(L, 1);
  int n = checkbit(L, 2) & 31;
  return pushbit(L, (int)(b >> n));
}

static int bit_arshift (lua_State *L) {
  int b = checkbit(L, 1);
  int n = checkbit(L, 2) & 31;
  return pushbit(L, b >> n);
}

static int bit_rol (lua_State *L) {
  unsigned int b = (unsigned int)checkbit(L, 1);
  int n = checkbit(L, 2) & 31;
  return pushbit(L, (int)((b << n) | (b >> ((32 - n) & 31))));
}

static int bit_ror (lua_State *L) {
  unsigned int b = (unsigned int)checkbit(L, 1);
  int n = checkbit(L, 2) & 31;
  return pushbit(L, (int)((b >> n) | (b << ((32 - n) & 31))));
}

static int bit_tohex (lua_State *L) {
  unsigned int b = (unsigned int)checkbit(L, 1);
  int n = lua_isnone(L, 2) ? 8 : checkbit(L, 2);
  int upper = 0;
  char buf[260];
  if (n < 0) { n = (int)(~(unsigned int)n + 1u); upper = 1; }
  if ((unsigned int)n > 254) n = 254;
  if (n < 8) b &= (1u << 4*n) - 1;
  snprintf(buf, sizeof(buf), upper ? "%.*X" : "%.*x", n, b);
  lua_pushstring(L, buf);
  return 1;
}

static const luaL_Reg bitlib[] = {
  {"tobit", bit_tobit}, {"bnot", bit_bnot}, {"band", bit_band},
  {"bor", bit_bor}, {"bxor", bit_bxor}, {"lshift", bit_lshift},
  {"rshift", bit_rshift}, {"arshift", bit_arshift}, {"rol", bit_rol},
  {"ror", bit_ror}, {"bswap", bit_bswap}, {"tohex", bit_tohex},
  {NULL, NULL}
};

LUAMOD_API int luaopen_bit (lua_State *L) {
  luaL_newlib(L, bitlib);
  return 1;
}

/* }====================================================== */


/*
** {======================================================
** 'jit' stub (no JIT compiler in the browser)
** =======================================================
*/

static int jit_nop (lua_State *L) { (void)L; return 0; }

static int jit_status (lua_State *L) {
  lua_pushboolean(L, 0);
  return 1;
}

static const luaL_Reg jitlib[] = {
  {"on", jit_nop}, {"off", jit_nop}, {"flush", jit_nop},
  {"status", jit_status}, {"attach", jit_nop},
  {NULL, NULL}
};

LUAMOD_API int luaopen_jit (lua_State *L) {
  luaL_newlib(L, jitlib);
  lua_newtable(L);  /* jit.opt */
  lua_pushcfunction(L, jit_nop);
  lua_setfield(L, -2, "start");
  lua_setfield(L, -2, "opt");
  lua_pushliteral(L, "LuaJIT 2.1.1774896198");
  lua_setfield(L, -2, "version");
  lua_pushinteger(L, 20199);
  lua_setfield(L, -2, "version_num");
  lua_pushliteral(L, "Other");
  lua_setfield(L, -2, "os");
  lua_pushliteral(L, "x64");
  lua_setfield(L, -2, "arch");
  return 1;
}

/* }====================================================== */


/*
** {======================================================
** Base library: Lua 5.1 functions, LuaJIT behaviour
** =======================================================
*/

/* raw 'ipairs', as LuaJIT (no metamethods) */
static int ipairsaux (lua_State *L) {
  lua_Integer i = luaL_checkinteger(L, 2) + 1;
  lua_pushinteger(L, i);
  return (lua_rawgeti(L, 1, i) == LUA_TNIL) ? 1 : 2;
}

static int pob_ipairs (lua_State *L) {
  luaL_checktype(L, 1, LUA_TTABLE);
  lua_pushcfunction(L, ipairsaux);
  lua_pushvalue(L, 1);
  lua_pushinteger(L, 0);
  return 3;
}

/* 'unpack' (also 'table.unpack'), raw as in LuaJIT */
static int pob_unpack (lua_State *L) {
  lua_Integer i, e;
  lua_Unsigned n;
  luaL_checktype(L, 1, LUA_TTABLE);
  i = luaL_optinteger(L, 2, 1);
  e = lua_isnoneornil(L, 3) ? (lua_Integer)lua_rawlen(L, 1)
                            : luaL_checkinteger(L, 3);
  if (i > e) return 0;
  n = (lua_Unsigned)e - i;
  if (l_unlikely(n >= (unsigned int)INT_MAX ||
                 !lua_checkstack(L, (int)(++n))))
    return luaL_error(L, "too many results to unpack");
  for (; i < e; i++)
    lua_rawgeti(L, 1, i);
  lua_rawgeti(L, 1, e);
  return (int)n;
}

static int pob_loadstring (lua_State *L) {
  size_t l;
  const char *s = luaL_checklstring(L, 1, &l);
  const char *chunkname = luaL_optstring(L, 2, s);
  if (luaL_loadbufferx(L, s, l, chunkname, NULL) == LUA_OK)
    return 1;
  luaL_pushfail(L);
  lua_insert(L, -2);
  return 2;
}

/* push the function designated by argument 1 (function or level) */
static int getfunc (lua_State *L, int opt) {
  if (lua_isfunction(L, 1)) {
    lua_pushvalue(L, 1);
    return 1;
  }
  else {
    lua_Debug ar;
    int level = opt ? (int)luaL_optinteger(L, 1, 1)
                    : (int)luaL_checkinteger(L, 1);
    luaL_argcheck(L, level >= 0, 1, "level must be non-negative");
    if (level == 0)
      return 0;  /* thread environment: the globals */
    if (lua_getstack(L, level, &ar) == 0)
      luaL_argerror(L, 1, "invalid level");
    lua_getinfo(L, "f", &ar);
    return 1;
  }
}

/* index of the environment (LUA_ENV) upvalue of function at 'idx', or 0 */
static int envupvalue (lua_State *L, int idx) {
  int i;
  const char *name;
  if (lua_iscfunction(L, idx)) return 0;
  for (i = 1; (name = lua_getupvalue(L, idx, i)) != NULL; i++) {
    lua_pop(L, 1);
    if (strcmp(name, LUA_ENV) == 0) return i;
  }
  return 0;
}

static int pob_getfenv (lua_State *L) {
  int up;
  if (!getfunc(L, 1) || (up = envupvalue(L, -1)) == 0) {
    lua_pushglobaltable(L);
    return 1;
  }
  lua_getupvalue(L, -1, up);
  return 1;
}

/* best effort: functions that use no globals have no '_ENV' upvalue */
static int pob_setfenv (lua_State *L) {
  int up;
  luaL_checktype(L, 2, LUA_TTABLE);
  if (!getfunc(L, 0))
    return 0;
  up = envupvalue(L, -1);
  if (up != 0) {
    /* give the function a private '_ENV' upvalue holding the new table */
    luaL_loadstring(L, "local e = ... return function() return e end");
    lua_pushvalue(L, 2);
    lua_call(L, 1, 1);
    lua_upvaluejoin(L, -2, up, -1, 1);
    lua_pop(L, 1);
  }
  return 1;
}

/* }====================================================== */


/*
** {======================================================
** Table library (LuaJIT)
** =======================================================
*/

static lua_Integer rawlen (lua_State *L, int idx) {
  return (lua_Integer)lua_rawlen(L, idx);
}

static int tinsert (lua_State *L) {
  lua_Integer i, n;
  luaL_checktype(L, 1, LUA_TTABLE);
  i = rawlen(L, 1) + 1;
  switch (lua_gettop(L)) {
    case 2: break;
    case 3: {
      for (n = luaL_checkinteger(L, 2); i > n; i--) {
        lua_rawgeti(L, 1, i - 1);
        lua_rawseti(L, 1, i);
      }
      i = n;
      break;
    }
    default:
      return luaL_error(L, "wrong number of arguments to 'insert'");
  }
  lua_rawseti(L, 1, i);  /* t[i] = v */
  return 0;
}

static int tremove (lua_State *L) {
  lua_Integer len, pos;
  luaL_checktype(L, 1, LUA_TTABLE);
  len = rawlen(L, 1);
  if (lua_isnoneornil(L, 2)) {
    if (len == 0) return 0;
    lua_geti(L, 1, len);
    lua_pushnil(L);
    lua_seti(L, 1, len);
    return 1;
  }
  pos = luaL_checkinteger(L, 2);
  if (pos >= 1 && pos <= len) {
    lua_Integer i;
    lua_geti(L, 1, pos);
    for (i = pos + 1; i <= len; i++) {
      lua_geti(L, 1, i);
      lua_seti(L, 1, i - 1);
    }
    lua_pushnil(L);
    lua_seti(L, 1, len);
    return 1;
  }
  return 0;
}

static int tconcat (lua_State *L) {
  luaL_Buffer b;
  size_t lsep;
  const char *sep;
  lua_Integer i, last;
  luaL_checktype(L, 1, LUA_TTABLE);
  sep = luaL_optlstring(L, 2, "", &lsep);
  i = luaL_optinteger(L, 3, 1);
  last = lua_isnoneornil(L, 4) ? rawlen(L, 1) : luaL_checkinteger(L, 4);
  luaL_buffinit(L, &b);
  for (; i <= last; i++) {
    int t = lua_rawgeti(L, 1, i);
    if (l_unlikely(t != LUA_TSTRING && t != LUA_TNUMBER))
      return luaL_error(L, "invalid value (%s) at index %I in table for "
                        "'concat'", lua_typename(L, t), (LUAI_UACINT)i);
    luaL_addvalue(&b);
    if (i != last)
      luaL_addlstring(&b, sep, lsep);
  }
  luaL_pushresult(&b);
  return 1;
}

static int tmaxn (lua_State *L) {
  lua_Number m = 0;
  luaL_checktype(L, 1, LUA_TTABLE);
  lua_pushnil(L);
  while (lua_next(L, 1)) {
    lua_pop(L, 1);  /* value */
    if (lua_type(L, -1) == LUA_TNUMBER) {
      lua_Number n = lua_tonumber(L, -1);
      if (n > m) m = n;
    }
  }
  lua_pushnumber(L, m);
  return 1;
}

static int tgetn (lua_State *L) {
  luaL_checktype(L, 1, LUA_TTABLE);
  lua_pushinteger(L, rawlen(L, 1));
  return 1;
}

static int tforeachi (lua_State *L) {
  lua_Integer i, n;
  luaL_checktype(L, 1, LUA_TTABLE);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  n = rawlen(L, 1);
  for (i = 1; i <= n; i++) {
    lua_pushvalue(L, 2);
    lua_pushinteger(L, i);
    lua_geti(L, 1, i);
    lua_call(L, 2, 1);
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 1);
  }
  return 0;
}

static int tforeach (lua_State *L) {
  luaL_checktype(L, 1, LUA_TTABLE);
  luaL_checktype(L, 2, LUA_TFUNCTION);
  lua_pushnil(L);
  while (lua_next(L, 1)) {
    lua_pushvalue(L, 2);
    lua_pushvalue(L, -3);  /* key */
    lua_pushvalue(L, -3);  /* value */
    lua_call(L, 2, 1);
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 2);  /* result and value */
  }
  return 0;
}


/* LuaJIT's (Lua 5.1's) quicksort, so that ties end up in the same order */

static void set2 (lua_State *L, lua_Integer i, lua_Integer j) {
  lua_rawseti(L, 1, i);
  lua_rawseti(L, 1, j);
}

static int sort_comp (lua_State *L, int a, int b) {
  if (!lua_isnil(L, 2)) {  /* function? */
    int res;
    lua_pushvalue(L, 2);
    lua_pushvalue(L, a-1);  /* -1 to compensate function */
    lua_pushvalue(L, b-2);  /* -2 to compensate function and 'a' */
    lua_call(L, 2, 1);
    res = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return res;
  }
  else  /* a < b? */
    return lua_compare(L, a, b, LUA_OPLT);
}

static void sorterror (lua_State *L) {
  luaL_error(L, "invalid order function for sorting");
}

static void auxsort (lua_State *L, lua_Integer l, lua_Integer u) {
  while (l < u) {  /* for tail recursion */
    lua_Integer i, j;
    /* sort elements a[l], a[(l+u)/2] and a[u] */
    lua_rawgeti(L, 1, l);
    lua_rawgeti(L, 1, u);
    if (sort_comp(L, -1, -2))  /* a[u] < a[l]? */
      set2(L, l, u);  /* swap a[l] - a[u] */
    else
      lua_pop(L, 2);
    if (u-l == 1) break;  /* only 2 elements */
    i = (l+u)/2;
    lua_rawgeti(L, 1, i);
    lua_rawgeti(L, 1, l);
    if (sort_comp(L, -2, -1)) {  /* a[i]<a[l]? */
      set2(L, i, l);
    }
    else {
      lua_pop(L, 1);  /* remove a[l] */
      lua_rawgeti(L, 1, u);
      if (sort_comp(L, -1, -2))  /* a[u]<a[i]? */
        set2(L, i, u);
      else
        lua_pop(L, 2);
    }
    if (u-l == 2) break;  /* only 3 elements */
    lua_rawgeti(L, 1, i);  /* Pivot */
    lua_pushvalue(L, -1);
    lua_rawgeti(L, 1, u-1);
    set2(L, i, u-1);
    /* a[l] <= P == a[u-1] <= a[u], only need to sort from l+1 to u-2 */
    i = l; j = u-1;
    for (;;) {  /* invariant: a[l..i] <= P <= a[j..u] */
      /* repeat ++i until a[i] >= P */
      while (lua_rawgeti(L, 1, ++i), sort_comp(L, -1, -2)) {
        if (i>=u) sorterror(L);
        lua_pop(L, 1);  /* remove a[i] */
      }
      /* repeat --j until a[j] <= P */
      while (lua_rawgeti(L, 1, --j), sort_comp(L, -3, -1)) {
        if (j<=l) sorterror(L);
        lua_pop(L, 1);  /* remove a[j] */
      }
      if (j<i) {
        lua_pop(L, 3);  /* pop pivot, a[i], a[j] */
        break;
      }
      set2(L, i, j);
    }
    lua_rawgeti(L, 1, u-1);
    lua_rawgeti(L, 1, i);
    set2(L, u-1, i);  /* swap pivot (a[u-1]) with a[i] */
    /* a[l..i-1] <= a[i] == P <= a[i+1..u] */
    /* adjust so that smaller half is in [j..i] and larger one in [l..u] */
    if (i-l < u-i) {
      j=l; i=i-1; l=i+2;
    }
    else {
      j=i+1; i=u; u=j-2;
    }
    auxsort(L, j, i);  /* call recursively the smaller one */
  }  /* repeat the routine for the larger one */
}

static int tsort (lua_State *L) {
  lua_Integer n;
  luaL_checktype(L, 1, LUA_TTABLE);
  n = rawlen(L, 1);
  luaL_checkstack(L, 40, "");  /* assume array is smaller than 2^40 */
  if (!lua_isnoneornil(L, 2))  /* is there a 2nd argument? */
    luaL_checktype(L, 2, LUA_TFUNCTION);
  lua_settop(L, 2);
  auxsort(L, 1, n);
  return 0;
}

static const luaL_Reg tablib[] = {
  {"insert", tinsert}, {"remove", tremove}, {"concat", tconcat},
  {"sort", tsort}, {"maxn", tmaxn}, {"getn", tgetn},
  {"foreach", tforeach}, {"foreachi", tforeachi}, {"unpack", pob_unpack},
  {NULL, NULL}
};

/* }====================================================== */


/*
** {======================================================
** Math library: Lua 5.1 functions
** =======================================================
*/

static int math_pow (lua_State *L) {
  lua_pushnumber(L, pow(luaL_checknumber(L, 1), luaL_checknumber(L, 2)));
  return 1;
}

static int math_atan2 (lua_State *L) {
  lua_pushnumber(L, atan2(luaL_checknumber(L, 1), luaL_checknumber(L, 2)));
  return 1;
}

static int math_log10 (lua_State *L) {
  lua_pushnumber(L, log10(luaL_checknumber(L, 1)));
  return 1;
}

static int math_ldexp (lua_State *L) {
  lua_pushnumber(L, ldexp(luaL_checknumber(L, 1),
                          (int)luaL_checkinteger(L, 2)));
  return 1;
}

static int math_frexp (lua_State *L) {
  int e;
  lua_pushnumber(L, frexp(luaL_checknumber(L, 1), &e));
  lua_pushinteger(L, e);
  return 2;
}

static int math_cosh (lua_State *L) {
  lua_pushnumber(L, cosh(luaL_checknumber(L, 1)));
  return 1;
}

static int math_sinh (lua_State *L) {
  lua_pushnumber(L, sinh(luaL_checknumber(L, 1)));
  return 1;
}

static int math_tanh (lua_State *L) {
  lua_pushnumber(L, tanh(luaL_checknumber(L, 1)));
  return 1;
}

/* LuaJIT's PRNG (Tausworthe, period 2^223) and 'math.random' semantics:
   the same sequences as natively, and float arguments are not truncated */

typedef struct PRNGState { unsigned long long u[4]; } PRNGState;

#define TW223_GEN(rs, z, r, i, k, q, s) \
  z = rs->u[i]; \
  z = (((z<<q)^z) >> (k-s)) ^ ((z&((unsigned long long)-1 << (64-k)))<<s); \
  r ^= z; rs->u[i] = z;

static unsigned long long prng_u64 (PRNGState *rs) {
  unsigned long long z, r = 0;
  TW223_GEN(rs, z, r, 0, 63, 31, 18)
  TW223_GEN(rs, z, r, 1, 58, 19, 28)
  TW223_GEN(rs, z, r, 2, 55, 24,  7)
  TW223_GEN(rs, z, r, 3, 47, 21,  8)
  return r;
}

static void prng_seed (PRNGState *rs, double d) {
  unsigned int r = 0x11090601;  /* 64-k[i] as four 8 bit constants. */
  int i;
  for (i = 0; i < 4; i++) {
    union { double d; unsigned long long u; } u;
    unsigned int m = 1u << (r&255);
    r >>= 8;
    u.d = d = d * 3.14159265358979323846 + 2.7182818284590452354;
    if (u.u < m) u.u += m;  /* Ensure k[i] MSB of u[i] are non-zero. */
    rs->u[i] = u.u;
  }
  for (i = 0; i < 10; i++)
    (void)prng_u64(rs);
}

static int math_random (lua_State *L) {
  int n = lua_gettop(L);
  PRNGState *rs = (PRNGState *)lua_touserdata(L, lua_upvalueindex(1));
  union { double d; unsigned long long u; } u;
  double d;
  u.u = (prng_u64(rs) & 0x000fffffffffffffULL) | 0x3ff0000000000000ULL;
  d = u.d - 1.0;
  if (n > 0) {
    double r1 = luaL_checknumber(L, 1);
    if (n == 1)
      d = floor(d*r1) + 1.0;  /* d is an int in range [1, r1] */
    else {
      double r2 = luaL_checknumber(L, 2);
      d = floor(d*(r2-r1+1.0)) + r1;  /* d is an int in range [r1, r2] */
    }
  }  /* else: d is a double in range [0, 1] */
  lua_pushnumber(L, d);
  return 1;
}

static int math_randomseed (lua_State *L) {
  PRNGState *rs = (PRNGState *)lua_touserdata(L, lua_upvalueindex(1));
  if (!lua_isnone(L, 1))
    prng_seed(rs, luaL_checknumber(L, 1));
  else
    prng_seed(rs, (double)time(NULL) + (double)clock());
  return 0;
}

static void openrandom (lua_State *L) {
  static const luaL_Reg randfuncs[] = {
    {"random", math_random}, {"randomseed", math_randomseed},
    {NULL, NULL}
  };
  PRNGState *rs;
  lua_getglobal(L, LUA_MATHLIBNAME);
  rs = (PRNGState *)lua_newuserdatauv(L, sizeof(PRNGState), 0);
  rs->u[0] = 0xa0d277570a345b8cULL;  /* LuaJIT's fixed initial seed */
  rs->u[1] = 0x764a296c5d4aa64fULL;
  rs->u[2] = 0x51220704070adeaaULL;
  rs->u[3] = 0x2a2717b5a7b7b927ULL;
  luaL_setfuncs(L, randfuncs, 1);
  lua_pop(L, 1);
}

static const luaL_Reg mathlib[] = {
  {"pow", math_pow}, {"atan2", math_atan2}, {"log10", math_log10},
  {"ldexp", math_ldexp}, {"frexp", math_frexp}, {"cosh", math_cosh},
  {"sinh", math_sinh}, {"tanh", math_tanh},
  {NULL, NULL}
};

/* }====================================================== */


static void setfuncs (lua_State *L, const char *lib, const luaL_Reg *l) {
  lua_getglobal(L, lib);
  luaL_setfuncs(L, l, 0);
  lua_pop(L, 1);
}

static void preload (lua_State *L, const char *name, lua_CFunction f) {
  luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_PRELOAD_TABLE);
  lua_pushcfunction(L, f);
  lua_setfield(L, -2, name);
  lua_pop(L, 1);
}


/*
** {======================================================
** Native versions of Path of Building's 64-bit flag helpers
** =======================================================
** Data/Global.lua defines OR64, AND64 and XOR64 in Lua (LuaJIT's bit
** operations are 32-bit), and ModDB, ModStore and the calculation modules
** call them in their hottest loops. 'luaL_pobnative' replaces each of them
** with C code doing the same arithmetic, but only when the function is the
** one below: same bytecode, same constants, same upvalue values (compared
** with 'REF64' compiled here). An upstream change to them therefore keeps
** the Lua code. The C versions take only number arguments and pass any
** other call to the Lua function, so results and errors are the same.
*/

static const char REF64[] =
"local HIGH_MASK_53 = 0x1FFFFF\n"
"local bit_band, bit_bor, bit_bxor = bit.band, bit.bor, bit.bxor\n"
"local m_floor = math.floor\n"
"local function or2(a, b)\n"
"	local high = bit_bor(m_floor(a / 0x100000000), m_floor(b / 0x100000000))\n"
"	local low = bit_bor(a % 0x100000000, b % 0x100000000)\n"
"	return bit_band(high, HIGH_MASK_53) * 0x100000000 + low\n"
"end\n"
"local function and2(a, b)\n"
"	local high = bit_band(m_floor(a / 0x100000000), m_floor(b / 0x100000000))\n"
"	local low = bit_band(a % 0x100000000, b % 0x100000000)\n"
"	return bit_band(high, HIGH_MASK_53) * 0x100000000 + low\n"
"end\n"
"local function xor2(a, b)\n"
"	local high = bit_bxor(m_floor(a / 0x100000000), m_floor(b / 0x100000000))\n"
"	local low = bit_bxor(a % 0x100000000, b % 0x100000000)\n"
"	return bit_band(high, HIGH_MASK_53) * 0x100000000 + low\n"
"end\n"
"function OR64(a, b, c, d, e, f, g, h)\n"
"	if b == nil then return a or 0 end\n"
"	local r = or2(a, b)\n"
"	if c == nil then return r end\n"
"	r = or2(r, c)\n"
"	if d == nil then return r end\n"
"	r = or2(r, d)\n"
"	if e == nil then return r end\n"
"	r = or2(r, e)\n"
"	if f == nil then return r end\n"
"	r = or2(r, f)\n"
"	if g == nil then return r end\n"
"	r = or2(r, g)\n"
"	if h == nil then return r end\n"
"	return or2(r, h)\n"
"end\n"
"function AND64(a, b, c, d, e, f, g, h)\n"
"	if b == nil then return a or 0 end\n"
"	local r = and2(a, b)\n"
"	if c == nil then return r end\n"
"	r = and2(r, c)\n"
"	if d == nil then return r end\n"
"	r = and2(r, d)\n"
"	if e == nil then return r end\n"
"	r = and2(r, e)\n"
"	if f == nil then return r end\n"
"	r = and2(r, f)\n"
"	if g == nil then return r end\n"
"	r = and2(r, g)\n"
"	if h == nil then return r end\n"
"	return and2(r, h)\n"
"end\n"
"function XOR64(a, b, c, d, e, f, g, h)\n"
"	if b == nil then return a or 0 end\n"
"	local r = xor2(a, b)\n"
"	if c == nil then return r end\n"
"	r = xor2(r, c)\n"
"	if d == nil then return r end\n"
"	r = xor2(r, d)\n"
"	if e == nil then return r end\n"
"	r = xor2(r, e)\n"
"	if f == nil then return r end\n"
"	r = xor2(r, f)\n"
"	if g == nil then return r end\n"
"	r = xor2(r, g)\n"
"	if h == nil then return r end\n"
"	return xor2(r, h)\n"
"end\n";

static const char *const names64[] = {"OR64", "AND64", "XOR64"};
static const char refkey64 = 0;  /* registry key of REF64's functions */

/* identical values: numbers compare bit for bit (so -0 differs from 0) */
static int samevalue (const TValue *a, const TValue *b) {
  if (ttypetag(a) != ttypetag(b)) return 0;
  if (ttisfloat(a)) {
    lua_Number x = fltvalue(a), y = fltvalue(b);
    return memcmp(&x, &y, sizeof(lua_Number)) == 0;
  }
  return luaV_rawequalobj(a, b);
}

static int sameclosure (const TValue *a, const TValue *b, int depth);

/* the same code, ignoring debug information */
static int sameproto (const Proto *a, const Proto *b, int depth) {
  int i;
  if (depth > 8) return 0;
  if (a->numparams != b->numparams || a->is_vararg != b->is_vararg ||
      a->maxstacksize != b->maxstacksize || a->sizecode != b->sizecode ||
      a->sizek != b->sizek || a->sizeupvalues != b->sizeupvalues ||
      a->sizep != b->sizep)
    return 0;
  if (memcmp(a->code, b->code, a->sizecode * sizeof(Instruction)) != 0)
    return 0;
  for (i = 0; i < a->sizek; i++)
    if (!samevalue(&a->k[i], &b->k[i])) return 0;
  for (i = 0; i < a->sizeupvalues; i++) {
    if (a->upvalues[i].instack != b->upvalues[i].instack ||
        a->upvalues[i].idx != b->upvalues[i].idx ||
        a->upvalues[i].kind != b->upvalues[i].kind)
      return 0;
  }
  for (i = 0; i < a->sizep; i++)
    if (!sameproto(a->p[i], b->p[i], depth + 1)) return 0;
  return 1;
}

/* Lua closures with the same code and the same upvalue values */
static int sameclosure (const TValue *a, const TValue *b, int depth) {
  const LClosure *ca, *cb;
  int i;
  if (!ttisLclosure(a) || !ttisLclosure(b)) return samevalue(a, b);
  ca = clLvalue(a); cb = clLvalue(b);
  if (!sameproto(ca->p, cb->p, depth)) return 0;
  for (i = 0; i < ca->nupvalues; i++) {
    const TValue *ua = ca->upvals[i]->v.p, *ub = cb->upvals[i]->v.p;
    if (ttisLclosure(ua) ? !sameclosure(ua, ub, depth + 1)
                         : !samevalue(ua, ub))
      return 0;
  }
  return 1;
}

static lua_Number op64 (int op, lua_Number a, lua_Number b) {
  /* the steps of or2/and2/xor2, with 'bit' and '%' as the VM does them */
  const lua_Number w = 4294967296.0;  /* 0x100000000 */
  int ha = tobit(l_mathop(floor)(a / w)), hb = tobit(l_mathop(floor)(b / w));
  lua_Number ma, mb;
  int la, lb, high, low;
  luai_nummod(NULL, a, w, ma);
  luai_nummod(NULL, b, w, mb);
  la = tobit(ma); lb = tobit(mb);
  switch (op) {
    case 0: high = ha | hb; low = la | lb; break;
    case 1: high = ha & hb; low = la & lb; break;
    default: high = ha ^ hb; low = la ^ lb; break;
  }
  return (lua_Number)(high & 0x1FFFFF) * w + (lua_Number)low;
}

static int native64 (lua_State *L) {
  int op = (int)lua_tointeger(L, lua_upvalueindex(2));
  int i, used, n = lua_gettop(L);
  lua_Number r;
  if (lua_isnoneornil(L, 2)) {  /* 'return a or 0' */
    if (lua_toboolean(L, 1)) lua_settop(L, 1);
    else lua_pushnumber(L, 0);
    return 1;
  }
  /* the arguments used: up to the first nil after the second, at most 8 */
  for (used = 2; used < 8 && !lua_isnoneornil(L, used + 1); used++) ;
  for (i = 1; i <= used; i++)
    if (lua_type(L, i) != LUA_TNUMBER) goto lua;
  r = lua_tonumber(L, 1);
  for (i = 2; i <= used; i++) r = op64(op, r, lua_tonumber(L, i));
  lua_pushnumber(L, r);
  return 1;
 lua:  /* anything else: the Lua function */
  lua_pushvalue(L, lua_upvalueindex(1));
  lua_insert(L, 1);
  lua_call(L, n, LUA_MULTRET);
  return lua_gettop(L);
}

/* push the table of REF64's functions, compiling it the first time */
static int pushref64 (lua_State *L) {
  if (lua_rawgetp(L, LUA_REGISTRYINDEX, &refkey64) == LUA_TTABLE) return 1;
  lua_pop(L, 1);
  if (luaL_loadbufferx(L, REF64, sizeof(REF64) - 1, "=REF64", "t") != LUA_OK)
    return 0;
  lua_newtable(L);  /* environment: reads globals, keeps its own */
  lua_newtable(L);
  lua_pushglobaltable(L);
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, -2);
  lua_pushvalue(L, -1);
  lua_setupvalue(L, -3, 1);  /* _ENV */
  lua_insert(L, -2);
  if (lua_pcall(L, 0, 0, 0) != LUA_OK) return 0;
  lua_pushvalue(L, -1);
  lua_rawsetp(L, LUA_REGISTRYINDEX, &refkey64);
  return 1;
}

LUALIB_API void luaL_pobnative (lua_State *L) {
  int i, top = lua_gettop(L);
  for (i = 0; i < 3; i++) {
    if (lua_getglobal(L, names64[i]) != LUA_TFUNCTION ||
        lua_iscfunction(L, -1)) {
      lua_settop(L, top);
      continue;
    }
    if (!pushref64(L)) {
      lua_settop(L, top);
      return;
    }
    lua_getfield(L, -1, names64[i]);
    if (sameclosure(s2v(L->top.p - 1), s2v(L->top.p - 3), 0)) {
      lua_pushvalue(L, top + 1);  /* the Lua function */
      lua_pushinteger(L, i);
      lua_pushcclosure(L, native64, 2);
      lua_setglobal(L, names64[i]);
    }
    lua_settop(L, top);
  }
}

static int pob_native (lua_State *L) {
  luaL_pobnative(L);
  return 0;
}

/* }====================================================== */

LUALIB_API int luaopen_luautf8 (lua_State *L);  /* lua-utf8 (luautf8.c) */


LUALIB_API void luaL_openpoblibs (lua_State *L) {
  static const luaL_Reg basefuncs[] = {
    {"ipairs", pob_ipairs}, {"unpack", pob_unpack},
    {"loadstring", pob_loadstring}, {"getfenv", pob_getfenv},
    {"setfenv", pob_setfenv},
    {NULL, NULL}
  };
  luaL_openlibs(L);
  /* LuaJIT has no 'utf8' global (Path of Building uses 'lua-utf8') */
  lua_pushnil(L);
  lua_setglobal(L, "utf8");
  luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);
  lua_pushnil(L);
  lua_setfield(L, -2, "utf8");
  lua_pop(L, 1);
  lua_pushglobaltable(L);
  luaL_setfuncs(L, basefuncs, 0);
  lua_pushliteral(L, "Lua 5.1");
  lua_setfield(L, -2, "_VERSION");
  lua_pop(L, 1);
  setfuncs(L, LUA_TABLIBNAME, tablib);
  setfuncs(L, LUA_MATHLIBNAME, mathlib);
  openrandom(L);
  luaL_requiref(L, "bit", luaopen_bit, 1);
  luaL_requiref(L, "jit", luaopen_jit, 1);
  lua_pop(L, 2);
  preload(L, "lua-utf8", luaopen_luautf8);
  /* for hosts written in Lua (the test runner) */
  lua_pushcfunction(L, pob_native);
  lua_setfield(L, LUA_REGISTRYINDEX, "pobweb.native");
}
