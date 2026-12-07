/*
** $Id: ltable.c $
** Lua tables (hash)
** See Copyright Notice in lua.h
*/

#define ltable_c
#define LUA_CORE

#include "lprefix.h"


/*
** POBWEB: this file is rewritten to follow LuaJIT 2.1's table
** implementation (lj_tab.c), behind Lua 5.4's interface, so that tables
** have the same layout as in LuaJIT: 'pairs'/'next' visit number and
** boolean keys in the same order as in native Path of Building, and '#'
** gives the same border for tables with holes. The array part holds keys
** 0..alimit-1 (array[k] is key k) and 'alimit' is always its real size.
** Number keys hash like LuaJIT's (doubles, x86/x64 variant); strings hash
** differently, but LuaJIT randomizes their placement anyway.
**
** Implementation of tables (aka arrays, objects, or hash tables).
** Tables keep its elements in two parts: an array part and a hash part.
** Non-negative integer keys are all candidates to be kept in the array
** part. The actual size of the array is the largest 'n' such that
** more than half the slots between 1 and n are in use.
** Hash uses a mix of chained scatter table with Brent's variation.
** A main invariant of these tables is that, if an element is not
** in its main position (i.e. the 'original' position that its hash gives
** to it), then the colliding element is in its own main position.
** Hence even when the load factor reaches 100%, performance remains good.
*/

#include <math.h>
#include <limits.h>

#include "lua.h"

#include "ldebug.h"
#include "ldo.h"
#include "lgc.h"
#include "lmem.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"
#include "lvm.h"


#define MAXABITS	28		/* LJ_MAX_ABITS */
#define MAXASIZE	((1u << (MAXABITS - 1)) + 1)  /* LJ_MAX_ASIZE */
#define MAXHBITS	26		/* LJ_MAX_HBITS */


#define hashpow2(t,n)		(gnode(t, lmod((n), sizenode(t))))

/*
** for other types, it is better to avoid modulo by power of 2, as
** they can have many 2 factors.
*/
#define hashmod(t,n)	(gnode(t, ((n) % ((sizenode(t)-1)|1))))


#define hashstr(t,str)		hashpow2(t, (str)->hash)
#define hashboolean(t,p)	hashpow2(t, p)


#define hashpointer(t,p)	hashmod(t, point2uint(p))


#define dummynode		(&dummynode_)

static const Node dummynode_ = {
  {{NULL}, LUA_VEMPTY,  /* value's value and type */
   LUA_VNIL, 0, {NULL}}  /* key type, next, and key value */
};


static const TValue absentkey = {ABSTKEYCONSTANT};


/* 'next' of a node as a pointer (NULL at the end of a chain) */
#define nextnode(n)	(gnext(n) != 0 ? (n) + gnext(n) : NULL)
#define setnextnode(n,x)	(gnext(n) = ((x) != NULL ? cast_int((x) - (n)) : 0))


static unsigned int fls32 (unsigned int x) {  /* index of highest set bit */
#if defined(__GNUC__)
  return 31u - cast_uint(__builtin_clz(x));
#else
  unsigned int r = 0;
  while (x >>= 1) r++;
  return r;
#endif
}


/* LuaJIT's hsize2hbits: hash bits for 'size' hash entries */
unsigned int luaH_hbits (unsigned int size) {
  return size ? (size == 1 ? 1 : 1 + fls32(size - 1)) : 0;
}


#define rol32(x,n)	(((x) << (n)) | ((x) >> (32 - (n))))

/* LuaJIT's hashnum/hashrot (x86/x64 variant) */
static unsigned int hashnum (lua_Number n) {
  union { lua_Number n; unsigned long long u; } x;
  unsigned int lo, hi;
  x.n = n;
  lo = (unsigned int)x.u;
  hi = (unsigned int)(x.u >> 32) << 1;
  lo ^= hi; hi = rol32(hi, 14);
  lo -= hi; hi = rol32(hi, 5);
  hi ^= lo; hi -= rol32(lo, 13);
  return hi;
}

#define hashnumber(t,n)	(gnode(t, hashnum(n) & (sizenode(t) - 1)))


static Node *mainpositionTV (const Table *t, const TValue *key) {
  switch (ttypetag(key)) {
    case LUA_VNUMINT:
      return hashnumber(t, cast_num(ivalue(key)));
    case LUA_VNUMFLT:
      return hashnumber(t, fltvalue(key));
    case LUA_VSHRSTR: {
      TString *ts = tsvalue(key);
      return hashstr(t, ts);
    }
    case LUA_VLNGSTR: {
      TString *ts = tsvalue(key);
      return hashpow2(t, luaS_hashlongstr(ts));
    }
    case LUA_VFALSE:
      return hashboolean(t, 0);
    case LUA_VTRUE:
      return hashboolean(t, 1);
    case LUA_VLIGHTUSERDATA: {
      void *p = pvalue(key);
      return hashpointer(t, p);
    }
    case LUA_VLCF: {
      lua_CFunction f = fvalue(key);
      return hashpointer(t, f);
    }
    default: {
      GCObject *o = gcvalue(key);
      return hashpointer(t, o);
    }
  }
}


l_sinline Node *mainpositionfromnode (const Table *t, Node *nd) {
  TValue key;
  getnodekey(cast(lua_State *, NULL), &key, nd);
  return mainpositionTV(t, &key);
}


/*
** Check whether key 'k1' is equal to the key in node 'n2'. This
** equality is raw, so there are no metamethods. Floats with integer
** values have been normalized, so integers cannot be equal to
** floats. A true 'deadok' means to accept dead keys as equal to their
** original values (see Lua 5.4's ltable.c).
*/
static int equalkey (const TValue *k1, const Node *n2, int deadok) {
  if ((rawtt(k1) != keytt(n2)) &&  /* not the same variants? */
       !(deadok && keyisdead(n2) && iscollectable(k1)))
   return 0;  /* cannot be same key */
  switch (keytt(n2)) {
    case LUA_VNIL: case LUA_VFALSE: case LUA_VTRUE:
      return 1;
    case LUA_VNUMINT:
      return (ivalue(k1) == keyival(n2));
    case LUA_VNUMFLT:
      return luai_numeq(fltvalue(k1), fltvalueraw(keyval(n2)));
    case LUA_VLIGHTUSERDATA:
      return pvalue(k1) == pvalueraw(keyval(n2));
    case LUA_VLCF:
      return fvalue(k1) == fvalueraw(keyval(n2));
    case ctb(LUA_VLNGSTR):
      return luaS_eqlngstr(tsvalue(k1), keystrval(n2));
    default:
      return gcvalue(k1) == gcvalueraw(keyval(n2));
  }
}


LUAI_FUNC unsigned int luaH_realasize (const Table *t) {
  return t->alimit;
}


/*
** "Generic" get version. Finds keys whose value is empty, too (LuaJIT
** keeps such keys and reuses their nodes).
*/
static const TValue *getgeneric (Table *t, const TValue *key, int deadok) {
  Node *n = mainpositionTV(t, key);
  for (;;) {  /* check whether 'key' is somewhere in the chain */
    if (equalkey(key, n, deadok))
      return gval(n);  /* that's it */
    else {
      int nx = gnext(n);
      if (nx == 0)
        return &absentkey;  /* not found */
      n += nx;
    }
  }
}


/* normalize a key: integral floats become integers (LuaJIT keys) */
static const TValue *normkey (lua_State *L, const TValue *key, TValue *aux) {
  if (l_unlikely(ttisnil(key)))
    luaG_runerror(L, "table index is nil");
  else if (ttisfloat(key)) {
    lua_Number f = fltvalue(key);
    lua_Integer k;
    if (luaV_flttointeger(f, &k, F2Ieq)) {  /* does key fit in an integer? */
      setivalue(aux, k);
      return aux;
    }
    else if (l_unlikely(luai_numisnan(f)))
      luaG_runerror(L, "table index is NaN");
  }
  return key;
}


/*
** returns the index of a 'key' for table traversals (LuaJIT's
** lj_tab_keyindex): array slots 0..asize-1 come first, then the hash
** nodes. The beginning of a traversal is signaled by 0.
*/
static unsigned int findindex (lua_State *L, Table *t, TValue *key,
                               unsigned int asize) {
  unsigned int i;
  TValue ik;
  if (ttisnil(key)) return 0;  /* first iteration */
  if (ttisfloat(key)) {  /* keys are floats; normalize */
    lua_Integer k;
    if (luaV_flttointeger(fltvalue(key), &k, F2Ieq)) {
      setivalue(&ik, k);
      key = &ik;
    }
  }
  if (ttisinteger(key) && l_castS2U(ivalue(key)) < asize)
    return cast_uint(ivalue(key)) + 1;
  else {
    const TValue *n = getgeneric(t, key, 1);
    if (l_unlikely(isabstkey(n)))
      luaG_runerror(L, "invalid key to 'next'");  /* key not found */
    i = cast_int(nodefromval(n) - gnode(t, 0));  /* key index in hash table */
    /* hash elements are numbered after array ones */
    return (i + 1) + asize;
  }
}


int luaH_next (lua_State *L, Table *t, StkId key) {
  unsigned int asize = t->alimit;
  unsigned int i = findindex(L, t, s2v(key), asize);  /* find original key */
  for (; i < asize; i++) {  /* try first array part */
    if (!isempty(&t->array[i])) {  /* a non-empty entry? */
      setfltvalue(s2v(key), cast_num(i));  /* POBWEB: float keys */
      setobj2s(L, key + 1, &t->array[i]);
      return 1;
    }
  }
  for (i -= asize; cast_int(i) < sizenode(t); i++) {  /* hash part */
    if (!isempty(gval(gnode(t, i)))) {  /* a non-empty entry? */
      Node *n = gnode(t, i);
      getnodekey(L, s2v(key), n);
      if (ttisinteger(s2v(key)))  /* POBWEB: float keys */
        setfltvalue(s2v(key), cast_num(ivalue(s2v(key))));
      setobj2s(L, key + 1, gval(n));
      return 1;
    }
  }
  return 0;  /* no more elements */
}


static void freehash (lua_State *L, Node *node, int lsize, int dummy) {
  if (!dummy)
    luaM_freearray(L, node, cast_sizet(1) << lsize);
}


/*
** {=============================================================
** Rehash (LuaJIT's lj_tab_resize and rehashtab)
** ==============================================================
*/

/* create a new (empty) hash part with 2^hbits nodes, or none */
static void setnodevector (lua_State *L, Table *t, unsigned int hbits) {
  t->idxslot = NULL;  /* POBWEB: nodes move */
  if (hbits == 0) {  /* no elements to hash part? */
    t->node = cast(Node *, dummynode);  /* use common 'dummynode' */
    t->lsizenode = 0;
    t->lastfree = NULL;  /* signal that it is using dummy node */
  }
  else {
    int i, size;
    Node *node;
    if (hbits > MAXHBITS)
      luaG_runerror(L, "table overflow");
    size = 1 << hbits;
    node = luaM_newvector(L, size, Node);
    for (i = 0; i < size; i++) {
      Node *n = node + i;
      gnext(n) = 0;
      setnilkey(n);
      setempty(gval(n));
    }
    t->node = node;
    t->lsizenode = cast_byte(hbits);
    t->lastfree = node + size;  /* all positions are free */
  }
}


static TValue *setslot (lua_State *L, Table *t, const TValue *key);


/*
** Resize table 't' to an array part of 'asize' slots (keys 0..asize-1)
** and a hash part of 2^hbits nodes, re-inserting the entries in LuaJIT's
** order: first the array slots that no longer fit, then the old hash
** nodes, in node order.
*/
void luaH_resize (lua_State *L, Table *t, unsigned int asize,
                                          unsigned int hbits) {
  unsigned int i;
  unsigned int oldasize = t->alimit;
  Node *oldnode = t->node;
  int oldlsize = t->lsizenode;
  int olddummy = isdummy(t);
  if (asize > MAXASIZE)
    luaG_runerror(L, "table overflow");
  if (asize > oldasize) {  /* array part grows? */
    TValue *array = luaM_reallocvector(L, t->array, oldasize, asize, TValue);
    for (i = oldasize; i < asize; i++)  /* clear new slots */
      setempty(&array[i]);
    t->array = array;
    t->alimit = asize;
  }
  setnodevector(L, t, hbits);  /* create new (empty) hash part */
  if (asize < oldasize) {  /* array part shrinks? */
    TValue *array = t->array;
    t->alimit = asize;
    for (i = asize; i < oldasize; i++) {  /* reinsert old array values */
      if (!isempty(&array[i])) {
        TValue k;
        setivalue(&k, i);
        setobj2t(L, setslot(L, t, &k), &array[i]);
      }
    }
    t->array = luaM_reallocvector(L, array, oldasize, asize, TValue);
  }
  if (!olddummy) {  /* reinsert pairs from old hash part */
    int size = 1 << oldlsize;
    int j;
    for (j = 0; j < size; j++) {
      Node *old = oldnode + j;
      if (!isempty(gval(old))) {
        TValue k;
        getnodekey(L, &k, old);
        setobj2t(L, setslot(L, t, &k), gval(old));
      }
    }
  }
  freehash(L, oldnode, oldlsize, olddummy);
}


/* change the array size, keeping the hash size (lj_tab_reasize) */
void luaH_resizearray (lua_State *L, Table *t, unsigned int nasize) {
  luaH_resize(L, t, nasize, isdummy(t) ? 0 : t->lsizenode);
}


static unsigned int countint (const TValue *key, unsigned int *bins) {
  if (ttisinteger(key)) {
    lua_Integer k = ivalue(key);
    if (l_castS2U(k) < MAXASIZE) {
      unsigned int uk = cast_uint(k);
      bins[uk > 2 ? fls32(uk - 1) : 0]++;
      return 1;
    }
  }
  return 0;
}


static unsigned int countarray (const Table *t, unsigned int *bins) {
  unsigned int na, b, i;
  unsigned int asize = t->alimit;
  if (asize == 0) return 0;
  for (na = i = b = 0; b < MAXABITS; b++) {
    unsigned int n, top = 2u << b;
    if (top >= asize) {
      top = asize - 1;
      if (i > top)
        break;
    }
    for (n = 0; i <= top; i++)
      if (!isempty(&t->array[i]))
        n++;
    bins[b] += n;
    na += n;
  }
  return na;
}


static unsigned int counthash (const Table *t, unsigned int *bins,
                               unsigned int *narray) {
  unsigned int total, na;
  int i, size = sizenode(t);
  for (total = na = 0, i = 0; i < size; i++) {
    Node *n = gnode(t, i);
    if (!isempty(gval(n))) {
      TValue k;
      getnodekey(cast(lua_State *, NULL), &k, n);
      na += countint(&k, bins);
      total++;
    }
  }
  *narray += na;
  return total;
}


static unsigned int bestasize (unsigned int bins[], unsigned int *narray) {
  unsigned int b, sum, na = 0, sz = 0, nn = *narray;
  for (b = 0, sum = 0; 2*nn > (1u<<b) && sum != nn; b++)
    if (bins[b] > 0 && 2*(sum += bins[b]) > (1u<<b)) {
      sz = (2u<<b)+1;
      na = sum;
    }
  *narray = sz;
  return na;
}


static void rehash (lua_State *L, Table *t, const TValue *ek) {
  unsigned int bins[MAXABITS];
  unsigned int total, asize, na, i;
  for (i = 0; i < MAXABITS; i++) bins[i] = 0;
  asize = countarray(t, bins);
  total = 1 + asize;
  total += counthash(t, bins, &asize);
  asize += countint(ek, bins);
  na = bestasize(bins, &asize);
  total -= na;
  luaH_resize(L, t, asize, luaH_hbits(total));
}

/* }============================================================= */


Table *luaH_new (lua_State *L) {
  GCObject *o = luaC_newobj(L, LUA_VTABLE, sizeof(Table));
  Table *t = gco2t(o);
  t->metatable = NULL;
  t->flags = cast_byte(maskflags);  /* table has no metamethod fields */
  t->array = NULL;
  t->alimit = 0;
  setnodevector(L, t, 0);
  return t;
}


/*
** Make the empty table 't' a copy of the template 'kt' built by the
** parser for a table constructor (LuaJIT's lj_tab_dup): same sizes,
** same node layout. Table values in the template mark keys whose value
** is set by code; they become empty.
*/
void luaH_copytemplate (lua_State *L, Table *t, const Table *kt) {
  unsigned int i;
  lua_assert(t->alimit == 0 && isdummy(t));
  t->idxslot = NULL;  /* POBWEB */
  if (kt->alimit > 0) {
    t->array = luaM_newvector(L, kt->alimit, TValue);
    for (i = 0; i < kt->alimit; i++)
      t->array[i] = kt->array[i];  /* may be empty */
    t->alimit = kt->alimit;
  }
  if (!isdummy(kt)) {
    int j, size = sizenode(kt);
    Node *node = luaM_newvector(L, size, Node);
    for (j = 0; j < size; j++) {
      node[j] = kt->node[j];  /* 'next' is relative, so it can be copied */
      if (ttistable(gval(node + j)))
        setempty(gval(node + j));
    }
    t->node = node;
    t->lsizenode = kt->lsizenode;
    t->lastfree = node + (kt->lastfree - kt->node);
  }
}


void luaH_free (lua_State *L, Table *t) {
  freehash(L, t->node, t->lsizenode, isdummy(t));
  luaM_freearray(L, t->array, t->alimit);
  luaM_free(L, t);
}


/*
** inserts a new key into a hash table and returns its (empty) value
** slot: LuaJIT's lj_tab_newkey (Brent's variation, plus the rechaining
** of keys that were placed through a node that had to be moved).
*/
static TValue *newkey (lua_State *L, Table *t, const TValue *key) {
  Node *n = mainpositionTV(t, key);
  t->idxslot = NULL;  /* POBWEB: nodes may move or be reused */
  if (!isempty(gval(n)) || isdummy(t)) {  /* main position is taken? */
    Node *nodebase = t->node;
    Node *collide, *freenode = t->lastfree;
    if (freenode == NULL) {  /* no hash part */
      rehash(L, t, key);
      return setslot(L, t, key);
    }
    do {
      if (freenode == nodebase) {  /* no free node found? */
        rehash(L, t, key);  /* grow table */
        return setslot(L, t, key);  /* retry key insertion */
      }
    } while (!keyisnil(--freenode));
    t->lastfree = freenode;
    collide = mainpositionfromnode(t, n);
    if (collide != n) {  /* colliding node not the main node? */
      while (nextnode(collide) != n)  /* find predecessor */
        collide = nextnode(collide);
      setnextnode(collide, freenode);  /* relink chain */
      /* copy colliding node into free node and free main node */
      {
        Node *nx = nextnode(n);
        *freenode = *n;
        setnextnode(freenode, nx);
      }
      gnext(n) = 0;
      setempty(gval(n));
      /* rechain pseudo-resurrected keys with colliding hashes */
      while (nextnode(freenode)) {
        Node *nn = nextnode(freenode);
        if (!isempty(gval(nn)) && mainpositionfromnode(t, nn) == n) {
          setnextnode(freenode, nextnode(nn));
          setnextnode(nn, nextnode(n));
          setnextnode(n, nn);
          while ((nn = nextnode(freenode)) != NULL) {
            if (!isempty(gval(nn))) {
              Node *mn = mainpositionfromnode(t, nn);
              if (mn != freenode && mn != nn) {
                setnextnode(freenode, nextnode(nn));
                setnextnode(nn, nextnode(mn));
                setnextnode(mn, nn);
              }
              else
                freenode = nn;
            }
            else
              freenode = nn;
          }
          break;
        }
        else
          freenode = nn;
      }
    }
    else {  /* otherwise use free node */
      setnextnode(freenode, nextnode(n));  /* insert into chain */
      setnextnode(n, freenode);
      n = freenode;
    }
  }
  setnodekey(L, n, key);
  luaC_barrierback(L, obj2gco(t), key);
  lua_assert(isempty(gval(n)));
  return gval(n);
}


/*
** Search function for integers.
*/
const TValue *luaH_getint (Table *t, lua_Integer key) {
  if (l_castS2U(key) < t->alimit)  /* 'key' in [0, t->alimit)? */
    return &t->array[key];
  else {  /* key is not in the array part; check the hash */
    Node *n = hashnumber(t, cast_num(key));
    for (;;) {  /* check whether 'key' is somewhere in the chain */
      if (keyisinteger(n) && keyival(n) == key)
        return gval(n);  /* that's it */
      else {
        int nx = gnext(n);
        if (nx == 0) break;
        n += nx;
      }
    }
    return &absentkey;
  }
}


/*
** search function for short strings
*/
const TValue *luaH_getshortstr (Table *t, TString *key) {
  Node *n = hashstr(t, key);
  lua_assert(key->tt == LUA_VSHRSTR);
  for (;;) {  /* check whether 'key' is somewhere in the chain */
    if (keyisshrstr(n) && eqshrstr(keystrval(n), key))
      return gval(n);  /* that's it */
    else {
      int nx = gnext(n);
      if (nx == 0)
        return &absentkey;  /* not found */
      n += nx;
    }
  }
}


const TValue *luaH_getstr (Table *t, TString *key) {
  if (key->tt == LUA_VSHRSTR)
    return luaH_getshortstr(t, key);
  else {  /* for long strings, use generic case */
    TValue ko;
    setsvalue(cast(lua_State *, NULL), &ko, key);
    return getgeneric(t, &ko, 0);
  }
}


/*
** POBWEB: search function for float keys (all numbers are floats), for
** the integral ones not in the array part: as 'luaH_get', without the
** type dispatch
*/
const TValue *luaH_getflt (Table *t, const TValue *key) {
  lua_Number n = fltvalue(key);
  if (n >= cast_num(LUA_MININTEGER) && n < -cast_num(LUA_MININTEGER) &&
      cast_num(cast(lua_Integer, n)) == n)
    return luaH_getint(t, cast(lua_Integer, n));
  return getgeneric(t, key, 0);  /* NaN or not integral */
}


/*
** main search function
*/
const TValue *luaH_get (Table *t, const TValue *key) {
  switch (ttypetag(key)) {
    case LUA_VSHRSTR: return luaH_getshortstr(t, tsvalue(key));
    case LUA_VNUMINT: return luaH_getint(t, ivalue(key));
    case LUA_VNIL: return &absentkey;
    case LUA_VNUMFLT: {
      lua_Integer k;
      if (luaV_flttointeger(fltvalue(key), &k, F2Ieq)) /* integral index? */
        return luaH_getint(t, k);  /* use specialized version */
      /* else... */
    }  /* FALLTHROUGH */
    default:
      return getgeneric(t, key, 0);
  }
}


/*
** Value slot for 'key', creating the key if needed (lj_tab_set). As in
** LuaJIT, the key is created even when the value stored is nil.
*/
static TValue *setslot (lua_State *L, Table *t, const TValue *key) {
  TValue aux;
  const TValue *slot;
  key = normkey(L, key, &aux);
  slot = luaH_get(t, key);
  if (!isabstkey(slot))
    return cast(TValue *, slot);
  return newkey(L, t, key);
}


/*
** Finish a raw "set table" operation, where 'slot' is where the value
** should have been (the result of a previous "get table").
** Beware: when using this function you probably need to check a GC
** barrier and invalidate the TM cache.
*/
void luaH_finishset (lua_State *L, Table *t, const TValue *key,
                                   const TValue *slot, TValue *value) {
  if (isabstkey(slot)) {
    TValue aux;
    slot = newkey(L, t, normkey(L, key, &aux));
  }
  setobj2t(L, cast(TValue *, slot), value);
}


/*
** beware: when using this function you probably need to check a GC
** barrier and invalidate the TM cache.
*/
void luaH_set (lua_State *L, Table *t, const TValue *key, TValue *value) {
  setobj2t(L, setslot(L, t, key), value);
}


void luaH_setint (lua_State *L, Table *t, lua_Integer key, TValue *value) {
  const TValue *p = luaH_getint(t, key);
  if (isabstkey(p)) {
    TValue k;
    setivalue(&k, key);
    p = newkey(L, t, &k);
  }
  setobj2t(L, cast(TValue *, p), value);
}


/*
** Border of a table, as LuaJIT's lj_tab_len computes it.
*/
static lua_Unsigned len_slow (Table *t, lua_Unsigned hi) {
  lua_Unsigned lo = hi;
  hi++;
  /* widening search for an upper bound */
  while (!isempty(luaH_getint(t, cast(lua_Integer, hi)))) {
    lo = hi;
    hi += hi;
    if (hi > 0x7fffffffu - 2) {  /* punt and do a linear search */
      lo = 1;
      while (!isempty(luaH_getint(t, cast(lua_Integer, lo)))) lo++;
      return lo - 1;
    }
  }
  /* binary search to find a non-nil to nil transition */
  while (hi - lo > 1) {
    lua_Unsigned mid = (lo + hi) >> 1;
    if (!isempty(luaH_getint(t, cast(lua_Integer, mid)))) lo = mid;
    else hi = mid;
  }
  return lo;
}


lua_Unsigned luaH_getn (Table *t) {
  lua_Unsigned hi = t->alimit;
  if (hi) hi--;
  /* in a growing array the last array element is very likely nil */
  if (hi > 0 && isempty(&t->array[hi])) {
    /* binary search to find a non-nil to nil transition in the array */
    lua_Unsigned lo = 0;
    while (hi - lo > 1) {
      lua_Unsigned mid = (lo + hi) >> 1;
      if (isempty(&t->array[mid])) hi = mid; else lo = mid;
    }
    return lo;
  }
  /* without a hash part, there's an implicit nil after the last element */
  return !isdummy(t) ? len_slow(t, hi) : hi;
}



#if defined(LUA_DEBUG)

/* export these functions for the test library */

Node *luaH_mainposition (const Table *t, const TValue *key) {
  return mainpositionTV(t, key);
}

#endif
