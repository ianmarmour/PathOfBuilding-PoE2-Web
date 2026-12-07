# Path of Building in the browser

This directory holds everything that makes the desktop application run in a
web browser. Nothing outside `web/` is modified: `src/`, `runtime/lua/` and
`spec/` are upstream's files, so merging upstream is a plain `git merge`.

| Directory | Contents |
| --- | --- |
| `vm/` | The Lua VM: Lua 5.4.7 patched to behave like the LuaJIT build Path of Building uses ([details](vm/README.md)) |
| `tests/` | Native build of the VM and a busted-compatible runner for upstream's spec suite |

## Updating from upstream

The `dev` branch mirrors upstream. To update, merge it and run the spec
suite with the VM (`make -C web/tests && web/tests/run-specs.sh`): since the
port does not modify upstream files, the merge itself cannot conflict, and
the tests show whether upstream started to depend on something the port
does not provide yet.
