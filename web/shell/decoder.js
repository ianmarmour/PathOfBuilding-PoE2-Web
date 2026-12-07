/*
 * Decode worker: fetches and decodes images with codec.wasm (the decoder of
 * the host, web/host/codec.c), off the thread that runs the program.
 *
 * Request:  { id, urls | bytes, name, flags, maxDim, bc7, s3tc }  (urls: the
 *           file, or its parts in order)
 * Response: { id, error } or { id, format, srgb, width, height, layers,
 *             levels, levelSizes, data (ArrayBuffer, transferred) }
 *
 * Every request's download starts when it arrives, so a worker has several
 * downloads going at once; images are decoded one at a time, in the order
 * of the requests (the loader sends the most urgent first) among those
 * already downloaded.
 */
import createCodec from './codec.mjs';

const codecReady = createCodec();
const queue = [];          // requests in arrival order: { req, bytes, error, done }
let busy = false;
let wake = null;           // resolves the wait for a download

function download(item) {
	const req = item.req;
	const got = req.bytes ? Promise.resolve(req.bytes) : Promise.all(req.urls.map(async (url) => {
		const res = await fetch(url);
		if (!res.ok) {
			throw new Error(`HTTP ${res.status}`);
		}
		return new Uint8Array(await res.arrayBuffer());
	})).then((parts) => {
		if (parts.length === 1) {
			return parts[0];
		}
		const bytes = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
		let offset = 0;
		for (const p of parts) {
			bytes.set(p, offset);
			offset += p.length;
		}
		return bytes;
	});
	got.then((bytes) => {
		item.bytes = bytes;
	}, (e) => {
		item.error = e;
	}).finally(() => {
		item.done = true;
		if (wake) {
			const w = wake;
			wake = null;
			w();
		}
	});
}

function decode(codec, req, bytes) {
	const src = codec._malloc(bytes.length || 1);
	codec.HEAPU8.set(bytes, src);
	const name = codec.stringToNewUTF8(req.name);
	try {
		const r = codec._codec_decode(src, bytes.length, name, req.flags, req.maxDim, req.bc7 ? 1 : 0, req.s3tc ? 1 : 0, 0) >> 2;
		const res = codec.HEAP32;
		if (res[r]) {
			return { id: req.id, error: codec.UTF8ToString(res[r + 25]) || 'cannot load image' };
		}
		const levels = res[r + 6];
		const levelSizes = Array.from(res.subarray(r + 9, r + 9 + levels));
		const dataPtr = res[r + 7] >>> 0;
		const size = res[r + 8] >>> 0;
		const data = codec.HEAPU8.slice(dataPtr, dataPtr + size).buffer;
		return {
			id: req.id,
			format: res[r + 1],
			srgb: res[r + 2],
			width: res[r + 3],
			height: res[r + 4],
			layers: res[r + 5],
			levels,
			levelSizes,
			data,
		};
	} finally {
		codec._codec_release();
		codec._free(src);
		codec._free(name);
	}
}

async function pump() {
	if (busy) {
		return;
	}
	busy = true;
	while (queue.length) {
		const i = queue.findIndex((item) => item.done);
		if (i < 0) {
			await new Promise((resolve) => { wake = resolve; });
			continue;
		}
		const { req, bytes, error } = queue.splice(i, 1)[0];
		let out;
		try {
			if (error) {
				throw error;
			}
			out = decode(await codecReady, req, bytes);
		} catch (e) {
			out = { id: req.id, error: String(e && e.message || e) };
		}
		self.postMessage(out, out.data ? [out.data] : []);
	}
	busy = false;
}

self.onmessage = (e) => {
	const item = { req: e.data, bytes: null, error: null, done: false };
	queue.push(item);
	download(item);
	pump();
};
