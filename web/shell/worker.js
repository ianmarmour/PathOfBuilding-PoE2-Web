/*
 * The program's thread: runs the wasm module (Lua VM + SimpleGraphic host),
 * draws to the page's canvas through an OffscreenCanvas, and provides the
 * host's platform functions (the Module.pob object used by lib.js).
 *
 * File system, laid out like an installed copy on Windows:
 *   /app             the program (script path and runtime path): files from
 *                    the core pack, and images fetched from the server when
 *                    first read;
 *   /user/Documents  the user's Documents folder (GetUserPath), kept in
 *                    IndexedDB: changes are saved shortly after each frame
 *                    that made them.
 */
import createPob from './pob.mjs';
import { Renderer } from './gl.js';
import { TextureLoader } from './textures.js';

const APP = '/app';
const USER_ROOT = '/user';
const USER_DOCS = '/user/Documents';
const TEX_DONE = 5;
const PERSIST_DELAY = 250;

const base = new URL('./', self.location.href);
let config = {};
let params = {};
const t0 = performance.now();

/* With ?timing in the page URL: startup milestones and slow frames */
function timing(what, ms) {
	if (params.timing !== undefined) {
		console.log(`[timing] ${what}: ${ms === undefined ? (performance.now() - t0).toFixed(0) + ' ms since start' : ms.toFixed(1) + ' ms'}`);
	}
}
let Module = null;
let renderer = null;
let loader = null;
let index = null;              // files.json
let started = false;
let imagesShown = false;       // ?timing: all images requested so far are shown
let exited = false;
let canvas = null;
let win = { cssW: 1280, cssH: 720, fbW: 1280, fbH: 720, dpr: 1 };
let focus = { visible: true, active: true, cursorOver: false };
let cursor = { x: 0, y: 0 };
let clipboardText = '';
const pendingInput = [];

function post(msg, transfer) {
	self.postMessage(msg, transfer || []);
}

function status(text, progress) {
	post({ type: 'status', text, progress });
}

function fail(message) {
	exited = true;
	post({ type: 'exit', message });
}

// ---------- Network requests (lcurl) ----------

const requests = new Map();
const sockets = new Map();
let nextRequestId = 1;

function resolveURL(url) {
	return new URL(url, base).href;
}

function headerBlock(status, statusText, headers) {
	let text = `HTTP/1.1 ${status} ${statusText || ''}\r\n`;
	for (const [name, value] of headers) {
		text += `${name}: ${value}\r\n`;
	}
	return text + '\r\n';
}

// Headers pages cannot set: the CORS proxy (tools/cors-proxy.js) takes
// them as X-Pob-<name>
const PROXY_HEADERS = ['user-agent', 'cookie', 'referer'];

function requestInit(req, viaProxy) {
	const headers = new Headers();
	const add = (name, value) => {
		if (viaProxy && PROXY_HEADERS.includes(name.toLowerCase())) {
			name = 'X-Pob-' + name;
		}
		try {
			headers.append(name, value);
		} catch { /* a header the browser does not let pages set */ }
	};
	for (const line of (req.headers || '').split('\n')) {
		const i = line.indexOf(':');
		if (i > 0) {
			add(line.slice(0, i).trim(), line.slice(i + 1).trim());
		}
	}
	if (req.userAgent && viaProxy && !headers.has('X-Pob-User-Agent')) {
		add('User-Agent', req.userAgent);
	}
	if (!viaProxy && req.method !== 'GET' && req.method !== 'HEAD' && isCrossOrigin(req.url)) {
		// A header that makes the browser ask the server first (preflight):
		// a server that does not allow other sites then never receives the
		// request, which can be repeated through the proxy without being
		// carried out twice (a login code works once, an upload is made once)
		headers.set('X-Requested-With', 'XMLHttpRequest');
	}
	return {
		method: req.method,
		headers,
		body: req.body && req.method !== 'GET' && req.method !== 'HEAD' ? req.body : undefined,
		redirect: 'follow',
		cache: 'no-store',
		credentials: 'omit',
	};
}

function isCrossOrigin(url) {
	try {
		return new URL(url, base).origin !== self.location.origin;
	} catch {
		return false;
	}
}

function proxied(url) {
	if (!config.corsProxy) {
		return null;
	}
	if (new URL(url).origin === self.location.origin) {
		return null;
	}
	return config.corsProxy.includes('{url}')
		? config.corsProxy.replace('{url}', encodeURIComponent(url))
		: config.corsProxy + encodeURIComponent(url);
}

async function runRequest(req) {
	let url;
	try {
		url = resolveURL(req.url);
	} catch {
		req.error = `URL: ${req.url}`;
		req.state = -1;
		return;
	}
	let res;
	try {
		res = await fetch(url, requestInit(req));
	} catch (e) {
		const alt = proxied(url);
		if (!alt) {
			req.error = String(e && e.message || e);
			req.state = -1;
			return;
		}
		try {
			res = await fetch(alt, requestInit(req, true));
		} catch (e2) {
			req.error = String(e2 && e2.message || e2);
			req.state = -1;
			return;
		}
	}
	try {
		req.body = new Uint8Array(await res.arrayBuffer());
	} catch (e) {
		req.error = String(e && e.message || e);
		req.state = -1;
		return;
	}
	req.status = res.status;
	req.headers = headerBlock(res.status, res.statusText, res.headers);
	req.finalURL = res.headers.get('X-Pob-Final-Url') || (res.redirected ? res.url : req.url);
	req.state = 1;
}

function runRequestSync(req) {
	let url;
	try {
		url = resolveURL(req.url);
	} catch {
		req.error = `URL: ${req.url}`;
		req.state = -1;
		return;
	}
	const attempt = (target, viaProxy) => {
		const xhr = new XMLHttpRequest();
		xhr.open(req.method, target, false);
		xhr.responseType = 'arraybuffer';
		const init = requestInit(req, viaProxy);
		for (const [name, value] of init.headers) {
			try {
				xhr.setRequestHeader(name, value);
			} catch { /* forbidden header */ }
		}
		xhr.send(init.body || null);
		return xhr;
	};
	let xhr;
	try {
		xhr = attempt(url);
	} catch (e) {
		const alt = proxied(url);
		try {
			if (!alt) {
				throw e;
			}
			xhr = attempt(alt, true);
		} catch (e2) {
			req.error = String(e2 && e2.message || e2);
			req.state = -1;
			return;
		}
	}
	req.body = new Uint8Array(xhr.response || new ArrayBuffer(0));
	req.status = xhr.status;
	const headers = [];
	for (const line of xhr.getAllResponseHeaders().trim().split(/[\r\n]+/)) {
		const i = line.indexOf(':');
		if (i > 0) {
			headers.push([line.slice(0, i).trim(), line.slice(i + 1).trim()]);
		}
	}
	req.headers = headerBlock(xhr.status, xhr.statusText, headers);
	req.finalURL = xhr.getResponseHeader('X-Pob-Final-Url') ||
		(xhr.responseURL && xhr.responseURL !== url ? xhr.responseURL : req.url);
	req.state = 1;
}

// ---------- File system ----------

function appName(path) {
	// '/app/TreeData/x.png' -> 'TreeData/x.png'
	if (!path) {
		return null;
	}
	let p = path.replace(/\\/g, '/');
	if (!p.startsWith('/')) {
		// Relative to the working directory, as natively
		p = `${Module.FS.cwd()}/${p}`;
	}
	const parts = [];
	for (const seg of p.split('/')) {
		if (seg === '' || seg === '.') {
			continue;
		}
		if (seg === '..') {
			parts.pop();
		} else {
			parts.push(seg);
		}
	}
	if (parts[0] !== APP.slice(1)) {
		return null;
	}
	return parts.slice(1).join('/');
}

/* The URLs of a file fetched on demand: one, or its parts in order (a large
 * file is served in parts, see PART_SIZE in tools/pack.py) */
function lazyURLs(name) {
	const entry = index.lazy[name];
	const path = `app/${name.split('/').map(encodeURIComponent).join('/')}`;
	if (!entry[5]) {
		return [new URL(`${path}?v=${entry[4]}`, base).href];
	}
	return Array.from({ length: entry[5] }, (_, i) => new URL(`${path}.part${i}?v=${entry[4]}`, base).href);
}

function lazyNode(path) {
	const FS = Module.FS;
	try {
		const node = FS.lookupPath(path, { follow: true }).node;
		return node && node.pobLazy ? node : null;
	} catch {
		return null;
	}
}

/* Reads a lazily fetched file into memory (a synchronous request: only used
 * when the program reads one of these files itself) */
function loadLazy(node) {
	const lazy = node.pobLazy;
	if (!lazy) {
		return;
	}
	const contents = new Uint8Array(lazy.size);
	let offset = 0;
	for (const url of lazy.urls) {
		const xhr = new XMLHttpRequest();
		xhr.open('GET', url, false);
		xhr.responseType = 'arraybuffer';
		xhr.send(null);
		if (xhr.status < 200 || xhr.status >= 300 || offset + xhr.response.byteLength > lazy.size) {
			throw new Module.FS.ErrnoError(29);   // EIO
		}
		contents.set(new Uint8Array(xhr.response), offset);
		offset += xhr.response.byteLength;
	}
	if (offset !== lazy.size) {
		throw new Module.FS.ErrnoError(29);
	}
	node.contents = contents;
	node.usedBytes = contents.length;
	node.pobLazy = null;
}

function createLazyFile(FS, path, size, urls) {
	const node = FS.create(path, 0o100666);
	node.pobLazy = { urls, size };
	node.usedBytes = size;
	node.contents = null;
	const memfsStream = node.stream_ops;
	const memfsNode = node.node_ops;
	// Fetched on first access to the contents: opening the file only to see
	// whether it exists (as PassiveTree:LoadImage does) costs nothing
	const ops = Object.create(memfsStream);
	for (const op of ['read', 'write', 'allocate', 'mmap', 'msync']) {
		if (memfsStream[op]) {
			ops[op] = function (stream, ...args) {
				if (stream.node.pobLazy) {
					loadLazy(stream.node);
				}
				return memfsStream[op].call(this, stream, ...args);
			};
		}
	}
	node.stream_ops = ops;
	node.node_ops = Object.assign(Object.create(memfsNode), {
		setattr(n, attr) {
			if (attr.size !== undefined && n.pobLazy) {
				// Truncated or rewritten: no longer the served file
				n.pobLazy = null;
				n.contents = null;
				n.usedBytes = 0;
			}
			return memfsNode.setattr(n, attr);
		},
	});
}

async function fetchCore(name, expectedSize) {
	const res = await fetch(new URL(name, base));
	if (!res.ok) {
		throw new Error(`Couldn't download program files (HTTP ${res.status})`);
	}
	const total = Number(res.headers.get('Content-Length')) || 0;
	let loaded = 0;
	const counter = new TransformStream({
		transform(chunk, controller) {
			loaded += chunk.length;
			if (total) {
				status('Downloading program files...', Math.min(1, loaded / total));
			}
			controller.enqueue(chunk);
		},
	});
	const zstd = name.endsWith('.zst');
	const stream = res.body.pipeThrough(counter);
	const buf = new Uint8Array(expectedSize);
	const off = zstd ? await unzstd(stream, buf) : await copyStream(stream.pipeThrough(new DecompressionStream('gzip')), buf);
	if (off !== expectedSize) {
		throw new Error('Program files are incomplete');
	}
	return buf;
}

async function copyStream(stream, buf) {
	let off = 0;
	const reader = stream.getReader();
	for (;;) {
		const { done, value } = await reader.read();
		if (done) {
			return off;
		}
		if (off + value.length > buf.length) {
			throw new Error('Program files are damaged');
		}
		buf.set(value, off);
		off += value.length;
	}
}

/* Decompresses a zstd stream into buf as it downloads, with the decoder in
 * codec.wasm (zstd packs about half the size of gzip, and browsers have no
 * zstd DecompressionStream) */
async function unzstd(stream, buf) {
	const { default: createCodec } = await import('./codec.mjs');
	const codec = await createCodec({ locateFile: (path) => new URL(path, base).href });
	const OUT = 1 << 20;
	const out = codec._malloc(OUT);
	const posPtr = codec._malloc(4);
	let inPtr = 0, inCap = 0, off = 0;
	if (!codec._unzstd_begin()) {
		throw new Error('Out of memory');
	}
	try {
		const reader = stream.getReader();
		for (;;) {
			const { done, value } = await reader.read();
			if (done) {
				return off;
			}
			if (value.length > inCap) {
				codec._free(inPtr);
				inCap = value.length;
				inPtr = codec._malloc(inCap);
			}
			codec.HEAPU8.set(value, inPtr);
			codec.HEAPU32[posPtr >> 2] = 0;
			for (;;) {
				const n = codec._unzstd_feed(inPtr, value.length, posPtr, out, OUT);
				if (n < 0 || off + n > buf.length) {
					throw new Error('Program files are damaged');
				}
				buf.set(codec.HEAPU8.subarray(out, out + n), off);
				off += n;
				if (n < OUT && codec.HEAPU32[posPtr >> 2] >= value.length) {
					break;
				}
			}
		}
	} finally {
		codec._unzstd_end();
		codec._free(inPtr);
		codec._free(posPtr);
		codec._free(out);
	}
}

function unpackCore(FS, pack) {
	const magic = new TextDecoder().decode(pack.subarray(0, 8));
	if (magic !== 'POBPACK1') {
		throw new Error('Program files are damaged');
	}
	const indexLen = new DataView(pack.buffer, pack.byteOffset + 8, 4).getUint32(0, true);
	const entries = JSON.parse(new TextDecoder().decode(pack.subarray(12, 12 + indexLen)));
	let off = 12 + indexLen;
	const dirs = new Set();
	for (const [name, size] of entries) {
		const path = `${APP}/${name}`;
		const dir = path.slice(0, path.lastIndexOf('/'));
		if (!dirs.has(dir)) {
			FS.mkdirTree(dir);
			dirs.add(dir);
		}
		// The file owns its slice of the pack: no copy
		FS.writeFile(path, pack.subarray(off, off + size), { canOwn: true });
		off += size;
	}
	for (const [name, info] of Object.entries(index.lazy)) {
		const path = `${APP}/${name}`;
		const dir = path.slice(0, path.lastIndexOf('/'));
		if (!dirs.has(dir)) {
			FS.mkdirTree(dir);
			dirs.add(dir);
		}
		createLazyFile(FS, path, info[0], lazyURLs(name));
	}
}

function syncfs(populate) {
	return new Promise((resolve, reject) => {
		Module.FS.syncfs(populate, (err) => (err ? reject(err) : resolve()));
	});
}

let persistTimer = 0;
let persisting = false;
let persistAgain = false;

function schedulePersist() {
	if (!persistTimer) {
		persistTimer = setTimeout(persist, PERSIST_DELAY);
	}
}

async function persist() {
	persistTimer = 0;
	if (persisting) {
		persistAgain = true;
		return;
	}
	persisting = true;
	try {
		await syncfs(false);
	} catch (e) {
		console.error('Saving user files failed:', e);
	}
	persisting = false;
	if (persistAgain) {
		persistAgain = false;
		schedulePersist();
	}
}

// ---------- Host platform functions (Module.pob) ----------

let fsDirty = false;
const consoleLines = [];

const platform = {
	texUpload(id, flags, format, srgb, width, height, layers, levels, dataPtr, levelSizesPtr) {
		const levelSizes = Array.from(Module.HEAPU32.subarray(levelSizesPtr >> 2, (levelSizesPtr >> 2) + levels));
		const layerSize = levelSizes.reduce((a, b) => a + b, 0);
		const data = Module.HEAPU8.slice(dataPtr, dataPtr + layerSize * layers);
		renderer.uploadNow(id, flags, { format, srgb, width, height, layers, levels, levelSizes, data });
	},
	texLoad(id, path, flags, pri) {
		loader.load(id, path, flags, pri);
	},
	texPriority(id, pri) {
		loader.setPriority(id, pri);
	},
	texFree(id) {
		loader.cancel(id);
		renderer.free(id);
	},
	assetInfo(path, infoPtr) {
		const name = appName(path);
		if (name === null || !(name in index.lazy) || !lazyNode(`${APP}/${name}`)) {
			if (params.timing !== undefined) {
				console.log(`[timing] loaded synchronously: ${path}`);
			}
			return 0;
		}
		const e = index.lazy[name];
		const i = infoPtr >> 2;
		Module.HEAP32[i] = e[1];
		Module.HEAP32[i + 1] = e[2];
		Module.HEAP32[i + 2] = e[3];
		return 1;
	},
	render(batchesPtr, numBatches, verticesPtr, numQuads, clearPtr) {
		const stride = 7 + renderer.maxTexUnits;
		const batches = Module.HEAP32.subarray(batchesPtr >> 2, (batchesPtr >> 2) + numBatches * stride);
		const vertices = Module.HEAPU8.subarray(verticesPtr, verticesPtr + numQuads * 4 * 36);
		const clear = Module.HEAPF32.subarray(clearPtr >> 2, (clearPtr >> 2) + 4);
		stats.drawn++;
		if (params.norender === undefined) {  // diagnostics: ?norender skips the GPU work
			renderer.render(batches, numBatches, stride, vertices, numQuads, clear, canvas.width, canvas.height);
		}
	},
	presentElided() {
		// The canvas keeps showing the last frame
	},
	clipboardCopy(text) {
		clipboardText = text;
		post({ type: 'copy', text });
	},
	clipboardPaste() {
		return clipboardText;
	},
	openURL(url) {
		post({ type: 'openURL', url });
	},
	// Local servers (sg_socket.c): the page asks for the address the
	// browser was sent to, which the server would have received
	socketListen(port, on) {
		if (on) {
			sockets.set(port, { url: null, cancelled: false });
		} else {
			sockets.delete(port);
		}
		post({ type: 'listen', port, on });
	},
	socketPoll(port) {
		const s = sockets.get(port);
		if (!s) {
			return { url: null, cancelled: true };
		}
		const r = { url: s.url, cancelled: s.cancelled };
		s.url = null;
		return r;
	},
	setTitle(title) {
		post({ type: 'title', title });
	},
	conPrint(text) {
		if (params.console !== undefined) {
			post({ type: 'log', text });
		}
		consoleLines.push(text);
		if (consoleLines.length > 2000) {
			consoleLines.splice(0, 1000);
		}
	},
	exit(message) {
		exited = true;
		persist().finally(() => {
			post({ type: 'exit', message: message || null });
		});
	},
	fsDirty() {
		fsDirty = true;
	},
	fetchStart(url, method, headers, body, follow, userAgent) {
		const id = nextRequestId++;
		const req = { url, method, headers, body, follow, userAgent, state: 0, sync: false };
		requests.set(id, req);
		// Started after the current call returns, unless fetchSync takes it
		queueMicrotask(() => {
			if (!req.sync && requests.get(id) === req) {
				runRequest(req).then(() => wakeForIO());
			}
		});
		return id;
	},
	fetchPoll(id) {
		const req = requests.get(id);
		return req ? req.state : -1;
	},
	fetchResult(id) {
		const req = requests.get(id) || { state: -1, error: 'no such request' };
		return {
			status: req.status || 0,
			headers: req.headers || '',
			body: req.state === 1 ? req.body : null,
			error: req.error || null,
			url: req.finalURL || req.url,
		};
	},
	fetchFree(id) {
		requests.delete(id);
	},
	fetchSync(id) {
		const req = requests.get(id);
		if (req) {
			req.sync = true;
			runRequestSync(req);
		}
	},
};

// ---------- Frame loop ----------

const hasRAF = typeof self.requestAnimationFrame === 'function';
let framePending = false;
let sleepUntil = 0;
let wakeTimer = 0;

function scheduleFrame() {
	if (framePending || exited) {
		return;
	}
	framePending = true;
	if (hasRAF) {
		self.requestAnimationFrame(frame);
	} else {
		setTimeout(() => frame(performance.now()), 1000 / 60);
	}
}

/* Something happened that the program should see: end a throttled sleep */
function wake() {
	sleepUntil = 0;
	scheduleFrame();
}

function wakeForIO() {
	// A sub script's transfer completed
	scheduleFrame();
}

const stats = { start: 0, last: 0, frames: 0, work: 0, maxWork: 0, uploads: 0, lua: 0, drawn: 0, maxInterval: 0 };

function frameStats(now, f0, f1, f2) {
	const st = stats;
	if (st.last) {
		st.maxInterval = Math.max(st.maxInterval, now - st.last);
	}
	st.last = now;
	if (!st.start) {
		st.start = now;
	}
	st.frames++;
	st.work += f2 - f0;
	st.uploads += f1 - f0;
	st.lua += Module._pobweb_frame_lua();
	st.maxWork = Math.max(st.maxWork, f2 - f0);
	if (now - st.start >= 2000) {
		const n = st.frames;
		console.log(`[timing] ${n} frames (${st.drawn} drawn), ${(1000 * n / (now - st.start)).toFixed(1)} fps; ` +
			`work avg ${(st.work / n).toFixed(1)} ms (OnFrame ${(st.lua / n).toFixed(1)} ms), max ${st.maxWork.toFixed(1)} ms; ` +
			`uploads avg ${(st.uploads / n).toFixed(1)} ms; max interval ${st.maxInterval.toFixed(1)} ms; ` +
			`images loading ${loader.pending}, uploading ${renderer.uploadQueue.length}`);
		Object.assign(st, { start: now, frames: 0, work: 0, maxWork: 0, uploads: 0, lua: 0, drawn: 0, maxInterval: 0 });
	}
}

/* ?gldebug: report the GPU and any WebGL errors (each frame; getError
 * waits for the GPU, so only when asked) */
let glDebugInfo = false;
function glDebugCheck() {
	const gl = renderer.gl;
	if (!glDebugInfo) {
		glDebugInfo = true;
		// RENDERER names the GPU in Firefox; Chromium and Safari mask it and
		// still need the (in Firefox deprecated) debug extension
		let vendor = gl.getParameter(gl.VENDOR), name = gl.getParameter(gl.RENDERER);
		if (name === 'WebKit WebGL') {
			const ext = gl.getExtension('WEBGL_debug_renderer_info');
			if (ext) {
				vendor = gl.getParameter(ext.UNMASKED_VENDOR_WEBGL);
				name = gl.getParameter(ext.UNMASKED_RENDERER_WEBGL);
			}
		}
		console.log(`[gldebug] ${vendor} / ${name}; ` +
			`${gl.getParameter(gl.VERSION)}; texture units ${renderer.maxTexUnits}, max size ${renderer.maxTexSize}; ` +
			`BC7 ${renderer.supportsBC7}, S3TC ${renderer.supportsS3TC}; lost ${gl.isContextLost()}`);
	}
	for (let e = gl.getError(), n = 0; e !== gl.NO_ERROR && n < 8; e = gl.getError(), n++) {
		console.warn(`[gldebug] WebGL error 0x${e.toString(16)} (${renderer.textures.size} textures, ${renderer.uploadQueue.length} uploading)`);
	}
}

function frame(now) {
	framePending = false;
	if (exited) {
		return;
	}
	if (now < sleepUntil) {
		// Throttled (SimpleGraphic sleeps 100 ms between frames when the
		// window is in the background)
		clearTimeout(wakeTimer);
		wakeTimer = setTimeout(scheduleFrame, sleepUntil - now);
		return;
	}
	const f0 = performance.now();
	renderer.processUploads();
	const f1 = performance.now();
	const r = Module._pobweb_frame();
	if (params.gldebug !== undefined) {
		glDebugCheck();
	}
	if (renderer.drewPending) {
		// Part of this frame was drawn without its pixels: draw the next one
		// even if it is the same (the program's view of a texture is "loaded"
		// once decoded, while the upload to the GPU can take a few frames, and
		// a lost context uploads everything again)
		renderer.drewPending = false;
		Module._pobweb_invalidate();
	}
	if (params.timing !== undefined) {
		frameStats(now, f0, f1, performance.now());
		if (started && !imagesShown && loader.pending === 0 && renderer.uploadQueue.length === 0) {
			imagesShown = true;
			timing('images loaded and uploaded');
		}
	}
	if (fsDirty) {
		fsDirty = false;
		schedulePersist();
	}
	if (r === 3) {
		exited = true;
		return;
	}
	if (!started) {
		started = true;
		timing('first frame done');
		recordStartupImages();
		post({ type: 'ready' });
	}
	sleepUntil = (r === 1 || r === 2) ? now + 100 : 0;
	scheduleFrame();
}

// ---------- Messages from the page ----------

function applyWindow() {
	renderer.resize(win.fbW, win.fbH);
	Module._pobweb_set_window(win.cssW, win.cssH, win.fbW, win.fbH, win.dpr);
}

function applyFocus() {
	Module._pobweb_set_focus(focus.visible ? 1 : 0, focus.active ? 1 : 0, focus.cursorOver ? 1 : 0);
}

function handleInput(msg) {
	switch (msg.type) {
	case 'resize':
		win = msg;
		if (Module) {
			applyWindow();
			wake();
		}
		break;
	case 'focus':
		focus = msg;
		if (Module) {
			applyFocus();
			wake();
		}
		break;
	case 'cursor':
		cursor = msg;
		if (Module) {
			Module._pobweb_set_cursor(msg.x, msg.y);
			wake();
		}
		break;
	case 'key':
		if (started && !exited) {
			Module._pobweb_key(msg.key, msg.event);
			if (fsDirty) {
				fsDirty = false;
				schedulePersist();
			}
			wake();
		}
		break;
	case 'releaseKeys':
		if (started && !exited) {
			Module._pobweb_release_keys();
		}
		break;
	case 'clipboard':
		clipboardText = msg.text;
		break;
	case 'redirect': {
		// The address for a local server (socketListen), or a cancel
		const s = sockets.get(msg.port);
		if (s) {
			if (msg.url) {
				s.url = msg.url;
			} else {
				s.cancelled = true;
			}
			wake();
		}
		break;
	}
	case 'closeRequest':
		if (started && !exited) {
			Module._pobweb_can_exit();
			wake();
		}
		persist();
		break;
	case 'pagehide':
		persist();
		break;
	}
}

self.onmessage = (e) => {
	const msg = e.data;
	if (msg.type === 'init') {
		init(msg).catch((err) => {
			console.error(err);
			fail(`Path of Building could not start:\n${err && err.message || err}`);
		});
	} else if (!Module) {
		if (msg.type === 'resize' || msg.type === 'focus' || msg.type === 'cursor' || msg.type === 'clipboard') {
			handleInput(msg);
		}
	} else {
		handleInput(msg);
	}
};

async function loadConfig() {
	try {
		const res = await fetch(new URL('config.json', base), { cache: 'no-cache' });
		if (res.ok) {
			return await res.json();
		}
	} catch { /* optional */ }
	return {};
}

/*
 * The images the program asked for first in the previous session, as
 * [path, flags]: kept in IndexedDB (a cache, apart from the user's files)
 * to fetch and decode them while the program starts.
 */
const STARTUP_DB = 'pobweb-cache';
const STARTUP_KEY = 'startup-images';
const RECORD_TIME = 10000;     // ms after the first frame

function cacheDB() {
	return new Promise((resolve, reject) => {
		const req = indexedDB.open(STARTUP_DB, 1);
		req.onupgradeneeded = () => req.result.createObjectStore('kv');
		req.onsuccess = () => resolve(req.result);
		req.onerror = () => reject(req.error);
	});
}

async function loadStartupImages() {
	try {
		const db = await cacheDB();
		return await new Promise((resolve) => {
			const req = db.transaction('kv').objectStore('kv').get(STARTUP_KEY);
			req.onsuccess = () => resolve(Array.isArray(req.result) ? req.result : []);
			req.onerror = () => resolve([]);
		});
	} catch {
		return [];
	}
}

async function saveStartupImages(list) {
	try {
		const db = await cacheDB();
		db.transaction('kv', 'readwrite').objectStore('kv').put(list, STARTUP_KEY);
	} catch { /* only an optimization */ }
}

function recordStartupImages() {
	setTimeout(() => {
		const seen = new Set();
		const list = [];
		for (const [path, flags] of loader.takeRecord() || []) {
			const key = `${flags}|${path}`;
			const name = appName(path);
			if (!seen.has(key) && name !== null && name in index.lazy) {
				seen.add(key);
				list.push([path, flags]);
			}
		}
		loader.dropPrefetched();
		saveStartupImages(list);
	}, RECORD_TIME);
}

async function init(msg) {
	canvas = msg.canvas;
	params = msg.params || {};
	win = { cssW: msg.cssW, cssH: msg.cssH, fbW: msg.fbW, fbH: msg.fbH, dpr: msg.dpr };
	focus = { visible: msg.visible, active: msg.active, cursorOver: false };
	status('Starting...');

	// The renderer and decode workers start while the program downloads
	renderer = new Renderer(canvas, () => {
		if (Module) {
			Module._pobweb_invalidate();
			wake();
		}
	});
	loader = new TextureLoader({
		renderer,
		workers: Math.max(2, Math.min(4, (navigator.hardwareConcurrency || 4) - 2)),
		source(path) {
			const name = appName(path);
			if (name !== null && name in index.lazy && lazyNode(`${APP}/${name}`)) {
				return { urls: lazyURLs(name) };
			}
			try {
				const data = Module.FS.readFile(path);
				return { bytes: data };
			} catch {
				return null;
			}
		},
		onEvent(id, st, width, height, layers, error) {
			Module._pobweb_tex_event(id, st, width, height, layers, error);
			if (st === TEX_DONE) {
				wake();
			}
		},
	});
	renderer.onReload = (id, path, flags) => loader.load(id, path, flags, 0x7FFFFFFF);
	loader.record();
	const startupImages = loadStartupImages();

	const [cfg, idx] = await Promise.all([
		loadConfig(),
		fetch(new URL('files.json', base), { cache: 'no-cache' }).then((r) => {
			if (!r.ok) {
				throw new Error(`Couldn't download the file index (HTTP ${r.status})`);
			}
			return r.json();
		}),
	]);
	config = cfg;
	index = idx;
	startupImages.then((list) => {
		for (const [path, flags] of list) {
			const name = appName(path);
			if (name !== null && name in index.lazy) {
				loader.prefetch(path, flags, lazyURLs(name));
			}
		}
		timing(`prefetching ${list.length} images`);
	});

	const modulePromise = createPob({
		pob: platform,
		print: (t) => console.log(t),
		printErr: (t) => console.warn(t),
		locateFile: (path) => new URL(path, base).href,
	});
	const corePromise = fetchCore(index.core, index.coreSize);
	const [mod, pack] = await Promise.all([modulePromise, corePromise]);
	timing('module and core pack ready');
	Module = mod;
	const FS = Module.FS;

	status('Preparing...');
	unpackCore(FS, pack);
	FS.mkdirTree(USER_ROOT);
	FS.mount(Module.IDBFS, { autoPersist: false }, USER_ROOT);
	timing('core unpacked');
	await syncfs(true);
	FS.mkdirTree(USER_DOCS);
	timing('user files loaded');

	applyWindow();
	applyFocus();
	Module._pobweb_set_cursor(cursor.x, cursor.y);

	status('Loading...');
	const scriptName = Module.stringToNewUTF8(`${APP}/Launch.lua`);
	const runtimePath = Module.stringToNewUTF8(APP);
	const userPath = Module.stringToNewUTF8(USER_DOCS);
	const r = Module._pobweb_init(scriptName, runtimePath, userPath, renderer.maxTexSize,
		renderer.supportsBC7 ? 1 : 0, renderer.supportsS3TC ? 1 : 0, renderer.maxTexUnits);
	timing('script initialised');
	if (fsDirty) {
		fsDirty = false;
		schedulePersist();
	}
	if (r === 3) {
		exited = true;
		return;
	}
	scheduleFrame();
}
