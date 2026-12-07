/*
 * Decode worker: fetches and decodes images with codec.wasm (the decoder of
 * the host, web/host/codec.c), off the thread that runs the program.
 *
 * Request:  { id, url | bytes, name, flags, maxDim, bc7, s3tc }
 * Response: { id, error } or { id, format, srgb, width, height, layers,
 *             levels, levelSizes, data (ArrayBuffer, transferred) }
 */
import createCodec from './codec.mjs';

const codecReady = createCodec();
const queue = [];
let busy = false;

async function handle(req) {
	const codec = await codecReady;
	let bytes = req.bytes;
	if (!bytes) {
		const res = await fetch(req.url);
		if (!res.ok) {
			throw new Error(`HTTP ${res.status}`);
		}
		bytes = new Uint8Array(await res.arrayBuffer());
	}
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
		const req = queue.shift();
		let out;
		try {
			out = await handle(req);
		} catch (e) {
			out = { id: req.id, error: String(e && e.message || e) };
		}
		self.postMessage(out, out.data ? [out.data] : []);
	}
	busy = false;
}

self.onmessage = (e) => {
	queue.push(e.data);
	pump();
};
