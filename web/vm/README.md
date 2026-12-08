# web/vm: the Lua VM for the browser build

Path of Building runs on LuaJIT 2.1, which cannot be compiled to
WebAssembly. This directory holds **Lua 5.4.7** (vendored from lua.org) with
a set of patches so that it runs Path of Building's code the way LuaJIT does:
the same syntax, the same number semantics and the same libraries. Measured
natively, LuaJIT's JIT compiler barely speeds up Path of Building (its work is
dominated by table access and function calls), so a fast interpreter is
enough.

Every change to a Lua source file is marked with a `POBWEB` comment, so
`grep -n POBWEB *.c *.h` lists the whole patch set. To upgrade Lua, vendor the
new release and re-apply those hunks (`git diff <vendor commit> -- web/vm`).

## Syntax (LuaJIT dialect used by Path of Building)

The LuaJIT build that Path of Building pins (commit `2460b3f`) carries syntax
extensions, and upstream code uses some of them. All of them are implemented
in `llex.c`, `lparser.c` and `lcode.c`:

| Syntax | Meaning |
| --- | --- |
| `a?.b`, `a?.[k]`, `f?.(x)`, `o:m?.(x)` | safe navigation: if the value before `?.` is nil, the result is nil (in a statement, the whole statement is skipped) |
| `a ?? b` | `b` if `a` is nil, else `a` |
| `c ? a : b` | conditional expression (right associative; use parentheses for method calls in the middle part) |
| `x += e`, `-=`, `*=`, `/=`, `%=`, `..=`, `&=`, `\|=`, `<<=`, `>>=`, `~>>=`, `x ~= e` (xor) | compound assignment; the operator must be followed directly by `=` |
| `continue` | next loop iteration (soft keyword) |
| `const x = e`, `const function f() end` | read-only locals (soft keyword); re-declaring a visible const is an error |
| `\|a, b\| -> e`, `\|\| -> e`, `x -> e`, `-> do ... end` | short functions |
| `!`, `&&`, `\|\|`, `!=` | aliases of `not`, `and`, `or`, `~=` |
| `& \| ~ << >> ~>>` | 32-bit bit operations (`~>>` is the arithmetic shift) |
| `1_000_000`, `0b1010` | digit separators and binary numerals |
| `goto` | soft keyword, as in LuaJIT's Lua 5.1 mode |

The parser follows LuaJIT's code generation, including corner cases such as
`a?.b.c` (only `a` is guarded) and multiple results from `x, y = o?.f()`.

## Numbers

LuaJIT has one number type, the double. The VM keeps Lua 5.4's integer
subtype internally but never lets Lua code see an integer:

- numerals, `tonumber` and string coercions always produce floats
  (`lobject.c`); `inf` and `nan` are accepted, as in LuaJIT;
- `lua_pushinteger` pushes a float (`lapi.c`), so library results are floats;
- `#` returns a float and ignores `__len` for tables (`lvm.c`);
- `next`/`pairs` return float keys (`ltable.c`);
- numbers print with `%.14g` and no `.0` suffix, NaN prints as `nan`;
- library arguments convert to integers like LuaJIT's `lj_lib_checkint`:
  truncation to int32, with out-of-range values and NaN becoming
  -2^31 (`string.sub(s, 1.9)` works, `("x"):rep(1/0)` is `""`) instead of
  raising an error (`lvm.h`, `lvm.c`);
- `string.format("%d", x)` converts through int64 like LuaJIT (out of range
  gives -2^63, never an error); `%x`/`%X`/`%o` accept [2^63, 2^64)
  (`lstrlib.c`);
- `%` is `a - floor(a/b)*b`, as in LuaJIT (`llimits.h`);
- bit operations convert operands with `bit.tobit` (round to nearest, modulo
  2^32) and return signed 32-bit results (`lobject.c`, `lvm.c`, `lcode.c`).

## Tables

`ltable.c` is rewritten after LuaJIT's `lj_tab.c` (behind the Lua 5.4
interface), so tables have LuaJIT's layout:

- the array part holds keys `0..n-1`; it is sized, and the hash part
  rehashed, with LuaJIT's rules;
- number keys hash like LuaJIT's (x86/x64 variant), and booleans too, so
  `pairs`/`next` visit number and boolean keys in the same order as native
  Path of Building, which matters wherever code depends on that order
  (LuaJIT randomizes string hashes, so no code can depend on string-key
  order);
- `#t` finds the same border as LuaJIT on tables with holes;
- storing nil into a missing key creates the key, as in LuaJIT;
- table constructors follow LuaJIT's code generation: constant entries are
  placed at compile time in a template table that `OP_NEWTABLE` copies
  (LuaJIT's `TDUP`), and sizes follow `TNEW`; array stores past the array
  part grow the table as `TSETB`/`TSETM` do (`lparser.c`, `lcode.c`,
  `lvm.c`).

`_ENV` is an ordinary name, as in Lua 5.1 (dkjson declares
`local _ENV = nil`): the environment upvalue is called `(_ENV)` (`llex.h`).

## Libraries

`lpobcompat.c` opens the libraries as Path of Building sees them on LuaJIT
(`luaL_openpoblibs`):

- `bit` (the LuaBitOp API) and a `jit` stub (`jit.off`, `jit.opt.start`...);
- Lua 5.1 functions: `unpack`, `loadstring`, `getfenv`/`setfenv` (best
  effort), `table.getn/maxn/foreach/foreachi`,
  `math.pow/atan2/log10/ldexp/frexp/cosh/sinh/tanh`;
- LuaJIT behaviour: `ipairs` and the table library use raw access;
  `table.sort` is LuaJIT's algorithm, so elements that compare equal end up in
  the same order as natively; `table.insert/remove/concat` follow LuaJIT;
  `_VERSION` is `"Lua 5.1"`; there is no `utf8` global;
- in `lstrlib.c`: `%x` in a `gsub` replacement means `x`, and `string.find`
  clamps its start position, as in Lua 5.1;
- also in `lstrlib.c`, a faster pattern matcher with the same results:
  `find`, `match`, `gmatch` and `gsub` work out, once per pattern string, a
  literal that every match must contain and the literal or character class a
  match must start with. A subject without that literal fails at once, and
  start positions where the match cannot begin are skipped with `memchr`.
  Patterns that could raise an error are matched the stock way, so errors
  are the same too. Character classes (`%a`, `%d`...) are looked up in a
  table. Path of Building's mod parser tries thousands of patterns against
  each line, and this cut the instructions of a headless start by 13%;
- `math.random` is LuaJIT's generator (Tausworthe, the same fixed initial
  seed), so seeded sequences match native ones exactly;
- native code for Path of Building's 64-bit flag helpers (`OR64`, `AND64`,
  `XOR64` in `Data/Global.lua`), which the mod and calculation code call in
  its hottest loops. `luaL_pobnative`, which the host's `LoadModule` calls
  after each module, swaps each of them for C only when it is exactly the
  function upstream ships today: same bytecode, constants and upvalue values
  as the copy compiled from `lpobcompat.c` (line numbers aside). If upstream
  changes them, the Lua code stays. The C code does the same floating-point
  steps as the Lua code, takes only number arguments and hands any other
  call to the Lua function, so results and errors are identical (checked
  against the Lua functions on random arguments, NaN, infinities, -0 and
  non-numbers included). A full recalculation of a build takes 10% less
  time;
- `lua-utf8`: [starwing/luautf8](https://github.com/starwing/luautf8), the
  same commit (`d65ebfa`) SimpleGraphic ships, vendored unmodified in
  `luautf8/` and built through `luautf8.c`.

## Error messages

Runtime errors use LuaJIT's wording (`attempt to call local 'f' (a nil
value)`, `'for' limit must be a number`, bit operations report `perform
arithmetic on`), since Path of Building shows them to users (`ldebug.c`).
Remaining differences: 5.4 names more library functions in `bad argument`
errors, and keeps the caller's position for errors in tail calls.

## Testing

`web/tests/minibusted.lua` runs upstream's spec suite (`spec/System`) with
any VM, so results can be compared with LuaJIT test by test:

```sh
make -C web/tests            # native build of this VM: web/tests/build/lua
web/tests/run-specs.sh       # one process per spec file, like busted
```

To get reference results, run the same script with a LuaJIT built from the
commit Path of Building pins (and `lua-utf8` on `LUA_CPATH`) and a second
output directory, then compare the `PASS`/`FAIL` lines.
