# Path of Building in the browser

This directory holds everything that makes the desktop application run in a
web browser. Nothing outside `web/` is modified: `src/`, `runtime/lua/` and
`spec/` are upstream's files, so merging upstream is a plain `git merge`.
(The only other additions are the two `web*.yml` workflows in
`.github/workflows/`.)

The browser runs the same Lua program as the desktop application, on:

| Directory | Contents |
| --- | --- |
| `vm/` | The Lua VM: Lua 5.4.7 patched to behave like the LuaJIT build Path of Building uses ([details](vm/README.md)) |
| `host/` | SimpleGraphic, the native runtime PoB's Lua code is written against, reimplemented in C (rendering, fonts, images, files, sub scripts, curl, zip, console); file names follow SimpleGraphic's (see `host/sg.h`) |
| `shell/` | The page (`index.html`, `main.js`: input, clipboard, links) and the worker that runs the program (`worker.js`, WebGL 2 renderer `gl.js`, image loading `textures.js`, `decoder.js`) |
| `tools/` | `pack.py` packs the program files, `serve.py` serves a build locally, `cors-proxy.js` the network proxy (see below) |
| `tests/` | Native build of the VM and a busted-compatible runner for upstream's spec suite |
| `third_party/` | zlib, zstd, stb, bcdec, libwebp (decoder) |

## How it runs

* The program runs in a worker, which draws to the page's canvas through an
  OffscreenCanvas, one frame per display refresh. As natively, a frame
  whose draw commands equal the previous frame's is not redrawn.
* Files are laid out as in an installed copy: `/app` holds the program
  (script and runtime path), `/user/Documents` the user's Documents folder.
  The program's files, except images, come in one pack at start,
  compressed with zstd (4 MB, about half of gzip; `tools/pack.py` falls
  back to gzip where the `zstd` command is missing) and decoded with
  `codec.wasm` as it downloads;
  images are fetched when first used, and decoded on other workers, which
  start with the page and download several images at once. The images the
  program asked for first in the previous session are remembered (in an
  IndexedDB cache) and fetched and decoded while the program starts.
  Uploads to the GPU take a few milliseconds of each frame; each mip level
  goes up in one call where it fits the frame's share, as a partial upload
  makes the browser clear the level first.
* The WebAssembly uses the current exception-handling instructions
  (`try_table`; `-sWASM_LEGACY_EXCEPTIONS=0`), which need Chrome 137,
  Firefox 131 or Safari 18.4; older browsers are told to update.
* User data (builds, settings) is what the desktop version keeps in
  Documents: here it is kept in the browser's IndexedDB, and saved shortly
  after each change.
* Sub scripts (update check, network requests) share the program's thread,
  taking what is left of each frame.

## Building

Needs [Emscripten](https://emscripten.org) (the version in
`.github/workflows/web.yml`), Python 3 and a C compiler.

    make -C web              # builds web/dist
    make -C web serve        # serves it on http://localhost:8080

`web/dist` is a static site that works from any path: publish it on any web
server. Images larger than 20 MiB are served in parts (`<name>.part0`, ...;
some hosts limit the size of a file), which the page fetches at once and
joins.

The `Web build` workflow publishes it to Cloudflare on pushes to the
default branch or to the branch named in the `DEPLOY_BRANCH` repository
variable, and when run by hand (and the upstream sync publishes each merge
whose checks pass): a Worker with the site as static assets on the custom
domain in `wrangler.toml` (pathofbuilding.dev), with the CORS proxy at
`/proxy` on the same origin (`tools/site-worker.js`). This fits Cloudflare's
free plan: static asset requests are free and unlimited, and only proxied
requests run the Worker (100,000 a day are free). It needs the account ID
in the `CLOUDFLARE_ACCOUNT_ID` repository variable and an API token in the
`CLOUDFLARE_API_TOKEN` repository secret, made from the "Edit Cloudflare
Workers" template with the domain's zone included. By hand:
`npx wrangler@4 deploy --config web/wrangler.toml` after writing
`{"corsProxy":"/proxy?url={url}"}` to `web/dist/config.json`.

The `Web upstream sync` workflow merges upstream's changes every 15
minutes. When upstream changes a file under `.github/workflows`, GitHub
refuses the push made with the workflow's own token: set the `SYNC_TOKEN`
repository secret to a fine-grained personal access token for this
repository with the "Contents" and "Workflows" permissions set to "Read
and write".

`shell/_headers` lets browsers keep the core pack and the files fetched on
demand without asking the server again on later visits: the pack's name
carries its content hash and the other files are requested with
`?v=<content hash>`, so a new version is always a new URL. Everything else
is checked with the server on each visit, as Cloudflare does by default.

URL parameters for diagnostics: `?console` (the program's console output in
the browser console), `?timing` (startup milestones, and frame rate and
frame times every 2 s), `?norender` (skip the GPU work, to tell script time
from rendering time), `?gldebug` (the GPU and driver the browser reports,
and any WebGL error after each frame).

## Network access

The program's requests (build import and sharing sites, trade,
pathofexile.com) go out with `fetch`, so the browser's cross-origin rules
apply, which the desktop application does not have. A request the browser
refuses is repeated through a CORS proxy when the deployment names one in
`config.json`, next to `index.html`. The Cloudflare deployment has its own
at `/proxy`; elsewhere, one is needed:

    { "corsProxy": "https://proxy.example.com/?url={url}" }

`tools/cors-proxy.js` is such a proxy, for Cloudflare Workers, Deno Deploy
or Bun. It only forwards to the hosts Path of Building contacts. To deploy
it on Cloudflare (free plan):

    cd web/tools
    npx wrangler deploy

then set `ALLOWED_ORIGIN` in `tools/wrangler.toml` to the site's origin
(for example `https://example.com`), deploy again, and name it in the
site's `config.json`, for example
`{"corsProxy": "https://pob-cors-proxy.you.workers.dev/?url={url}"}`.

### Path of Exile account login (character import)

The desktop application logs in by opening pathofexile.com's authorization
page and receiving the redirect back on a local port
(`src/LaunchServer.lua`, with LuaSocket). The browser version provides
LuaSocket's server side (`host/sg_socket.c`): when the program waits for
that redirect, the page shows a box asking for the address the browser was
sent to. After logging in, the pathofexile.com tab goes to
`http://localhost:49082/?code=...`, which does not load; copy that address
from the address bar and paste it into the box (Ctrl+V or its Paste button):
the login continues by itself. If the page may read the clipboard, copying
the address and returning to the page is enough.

Exchanging the login code for a token needs the CORS proxy
(`www.pathofexile.com/oauth/token` does not allow requests from web pages);
the account API itself (`api.pathofexile.com`) is reached directly.

## Tests

    make -C web/tests
    web/tests/run-specs.sh

runs upstream's `spec/System` suite with the port's VM and reports failures
not listed in `tests/known-failures.txt` (tests that also fail with
upstream's own LuaJIT and busted setup). `make -C web/tests node` builds the
VM for Node as the browser runs it (WebAssembly), to run the suite with:
`web/tests/run-specs.sh web/tests/lua-node.sh`.

In CI, the suite also runs with LuaJIT in upstream's test image, and the
tests failing there (upstream's own failures at the time) are not counted
against the port (`REFERENCE=<failed.txt> web/tests/run-specs.sh`).

    python3 web/tests/check-api.py

checks that every SimpleGraphic function the program calls (as listed in
upstream's `src/_SimpleGraphic.def.lua`) and every module it requires is
provided by the port.

## Updating from upstream

This is automatic: every 15 minutes the `Web upstream sync` workflow
checks upstream's `dev` branch (mirrored here as `dev`), and when it has
new commits merges them into the default branch and pushes the merge. It
then runs the `Web build` checks (API check, spec suite, build) on the
merged commit and, when they pass, publishes the site. The port does not
modify upstream's files, so a merge never needs a person: in a conflict,
upstream's version is taken for its files and the port's for `web/` and
the `web*.yml` workflows.

When the checks fail, the branch still has upstream's changes, the site
stays at the last version that passed, and an issue titled "Upstream sync:
checks failing" links to the failing run; the next merge whose checks
pass closes it. The workflow can also be run by hand (Actions → Web
upstream sync → Run workflow). By hand, the same update is:

    git fetch https://github.com/PathOfBuildingCommunity/PathOfBuilding-PoE2.git dev
    git merge FETCH_HEAD
    python3 web/tests/check-api.py
    make -C web/tests && web/tests/run-specs.sh

What can need work after an update:

* A new SimpleGraphic function used by the Lua code: add it in
  `host/sg_api.c`, following SimpleGraphic's implementation.
* A new native Lua module required by the Lua code: preload it in
  `host/sg_main.c` (as `lcurl`, `lzip`, `sha1`).
* A change in which files ship: `tools/pack.py` follows upstream's
  `manifest.cfg`, so new program files are picked up as they are.

## Performance

Script time dominates: an idle frame of the passive tree runs about 1.1
million table lookups. The interpreter runs at about the speed of native
Lua 5.4. A compiler from Lua bytecode to WebAssembly was tried and gave no
gain, since the lookups, not instruction dispatch, take the time.

Most of those lookups miss in the object and continue through its
metatable's `__index` (methods of PoB's classes, fields of passive tree
nodes shared by each build's copy). The VM therefore keeps each
metatable's `__index` slot (`Table.idxslot` in `vm/lobject.h`), and does
one level of `__index`, absent fields, equality and float keys inline in
the interpreter loop (marked `POBWEB` in `vm/lvm.c`).
