#!/usr/bin/env python3
"""Checks that the browser host provides the SimpleGraphic API and the
native modules that Path of Building's code uses.

src/_SimpleGraphic.def.lua lists SimpleGraphic's functions and methods
(upstream keeps it in step with the native runtime). A name listed there
that the host (host/*.c) does not register is reported if the program's
code (src/, without the Export tools) calls it: after merging upstream,
that is a function to add in host/sg_api.c.

Likewise, a module the code requires must be a Lua file of the program
(src/, runtime/lua/) or a native module the VM or host preloads.

    python3 web/tests/check-api.py
"""

import pathlib
import re
import sys

root = pathlib.Path(__file__).resolve().parents[2]
src = root / "src"
host = root / "web" / "host"

defs = (src / "_SimpleGraphic.def.lua").read_text(encoding="utf-8", errors="replace")
names = set(re.findall(r"^function ([A-Za-z_][\w.:]*)\s*\(", defs, re.M))

host_c = "".join(p.read_text(encoding="utf-8", errors="replace") for p in sorted(host.glob("*.c")))
host_funcs = set(re.findall(r"ADDFUNC(?:CL)?\((\w+)", host_c))
host_methods = set(re.findall(r'ADDMETHOD\("(\w+)"', host_c))

code = []
for p in sorted(src.rglob("*.lua")):
    rel = p.relative_to(src).as_posix()
    if rel.startswith("Export/") or rel in ("_SimpleGraphic.def.lua", "HeadlessWrapper.lua"):
        continue
    code.append((rel, p.read_text(encoding="utf-8", errors="replace")))


def used(pattern):
    rx = re.compile(pattern)
    return [rel for rel, text in code if rx.search(text)]


missing = []
for name in sorted(names):
    if ":" in name:  # method of a handle class
        method = name.split(":", 1)[1]
        if method in host_methods or used(r"function\s+[\w.]+:%s\s*\(" % re.escape(method)):
            continue  # provided, or also a method of the program's own classes
        where = used(r":%s\s*\(" % re.escape(method))
    elif "." in name:  # e.g. Texture.new
        table = name.split(".", 1)[0]
        if table in host_funcs:
            continue
        where = used(r"\b%s\s*\." % re.escape(table))
    else:
        if name in host_funcs:
            continue
        where = used(r"(?<![\w.:])%s\s*\(" % re.escape(name))
    if where:
        missing.append((name, where))

# Modules: Lua files on the program's path, or preloaded by the VM or host
native = set(re.findall(r'(?:preload|luaL_requiref)\(L, "([\w.-]+)"', host_c))
for p in sorted((root / "web" / "vm").glob("*.c")):
    native |= set(re.findall(r'(?:preload|luaL_requiref)\(L, "([\w.-]+)"', p.read_text(encoding="utf-8", errors="replace")))
native |= {"string", "table", "math", "io", "os", "coroutine", "debug", "package", "utf8", "_G"}
lua_dirs = [src, root / "runtime" / "lua"]


def module_found(name):
    if name in native:
        return True
    rel = name.replace(".", "/")
    return any((d / f"{rel}.lua").exists() or (d / rel / "init.lua").exists() for d in lua_dirs)


required = {}
for rel, text in code:
    for m in re.finditer(r"""\b(?:require|prerequire)\s*\(?\s*["']([^"']+)["']""", text):
        required.setdefault(m.group(1), rel)
missing_modules = sorted((name, rel) for name, rel in required.items() if not module_found(name))

if missing or missing_modules:
    if missing:
        print("SimpleGraphic functions used by the program but not provided by web/host:")
        for name, where in missing:
            print(f"  {name}  (used in {', '.join(where[:5])}{' ...' if len(where) > 5 else ''})")
    if missing_modules:
        print("Modules required by the program that neither its files nor the VM/host provide:")
        for name, rel in missing_modules:
            print(f"  {name}  (required in {rel})")
    sys.exit(1)
print(f"SimpleGraphic API: all {len(names)} definitions used by the program are provided; "
      f"all {len(required)} required modules are available")
