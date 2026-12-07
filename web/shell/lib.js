/*
 * The js_* imports of the host (declared at the end of web/host/sg.h).
 *
 * Each import forwards to the runtime object that worker.js passes to the
 * module as Module.pob, so this file stays a thin, stable binding: the
 * runtime is written in plain JavaScript in worker.js, gl.js and textures.js.
 */
addToLibrary({
	$pobStr: (ptr) => (ptr ? UTF8ToString(ptr) : null),
	$pobNewStr: (str) => (str == null ? 0 : stringToNewUTF8(str)),

	js_tex_upload__deps: [],
	js_tex_upload: (id, flags, format, srgb, width, height, layers, levels, data, levelSizes) => {
		Module.pob.texUpload(id, flags, format, srgb, width, height, layers, levels, data, levelSizes);
	},
	js_tex_load__deps: ['$pobStr'],
	js_tex_load: (id, path, flags, pri) => {
		Module.pob.texLoad(id, pobStr(path), flags, pri);
	},
	js_tex_priority: (id, pri) => {
		Module.pob.texPriority(id, pri);
	},
	js_tex_free: (id) => {
		Module.pob.texFree(id);
	},
	js_asset_info__deps: ['$pobStr'],
	js_asset_info: (path, info) => Module.pob.assetInfo(pobStr(path), info),

	js_render: (batches, numBatches, vertices, numQuads, clearColor) => {
		Module.pob.render(batches, numBatches, vertices, numQuads, clearColor);
	},
	js_present_elided: () => {
		Module.pob.presentElided();
	},

	js_clipboard_copy__deps: ['$pobStr'],
	js_clipboard_copy: (text) => {
		Module.pob.clipboardCopy(pobStr(text));
	},
	js_clipboard_paste__deps: ['$pobNewStr'],
	js_clipboard_paste: () => pobNewStr(Module.pob.clipboardPaste()),
	js_open_url__deps: ['$pobStr'],
	js_open_url: (url) => {
		Module.pob.openURL(pobStr(url));
	},
	js_set_title__deps: ['$pobStr'],
	js_set_title: (title) => {
		Module.pob.setTitle(pobStr(title));
	},
	js_con_print__deps: ['$pobStr'],
	js_con_print: (text) => {
		Module.pob.conPrint(pobStr(text));
	},
	js_exit__deps: ['$pobStr'],
	js_exit: (msg) => {
		Module.pob.exit(pobStr(msg));
	},
	js_fs_dirty: () => {
		Module.pob.fsDirty();
	},
	js_now: () => performance.now(),

	js_fetch__deps: ['$pobStr'],
	js_fetch: (url, method, headers, body, bodyLen, follow, userAgent) => Module.pob.fetchStart(
		pobStr(url), pobStr(method), pobStr(headers),
		bodyLen ? HEAPU8.slice(body, body + bodyLen) : null, !!follow, pobStr(userAgent)),
	js_fetch_poll: (id) => Module.pob.fetchPoll(id),
	js_fetch_status: (id) => Module.pob.fetchResult(id).status,
	js_fetch_headers__deps: ['$pobNewStr'],
	js_fetch_headers: (id) => pobNewStr(Module.pob.fetchResult(id).headers),
	js_fetch_body: (id, lenPtr) => {
		const body = Module.pob.fetchResult(id).body;
		const len = body ? body.length : 0;
		HEAPU32[lenPtr >> 2] = len;
		if (!len) {
			return 0;
		}
		const ptr = _malloc(len);
		HEAPU8.set(body, ptr);
		return ptr;
	},
	js_fetch_error__deps: ['$pobNewStr'],
	js_fetch_error: (id) => pobNewStr(Module.pob.fetchResult(id).error),
	js_fetch_url__deps: ['$pobNewStr'],
	js_fetch_url: (id) => pobNewStr(Module.pob.fetchResult(id).url),
	js_fetch_free: (id) => {
		Module.pob.fetchFree(id);
	},
	js_fetch_sync: (id) => {
		Module.pob.fetchSync(id);
	},

	js_socket_listen: (port, on) => {
		Module.pob.socketListen(port, !!on);
	},
	js_socket_poll__deps: ['$pobNewStr'],
	js_socket_poll: (port, statePtr) => {
		const r = Module.pob.socketPoll(port);
		HEAP32[statePtr >> 2] = r.cancelled ? -1 : 0;
		return pobNewStr(r.url);
	},
});
